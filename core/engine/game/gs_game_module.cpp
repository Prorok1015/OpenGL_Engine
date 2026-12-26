#include <snk/game/gs_game_module.h>
#include "gs_module_images.h"
#include <snk/command/cmd_registry.h>
#include <snk/config/cfg_variables.h>
#include <snk/game/gs_audio_settings.h>
#include <snk/game/gs_game_settings_registry.h>
#include <snk/game/gs_package_assets.h>
#include <snk/game/gs_player_bindings.h>
#include <snk/game/gs_saves.h>
#include <snk/game/gs_setting_delivery.h>
#include <snk/game/gs_settings.h>
#include <snk/game/gs_user_settings_file.h>
#include <snk/input/inp_input_router.h>
#include <snk/render/rnd_material_instance_cache.h>
#include <snk/render/rnd_pipeline_pass.h>
#include <snk/render/rnd_pipeline_pass_registry.h>
#include <snk/render/rnd_render_system.h>
#include <snk/render/shader/rnd_material_compiler.h>
#include <snk/render/text/rnd_text_services.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_hot_reload_manager.h>
#include <snk/scene/scn_schema_components.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/logger/engine_log_sinks.h>
#include <algorithm>
#include <format>
#include <memory>
#include <stdexcept>
#include <utility>

namespace {

	// A non-owning entry: the layer owns the service.
	template<class T>
	std::shared_ptr<T> borrowed(T& object)
	{
		return std::shared_ptr<T>(std::shared_ptr<void>{}, &object);
	}

	class game_module_layer final : public app::modules::module_layer
	{
	public:
		game_module_layer(scn::context_manager& contexts, ds::app_data_storage& root, ds::task_system* tasks, std::string& current,
			std::string_view module)
			: m_contexts(contexts)
			, m_tasks(tasks)
			, m_current(current)
			, m_storage(&root, ds::app_data_storage::isolated)
		{
			// The game layer moves to it in activate(), once the module has registered: the worlds built then see the
			// module's systems and types.
			m_layer = &m_contexts.create_layer(m_tasks);
			m_layer->resources().limit_writes_to(gs::module_resource_prefix(module));
			m_storage.attach(borrowed(*m_layer));
			m_storage.attach(borrowed(m_layer->resources()));
			m_storage.attach(borrowed(m_layer->descs()));
			m_storage.attach(borrowed(m_layer->assembler()));
			m_storage.attach(borrowed(m_layer->systems()));
			m_storage.attach(borrowed(m_layer->components()));
			// Borrowed like the rest: the layer destroys its hot reload manager while its resources are still there.
			m_storage.attach(borrowed(*m_layer->hot_reload()));
			// scn::measure_text takes the module's storage and reads the engine's text services through it (#1655).
			m_storage.expose<rnd::text_services>();
			// Plain data and exported calls only, made for modules; res::save_service under it stays hidden (#1901).
			m_storage.expose<gs::saves>();
			// Not gs::input_actions under it: its update and set_user_folder are the host's (#1902).
			m_storage.expose<gs::player_bindings>();
			cfg::reset_unused_warnings();
			m_storage.construct<gs::game_settings>(root.has_value<gs::user_settings>() ? &root.require<gs::user_settings>() : nullptr);
			m_storage.construct<gs::module_context>(*m_layer, root.require_shared<cmd::command_registry>().get(), m_tasks,
				root.has_value<inp::input_router>() ? &root.require<inp::input_router>() : nullptr, &m_contexts,
				root.has_value<rnd::render_system>() ? &root.require<rnd::render_system>() : nullptr,
				root.has_value<gs::package_assets>() ? &root.require<gs::package_assets>() : nullptr, module,
				root.has_value<loc::localization>() ? &root.require<loc::localization>() : nullptr);
			if (root.has_value<gs::setting_delivery>()) {
				m_delivery = &root.require<gs::setting_delivery>();
				m_delivery->bind(m_storage.require<gs::game_settings>(), *m_layer, m_contexts);
			}
			if (root.has_value<gs::game_settings_registry>()) {
				m_registry = &root.require<gs::game_settings_registry>();
				try {
					m_registry->add(module, m_storage.require<gs::game_settings>());
				} catch (...) {
					// The destructor does not run for a constructor that throws: the delivery must not keep the settings.
					if (m_delivery) m_delivery->unbind(m_storage.require<gs::game_settings>());
					throw;
				}
			}
			if (root.has_value<rnd::render_system>()) {
				m_render = &root.require<rnd::render_system>();
				m_compiler_at_load = m_render->material_compiler();
			}
			m_current = module;
		}

		~game_module_layer() override
		{
			// Its tasks, its worlds (the set "level" goes with the change of the game layer), the rest of the layer,
			// then the module's services: none of them may run the module's code after the layer is gone.
			// gs::game_module::shutdown_services already stopped the tasks and ran their continuations, before the module's
			// shutdown_content (#579); this finds nothing left then, and covers a layer whose module never got that far.
			if (m_registry) m_registry->remove(m_storage.require<gs::game_settings>());
			if (m_delivery) m_delivery->unbind(m_storage.require<gs::game_settings>());
			m_layer->stop_tasks();
			// Stopping them queued the main-thread continuations of the module's tasks (then_main, with an owner or
			// without): they run now, while the layer is there, so none of them holds the module's code past its unload
			// (#406). Only those: the rest of the main queue waits for its frame.
			ds::detail::run_pending_main(m_layer->tasks());
			m_storage.require<gs::module_context>().withdraw_package_assets();
			// Already gone, unless the module's shutdown threw before that.
			m_storage.require<gs::module_context>().release_pass_types();
			// After the continuations above, which may still register one.
			m_storage.require<gs::module_context>().release_images();
			// Before destroy_layer like the registry's remove() above; the two do not depend on each other.
			restore_material_compiler();
			if (m_active) {
				m_contexts.set_game_layer(&m_contexts.create_layer(m_tasks));
			}
			destroy(*m_layer);
			m_storage = ds::app_data_storage{};
			m_current.clear();
		}

		// From inside one of the module's callbacks (a continuation of its tasks, or a callback held by layer.tasks())
		// the unload would destroy the code that runs it.
		std::string unload_refusal() const override
		{
			if (ds::detail::running_callbacks(m_layer->tasks()) > 0) {
				return "called from inside one of the module's callbacks; unload from a main-queue item of the engine "
					"(task_system::post_main) instead";
			}
			// A system or a bus subscriber (WORLD_BUS 3.4) of the module would be on the stack.
			if (m_contexts.any_updating()) {
				return "called during the scene's update (a system or a bus subscriber); unload from a main-queue item of "
					"the engine (task_system::post_main) instead";
			}
			if (m_render && m_render->running_passes()) {
				return "called while a frame is drawn or a pipeline is built (a render pass of the module may be running); unload from "
					"a main-queue item of the engine (task_system::post_main) instead";
			}
			return {};
		}

		// The new layer becomes the game layer before the empty one goes, so the game layer changes once.
		void activate() override
		{
			auto* previous = m_contexts.game_layer();
			// Before the swap: a throwing layer-change callback leaves m_layer as the game layer, and the destructor
			// must then put a fresh one in its place.
			m_active = true;
			if (m_render && m_render->material_compiler() != m_compiler_at_load) {
				m_registered_compiler = m_render->material_compiler().get();
			}
			gs::audio_settings::declare(m_storage.require<gs::game_settings>());
			// The module has registered: a value of game/ that no setting claims is a typo or belongs to a module that is not loaded.
			cfg::warn_unused_layers();
			m_contexts.set_game_layer(m_layer);
			if (previous) {
				destroy(*previous);
			}
		}

		game_module_layer(const game_module_layer&) = delete;
		game_module_layer& operator=(const game_module_layer&) = delete;

		ds::app_data_storage& storage() override { return m_storage; }

	private:
		void destroy(scn::scene_layer& layer)
		{
			if (m_render) m_render->material_instances().release_instances();
			m_contexts.destroy_layer(layer);
		}

		// A compiler the module left set would run its code after the module is unloaded (#1542): the one from before
		// the load goes back. Also over another one wrapped on top of the module's (wrapping is last in, first out only):
		// losing that wrapper can be repaired, calling unloaded code cannot.
		void restore_material_compiler()
		{
			if (!m_render) {
				return;
			}
			const auto current = m_render->material_compiler();
			if (current == m_compiler_at_load) {
				return;
			}
			if (m_registered_compiler && current.get() != m_registered_compiler) {
				egLOG_ERROR("app", "module '{}': its material compiler was wrapped by another, which is dropped too; wrap and "
					"unwrap in last in, first out order", m_current);
			} else {
				egLOG_WARN("app", "module '{}' left its material compiler set; the compiler from before its load is put back", m_current);
			}
			m_render->set_material_compiler(m_compiler_at_load);
		}

		scn::context_manager& m_contexts;
		ds::task_system* m_tasks = nullptr;
		std::string& m_current;
		gs::setting_delivery* m_delivery = nullptr;
		gs::game_settings_registry* m_registry = nullptr;
		scn::scene_layer* m_layer = nullptr;
		bool m_active = false;
		rnd::render_system* m_render = nullptr;
		std::shared_ptr<rnd::material_compiler_interface> m_compiler_at_load;
		const rnd::material_compiler_interface* m_registered_compiler = nullptr;
		ds::app_data_storage m_storage;
	};

}

bool gs::module_context::add_command(cmd::command_desc desc)
{
	if (!m_commands) {
		egLOG_ERROR("app", "module_context: no command registry, command '{}' not added", desc.id);
		return false;
	}
	cmd::registration added = m_commands->add(std::move(desc));
	if (!added.active()) {
		return false;
	}
	m_layer.keep(std::move(added));
	return true;
}

ds::task_handle<void> gs::module_context::run(ds::lane lane, ds::task_desc desc, std::function<void(ds::task_context&)> fn)
{
	ASSERT_MSG(m_tasks, "module_context::run: the layer has no task system");
	if (!m_tasks) {
		return {};
	}
	// Started by a system of one of the layer's sets: Stop of a Play set cancels it, the level's tasks go on. Only the
	// main thread builds and updates sets; from a task of a set (or its continuation) the child joins that set in ds.
	const scn::context_set* set = m_tasks->on_main() ? scn::context_set::current() : nullptr;
	if (set && set->layer() == &m_layer) {
		return m_tasks->run(lane, std::move(desc), m_layer.tasks(), set->tasks(), std::move(fn));
	}
	return m_tasks->run(lane, std::move(desc), m_layer.tasks(), std::move(fn));
}

namespace {

	// What the layer keeps for the module's input stack layers: when the layer is destroyed it takes them out of every set. The
	// router may already be gone (the application shutting down), which its liveness token says.
	class module_input_cleanup
	{
	public:
		explicit module_input_cleanup(std::weak_ptr<inp::input_router*> router) : m_router(std::move(router)) {}
		module_input_cleanup(module_input_cleanup&&) noexcept = default;
		module_input_cleanup& operator=(module_input_cleanup&&) noexcept = default;
		~module_input_cleanup()
		{
			if (const auto alive = m_router.lock(); alive && *alive) (*alive)->remove_owner(inp::layer_owner::module);
		}

	private:
		std::weak_ptr<inp::input_router*> m_router;
	};

}

loc::localization& gs::module_context::localization() const
{
	ASSERT_MSG(m_localization, "module_context::localization: the engine has no localization service");
	return *m_localization;
}

gs::module_context::module_context(scn::scene_layer& layer, cmd::command_registry* commands, ds::task_system* tasks,
	inp::input_router* input, scn::context_manager* contexts, rnd::render_system* render, gs::package_assets* assets,
	std::string_view module, loc::localization* localization)
	: m_layer(layer), m_commands(commands), m_tasks(tasks), m_input(input), m_contexts(contexts), m_render(render),
	m_package_assets(assets), m_module(module), m_localization(localization)
{
	if (m_input) m_layer.keep(module_input_cleanup{ m_input->liveness() });
	if (!m_render) {
		m_no_images = "the engine draws nothing";
		return;
	}
	const res::tag root{ m_layer.resources().write_prefix() };
	std::string_view owner = root.relative();
	if (constexpr std::string_view folder = "modules/"; owner.starts_with(folder)) owner.remove_prefix(folder.size());
	if (owner.ends_with('/')) owner.remove_suffix(1);
	if (const std::string why = module_images::name_problem(owner); !why.empty()) {
		m_no_images = std::format("the module's name cannot be a part of a tag: {}", why);
		return;
	}
	m_images = std::make_shared<module_images>(m_render->get_texture_manager(), owner);
}

gs::module_images* gs::module_context::images_here(std::string_view call) const
{
	if (!m_images) {
		return nullptr;
	}
	if (!m_images->textures().on_owner_thread()) {
		egLOG_ERROR("render/texture", "module_context::{}: main thread only, use then_main", call);
		return nullptr;
	}
	return m_images.get();
}

scn::context_set* gs::module_context::running_set() const
{
	if (scn::context_set* set = scn::context_set::current()) {
		return set->layer() == &m_layer ? set : nullptr;
	}
	scn::context_set* running = nullptr;
	if (m_contexts) {
		m_contexts->for_each_set([&](scn::context_set& set) {
			if (set.layer() == &m_layer && ds::detail::running_in_group(set.tasks())) running = &set;
		});
	}
	return running;
}

res::tag gs::module_context::register_runtime(std::string_view name, const std::function<rnd::texture_id(const res::tag&)>& add)
{
	if (!m_images) {
		if (!m_no_images_said.exchange(true)) egLOG_ERROR("render/texture", "the module registers no images: {}", m_no_images);
		return {};
	}
	module_images* images = images_here("register_image");
	if (!images) {
		return {};
	}
	if (images->closed()) {
		egLOG_ERROR("render/texture", "the module's image is not registered: the module is being unloaded");
		return {};
	}
	scn::context_set* set = running_set();
	const res::tag image = images->tag_for(set, name);
	if (!image.is_valid() || !images->has_room_for(image) || !add(image).is_valid()) {
		return {};
	}
	images->add(m_images, image, set);
	return image;
}

res::tag gs::module_context::register_image(std::string_view name, std::span<const std::byte> encoded, rnd::runtime_image_options options)
{
	return register_runtime(name, [&](const res::tag& image) { return m_images->textures().register_image(image, encoded, options); });
}

res::tag gs::module_context::register_pixels(std::string_view name, std::span<const std::uint8_t> rgba, glm::ivec2 size,
	rnd::runtime_image_options options)
{
	return register_runtime(name, [&](const res::tag& image) { return m_images->textures().register_pixels(image, rgba, size, options); });
}

bool gs::module_context::release_image(const res::tag& image)
{
	module_images* images = images_here("release_image");
	return images && images->release(image);
}

bool gs::module_context::image_ready(const res::tag& image) const
{
	const module_images* images = images_here("image_ready");
	return images && images->contains(image) && images->textures().is_ready(images->textures().id_of(image));
}

bool gs::module_context::image_failed(const res::tag& image) const
{
	const module_images* images = images_here("image_failed");
	return images && images->contains(image)
		&& (images->textures().registration_failed(image) || images->textures().has_failed(images->textures().id_of(image)));
}

void gs::module_context::release_images()
{
	if (m_images) m_images->close();
}

bool gs::module_context::package_asset(std::string_view tag)
{
	const res::tag asset{ tag };
	if (asset.protocol() != res::tag::default_protocol() || asset.relative().empty()) {
		egLOG_ERROR("project/package", "module '{}': package_asset(\"{}\"): expected a res:// file, or a folder ending with '/'", m_module, tag);
		return false;
	}
	if (m_package_assets) {
		m_package_assets->add(&m_layer, m_module, asset.view());
	}
	return true;
}

void gs::module_context::withdraw_package_assets()
{
	if (m_package_assets) {
		m_package_assets->remove(&m_layer);
	}
}

bool gs::module_context::register_component(desc::type_schema schema)
{
	return register_component(std::move(schema), json::array{});
}

bool gs::module_context::register_component(desc::type_schema schema, const json::array& migrations)
{
	if (!m_contexts) {
		egLOG_ERROR("scene", "module_context::register_component('{}'): the engine has no context manager", schema.name);
		return false;
	}
	auto registration = scn::register_schema_component(*m_contexts, m_layer, std::move(schema), migrations);
	if (!registration) {
		return false;
	}
	m_layer.keep(std::move(registration));
	return true;
}

bool gs::module_context::mark_document(std::string_view type_name)
{
	return m_layer.descs().mark_document(type_name);
}

bool gs::module_context::register_pass_type(std::unique_ptr<rnd::pipeline_pass_type> type)
{
	ASSERT_MSG(type, "module_context::register_pass_type: no type");
	if (!type) {
		return false;
	}
	if (!m_render) {
		egLOG_ERROR("render", "module_context::register_pass_type: the engine draws nothing, the module's pass type is not registered");
		return false;
	}
	// The control block is made here: one of the module's would outlive its code (#406).
	auto registration = std::make_shared<rnd::pass_type_registration>(
		m_render->pass_registry().add(std::shared_ptr<rnd::pipeline_pass_type>(std::move(type))));
	if (!registration->active()) {
		return false;
	}
	m_pass_types.push_back(std::move(registration));
	return true;
}

void gs::module_context::release_pass_types()
{
	if (m_render && m_render->running_passes()) {
		egLOG_ERROR("render", "module_context::release_pass_types: called while a frame is drawn or a pipeline is built, the pass types stay "
			"until the module is unloaded");
		return;
	}
	while (!m_pass_types.empty()) {
		m_pass_types.pop_back();
	}
}

gs::input_stack_handle gs::module_context::input_stack(std::string_view set) const
{
	if (!m_input) {
		egLOG_ERROR("input", "module_context::input_stack('{}'): the engine has no input router", set);
		return {};
	}
	if (!m_contexts || !m_contexts->find_set(set)) {
		egLOG_ERROR("input", "module_context::input_stack('{}'): there is no such set (the stack of \"play\" is there while Play runs)", set);
		return {};
	}
	return input_stack_handle{ m_input, std::string{ set } };
}

gs::input_stack_handle::input_stack_handle(inp::input_router* router, std::string set) : m_router(router), m_set(std::move(set)) {}

gs::input_stack_handle::input_stack_handle(input_stack_handle&& other) noexcept
	: m_router(std::exchange(other.m_router, nullptr)), m_set(std::move(other.m_set)) {}

gs::input_stack_handle& gs::input_stack_handle::operator=(input_stack_handle&& other) noexcept
{
	m_router = std::exchange(other.m_router, nullptr);
	m_set = std::move(other.m_set);
	return *this;
}

gs::input_stack_handle::~input_stack_handle() = default;

void gs::input_stack_handle::send(inp::stack_command command)
{
	if (m_router) m_router->queue_command(m_set, std::move(command));
}

void gs::input_stack_handle::push(std::string_view world, inp::stack_layer_desc layer)
{
	send({ .kind = inp::stack_command_kind::push, .world = std::string{ world }, .layer = std::move(layer) });
}

void gs::input_stack_handle::replace(std::string_view world, inp::stack_layer_desc layer)
{
	send({ .kind = inp::stack_command_kind::replace, .world = std::string{ world }, .layer = std::move(layer) });
}

void gs::input_stack_handle::remove(std::string_view world, std::string_view layer)
{
	send({ .kind = inp::stack_command_kind::remove, .world = std::string{ world }, .name = std::string{ layer } });
}

void gs::input_stack_handle::set_active(std::string_view world, std::string_view layer, bool active)
{
	send({ .kind = inp::stack_command_kind::set_active, .world = std::string{ world }, .name = std::string{ layer }, .active = active });
}

void gs::input_stack_handle::set_order(std::string_view world, std::string_view layer, int order)
{
	send({ .kind = inp::stack_command_kind::set_order, .world = std::string{ world }, .name = std::string{ layer }, .order = order });
}

void gs::input_stack_handle::set_world_active(std::string_view world, bool active)
{
	send({ .kind = inp::stack_command_kind::set_world_active, .world = std::string{ world }, .active = active });
}

std::string gs::module_resource_prefix(std::string_view module)
{
	return std::format("memory://modules/{}/", module);
}

void gs::module_context::add_log_sink(engine::log_callback_t callback)
{
	m_layer.keep(engine::add_log_sink(std::move(callback)));
}

std::unique_ptr<app::modules::module_layer> gs::game_layer_factory::create(ds::app_data_storage& root, std::string_view module)
{
	if (!m_current.empty()) {
		std::string message = std::format("game module '{}' refused: game module '{}' is loaded, and one game module at a "
			"time is supported", module, m_current);
		// Logged by whoever loads the module (core::load_project_modules), like the loader's own refusals.
		throw std::logic_error(std::move(message));
	}
	egLOG_INFO("app", "game layer for module '{}'", module);
	return std::make_unique<game_module_layer>(m_contexts, root, m_tasks, m_current, module);
}
