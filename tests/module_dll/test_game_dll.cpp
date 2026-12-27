#include "test_game_dll_api.h"
#include <snk/application/app_module_entry.h>
#include <snk/audio/aud_audio.h>
#include <snk/command/cmd_types.h>
#include <snk/common/ds/ds_store.hpp>
#include <snk/common/deprecated_use.h>
#include <snk/desc/desc_base.hpp>
#include <snk/desc/desc_describe_ops.h>
#include <snk/desc/desc_schema_desc.h>
#include <snk/desc/desc_schema.h>
#include <snk/desc/desc_system.h>
#include <snk/ecs/ecs_bus.hpp>
#include <snk/ecs/ecs_bus_context.hpp>
#include <snk/ecs/ecs_component.h>
#include <snk/ecs/ecs_component_registry.hpp>
#include <snk/ecs/ecs_system.h>
#include <snk/game/gs_game_module.h>
#include <snk/game/gs_module_layout_key.h>
#include <snk/resource/res_system.h>
#include <snk/resource/resources/res_resource_text.h>
#include <snk/model_codec/res_tag.h>
#include <snk/scene/ui/scn_ui_pointer.h>
#include <snk/scene/scn_animation.h>
#include <snk/scene/scn_animation_collection_desc.h>
#include <snk/scene/level/scn_prefab_spawn.h>
#include <snk/scene/level/scn_scene_switch.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_ecs_assembler.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_scene_layer.h>
#include <snk/scene/scn_schema_components.h>
#include <snk/scene/scn_timeline_player.h>
#include <snk/scene/scn_tween.h>

#include <boost/json.hpp>
#include <entt/entt.hpp>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <filesystem>
#include <stdexcept>
#include <system_error>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// A game module as its own shared library, the way a game.dll is built (#220 PR-7): it registers into the layer
// module_loader gives it and is loaded by tests/module_dll/app_module_dll_tests.cpp through native_library_source.

namespace dll_game {
	BOOST_DESCRIBE_STRUCT(dll_component, (), (value))
	BOOST_DESCRIBE_STRUCT(dll_clicks, (), (count))
}

namespace {

// In the layer's storage: a level switch replaces the worlds, not this.
struct dll_rounds {
	int played = 0;
};
dll_rounds* g_rounds = nullptr;

void request_once(entt::registry& reg, std::string_view level)
{
	if (scn::level_switch(reg).status == scn::level_switch_status::idle) scn::request_level(reg, res::tag{ std::string{ level } });
}

void dll_menu(entt::registry& reg) { request_once(reg, dll_game::round_tag); }
void dll_pause(entt::registry& reg) { scn::request_pause(reg, dll_game::pause_reason); }

void dll_sound(entt::registry& reg)
{
	const aud::voice_id voice = aud::play(reg, res::tag{ std::string{ dll_game::sound_tag } }, { .volume = 0.5f });
	aud::stop(reg, voice, 0.25f);
	reg.emplace<dll_game::dll_component>(reg.create(), dll_game::dll_component{ static_cast<int>(voice.value) });
}

void dll_arena_blob(entt::registry& reg)
{
	const entt::id_type id = scn::schema_component_id(dll_game::arena_blob_name);
	if (std::as_const(reg).storage<desc::dyn_blob>(id)) {
		return;
	}
	boost::json::monotonic_resource arena;
	desc::dyn_blob blob;
	blob.bytes.resize(4);
	blob.handles.emplace_back(boost::json::string(dll_game::arena_blob_text, boost::json::storage_ptr(&arena)));
	scn::emplace_schema_component(reg, reg.create(), id, blob);
}

void dll_round(entt::registry& reg)
{
	if (reg.view<dll_game::dll_component>().empty() && g_rounds) {
		++g_rounds->played;
		reg.emplace<dll_game::dll_component>(reg.create(), dll_game::dll_component{ g_rounds->played });
	}
	request_once(reg, dll_game::result_tag);
}

void dll_result(entt::registry& reg) { request_once(reg, dll_game::menu_tag); }

struct dll_service {
	int frames = 0;
};

class dll_desc final : public desc::desc_base
{
public:
	int value = 0;

	void deserialize(desc::desc_system&, const boost::json::object& obj) override
	{
		if (const auto* v = obj.if_contains("value")) {
			value = static_cast<int>(v->to_number<std::int64_t>());
		}
	}

	void serialize(boost::json::object& obj) const override { obj["value"] = value; }
};

class dll_config final : public desc::schema_desc<dll_config>
{
public:
	static constexpr std::string_view __type = "dll.config";
	using base_type = desc::desc_base; // dll_linked refers to it: the resource system finds the desc adapter through it

	float speed = 3.0f;
	int goal = 10;

	BOOST_DESCRIBE_CLASS(dll_config, (), (speed, goal), (), ())
};

// Described in C++, unlike the card and the pack: a schema without a C++ type cannot hold a map.
class dll_rules final : public desc::schema_desc<dll_rules>
{
public:
	static constexpr std::string_view __type = "dll.rules";

	int hand = 5;
	std::map<std::string, int> limits;

	BOOST_DESCRIBE_CLASS(dll_rules, (), (hand, limits), (), ())
};

class dll_linked final : public desc::schema_desc<dll_linked>
{
public:
	static constexpr std::string_view __type = "dll.linked";

	res::res_handle<dll_config> link;
	res::tag icon;

	BOOST_DESCRIBE_CLASS(dll_linked, (), (link, icon), (), ())
};

}

namespace desc {
	template<>
	inline constexpr auto field_attrs<dll_linked> = attrs(f("link").kind(field_kind::desc_ref).ref("dll.config").write_if_valid());
}

namespace {

// The builds a reload swaps between (#435, CMakeLists.txt): TEST_DLL_V2 moves by 2, TEST_DLL_FAILING fails to register,
// TEST_DLL_BAD_API reports the next major API version, TEST_DLL_OLD_API the last one of 3.x.
#if defined(TEST_DLL_V2)
constexpr int k_step = 2;
#else
constexpr int k_step = 1;
#endif
#if defined(TEST_DLL_FAILING)
constexpr bool k_fails = true;
#else
constexpr bool k_fails = false;
#endif
#if defined(TEST_DLL_BAD_RESTORE)
constexpr bool k_keeper_traps = true;
#else
constexpr bool k_keeper_traps = false;
#endif

void dll_menu_clicks(entt::registry& reg, const ecs::event_reader<scn::ui_pointer_event>& events)
{
	auto counted = reg.view<dll_game::dll_clicks>();
	if (counted.empty()) reg.emplace<dll_game::dll_clicks>(reg.create());
	auto& clicks = reg.get<dll_game::dll_clicks>(reg.view<dll_game::dll_clicks>().front());
	for (const auto& event : events.events()) {
		if (event.payload.kind == scn::ui_pointer_kind::click) ++clicks.count;
	}
}

struct dll_keeper : ecs::system_interface
{
	dll_keeper()
	{
		if constexpr (k_keeper_traps) {
			std::error_code ec;
			if (std::filesystem::exists(dll_game::keeper_trap_file, ec)) {
				throw std::runtime_error("the keeper of this build cannot start");
			}
		}
	}
	void run(entt::view<entt::get_t<dll_game::dll_component>> view) { frames += static_cast<int>(view.size()); }
	int frames = 0;
};

void dll_move(entt::view<entt::get_t<dll_game::dll_component>> view)
{
	for (auto&& [entity, component] : view.each()) {
		component.value += k_step;
	}
}

SNK_DEPRECATED_USE_BEGIN
void dll_animate(entt::registry& reg, entt::view<entt::get_t<const scn::animation_collection_component>> models)
{
	for (auto&& [model, clips] : models.each()) {
		const auto* player = reg.try_get<scn::timeline_player>(model);
		const auto plays = [&clips, player](std::string_view name) {
			const scn::animation_clip_ref* clip = clips.find(name);
			return player && clip && player->clip == clip->timeline.get_tag();
		};
		if (plays("idle")) {
			scn::play_animation(reg, model, "walk");
		} else if (plays("walk")) {
			scn::play_animation(reg, model, "jump", false);
		}
	}
}

void dll_back_to_idle(entt::registry& reg, const ecs::event_reader<scn::animation_finished>& finished)
{
	for (const auto& e : finished.events()) {
		if (reg.valid(e.payload.entity)) scn::play_animation(reg, e.payload.entity, "idle");
	}
}
SNK_DEPRECATED_USE_END

void dll_timeline_heard(entt::registry& reg, const ecs::event_reader<scn::timeline_event>& events,
	const ecs::event_reader<scn::timeline_finished>& finished)
{
	if (events.events().empty() && finished.events().empty()) return;
	auto heard = reg.view<dll_game::dll_timeline_heard>();
	if (heard.empty()) reg.emplace<dll_game::dll_timeline_heard>(reg.create());
	auto& heard_so_far = reg.get<dll_game::dll_timeline_heard>(reg.view<dll_game::dll_timeline_heard>().front());
	for (const auto& e : events.events()) {
		heard_so_far.order.push_back(e.payload.name);
		if (const auto* data = e.payload.data.if_object(); data && data->contains("loud")) heard_so_far.data_seen = true;
	}
	for (std::size_t i = 0; i < finished.events().size(); ++i) {
		heard_so_far.order.push_back("finished");
	}
}

void dll_timeline_start(entt::registry& reg, entt::view<entt::get_t<dll_game::dll_timeline_request>> requests)
{
	for (auto&& [entity, request] : requests.each()) {
		if (request.started) continue;
		request.started = request.once
			? scn::play_timeline(reg, entity, res::tag{ request.clip }, 1.0f, 0.2f, scn::timeline_player_wrap::once)
			: scn::play_timeline(reg, entity, res::tag{ request.clip });
	}
}

void dll_tween_start(entt::registry& reg, entt::view<entt::get_t<dll_game::dll_tween_request>> requests)
{
	for (auto&& [entity, request] : requests.each()) {
		if (request.started) continue;
		request.started = static_cast<bool>(scn::tween(reg, entity, "transform", "/position", glm::vec3{ request.to, 0.0f, 0.0f }, 0.4f));
	}
}

// One call to spawn a segment, one to remove one: no hand-made entities, no cleanup of the systems' queues.
struct dll_snake : ecs::system_interface
{
	void run(entt::registry& reg)
	{
		// Entity handles do not survive a rebuild of the world (reload_context, Play's restore): another registry's are dropped.
		if (owner != &reg) {
			segments.clear();
			owner = &reg;
		}
		eng::transform3d at;
		at.set_pos(glm::vec3(static_cast<float>(spawned++), 0.0f, 0.0f));
		const entt::entity head = scn::spawn_prefab(reg, res::tag{ std::string{ dll_game::segment_tag } }, at);
		if (head == entt::null) return;
		segments.push_back(head);
		if (segments.size() > dll_game::snake_length) {
			scn::despawn(reg, segments.front());
			segments.pop_front();
		}
	}
	std::deque<entt::entity> segments;
	const entt::registry* owner = nullptr;
	int spawned = 0;
};

res::resource_system* g_config_resources = nullptr;
// The cache lets go of a block nobody holds: a handle dropped at the end of a frame would start the load over every frame.
res::res_handle<dll_config> g_config_handle;

// A game reads its config the way the template does: asks for the handle every frame, a hit of the cache until the file is
// signalled as changed, and keeps the last value it got while the new one loads.
void dll_read_config(entt::registry& reg)
{
	if (!g_config_resources) return;
	auto seen = reg.view<dll_game::dll_config_seen>();
	if (seen.empty()) reg.emplace<dll_game::dll_config_seen>(reg.create());
	g_config_handle = g_config_resources->require<dll_config>(res::tag{ std::string{ dll_game::config_tag } });
	const std::shared_ptr<dll_config> config = g_config_handle.get();
	if (config) reg.get<dll_game::dll_config_seen>(seen.front()).speed = config->speed;
}

class test_game_dll_module final : public gs::game_module
{
public:
	std::string_view name() const override { return dll_game::module_name; }
	std::vector<std::string_view> depends_on() const override { return {}; }

protected:
	void register_content(scn::scene_layer& layer, ds::app_data_storage& data) override
	{
		if constexpr (k_fails) {
			static_cast<void>(layer);
			static_cast<void>(data);
			throw std::runtime_error("this build of test_game_dll fails to register");
		} else {
			register_everything(layer, data);
		}
	}

	void shutdown_content(scn::scene_layer&, ds::app_data_storage& data) override
	{
		// Also after a registration that failed before it was made.
		if (data.has_value<dll_service>()) {
			data.destruct<dll_service>();
		}
		g_config_resources = nullptr;
		g_config_handle = {};
		if (data.has_value<dll_rounds>()) {
			g_rounds = nullptr;
			data.destruct<dll_rounds>();
		}
	}

private:
	static std::string write_dll_event(const dll_game::dll_event& event)
	{
		return "{\"written_by\":\"dll\",\"value\":" + std::to_string(event.value) + "}";
	}

	static void register_everything(scn::scene_layer& layer, ds::app_data_storage& data)
	{
		layer.descs().register_component_desc<dll_desc>(dll_game::desc_type);
		layer.assembler().register_desc_spawner(dll_game::desc_type, [](entt::registry& reg, entt::entity e, const desc::desc_base& base, const std::string_view) {
			reg.emplace_or_replace<dll_game::dll_component>(e, dll_game::dll_component{ static_cast<const dll_desc&>(base).value });
		});
		layer.descs().register_document<dll_config>(dll_game::document_type);
		layer.descs().register_desc<dll_linked>(dll_game::linked_type);
		layer.descs().register_migration(dll_game::migrated_type, 1, [](boost::json::object& obj) { obj["migrated_by"] = "dll"; });
		layer.descs().register_migration(dll_game::migrated_type, 2, "renames old to new",
			[](boost::json::object& obj, desc::migration_context& context) {
				if (const auto* old = obj.if_contains("old")) {
					// A copy first: adding "new" may grow the object and move "old".
					boost::json::value moved = *old;
					obj.erase("old");
					obj["new"] = std::move(moved);
				} else {
					context.warn("no 'old' field");
				}
			});
		layer.descs().register_schema(desc::parse_type_schema(boost::json::parse(dll_game::migrated_schema_json).as_object()));
		layer.descs().register_schema(desc::parse_type_schema(boost::json::parse(dll_game::schema_document_json).as_object()));
		data.require<gs::module_context>().mark_document(dll_game::schema_document_type);
		desc::schema_registry& schemas = layer.descs().schemas();
		schemas.add_enum(desc::parse_enum_schema(boost::json::parse(dll_game::rarity_enum_json).as_object()));
		for (const char* schema : { dll_game::card_schema_json, dll_game::pack_schema_json }) {
			layer.descs().register_schema(desc::parse_type_schema(boost::json::parse(schema).as_object(), &schemas));
		}
		for (const std::string_view type : { dll_game::card_type, dll_game::pack_type }) {
			data.require<gs::module_context>().mark_document(type);
		}
		layer.descs().register_document<dll_rules>(dll_game::rules_type);
		layer.systems().register_system<&dll_move>(std::string{ dll_game::system_name });
		layer.systems().register_system<&dll_animate>(std::string{ dll_game::animate_system_name });
		layer.systems().register_system<&dll_back_to_idle>(std::string{ dll_game::back_to_idle_system_name },
			{ .phase = ecs::phase::post_update });
		layer.systems().register_system<&dll_timeline_heard>(std::string{ dll_game::timeline_heard_system_name },
			{ .phase = ecs::phase::post_update });
		layer.systems().register_system<&dll_menu_clicks>(std::string{ dll_game::menu_click_system_name },
			{ .phase = ecs::phase::post_update });
		layer.systems().register_system<&dll_timeline_start>(std::string{ dll_game::timeline_start_system_name },
			{ .phase = ecs::phase::pre_update });
		layer.systems().register_system<&dll_tween_start>(std::string{ dll_game::tween_start_system_name },
			{ .phase = ecs::phase::pre_update });
		layer.systems().register_system<&dll_keeper::run, dll_keeper>(std::string{ dll_game::keeper_system_name }, {});
		layer.systems().register_system<&dll_snake::run, dll_snake>(std::string{ dll_game::snake_system_name }, {});
		g_config_resources = &layer.resources();
		layer.systems().register_system<&dll_read_config>(std::string{ dll_game::config_system_name });
		layer.systems().register_system<&dll_menu>(std::string{ dll_game::menu_system_name });
		layer.systems().register_system<&dll_pause>(std::string{ dll_game::pause_system_name });
		layer.systems().register_system<&dll_sound>(std::string{ dll_game::sound_system_name });
		layer.systems().register_system<&dll_round>(std::string{ dll_game::round_system_name });
		layer.systems().register_system<&dll_arena_blob>(std::string{ dll_game::arena_blob_system_name });
		layer.systems().register_system<&dll_result>(std::string{ dll_game::result_system_name });
		g_rounds = &data.construct<dll_rounds>();
		layer.components().add<dll_game::dll_component>(std::string{ dll_game::component_name });
		// Its functions and schema live in this library: the layer drops them before the library goes.
		layer.catalog().add<dll_game::dll_component>(std::string{ dll_game::component_name },
			desc::bind_described<dll_game::dll_component>(dll_game::component_name, 1, desc::schema_kind::component));
		// A world that holds a component outside the catalog cannot be saved for a reload in Play.
		layer.catalog().add<dll_game::dll_clicks>(std::string{ dll_game::clicks_component_name },
			desc::bind_described<dll_game::dll_clicks>(dll_game::clicks_component_name, 1, desc::schema_kind::component));
		ecs::register_component<dll_game::dll_component>(layer.meta());
		{
			using namespace entt::literals;
			ecs::register_component<dll_game::dll_link>(layer.meta())
				.data<&dll_game::dll_link::target>("target"_hs)
				.data<&dll_game::dll_link::value>("value"_hs);
		}
		data.require<gs::module_context>().observe<dll_game::dll_link>({}, scn::observed::construct,
			[](ecs::bus_context& ctx, entt::entity entity) {
				// The world is read-only here: the record lands with the next apply_commands.
				ctx.changer().emplace<dll_game::dll_link_seen>(entity, ctx.registry().get<dll_game::dll_link>(entity).target);
			});
		data.require<gs::module_context>().register_component(
			desc::parse_type_schema(boost::json::parse(dll_game::schema_component_json).as_object()));
		layer.events().add<dll_game::dll_event>({}, &write_dll_event);
		auto& service = data.construct<dll_service>();

		// Only when the host stored them: it checks that the callbacks are registered (held_count).
		auto* frames = &service.frames;
		for (const std::string_view name : { dll_game::waited_tag, dll_game::failing_tag }) {
			const res::tag tag{ std::string{ name } };
			if (layer.resources().exists(tag)) {
				layer.resources().require<desc::desc_base>(tag).then(layer.tasks(), [frames](desc::desc_base&) { ++*frames; });
			}
		}
		if (layer.resources().exists(res::tag{ std::string{ dll_game::base_tag } })) {
			for (const std::string_view name : { dll_game::base_tag, dll_game::base_missing_tag }) {
				layer.resources().require<res::text_resource>(res::tag{ std::string{ name } })
					.then(layer.tasks(), [frames](res::text_resource&) { ++*frames; });
			}
		}
		if (layer.resources().exists(res::tag{ std::string{ dll_game::keeps_tag } })) {
			data.require<gs::module_context>().add_log_sink([frames](std::string_view, engine::log_level, std::string_view) { ++*frames; });
			cmd::command_desc ping;
			ping.id = dll_game::command_id;
			ping.summary = "Counts a call in the module";
			ping.category = cmd::agent_category::read;
			ping.invoke = [frames](const cmd::call&) {
				++*frames;
				return cmd::result::success(boost::json::object{});
			};
			data.require<gs::module_context>().add_command(std::move(ping));
		}
		data.require<gs::module_context>().run(ds::lane::compute, ds::task_desc{ .name = "dll.task" }, [](ds::task_context&) {})
			.then_main(layer.tasks(), [frames](ds::task_result<void>&) { ++*frames; });
	}
};

}

#if defined(TEST_DLL_BAD_LAYOUT)
// Built as if against an engine whose types have other layouts (#614).
#undef SNK_DETAIL_MODULE_LAYOUT_KEY
#define SNK_DETAIL_MODULE_LAYOUT_KEY (::gs::module_layout_key() ^ 1u)
#endif

#if defined(TEST_DLL_NO_LAYOUT)
// Built as if without the key's header: the host refuses a library that reports no key (#922).
#undef SNK_DETAIL_MODULE_LAYOUT_KEY
#define SNK_DETAIL_MODULE_LAYOUT_KEY 0u
#endif

#if defined(TEST_DLL_BAD_API) || defined(TEST_DLL_OLD_API)
namespace {
#if defined(TEST_DLL_OLD_API)
// The last API before 4.0: a game built before #758 (the code is today's; only the version says otherwise).
constexpr std::uint32_t k_reported_api = 0x0003'0013u;
#else
constexpr std::uint32_t k_reported_api = SNK_MODULE_API_VERSION + 0x0001'0000u;
#endif
}
extern "C" {
SNK_MODULE_EXPORT std::uint32_t snk_module_api_version() { return k_reported_api; }
SNK_MODULE_EXPORT const struct snk_module_build_info* snk_module_build_info()
{
	static const struct snk_module_build_info info = [] {
		auto built = ::app::modules::make_build_info();
		built.api = k_reported_api;
		return built;
	}();
	return &info;
}
SNK_MODULE_EXPORT ::app::modules::module_interface* snk_create_module() { return new test_game_dll_module(); }
SNK_MODULE_EXPORT void snk_destroy_module(::app::modules::module_interface* module) { delete module; }
// Another layout too: the host reports the api, which says what to change, not the layout (#614).
SNK_MODULE_EXPORT std::uint64_t snk_module_layout_key() { return ::gs::module_layout_key() ^ 1u; }
}
#else
SNK_DECLARE_MODULE(test_game_dll_module)
#endif

#if defined(TEST_DLL_SIBLING)
// #1304: a build that needs test_sibling_dll, found beside the module's copy ($ORIGIN on Linux, the DLL's folder on
// Windows).
extern "C" int snk_test_sibling_value();
extern "C" SNK_MODULE_EXPORT int snk_test_sibling_probe();
extern "C" SNK_MODULE_EXPORT int snk_test_sibling_probe()
{
	return snk_test_sibling_value();
}
#endif
