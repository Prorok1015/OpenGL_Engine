#pragma once
#include <snk/application/app_module_interface.h>
#include <snk/application/app_module_layer.h>
#include <snk/command/cmd_types.h>
#include <snk/common/ds/ds_store.hpp>
#include <snk/common/engine_assert.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/config/cfg_api.h>
#include <snk/game/gs_module_layout.h>
#include <snk/game/gs_input_stack_handle.h>
#include <snk/model_codec/res_tag.h>
#include <snk/render/texture/rnd_runtime_image_options.h>
#include <snk/render/texture/rnd_texture_id.h>
#include <snk/scene/scn_scene_layer.h>
#include <snk/common/snk_api.h>
#include <glm/vec2.hpp>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The file that declares a module has app_module_entry.h before this header: it alone gets the key's type list (#922).
#if defined(SNK_DECLARE_MODULE)
#include <snk/game/gs_module_layout_key.h>
#endif

namespace scn { class context_manager; class context_set; }
namespace cmd { class command_registry; }
namespace inp { class input_router; }
namespace loc { class localization; }
namespace rnd { class pipeline_pass_type; class render_system; }

namespace gs
{
	class module_images;

	// Base of a game module (MODULE_LAYER.md): it is layered(), so the module loader gives it a layer, and it fills
	// the layer in register_content. The layer goes away as a whole after shutdown, so nothing registered there needs
	// to be removed by hand.
	//
	// Everything the module adds goes through the layer: systems, phases, descs, spawners, component names, meta
	// (ecs::register_component<T>(layer.meta()), never a binary's entt::locator), message types (layer.channels()).
	// `data` (the layer's storage) is isolated: the base's registries are not handed out, and what the module registers
	// in the engine outside the layer (commands, log sinks, tasks) goes through gs::module_context, which the layer
	// keeps and removes before it goes. Its own services go into `data` and are destroyed after the layer (or by
	// shutdown_content). On shutdown the layer's tasks stop and their main-thread continuations run first, and a task
	// started from one of them is cancelled at once, so none of the module's code runs after shutdown_content or the
	// services it destroys (#579). The base sets are built from the base registries alone and the module's sets go
	// with its layer, so unloading needs no rebuild_all_plans.
	class game_module : public app::modules::module_interface
	{
	public:
		bool layered() const final { return true; }
		std::vector<std::string_view> depends_on() const override { return { "core", "engine" }; }

		void register_services(ds::app_data_storage& data) final { register_content(data.require<scn::scene_layer>(), data); }
		void initialize_services(ds::app_data_storage& data) override { initialize_content(data.require<scn::scene_layer>(), data); }
		void shutdown_services(ds::app_data_storage& data) final;

	protected:
		virtual void register_content(scn::scene_layer& layer, ds::app_data_storage& data) = 0;
		virtual void initialize_content(scn::scene_layer&, ds::app_data_storage&) {}
		// Stops what runs the module's code outside what the layer drops by itself. The layer's tasks and their
		// continuations have already finished, and a task started now is cancelled at once. So the module's tasks must
		// honour cancellation (task_context::stop): the unload waits for them before this, and one that waits for
		// something only this sets would hang it.
		virtual void shutdown_content(scn::scene_layer&, ds::app_data_storage&) {}
	};

	class package_assets;

	// Where a game module's layer may store and erase resources: memory://modules/<module>/ (MODULE_LAYER.md). Any
	// other tag, res:// included, is refused with std::logic_error.
	SNK_API std::string module_resource_prefix(std::string_view module);

	// What a game module registers in the engine outside its layer (MODULE_LAYER.md sec. 5), in its layer's storage
	// (data.require<gs::module_context>()). Every registration is kept by the layer and removed when the layer goes, so
	// the engine holds nothing that refers to the module.
	class SNK_API module_context
	{
	public:
		// With an input router, the layer keeps a cleanup that takes every input stack layer of the module away when the layer goes
		// (unload, code reload): a module's layers never outlive it in a set that survives it.
		module_context(scn::scene_layer& layer, cmd::command_registry* commands, ds::task_system* tasks,
			inp::input_router* input = nullptr, scn::context_manager* contexts = nullptr, rnd::render_system* render = nullptr,
			package_assets* assets = nullptr, std::string_view module = {}, loc::localization* localization = nullptr);

		// A command in the process-wide registry; false when there is none or it refused the command (logged).
		bool add_command(cmd::command_desc desc);
		// A listener of the engine log; the only way a module gets one (installing one directly is base-only).
		void add_log_sink(engine::log_callback_t callback);
		// The configuration, read-only: defining or writing a variable is base-only.
		const cfg::config_view& config() const { return m_config; }
		// A task bound to the layer: cancelled and waited for before the layer's worlds go. Not a template: the task's
		// state is made by the engine, not by the module's code, whose control block and vtable would otherwise stay
		// in the engine's queues after the module is gone (#406). A result goes back through what `fn` captures.
		ds::task_handle<void> run(ds::lane lane, ds::task_desc desc, std::function<void(ds::task_context&)> fn);

		// A bus subscription (WORLD_BUS.md 3.4) heard in the worlds of the layer's sets that `filter` matches (level, Play,
		// previews; {set, world} names one world, since the Play twin repeats the level's names). Called per event of T
		// on the main thread during the world's delivery; what it emits goes to the next delivery, what it changes
		// through bus_context::changer()/spawner() lands right after the delivery. The layer keeps it: it survives a
		// data reload (desc, level) and goes with the layer (unload, code reload). The returned connection may be
		// disconnected earlier. T must be an event type of the layer (the engine's or layer.events()).
		template <class T>
		ecs::connection& subscribe(scn::event_filter filter, std::function<void(ecs::bus_context&, const ecs::envelope<T>&)> fn)
		{
			ASSERT_MSG(m_layer.events().contains<T>(), "module_context::subscribe: {} is not an event type of the layer", entt::type_name<T>::value());
			return m_layer.keep(m_layer.subscriptions().subscribe<T>(std::move(filter), std::move(fn)));
		}

		// An observer of component T (module API 3.4): `fn` runs on `what` (construct, update, destroy) of T in the worlds
		// of the layer's sets that `filter` matches. It is connected to a world when the world is created (to one that
		// already exists, at its next update), and like a bus subscriber it hears nothing while the set is in Edit (a
		// level load, an editor edit). Kept by the layer like a subscription. A hot reload in Play (HOT_RELOAD_PLAY.md 6) puts back entities that already existed with these
		// observers muted, so a counter they keep is not counted twice. Connecting to registry.on_construct<T>() directly
		// is not muted and outlives nothing safely: use this instead.
		template <class T>
		ecs::connection& observe(scn::event_filter filter, scn::observed what, std::function<void(ecs::bus_context&, entt::entity)> fn)
		{
			return m_layer.keep(m_layer.subscriptions().observe<T>(std::move(filter), what, std::move(fn)));
		}

		// A component without a C++ type, described by `schema` alone (#606): its desc type, spawner, name and catalog
		// entry go into the layer, which keeps the registration until it goes (the component's pools in the layer's
		// worlds are cleared then). False when it is refused (logged): no component schema, a taken name or id, a
		// schema that cannot be bound.
		bool register_component(desc::type_schema schema);

		// The same with the schema's declarative "migrations" (EPIC-58 section 3.5): steps of the module's own type, removed with
		// its layer. Also refused when they are malformed, do not lead to the schema's version, or the type has C++ steps.
		bool register_component(desc::type_schema schema, const json::array& migrations);

		// Marks a desc type of the layer (registered with layer.descs().register_desc<T>; a component is always refused) as a data
		// document the editor opens and edits from its schema (module API 3.17, EPIC-56, scenario F33): `desc::desc_system::
		// mark_document` of the layer's desc system. A type that has a custom field with a json_codec is marked through
		// layer.descs().register_document<T> instead, which knows the codecs. False when the type is refused (logged).
		bool mark_document(std::string_view type_name);

		// The input stack of `set` (module API 3.7). A set that does not exist (`"play"` while Play does not run) gives an empty
		// handle and an error in the log: the stack lives and dies with its set, the file of the level holds the defaults.
		input_stack_handle input_stack(std::string_view set) const;

		// A code pass of the module (EPIC-85 section 4, #1627), which a pipeline names as `primitive`: call it in register_content. The
		// name has a dot ("game.outline"). False, logged, when it is refused: a name without a dot or taken, a params_schema() that is
		// no schema, an engine that draws nothing. On unload the passes and the type are destroyed before shutdown_content, so a
		// pass may use the module's services to its end; a pipeline draws without them until the type is back.
		bool register_pass_type(std::unique_ptr<rnd::pipeline_pass_type> type);
		// The engine calls it on shutdown. Destroys every pass the engine made of the module's types, and the types. Refused (logged) from
		// a pass, a frame or a pipeline build: the unload releases them then.
		void release_pass_types();

		// Puts an asset into the packaged game that only the module's code names (module API 4.1, EPIC-71): the cook follows the
		// references in the data and cannot see a tag in code. A res:// file, or a folder with everything in it when it ends
		// with '/'. Call it in register_content; it loads nothing, and a game that runs from its pack ignores it. A file that is
		// not there fails the cook, not the load. False, logged, for anything but a res:// tag.
		bool package_asset(std::string_view tag);
		// The engine calls it when the layer goes.
		void withdraw_package_assets();

		// A picture the module made while it runs (EPIC-65, #1825): a PNG or JPEG file in memory, decoded on the workers. The tag
		// goes wherever a texture's does (scn::ui_image::texture); the engine chooses it from the module, the set and `name`, and the
		// same name in the same set always has the same one. The name again replaces the picture, the last registration wins:
		// name a place ("card/3"), not a request, since a tag's slot is never deleted.
		// The picture lives as long as a task of run() would: it belongs to the level of the set whose code runs now, a continuation
		// of a task of the set included, and goes with Stop of Play and with a change of the set's level. One that must outlive the
		// level is registered outside a set (register_content, a command: it stays until the module is unloaded) or from a set of
		// the game that keeps its level. At most 4096 are registered at a time.
		// An empty tag, with the reason in the log: a name with an empty part, "..", a control character or another character a
		// file name cannot hold, no bytes, one image too many, an engine that draws nothing, a module being unloaded, another thread
		// than the main one (like the four below).
		res::tag register_image(std::string_view name, std::span<const std::byte> encoded, rnd::runtime_image_options options = {});
		// `rgba`: size.x * size.y RGBA8 pixels, the top row first.
		res::tag register_pixels(std::string_view name, std::span<const std::uint8_t> rgba, glm::ivec2 size,
			rnd::runtime_image_options options = {});
		// What shows it draws the failed placeholder until the name is registered again. False when it is not registered.
		bool release_image(const res::tag& image);
		// Of a registered image, false for any other. Ready: it has a picture to draw. Failed: the last registration of the name gave
		// none (its file did not decode). Both when a picture shown before a bad one stays on the screen.
		bool image_ready(const res::tag& image) const;
		bool image_failed(const res::tag& image) const;
		// The engine calls it on unload. Releases every image of the module; none is registered after it.
		void release_images();

		// The strings of the project (EPIC-76): the language shown, the player's choice, a string by key with arguments. A
		// project without localization has an empty language() and formats a key as itself. A change is heard as the bus
		// event loc::strings_changed.
		loc::localization& localization() const;

	private:
		res::tag register_runtime(std::string_view name, const std::function<rnd::texture_id(const res::tag&)>& add);
		// Null, with an error in the log, on another thread than the renderer's, and when there are none.
		module_images* images_here(std::string_view call) const;
		// The set whose code runs now (its systems, spawners, continuations of its tasks); null for none of the layer's.
		scn::context_set* running_set() const;

		scn::scene_layer& m_layer;
		cmd::command_registry* m_commands = nullptr;
		ds::task_system* m_tasks = nullptr;
		cfg::config_view m_config;
		inp::input_router* m_input = nullptr;
		scn::context_manager* m_contexts = nullptr;
		rnd::render_system* m_render = nullptr;
		// rnd::pass_type_registration, which a module does not see.
		std::vector<std::shared_ptr<void>> m_pass_types;
		package_assets* m_package_assets = nullptr;
		std::string m_module;
		loc::localization* m_localization = nullptr;
		// Null: m_no_images says why.
		std::shared_ptr<module_images> m_images;
		std::string m_no_images;
		std::atomic<bool> m_no_images_said{ false };
	};

	inline void game_module::shutdown_services(ds::app_data_storage& data)
	{
		auto& layer = data.require<scn::scene_layer>();
		layer.stop_tasks();
		ds::detail::run_pending_main(layer.tasks());
		if (data.has_value<module_context>()) {
			data.require<module_context>().release_pass_types();
		}
		shutdown_content(layer, data);
	}

	// The engine's module_layer_factory: while a game module is loaded its layer is the game layer, and a fresh empty
	// one replaces it afterwards. One game module at a time: a second one is refused (std::logic_error) until layers
	// of several modules are designed (#21). Destroying a module's layer goes: its tasks, its worlds, the rest of the
	// layer, then the module's services (MODULE_LAYER.md sec. 6).
	class SNK_API game_layer_factory final : public app::modules::module_layer_factory
	{
	public:
		// `tasks`: what the layers' tasks run on (scn::scene_layer::tasks); null when modules run none.
		explicit game_layer_factory(scn::context_manager& contexts, ds::task_system* tasks = nullptr)
			: m_contexts(contexts), m_tasks(tasks) {}
		std::unique_ptr<app::modules::module_layer> create(ds::app_data_storage& root, std::string_view module) override;

	private:
		scn::context_manager& m_contexts;
		ds::task_system* m_tasks = nullptr;
		// The game module whose layer is the game layer now; empty: none.
		std::string m_current;
	};
}
