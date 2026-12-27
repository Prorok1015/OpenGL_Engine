#include <boost/test/unit_test.hpp>
#include "../aud_test_ear.hpp"
#include "../aud_test_wav.hpp"
#include "../test_module_env.hpp"
#include "../test_quad_geometry.hpp"
#include "test_dll_project.hpp"
#include "test_game_dll_api.h"
#include "edt_editor_camera.h"
#include "edt_input_target.h"
#include "edt_level_controller.h"
#include "edt_module_swap_gate.h"
#include "edt_play_session.h"
#include "edt_scene_document.h"
#include "edt_scene_editor.h"
#include "edt_world_controller.h"
#include <snk/audio/aud_audio_system.h>
#include <snk/audio/aud_command_queue.h>
#include <snk/audio/aud_sound_resource.h>
#include <snk/common/logger/engine_log_sinks.h>
#include <snk/game/gs_audio_frame_stage.h>
#include <snk/core/core_project_modules.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/editor/edt_selection_service.h>
#include <snk/game/gs_input_routing.h>
#include <snk/input/inp_ecs_input_manager.h>
#include <snk/input/inp_events.hpp>
#include <snk/input/inp_input_router.h>
#include <snk/render/geom/rnd_geometry_desc.h>
#include <snk/scene/level/scn_camera_marks.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_geometry_holds.h>
#include <snk/scene/scn_spatial.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/ui/scn_ui_pointer.h>
#include <snk/scene/level/scn_world_display.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_level_desc.h>
#include <snk/scene/level/scn_prefab_spawn.h>
#include <snk/scene/level/scn_scene_switch.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_scene_layer.h>
#include <boost/json.hpp>
#include <entt/entt.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <system_error>
#include <functional>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// #600 (HOT_RELOAD_PLAY.md 11): Play keeps its world across a reload of the game module built as a real library, the
// way the editor reloads it (project_module_host with the editor's swap gate), and runs the code of the build that
// came in. CI runs it in the ASan+UBSan job: the swap frees the library the snapshot was taken from.

namespace {

const std::filesystem::path g_module_path{ SNK_TEST_GAME_DLL_PATH };
const std::filesystem::path g_v2_path{ SNK_TEST_GAME_DLL_V2_PATH };
const std::filesystem::path g_failing_path{ SNK_TEST_GAME_DLL_FAILING_PATH };
const std::filesystem::path g_bad_restore_path{ SNK_TEST_GAME_DLL_BAD_RESTORE_PATH };

constexpr const char* PLAY_LEVEL = R"json({"__type":"level_desc","name":"lv","worlds":[
	{"__type":"world_desc","name":"w0","systems":["dll::move","dll::keeper"],
	 "components":{"g":{"__type":"dll_desc","value":2}}}]})json";

constexpr const char* EMPTY_LEVEL = R"json({"__type":"level_desc","name":"lv","worlds":[
	{"__type":"world_desc","name":"w0","systems":[]}]})json";

// #551: the module's snake, alone in the world.
// #564: the module's rounds, one level each.
constexpr const char* MENU_LEVEL = R"json({"__type":"level_desc","name":"menu","worlds":[
	{"__type":"world_desc","name":"menu","systems":["dll::menu"]}]})json";
constexpr const char* ROUND_LEVEL = R"json({"__type":"level_desc","name":"round","worlds":[
	{"__type":"world_desc","name":"round","systems":["dll::round"]}]})json";
constexpr const char* RESULT_LEVEL = R"json({"__type":"level_desc","name":"result","worlds":[
	{"__type":"world_desc","name":"result","systems":["dll::result"]}]})json";

constexpr const char* SNAKE_LEVEL = R"json({"__type":"level_desc","name":"lv","worlds":[
	{"__type":"world_desc","name":"w0","systems":["dll::snake"]}]})json";
constexpr const char* SEGMENT = R"json({"__type":"prefab_desc","__version":5,"children":[{"__id":"00000000000000b1","name":"scale"}]})json";
// A prefab with a component of the module: only the assembler of the layer loaded now can build it.
constexpr const char* MARKED = R"json({"__type":"prefab_desc","__version":5,"children":[
	{"__id":"00000000000000c1","name":"mark","components":{"g":{"__type":"dll_desc","value":7}}}]})json";

// #1632: a HUD a game module puts on the screen: the world is an embedded one of the level, the display is in the module's prefab.
constexpr const char* HUD_LEVEL = R"json({"__type":"level_desc","name":"lv","worlds":[
	{"__type":"world_desc","__version":5,"name":"w0","systems":["dll::snake"],"children":[{"__id":"00000000000000e1","name":"screen",
		"components":{"embed":{"__type":"embedded_world_desc","content":"memory://t/hud.prefab.desc","name":"hud"}}}]}]})json";
constexpr const char* HUD_DISPLAY = R"json({"__type":"prefab_desc","__version":5,
	"components":{"display":{"__type":"world_display_desc","world":"hud","output":"screen"}},
	"children":[{"__id":"00000000000000b1","name":"scale"}]})json";

// #1634: a menu on the screen whose clicks a system of the module hears.
constexpr const char* CLICK_LEVEL = R"json({"__type":"level_desc","name":"lv","worlds":[
	{"__type":"world_desc","__version":5,"name":"w0","systems":[],"children":[
		{"__id":"00000000000000e1","name":"cam","components":{"camera":{"__type":"camera_desc","__version":2,"viewport":[0,0,640,360]}}},
		{"__id":"00000000000000e2","name":"screen","components":{
			"display":{"__type":"world_display_desc","world":"menu","output":"screen"},"input":{"__type":"display_input_desc"}}}]},
	{"__type":"world_desc","__version":5,"name":"menu","systems":["scn::ui_layout","scn::ui_pointer","dll::menu_clicks"],"children":[
		{"__id":"00000000000000f1","name":"cam","components":{"camera":{"__type":"camera_desc","__version":2,
			"color_targets":["memory://__menu_rt"],"viewport":[0,0,640,360]}}},
		{"__id":"00000000000000f2","name":"layout","components":{"root":{"__type":"ui_root_desc","size":[640,360]}},"children":[
			{"__id":"00000000000000f3","name":"button","components":{
				"at":{"__type":"ui_anchor_desc","offset_max":[100,50]},"takes":{"__type":"ui_capture_desc"}}}]}]}]})json";

// The same with the menu on a mesh of the level: the output of the display is "object".
std::string monitor_level()
{
	std::string out = CLICK_LEVEL;
	const std::string_view screen = R"("output":"screen")";
	out.replace(out.find(screen), screen.size(), R"("output":"object")");
	return out;
}

// The warnings of destroyed layers whose resources are still held (res::resource_system::~resource_system).
struct layer_leftovers
{
	std::atomic<int> count = 0;
	engine::log_sink_handle sink = engine::add_log_sink([this](std::string_view category, engine::log_level, std::string_view message) {
		if (category == "resource/layer" && message.find("still referenced") != std::string_view::npos) ++count;
	});
};

struct dll_play_fixture : test_util::module_env
{
	dll_play_fixture()
	{
		services.ctx_manager = root.require_shared<scn::context_manager>();
		services.base_descs = descs.get();
		services.base_resources = rs.get();
		services.base_assembler = assembler.get();
		services.base_sfactory = &sf;
		contexts().set_on_reload([this] { level_ctrl.resync_worlds_after_reload(); });
		contexts().set_on_game_layer_change([this](scn::context_manager::game_layer_change change) {
			gate.on_game_layer_change(change == scn::context_manager::game_layer_change::before);
		});
		// The trap is set around Play's restore only: the level, rebuilt in the new layer just before, starts its keeper.
		gate.set_play_hooks([this] { play.before_module_swap(); }, [this](const core::reload_report& report) {
			if (trap_restore) std::ofstream{ dll_game::keeper_trap_file } << "trap";
			play.after_module_swap(report);
			std::error_code ec;
			std::filesystem::remove(dll_game::keeper_trap_file, ec);
		});
		contexts().level_set().set_mode(ecs::run_mode::edit);
		auto& catalog = contexts().catalog();
		if (!catalog.find(entt::type_hash<scn::name_component>::value())) scn::register_engine_components(catalog);
		edt::register_camera_components(catalog);
	}

	~dll_play_fixture()
	{
		play.stop();
		// A test whose module was refused gets here without one: unload would throw out of the destructor.
		if (loader.state(dll_game::module_name) == app::modules::module_state::initialized) {
			loader.unload(dll_game::module_name, root);
		}
		contexts().set_on_game_layer_change(nullptr);
		contexts().set_on_reload(nullptr);
		root.destruct<prj::project_context>();
	}

	void open_level(const char* level = PLAY_LEVEL)
	{
		const res::tag tag = put("lv.desc", level);
		state.editor_tag = tag;
		state.level_tag = tag;
		auto handle = services.resources()->require_sync<scn::level_desc>(tag);
		BOOST_REQUIRE(level_ctrl.finish_level_load(handle));
	}

	// The editor's reload: the snapshot, the swap through the gate, then the frames until the restored set runs.
	core::reload_report reload_play()
	{
		const std::string refusal = play.capture_for_reload();
		BOOST_REQUIRE_MESSAGE(refusal.empty(), refusal);
		const core::reload_report report = host.reload(std::string{ dll_game::module_name }, gate.hooks());
		play.end_reload();
		run_reload_polls();
		return report;
	}

	// UI frames until the restored set runs.
	void run_reload_polls()
	{
		for (int frame = 0; frame < 10 && play.reloading(); ++frame) {
			pump();
			auto polls = std::exchange(reload_polls, {});
			for (auto& poll : polls) {
				if (poll()) reload_polls.push_back(std::move(poll));
			}
		}
	}

	void run_frame() { contexts().update(std::chrono::duration<float>(0.016f)); }

	int value_in_play()
	{
		scn::context_set* set = contexts().find_set(edt::k_play_set);
		scn::world_context* world = set ? set->find("w0") : nullptr;
		if (!world) return -1;
		auto view = world->state().view<dll_game::dll_component>();
		return view.size() == 1u ? view.get<dll_game::dll_component>(view.front()).value : -1;
	}

	scn::world_context* play_world()
	{
		scn::context_set* set = contexts().find_set(edt::k_play_set);
		return set ? set->find("w0") : nullptr;
	}

	std::size_t segments_in_play()
	{
		scn::world_context* world = play_world();
		if (!world) return 0;
		std::size_t count = 0;
		for (auto&& [e, name] : world->state().view<scn::name_component>().each()) {
			if (name.name == dll_game::segment_name) ++count;
		}
		return count;
	}

	boost::json::object read_report() const
	{
		std::ifstream in(project.game / ".cache" / "hot_reload" / "last_play_snapshot.json", std::ios::binary);
		const std::string text{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
		return text.empty() ? boost::json::object{} : boost::json::parse(text).as_object();
	}

	// A folder per test: copy folder numbers never repeat for one folder in a process (#1304), and each test counts
	// its copies from 0.
	test_util::dll_project project{ std::format("dll_play_reload_{}",
		static_cast<unsigned long>(boost::unit_test::framework::current_test_case().p_id)), root };
	edt::editor_services services;
	edt::scene_document state;
	edt::editor_events events;
	edt::selection_service selection{ events };
	edt::scene_editor scene_ed{ state, services };
	edt::world_controller world_ctrl{ state, services };
	edt::level_controller level_ctrl{ state, services, scene_ed, world_ctrl };
	std::vector<std::function<bool()>> reload_polls;
	std::vector<std::string> notices;
	int revert_requests = 0;
	bool trap_restore = false;
	edt::play_session play{ state, services, world_ctrl, selection, events, edt::play_session_options{
		.each_frame = [this](const std::string&, std::function<bool()> poll) { reload_polls.push_back(std::move(poll)); },
		.project_root = project.game, .report_full_snapshot = true,
		.notify = [this](const std::string& message) { notices.push_back(message); },
		.revert_module = [this](const std::string&) { ++revert_requests; } } };
	edt::module_swap_gate gate{ [this](bool before) {
		if (before) level_ctrl.detach_from_game_layer();
		else level_ctrl.attach_to_game_layer();
	} };
	core::project_module_host host{ loader, root, test_util::trusting_options() };
};

}

BOOST_FIXTURE_TEST_SUITE(edt_play_reload_dll_tests, dll_play_fixture)

BOOST_AUTO_TEST_CASE(play_keeps_its_world_across_a_reload_of_the_library_and_runs_the_new_build)
{
	project.build(g_module_path);
	BOOST_REQUIRE(host.load_all().loaded.size() == 1u);
	open_level();
	BOOST_REQUIRE(play.start());
	run_frame();
	BOOST_REQUIRE(value_in_play() == 3);

	project.rebuild(g_v2_path);
	const core::reload_report report = reload_play();

	BOOST_CHECK_MESSAGE(report.status == core::reload_status::reloaded, report.message);
	// Nothing keeps the first build: Play's set, the snapshot and the level hold no reference into it.
	BOOST_TEST(test_util::resident(project.copy(1)));
	BOOST_TEST(!test_util::resident(project.copy(0)));
	BOOST_TEST(!play.reloading());
	BOOST_TEST((play.state() == edt::play_state::playing));
	BOOST_TEST(play.reload_number() == 1u);
	BOOST_TEST(value_in_play() == 3); // the value of before the swap, not the level's 2
	run_frame();
	BOOST_TEST(value_in_play() == 5); // the new build moves by 2
	const boost::json::object written = read_report();
	BOOST_REQUIRE(written.contains("play"));
	BOOST_TEST(written.at("play").as_string() == "kept");
	BOOST_REQUIRE(written.at("worlds").as_array().size() == 1u);
	BOOST_TEST(written.at("worlds").as_array()[0].at("state").is_object()); // report_full_snapshot
}

// #1898: the editor leaves while Play runs. Play and the level let go of the module's layer (game_layer_component), the
// library is closed, and Play, the level and the selection are destroyed after it.
BOOST_AUTO_TEST_CASE(play_and_the_level_hold_nothing_of_a_library_closed_at_exit)
{
	project.build(g_module_path);
	BOOST_REQUIRE(host.load_all().loaded.size() == 1u);
	open_level();
	BOOST_REQUIRE(play.start());
	run_frame();
	BOOST_REQUIRE(value_in_play() == 3);
	contexts().set_on_game_layer_change([this](scn::context_manager::game_layer_change change) {
		if (change != scn::context_manager::game_layer_change::before) return;
		play.stop();
		level_ctrl.detach_from_game_layer();
	});

	loader.shutdown_all_services(root);
	BOOST_TEST(!test_util::resident(project.copy(0)));
	run_frame();
	pump();
}

// #551: the game spawns and removes a prefab with one call each; after a reload in Play the world spawns with the new
// layer's assembler, not the unloaded library's.
// #564 AC1 on the test module: menu -> round -> result -> a new round, each a level the game asks for with
// scn::request_level; the rounds played outlive the worlds in the layer's storage; the edited level stays the menu.
BOOST_AUTO_TEST_CASE(a_game_goes_menu_round_result_and_a_new_round_through_request_level_in_play)
{
	project.build(g_module_path);
	BOOST_REQUIRE(host.load_all().loaded.size() == 1u);
	put("dll_menu.desc", MENU_LEVEL);
	put("dll_round.desc", ROUND_LEVEL);
	put("dll_result.desc", RESULT_LEVEL);
	contexts().set_level_set_switchable(false);
	open_level(MENU_LEVEL);
	const std::vector<std::string> document_worlds = state.world_names;
	BOOST_REQUIRE(play.start());

	std::vector<std::string> seen;
	std::vector<int> rounds;
	for (int frame = 0; frame < 60 && rounds.size() < 2u; ++frame) {
		run_frame();
		pump();
		scn::context_set* set = contexts().find_set(edt::k_play_set);
		BOOST_REQUIRE(set);
		set->for_each([&](scn::world_context& world) {
			const std::string name{ world.get_name() };
			if (seen.empty() || seen.back() != name) {
				seen.push_back(name);
				if (name == "round") {
					auto view = world.state().view<dll_game::dll_component>();
					if (view.size() == 1u) rounds.push_back(view.get<dll_game::dll_component>(view.front()).value);
				}
			}
		});
	}
	BOOST_TEST((seen == std::vector<std::string>{ "menu", "round", "result", "menu", "round" }));
	BOOST_TEST((rounds == std::vector<int>{ 1, 2 }));
	BOOST_TEST((state.world_names == document_worlds));
	BOOST_TEST(contexts().level_set().has("menu"));
	contexts().set_level_set_switchable(true);
}

BOOST_AUTO_TEST_CASE(a_system_of_a_module_pauses_play_through_request_pause)
{
	project.build(g_module_path);
	BOOST_REQUIRE(host.load_all().loaded.size() == 1u);
	open_level(R"json({"__type":"level_desc","name":"pausing","worlds":[
		{"__type":"world_desc","name":"pausing","systems":["dll::pause"]}]})json");
	BOOST_REQUIRE(play.start());
	run_frame();
	BOOST_TEST((play.state() == edt::play_state::paused));
	BOOST_REQUIRE(play.paused_by().has_value());
	BOOST_TEST(play.paused_by()->reason == std::string{ dll_game::pause_reason });
}

BOOST_AUTO_TEST_CASE(a_snake_spawns_and_despawns_with_one_call_each_and_spawns_again_after_a_reload_in_play)
{
	project.build(g_module_path);
	BOOST_REQUIRE(host.load_all().loaded.size() == 1u);
	put("dll_segment.prefab.desc", SEGMENT);
	open_level(SNAKE_LEVEL);
	BOOST_REQUIRE(play.start());
	for (std::size_t frame = 0; frame < dll_game::snake_length + 3; ++frame) run_frame();
	BOOST_TEST(segments_in_play() == dll_game::snake_length);

	project.rebuild(g_v2_path);
	const core::reload_report report = reload_play();
	BOOST_REQUIRE_MESSAGE(report.status == core::reload_status::reloaded, report.message);
	scn::world_context* world = play_world();
	BOOST_REQUIRE(world);
	// Built by the new build's spawner: the unloaded library's assembler would run code that is gone (the ASan job).
	const res::tag marked = put("dll_marked.prefab.desc", MARKED);
	const entt::entity mark = scn::spawn_prefab(world->state(), marked);
	BOOST_REQUIRE(mark != entt::null);
	std::vector<int> values;
	for (auto&& [e, component] : world->state().view<dll_game::dll_component>().each()) values.push_back(component.value);
	BOOST_TEST(values == std::vector<int>{ 7 }, boost::test_tools::per_element());

	const entt::entity spawned = scn::spawn_prefab(world->state(), res::tag{ std::string{ dll_game::segment_tag } });
	BOOST_REQUIRE(spawned != entt::null);
	BOOST_TEST(world->state().all_of<scn::children_component>(spawned));
	scn::despawn(world->state(), spawned);
	run_frame(); // the new build's snake runs too
	BOOST_TEST(!world->state().valid(spawned));
	BOOST_TEST(segments_in_play() >= dll_game::snake_length);
}

BOOST_AUTO_TEST_CASE(a_hud_of_a_module_and_its_worlds_are_made_again_by_the_build_that_comes_in)
{
	project.build(g_module_path);
	BOOST_REQUIRE(host.load_all().loaded.size() == 1u);
	put("dll_segment.prefab.desc", HUD_DISPLAY);
	put("hud.prefab.desc", MARKED);
	open_level(HUD_LEVEL);
	BOOST_REQUIRE(play.start());

	const auto frames = [this] {
		for (std::size_t frame = 0; frame < dll_game::snake_length + 3; ++frame) {
			run_frame();
			pump();
		}
	};
	const auto check_hud = [this](std::size_t displays) {
		scn::context_set* set = contexts().find_set(edt::k_play_set);
		BOOST_REQUIRE(set);
		scn::world_context* hud = set->find("hud");
		BOOST_REQUIRE(hud);
		std::vector<int> values;
		for (auto&& [e, component] : hud->state().view<dll_game::dll_component>().each()) values.push_back(component.value);
		BOOST_TEST(values == std::vector<int>{ 7 }, boost::test_tools::per_element());
		scn::world_context* world = set->find("w0");
		BOOST_REQUIRE(world);
		BOOST_TEST(world->state().view<scn::world_display>().size() == displays);
	};
	frames();
	check_hud(dll_game::snake_length);

	project.rebuild(g_v2_path);
	const core::reload_report report = reload_play();
	BOOST_REQUIRE_MESSAGE(report.status == core::reload_status::reloaded, report.message);
	frames();
	// The new build's snake knows none of the restored segments: its own three come on top of them.
	check_hud(2 * dll_game::snake_length);
}

BOOST_AUTO_TEST_CASE(a_click_on_a_menu_reaches_the_module_and_again_after_a_reload_in_play)
{
	scn::init_ui_layout_system(sf);
	scn::init_ui_pointer_system(sf);
	project.build(g_module_path);
	BOOST_REQUIRE(host.load_all().loaded.size() == 1u);
	open_level(CLICK_LEVEL);
	BOOST_REQUIRE(play.start());

	auto source = std::make_shared<inp::ecs_input_manager>();
	inp::input_router router(source);
	const auto send = [&source](auto payload) {
		inp::input_event e;
		e.construct_payload<decltype(payload)>(payload);
		source->on_handle_event(nullptr, e);
	};
	const auto frame = [this, &router, &source] {
		router.clear_bindings();
		router.bind_game_view({ std::string{ edt::k_play_set }, "w0" }, { 0, 0, 640, 360 });
		gs::route_input(router, contexts());
		run_frame();
		source->reset_frame_deltas();
		pump();
	};
	const auto click = [&] {
		send(core::inp::mouse_click_event{ core::inp::MOUSE_BUTTONS::LEFT, core::inp::KEY_ACTION::DOWN });
		frame();
		send(core::inp::mouse_click_event{ core::inp::MOUSE_BUTTONS::LEFT, core::inp::KEY_ACTION::UP });
		frame();
		frame();
	};
	const auto heard = [this] {
		scn::context_set* set = contexts().find_set(edt::k_play_set);
		scn::world_context* menu = set ? set->find("menu") : nullptr;
		if (!menu) return -1;
		auto view = menu->state().view<dll_game::dll_clicks>();
		return view.size() == 1u ? view.get<dll_game::dll_clicks>(view.front()).count : -1;
	};
	send(core::inp::cursor_move_event{ glm::vec2{ 50.f, 25.f } });
	for (int i = 0; i < 3; ++i) frame();
	const int before = heard();
	BOOST_REQUIRE(before >= 0);
	click();
	BOOST_TEST(heard() == before + 1);

	project.rebuild(g_v2_path);
	const core::reload_report report = reload_play();
	BOOST_REQUIRE_MESSAGE(report.status == core::reload_status::reloaded, report.message);
	for (int i = 0; i < 3; ++i) frame();
	const int after = heard();
	BOOST_REQUIRE(after >= 0);
	click();
	BOOST_TEST(heard() == after + 1);
}

// #1634: the camera looks down -Z at a 2 units high view and the 1 x 1 monitor covers (230, 90) .. (410, 270).
BOOST_AUTO_TEST_CASE(a_click_on_a_monitor_reaches_the_module)
{
	descs->register_desc<rnd::geometry_desc>("geometry_desc");
	scn::init_ui_layout_system(sf);
	scn::init_ui_pointer_system(sf);
	project.build(g_module_path);
	BOOST_REQUIRE(host.load_all().loaded.size() == 1u);
	open_level(monitor_level().c_str());
	BOOST_REQUIRE(play.start());

	const std::vector<float> corners{ -0.5f, -0.5f, 0.f, 0.f, 0.f, 0.5f, -0.5f, 0.f, 1.f, 0.f,
		0.5f, 0.5f, 0.f, 1.f, 1.f, -0.5f, 0.5f, 0.f, 0.f, 1.f };
	const auto geometry = require_loaded<rnd::geometry_desc>(put("monitor.geom.desc",
		R"({"__type":"geometry_desc","layout":{"position":"vec3","uv":"vec2"},"indices":[0,1,2,0,2,3],"vertices":)"
		+ test_util::bytes_json(corners) + "}"));
	entt::entity lens = entt::null;
	{
		auto& room = contexts().find_set(edt::k_play_set)->find("w0")->state();
		// Play puts the editor's camera into the active world beside the level's: the level's is the one that sees a display.
		const auto cameras = room.view<scn::camera_component>(entt::exclude<scn::tool_camera>);
		BOOST_REQUIRE(std::distance(cameras.begin(), cameras.end()) == 1);
		lens = cameras.front();
		room.get<scn::camera_component>(lens).projection = scn::camera_projection::ortho;
		room.get<scn::camera_component>(lens).ortho_size = 2.f;
		room.emplace_or_replace<scn::world_transform>(lens,
			scn::world_transform{ glm::translate(glm::mat4{ 1.f }, glm::vec3{ 0.f, 0.f, 10.f }) });
		const entt::entity shown = room.view<scn::world_display>().front();
		room.emplace_or_replace<scn::world_transform>(shown, scn::world_transform{ glm::mat4{ 1.f } });
		room.emplace<scn::renderable>(shown);
		room.emplace<scn::mesh_component>(shown, scn::mesh_component{ scn::mesh_view{ 0, 4, 0, 6 } });
		room.emplace<scn::geometry_component>(shown, scn::geometry_component{ .geom_tag = geometry.get_tag() });
	}

	auto source = std::make_shared<inp::ecs_input_manager>();
	inp::input_router router(source);
	const auto send = [&source](auto payload) {
		inp::input_event e;
		e.construct_payload<decltype(payload)>(payload);
		source->on_handle_event(nullptr, e);
	};
	const auto frame = [this, &router, &source] {
		router.clear_bindings();
		router.bind_game_view({ std::string{ edt::k_play_set }, "w0" }, { 0, 0, 640, 360 });
		gs::route_input(router, contexts());
		run_frame();
		source->reset_frame_deltas();
		pump();
	};
	const auto heard = [this] {
		scn::world_context* menu = contexts().find_set(edt::k_play_set)->find("menu");
		auto view = menu->state().view<dll_game::dll_clicks>();
		return view.size() == 1u ? view.get<dll_game::dll_clicks>(view.front()).count : -1;
	};
	// The pixel (50, 25) of the menu's camera.
	send(core::inp::cursor_move_event{ glm::vec2{ 244.0625f, 102.5f } });
	for (int i = 0; i < 3; ++i) frame();
	{
		scn::context_set& set = *contexts().find_set(edt::k_play_set);
		auto& room = set.find("w0")->state();
		const entt::entity shown = room.view<scn::world_display>().front();
		const auto* held = scn::geometry_holds::of(room).find(shown);
		BOOST_REQUIRE_MESSAGE(held && held->is_ready(), "the monitor's geometry is not held and ready");
		const auto line = scn::ray_from_screen(room, lens, glm::vec2{ 244.0625f, 102.5f }, glm::vec2{ 640.f, 360.f });
		BOOST_REQUIRE(line);
		const auto hit = scn::raycast_closest(room, *line);
		BOOST_REQUIRE_MESSAGE(hit && hit->entity == shown, "the camera's ray under the cursor misses the monitor");
		BOOST_REQUIRE_MESSAGE(scn::uv_at(room, *hit).has_value(), "the hit on the monitor has no uv");
		const auto* cursor = set.find("menu")->state().ctx().find<scn::display_cursor>();
		BOOST_REQUIRE_MESSAGE(cursor && cursor->inside, "the menu has no cursor from the monitor");
		const glm::vec2 at = set.find("menu")->state().ctx().get<inp::input_state>().mouse_pos;
		BOOST_REQUIRE_MESSAGE(glm::distance(at, glm::vec2{ 50.f, 25.f }) < 0.1f, std::format("the menu's cursor is at {}, {}", at.x, at.y));
	}
	const int before = heard();
	BOOST_REQUIRE(before >= 0);
	const auto check_cursor = [this](const char* when) {
		scn::world_context* menu = contexts().find_set(edt::k_play_set)->find("menu");
		const auto* cursor = menu->state().ctx().find<scn::display_cursor>();
		BOOST_REQUIRE_MESSAGE(cursor && cursor->inside, std::format("the menu has no cursor after the {}", when));
		const glm::vec2 at = menu->state().ctx().get<inp::input_state>().mouse_pos;
		BOOST_REQUIRE_MESSAGE(glm::distance(at, glm::vec2{ 50.f, 25.f }) < 0.1f,
			std::format("after the {} the menu's cursor is at {}, {}", when, at.x, at.y));
	};
	send(core::inp::mouse_click_event{ core::inp::MOUSE_BUTTONS::LEFT, core::inp::KEY_ACTION::DOWN });
	frame();
	check_cursor("press");
	BOOST_REQUIRE_MESSAGE(contexts().find_set(edt::k_play_set)->find("menu")->state().ctx()
		.get<inp::input_state>().mouse[static_cast<std::size_t>(core::inp::MOUSE_BUTTONS::LEFT)], "the menu did not get the button");
	send(core::inp::mouse_click_event{ core::inp::MOUSE_BUTTONS::LEFT, core::inp::KEY_ACTION::UP });
	frame();
	check_cursor("release");
	frame();
	BOOST_TEST(heard() == before + 1);

	play.stop();
	descs->unregister_desc("geometry_desc");
}

// #551: a despawn asked for between two frames is carried out before Play's snapshot, not lost in it.
BOOST_AUTO_TEST_CASE(a_despawn_queued_before_a_reload_in_play_is_carried_out_before_the_snapshot)
{
	project.build(g_module_path);
	BOOST_REQUIRE(host.load_all().loaded.size() == 1u);
	put("dll_segment.prefab.desc", SEGMENT);
	open_level();
	BOOST_REQUIRE(play.start());
	run_frame();
	scn::world_context* world = play_world();
	BOOST_REQUIRE(world);
	const entt::entity spawned = scn::spawn_prefab(world->state(), res::tag{ std::string{ dll_game::segment_tag } });
	BOOST_REQUIRE(spawned != entt::null);
	BOOST_REQUIRE(segments_in_play() == 1u);
	scn::despawn(world->state(), spawned);

	project.rebuild(g_v2_path);
	const core::reload_report report = reload_play();
	BOOST_REQUIRE_MESSAGE(report.status == core::reload_status::reloaded, report.message);
	BOOST_TEST(segments_in_play() == 0u);
}

// The new build fails to register: the previous copy is loaded again and Play goes on in it.
// #1972: the worlds keep the numbers aud::play gave them across a reload, so the new set goes on counting: an old number stops
// nothing of the new run.
BOOST_AUTO_TEST_CASE(the_numbers_of_sounds_go_on_across_a_reload_in_play)
{
	project.build(g_module_path);
	BOOST_REQUIRE(host.load_all().loaded.size() == 1u);
	open_level(R"json({"__type":"level_desc","name":"lv","worlds":[{"__type":"world_desc","name":"w0","systems":["dll::sound"]}]})json");
	BOOST_REQUIRE(play.start());
	run_frame();
	run_frame();
	BOOST_TEST(contexts().find_set(edt::k_play_set)->sounds().last_voice() == 2u);

	project.rebuild(g_v2_path);
	const core::reload_report report = reload_play();
	BOOST_REQUIRE_MESSAGE(report.status == core::reload_status::reloaded, report.message);
	scn::context_set* set = contexts().find_set(edt::k_play_set);
	BOOST_REQUIRE(set);
	BOOST_TEST(set->sounds().last_voice() == 2u);
	run_frame();
	std::vector<int> numbers;
	for (auto&& [e, component] : play_world()->state().view<dll_game::dll_component>().each()) numbers.push_back(component.value);
	std::ranges::sort(numbers);
	BOOST_TEST(numbers == (std::vector<int>{ 1, 2, 3 }), boost::test_tools::per_element());
}

// #1972: after a reload in Play the loops of the level start again, a short sound that was playing does not.
BOOST_AUTO_TEST_CASE(a_short_sound_of_the_level_is_not_heard_again_after_a_reload_in_play)
{
	aud::register_sound_descs(*descs);
	aud::register_sound_support(*rs, *descs);
	rs->store(tag_of("tone.wav"), test_util::wav_of(0.1f, 5.f));
	put("theme.sound.desc", R"({"__type":"sound_desc","__version":1,"clips":["memory://t/tone.wav"],"loop":true,"load":"stream"})");
	put("shout.sound.desc", R"({"__type":"sound_desc","__version":1,"clips":["memory://t/tone.wav"]})");
	put("wind.sound.desc", R"({"__type":"sound_desc","__version":1,"clips":["memory://t/tone.wav"],"loop":true})");
	aud::audio_system audio(*rs, tasks);
	gs::audio_frame sounds;
	const auto frames = [&](int count) {
		for (int i = 0; i < count; ++i) {
			run_frame();
			pump();
			sounds.run(contexts(), &audio, 0.016f);
		}
	};

	project.build(g_module_path);
	BOOST_REQUIRE(host.load_all().loaded.size() == 1u);
	open_level(R"json({"__type":"level_desc","name":"lv","worlds":[{"__type":"world_desc","__version":5,"name":"w0","systems":["dll::move"],"children":[
		{"__id":"00000000000000d1","name":"shout","components":{"sound":{"__type":"audio_source_desc","sound":"memory://t/shout.sound.desc"}}},
		{"__id":"00000000000000d2","name":"wind","components":{"sound":{"__type":"audio_source_desc","sound":"memory://t/wind.sound.desc"}}}]}]})json");
	frames(4);
	BOOST_TEST(audio.stats().voices == 0u); // Edit
	BOOST_REQUIRE(play.start());
	frames(5);
	BOOST_TEST(audio.stats().voices == 2u);
	BOOST_TEST(aud::play_music(play_world()->state(), tag_of("theme.sound.desc")));
	frames(4);
	BOOST_TEST(audio.stats().music == 1u);

	project.rebuild(g_v2_path);
	const core::reload_report report = reload_play();
	BOOST_REQUIRE_MESSAGE(report.status == core::reload_status::reloaded, report.message);
	BOOST_REQUIRE((play.state() == edt::play_state::playing));
	// Nothing of the first build is kept, and the music is the one of before.
	BOOST_TEST(!test_util::resident(project.copy(0)));
	frames(20);
	BOOST_TEST(audio.stats().music == 1u);
	BOOST_TEST(audio.stats().music_fading == 0u);
	BOOST_TEST(audio.stats().sources == 2u);
	BOOST_TEST(audio.stats().voices == 1u);
	play.stop();
	frames(2);
	BOOST_TEST(audio.stats().voices == 0u);
	BOOST_TEST(audio.stats().music == 0u);
}

// #1973: the check of the music tests below sees a resource that outlives the layer it was loaded through.
BOOST_AUTO_TEST_CASE(a_resource_held_past_the_reload_of_its_layer_is_reported)
{
	aud::register_sound_descs(*descs);
	const res::tag theme = put("theme.sound.desc", R"({"__type":"sound_desc","__version":1,"clips":["memory://t/climb.wav"]})");
	layer_leftovers leftovers;

	project.build(g_module_path);
	BOOST_REQUIRE(host.load_all().loaded.size() == 1u);
	open_level();
	BOOST_REQUIRE(play.start());
	const auto held = contexts().game_layer()->resources().require_sync<desc::desc_base>(theme);
	BOOST_REQUIRE(held.is_ready());
	project.rebuild(g_v2_path);
	const core::reload_report report = reload_play();
	BOOST_REQUIRE_MESSAGE(report.status == core::reload_status::reloaded, report.message);
	BOOST_TEST(leftovers.count == 1);
}

// #1973: the music of Play stands while the module is swapped and goes on from its place, also when the new build is taken back.
// When Play does not come back, neither does the music.
BOOST_AUTO_TEST_CASE(the_music_goes_on_from_its_place_after_a_reload_in_play_and_ends_when_play_does_not_come_back)
{
	aud::register_sound_descs(*descs);
	aud::register_sound_support(*rs, *descs);
	rs->store(tag_of("climb.wav"), test_util::stairs());
	const res::tag theme = put("theme.sound.desc",
		R"({"__type":"sound_desc","__version":1,"clips":["memory://t/climb.wav"],"loop":true,"load":"stream"})");
	aud::audio_system audio(*rs, tasks);
	float heard = 0.f;
	audio.set_output(std::make_unique<test_util::ear>(heard));
	gs::audio_frame sounds;
	layer_leftovers leftovers;
	// Which of the stairs is heard after `count` frames of 0.02 s; one lasts 5 frames.
	const auto stair_after = [&](int count) {
		for (int i = 0; i < count; ++i) {
			run_frame();
			pump();
			heard = 0.f;
			sounds.run(contexts(), &audio, 0.02f);
		}
		return std::lround(heard / test_util::k_stair);
	};

	project.build(g_module_path);
	BOOST_REQUIRE(host.load_all().loaded.size() == 1u);
	open_level();
	BOOST_REQUIRE(play.start());
	BOOST_REQUIRE(aud::play_music(play_world()->state(), theme, 0.f));
	const long before = stair_after(10);
	BOOST_TEST(before >= 1);

	project.rebuild(g_v2_path);
	const core::reload_report report = reload_play();
	BOOST_REQUIRE_MESSAGE(report.status == core::reload_status::reloaded, report.message);
	BOOST_TEST(!test_util::resident(project.copy(0)));
	BOOST_TEST(leftovers.count == 0);
	BOOST_TEST(stair_after(10) == before + 2);

	project.rebuild(g_bad_restore_path);
	trap_restore = true;
	BOOST_REQUIRE((reload_play().status == core::reload_status::reloaded));
	BOOST_REQUIRE(play.reloading());
	BOOST_TEST(stair_after(7) == 0);
	BOOST_TEST(audio.stats().music == 1u);
	const core::reload_report reverted = host.revert(std::string{ dll_game::module_name }, gate.hooks());
	play.end_revert(reverted);
	trap_restore = false;
	run_reload_polls();
	BOOST_REQUIRE((play.state() == edt::play_state::playing));
	BOOST_TEST(stair_after(10) == before + 4);
	BOOST_TEST(leftovers.count == 0);

	play.stop();
	BOOST_TEST(stair_after(2) == 0);
	BOOST_TEST(audio.stats().music == 0u);
}

BOOST_AUTO_TEST_CASE(the_music_ends_when_the_build_play_cannot_be_restored_in_is_not_taken_back)
{
	aud::register_sound_descs(*descs);
	aud::register_sound_support(*rs, *descs);
	rs->store(tag_of("climb.wav"), test_util::stairs());
	const res::tag theme = put("theme.sound.desc", R"({"__type":"sound_desc","__version":1,"clips":["memory://t/climb.wav"],"loop":true})");
	aud::audio_system audio(*rs, tasks);
	gs::audio_frame sounds;
	const auto frames = [&](int count) {
		for (int i = 0; i < count; ++i) {
			run_frame();
			pump();
			sounds.run(contexts(), &audio, 0.02f);
		}
	};

	project.build(g_module_path);
	BOOST_REQUIRE(host.load_all().loaded.size() == 1u);
	open_level();
	BOOST_REQUIRE(play.start());
	BOOST_REQUIRE(aud::play_music(play_world()->state(), theme, 0.f));
	frames(6);
	BOOST_TEST(audio.stats().music == 1u);

	project.rebuild(g_bad_restore_path);
	trap_restore = true;
	BOOST_REQUIRE((reload_play().status == core::reload_status::reloaded));
	trap_restore = false;
	frames(3);
	BOOST_TEST(audio.stats().music == 1u);
	play.end_revert(core::reload_report{ core::reload_status::refused, "nothing can take the build back" });
	BOOST_TEST(!play.active());
	frames(3);
	BOOST_TEST(audio.stats().music == 0u);
}

BOOST_AUTO_TEST_CASE(play_keeps_its_world_when_the_reload_rolls_back_to_the_previous_build)
{
	project.build(g_module_path);
	BOOST_REQUIRE(host.load_all().loaded.size() == 1u);
	open_level();
	BOOST_REQUIRE(play.start());
	run_frame();
	run_frame();
	BOOST_REQUIRE(value_in_play() == 4);

	project.rebuild(g_failing_path);
	const core::reload_report report = reload_play();

	BOOST_CHECK_MESSAGE(report.status == core::reload_status::rolled_back, report.message);
	// The previous copy is loaded again; the failing build's copy is gone with its folder.
	BOOST_TEST(test_util::resident(project.copy(0)));
	BOOST_TEST(!std::filesystem::exists(project.copy_folder(1)));
	BOOST_TEST(play.active());
	BOOST_TEST(value_in_play() == 4);
	run_frame();
	BOOST_TEST(value_in_play() == 5); // the previous build moves by 1
	const boost::json::object written = read_report();
	BOOST_REQUIRE(written.contains("module_reload"));
	BOOST_TEST(written.at("module_reload").at("status").as_string() == "rolled_back");
}

// #601 (HOT_RELOAD_PLAY.md 3.5): the new build cannot restore Play (a system of it throws from its constructor); the
// previous copy is loaded again, Play goes on in it, and the build taken back is not loaded again.
BOOST_AUTO_TEST_CASE(a_build_play_cannot_be_restored_in_is_taken_back_and_play_goes_on_in_the_previous_copy)
{
	project.build(g_module_path);
	BOOST_REQUIRE(host.load_all().loaded.size() == 1u);
	open_level();
	BOOST_REQUIRE(play.start());
	run_frame();
	BOOST_REQUIRE(value_in_play() == 3);

	project.rebuild(g_bad_restore_path);
	trap_restore = true;
	const core::reload_report report = reload_play();

	BOOST_CHECK_MESSAGE(report.status == core::reload_status::reloaded, report.message);
	BOOST_TEST(revert_requests == 1);
	BOOST_TEST(play.reloading());

	// What the editor does on the next UI frame.
	const core::reload_report reverted = host.revert(std::string{ dll_game::module_name }, gate.hooks());
	play.end_revert(reverted);
	trap_restore = false;
	run_reload_polls();

	BOOST_CHECK_MESSAGE(reverted.status == core::reload_status::reloaded, reverted.message);
	BOOST_TEST(revert_requests == 1);
	BOOST_TEST(!play.reloading());
	BOOST_TEST((play.state() == edt::play_state::playing));
	BOOST_TEST(test_util::resident(project.copy(0)));
	BOOST_TEST(!test_util::resident(project.copy(1)));
	BOOST_TEST(value_in_play() == 3);
	run_frame();
	BOOST_TEST(value_in_play() == 4); // the previous copy moves by 1
	const boost::json::object written = read_report();
	BOOST_REQUIRE(written.contains("play"));
	BOOST_TEST(written.at("play").as_string() == "reverted");
	BOOST_REQUIRE(!notices.empty());
	BOOST_TEST(notices.back().find("cannot start") != std::string::npos);

	const core::reload_report again = host.reload(std::string{ dll_game::module_name }, gate.hooks());
	BOOST_TEST((again.status == core::reload_status::refused));
	BOOST_TEST(play.active());
	BOOST_TEST(value_in_play() == 4);
}

// The level, Play and the swap gate are then destroyed by the fixture, with no module to unload.
BOOST_AUTO_TEST_CASE(a_refused_build_leaves_an_editor_that_plays_a_level_without_it_and_goes_away)
{
	project.build(g_failing_path);
	BOOST_REQUIRE(host.load_all().refused.size() == 1u);
	BOOST_TEST(!test_util::resident(project.copy(0)));

	open_level(EMPTY_LEVEL);
	BOOST_REQUIRE(play.start());
	run_frame();
	BOOST_TEST((play.state() == edt::play_state::playing));
	BOOST_TEST(play_world() != nullptr);
}

BOOST_AUTO_TEST_SUITE_END()
