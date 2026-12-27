#pragma once
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>
#include <entt/entity/entity.hpp>

// What the host test knows of the game module in test_game_dll (a shared library loaded from disk).
namespace dll_game {

	struct dll_component {
		int value = 0;
	};

	// A C++ component of the module with an entity field, registered with its fields in the module's meta context
	// (#738, #784): moved from the sandbox by the engine's code through the module's adapter.
	struct dll_link {
		entt::entity target = entt::null;
		int value = 0;
	};

	// What the module's on_construct observer of dll_link saw in `target` when the component was placed.
	struct dll_link_seen {
		entt::entity target = entt::null;
	};

	inline constexpr std::string_view module_name = "test_game_dll";
	inline constexpr std::string_view desc_type = "dll_desc";
	inline constexpr std::string_view system_name = "dll::move";
	// Moves every animated model one clip on per frame with scn::play_animation (#563): idle -> walk -> jump (once).
	inline constexpr std::string_view animate_system_name = "dll::animate";
	// After the delivery point: a model whose clip without loop ended (scn::animation_finished) plays idle again.
	inline constexpr std::string_view back_to_idle_system_name = "dll::back_to_idle";
	// After the delivery point: counts what the module heard of the engine's timeline players (#1472 PR 3a) into a
	// dll_timeline_heard of the world.
	inline constexpr std::string_view timeline_heard_system_name = "dll::timeline_heard";
	// What the module heard, in order: the marker names, then "finished" for an end.
	struct dll_timeline_heard {
		std::vector<std::string> order;
		bool data_seen = false;
	};
	// Before the players: the module starts the clip of each request itself with scn::play_timeline.
	inline constexpr std::string_view timeline_start_system_name = "dll::timeline_start";
	struct dll_timeline_request {
		std::string clip;
		bool started = false;
		// Played once whatever the clip's file says, with a blend (#1475).
		bool once = false;
	};
	// Before the players: the module tweens the position of each request's entity to (to, 0, 0) in 0.4 s with scn::tween
	// (#1472 PR 3b).
	inline constexpr std::string_view tween_start_system_name = "dll::tween_start";
	struct dll_tween_request {
		float to = 0.0f;
		bool started = false;
	};
	// The menu of the module (#1634): counts into dll_clicks of its world the clicks it hears on its elements.
	inline constexpr std::string_view menu_click_system_name = "dll::menu_clicks";
	struct dll_clicks {
		int count = 0;
	};
	inline constexpr std::string_view clicks_component_name = "dll.clicks";
	inline constexpr std::string_view component_name = "dll.component";
	// A component without a C++ type (#606), registered from this schema through module_context::register_component.
	inline constexpr std::string_view schema_component_name = "dll.schema_health";
	inline constexpr const char* schema_component_json = R"json({
		"name": "dll.schema_health", "kind": "component",
		"fields": [ { "name": "hp", "kind": "f32", "default": 10 }, { "name": "target", "kind": "entity" } ]
	})json";
	// Data documents (#789): a described type the module marks with desc_system::register_document<T> (inline, compiled in
	// the module), and a type of a schema alone it marks through gs::module_context::mark_document (an export of 3.17).
	inline constexpr std::string_view document_type = "dll.config";
	inline constexpr std::string_view schema_document_type = "dll.settings";
	// A game config read at run time (#800, F33): a system of the module takes res://config/game.desc as a dll.config every
	// frame and keeps what it read in a dll_config_seen of the world (speed -1: nothing read yet).
	struct dll_config_seen {
		float speed = -1.0f;
	};
	inline constexpr std::string_view config_system_name = "dll::read_config";
	inline constexpr std::string_view config_tag = "res://config/game.desc";
	// A described desc of the module with a desc reference (link, to a dll.config) and a res::tag (icon): the module's
	// inline readers take a path or a {guid, path} object alike (#758).
	inline constexpr std::string_view linked_type = "dll.linked";
	// A type the module migrates from version 1 (#786): the steps live in the engine's registry, written by its code.
	inline constexpr std::string_view migrated_type = "dll.migrated";
	// The schema of migrated_type at the version its steps lead to: a type with steps alone is unknown_type to the
	// migration scan (it cannot be loaded), so the module registers both (#764).
	inline constexpr const char* migrated_schema_json = R"json({
		"name": "dll.migrated", "version": 3,
		"fields": [ { "name": "migrated_by", "kind": "string" }, { "name": "new", "kind": "i32" } ] })json";
	inline constexpr const char* schema_document_json = R"json({
		"name": "dll.settings", "kind": "desc",
		"fields": [ { "name": "speed", "kind": "f32", "default": 2 }, { "name": "goals", "kind": "array", "element": "i32" } ]
	})json";
	// The data of a card game (AC02, #1826): a card, a pack that lists cards, the rules with named numbers.
	inline constexpr std::string_view card_type = "dll.card";
	inline constexpr std::string_view pack_type = "dll.pack";
	inline constexpr std::string_view rules_type = "dll.rules";
	inline constexpr const char* rarity_enum_json = R"json({
		"name": "dll.rarity", "items": { "common": 0, "rare": 1, "legendary": 2 }, "fallback": 0 })json";
	inline constexpr const char* card_schema_json = R"json({
		"name": "dll.card", "kind": "desc",
		"fields": [ { "name": "title", "kind": "string" }, { "name": "cost", "kind": "i32", "default": 1 },
			{ "name": "rarity", "kind": "enumeration", "ref_type": "dll.rarity", "default": "common" } ]
	})json";
	inline constexpr const char* pack_schema_json = R"json({
		"name": "dll.pack", "kind": "desc",
		"fields": [ { "name": "cards", "kind": "array", "element": "desc_ref", "ref_type": "dll.card" } ]
	})json";
	// An event type of the module with a payload writer of the module's code (#605): the bus journal reaches the writer
	// through ecs::detail::bus_journal_source, which only a type made by a module built for 3.14 has.
	struct dll_event
	{
		int value = 0;
	};
	// A system of the module that keeps state in its fields (#601). The bad_restore build's one cannot start while the
	// file keeper_trap_file (an absolute path in the build tree) exists: Play cannot be restored in that build.
	inline constexpr std::string_view keeper_system_name = "dll::keeper";
	inline constexpr const char* keeper_trap_file = SNK_TEST_KEEPER_TRAP_PATH;
	// When the host stored it before loading, the module waits for it with res_handle::then (#406): a callback of the
	// library's code on a block that settles after the library is gone.
	inline constexpr std::string_view waited_tag = "memory://t/dll_waited.desc";
	// Same, for a resource that fails to load: its callback is dropped without a call.
	inline constexpr std::string_view failing_tag = "memory://t/dll_failing.desc";
	// When the host stored base_tag (a text: the base's adapter), the module waits for it and for base_missing_tag
	// (never stored, fails) through res_handle::then (#416): blocks of the BASE's cache, requested from the library.
	inline constexpr std::string_view base_tag = "memory://t/dll_base.txt";
	inline constexpr std::string_view base_missing_tag = "memory://t/dll_base_missing.txt";
	// When the host stored it, the module also registers what the engine keeps outside its layer: a log sink and a command.
	inline constexpr std::string_view keeps_tag = "memory://t/dll_keeps.txt";
	inline constexpr std::string_view command_id = "dll.ping";
	// The demo's snake on the public API (#551): every frame a segment (the prefab segment_tag, stored by the host) is
	// spawned at the head with scn::spawn_prefab, and once there are snake_length the oldest goes with scn::despawn.
	inline constexpr std::string_view snake_system_name = "dll::snake";
	inline constexpr std::string_view segment_tag = "memory://t/dll_segment.prefab.desc";
	inline constexpr std::string_view segment_name = "dll_segment";
	inline constexpr std::size_t snake_length = 3;
	// A game's rounds on the public API (#564): menu -> round -> result -> menu, each a level of one world that runs one
	// of these systems and asks for the next level with scn::request_level. The number of rounds played is kept in the
	// module layer's storage, which outlives the worlds, and written into the round's world as a dll_component.
	inline constexpr std::string_view menu_system_name = "dll::menu";
	inline constexpr std::string_view round_system_name = "dll::round";
	// Hands the engine, once, a blob whose one handle lives in an arena of the module's that is gone when the system
	// returns (#826): the world must keep its own copy. Pool id: scn::schema_component_id(arena_blob_name).
	inline constexpr std::string_view arena_blob_system_name = "dll::arena_blob";
	inline constexpr std::string_view arena_blob_name = "dll.arena_blob";
	inline constexpr std::string_view arena_blob_text = "from the module's arena";
	inline constexpr std::string_view result_system_name = "dll::result";
	// Asks for a pause of Play with scn::request_pause (#565), every frame it runs.
	inline constexpr std::string_view pause_system_name = "dll::pause";
	inline constexpr std::string_view pause_reason = "the module asked";
	// Plays sound_tag with aud::play (#1972), stops it at once and keeps the number of the voice in a dll_component.
	inline constexpr std::string_view sound_system_name = "dll::sound";
	inline constexpr std::string_view sound_tag = "memory://t/dll.sound.desc";
	inline constexpr std::string_view menu_tag = "memory://t/dll_menu.desc";
	inline constexpr std::string_view round_tag = "memory://t/dll_round.desc";
	inline constexpr std::string_view result_tag = "memory://t/dll_result.desc";

}
