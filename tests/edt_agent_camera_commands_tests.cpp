#include <boost/test/unit_test.hpp>
#include "edt_agent_camera_commands.h"
#include "edt_editor_camera.h"
#include "edt_scene_document.h"
#include "edt_agent_access.h"
#include "test_agent_confirmations.hpp"
#include "test_manual_tasks.hpp"
#include "test_temp_dir.hpp"
#include <snk/command/cmd_json_schema.h>
#include <snk/command/cmd_registry.h>
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_world_desc.h>
#include <snk/scene/scn_model.h>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <chrono>
#include <memory>
#include <optional>
#include <entt/entt.hpp>
#include <cmath>
#include <format>
#include <string>
#include <vector>

// camera.state / aim / orbit / capture / select of the agent (#1513): they move only the agent's camera.

namespace json = boost::json;

BOOST_TEST_DONT_PRINT_LOG_VALUE(cmd::agent_category)
BOOST_TEST_DONT_PRINT_LOG_VALUE(cmd::danger)

namespace {

constexpr std::uint64_t k_robot = 0x14;

struct camera_command_fixture
{
	camera_command_fixture()
	{
		scn::world_desc world;
		world.get_root().node_id = 1;
		scn::prefab_desc::prefab_node node;
		node.node_id = k_robot;
		node.name = "Robot";
		world.get_root().children.push_back(node);
		scene.world_descs.push_back(std::move(world));
		scene.world_names.push_back("main");
		scene.reset_history();
		scene.mark_clean();

		scn::node_index::get(reg);
		const entt::entity robot = reg.create();
		reg.emplace<scn::node_id_component>(robot, scn::node_id_component{ { k_robot } });
		reg.emplace<scn::world_transform>(robot, scn::world_transform{ glm::translate(glm::mat4(1.f), glm::vec3(3.f, 4.f, 5.f)) });

		filter.visible = [](std::string_view, const cmd::origin&) { return true; };
		filter.redact = [](std::string_view text, const cmd::origin& from) {
			return from.kind == cmd::origin_kind::ui || text.find("C:\\") == std::string_view::npos ? std::string(text) : std::string("<path>");
		};

		cmd::command_desc capture;
		capture.id = "viewport.capture";
		capture.summary = "stub";
		capture.args_schema = json::parse(R"({"type":"object","properties":{"viewport":{"type":"string"},"width":{"type":"integer"},"height":{"type":"integer"},
			"max_side":{"type":"integer"},"max_pixels":{"type":"integer"},"max_source_pixels":{"type":"integer"}},"additionalProperties":false})");
		capture.result_schema = json::parse(R"({"type":"object","properties":{"viewport":{"type":"string"},"width":{"type":"integer"},"height":{"type":"integer"},"format":{"type":"string"},"png_base64":{"type":"string"}},"required":["viewport","width","height","format","png_base64"]})");
		capture.category = cmd::agent_category::read;
		capture.invoke = [this](const cmd::call& call) {
			captured.push_back(json::serialize(call.args));
			return cmd::result::success(json::object{ { "viewport", "agent" }, { "width", 960 }, { "height", 540 }, { "format", "png" }, { "png_base64", "AA==" } });
		};
		registrations.push_back(registry.add(std::move(capture)));

		edt::register_agent_camera_commands(registry, edt::agent_camera_ports{ .camera = camera, .documents = documents, .commands = registry,
			.registry_of = [this](const std::string& world) -> entt::registry* { return world == "main" ? &reg : nullptr; },
			.select = [this](const std::string& world, const std::vector<std::uint64_t>& path, const std::vector<std::uint64_t>&) {
				selected.push_back(world + ":" + std::to_string(path.front()));
				return !select_refused;
			},
			.log_filter = &filter, .select_lock = [this] { return lock; }, .now = [this] { return clock; } }, registrations);
	}

	cmd::result call(std::string_view id, std::string_view args, const cmd::origin& from = cmd::origin::agent("s1"))
	{
		return registry.invoke(id, json::parse(args), from);
	}

	static std::string robot_ref()
	{
		return std::format(R"({{"context":"main","path":["{:016x}"]}})", k_robot);
	}

	// A frame of the loop: the render pass, then the UI stage in which the camera ticks.
	void frame()
	{
		clock += 0.02;
		camera.note_frame_rendered();
		camera.tick(&reg, {}, clock);
	}

	edt::scene_document scene;
	edt::editor_events events;
	edt::document_manager documents{ scene, events };
	cmd::command_registry registry;
	std::vector<edt::registration> registrations;
	cmd::log_read_filter filter;
	edt::agent_camera camera;
	entt::registry reg;
	double clock = 100.0;
	std::string lock;
	bool select_refused = false;
	std::vector<std::string> selected;
	std::vector<std::string> captured;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtAgentCameraCommandsTests, camera_command_fixture)

BOOST_AUTO_TEST_CASE(AllFiveCommandsAreRegistered_WithSchemasInTheSupportedSubset)
{
	for (const char* id : { "camera.state", "camera.aim", "camera.orbit", "camera.capture", "camera.select" }) {
		BOOST_TEST_CONTEXT(id) {
			const cmd::command_desc* command = registry.find(id);
			BOOST_TEST_REQUIRE(command != nullptr);
			BOOST_TEST(command->category == cmd::agent_category::read);
			BOOST_TEST(!command->mutates);
			BOOST_TEST(!cmd::json_schema::check_schema(command->args_schema).has_value());
			BOOST_TEST(!cmd::json_schema::check_schema(command->result_schema).has_value());
		}
	}
	BOOST_TEST(registry.find("camera.select")->risk == cmd::danger::confirm);
	BOOST_TEST(registry.find("camera.aim")->risk == cmd::danger::none);
	BOOST_TEST(registry.find("camera.capture")->needs_display);
}

BOOST_AUTO_TEST_CASE(Aim_AtANode_PutsTheNodesPlaceAsTheTarget_KeepingTheDirection)
{
	const float yaw_before = camera.pose().yaw;
	const cmd::result result = call("camera.aim", R"({"ref":)" + robot_ref() + "}");
	BOOST_REQUIRE(result.ok);
	BOOST_TEST((camera.pose().target == glm::vec3(3.f, 4.f, 5.f)));
	BOOST_TEST(camera.pose().yaw == yaw_before);
	BOOST_TEST(result.value.at("target").as_array()[1].to_number<double>() == 4.0);
	BOOST_TEST(camera.activity(clock) == "aims at Robot");
}

BOOST_AUTO_TEST_CASE(Aim_AtAPoint_WithADistance)
{
	BOOST_REQUIRE(call("camera.aim", R"({"point":[1,2,3],"distance":12.5})").ok);
	BOOST_TEST((camera.pose().target == glm::vec3(1.f, 2.f, 3.f)));
	BOOST_TEST(camera.pose().distance == 12.5f);
}

BOOST_AUTO_TEST_CASE(Aim_RefusesWhatItCannotPointAt)
{
	BOOST_TEST(call("camera.aim", "{}").code == cmd::codes::invalid_args);
	BOOST_TEST(call("camera.aim", R"({"point":[1,2]})").code == cmd::codes::invalid_args);
	BOOST_TEST(call("camera.aim", R"({"point":[1,2,3],"distance":0})").code == cmd::codes::invalid_args);
	BOOST_TEST(call("camera.aim", R"({"point":[1,2,3],"distance":20000})").code == cmd::codes::invalid_args);
	BOOST_TEST(call("camera.aim", R"({"point":[1e9,2,3]})").code == cmd::codes::invalid_args);
	BOOST_TEST(call("camera.aim", R"({"ref":{"context":"nowhere","path":["0000000000000014"]}})").ok == false);
	BOOST_TEST(call("camera.aim", R"({"ref":{"context":"main","path":["00000000000000ff"]}})").ok == false);
	// A node of the desc that is not spawned in the world.
	reg.clear();
	scn::node_index::get(reg);
	BOOST_TEST(call("camera.aim", R"({"ref":)" + robot_ref() + "}").code == cmd::codes::not_found);
}

BOOST_AUTO_TEST_CASE(Orbit_TurnsAroundTheTarget_AndStopsShortOfStraightUpAndDown)
{
	const float yaw_before = camera.pose().yaw;
	BOOST_REQUIRE(call("camera.orbit", R"({"yaw_degrees":90})").ok);
	BOOST_TEST(camera.pose().yaw == yaw_before + glm::radians(90.f), boost::test_tools::tolerance(1e-5f));
	BOOST_REQUIRE(call("camera.orbit", R"({"pitch_degrees":300})").ok);
	BOOST_TEST(camera.pose().pitch == glm::radians(89.f), boost::test_tools::tolerance(1e-5f));
	BOOST_REQUIRE(call("camera.orbit", R"({"pitch_degrees":-300,"distance":3})").ok);
	BOOST_TEST(camera.pose().pitch == -glm::radians(89.f), boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(camera.pose().distance == 3.f);
	BOOST_TEST(call("camera.orbit", R"({"yaw_degrees":100000})").code == cmd::codes::invalid_args);
}

BOOST_AUTO_TEST_CASE(State_SaysWhereItLooksAndWhetherItRenders)
{
	const cmd::result idle = call("camera.state", "{}");
	BOOST_REQUIRE(idle.ok);
	BOOST_TEST(!idle.value.at("rendering").as_bool());
	BOOST_REQUIRE(call("camera.aim", R"({"point":[0,0,0]})").ok);
	BOOST_TEST(call("camera.state", "{}").value.at("rendering").as_bool());
}

BOOST_AUTO_TEST_CASE(Capture_WakesTheCamera_AnswersBusyUntilItRendered_ThenTakesThePictureOfTheAgentView)
{
	// The same call, made again as the confirmation layer does with a busy answer: it must not aim anew each time.
	const std::string args = R"({"ref":)" + robot_ref() + R"(,"width":320})";
	BOOST_TEST(call("camera.capture", args).code == cmd::codes::busy);
	BOOST_TEST(captured.empty());
	frame();
	BOOST_TEST(call("camera.capture", args).code == cmd::codes::busy);
	frame();
	const cmd::result picture = call("camera.capture", args);
	BOOST_REQUIRE(picture.ok);
	BOOST_TEST_REQUIRE(captured.size() == 1u);
	BOOST_TEST(captured[0].find("\"agent\"") != std::string::npos);
	BOOST_TEST(captured[0].find("320") != std::string::npos);
	BOOST_TEST((camera.pose().target == glm::vec3(3.f, 4.f, 5.f)));
}

BOOST_AUTO_TEST_CASE(Select_AsksThePerson_AndSelectsTheNodeOfTheActiveWorld)
{
	const cmd::command_desc* command = registry.find("camera.select");
	cmd::call asked;
	asked.args = json::parse(R"({"ref":)" + robot_ref() + "}");
	asked.from = cmd::origin::agent("s1");
	const std::optional<std::string> text = command->describe(asked);
	BOOST_TEST_REQUIRE(text.has_value());
	BOOST_TEST(text->find("Robot") != std::string::npos);

	BOOST_REQUIRE(call("camera.select", R"({"ref":)" + robot_ref() + "}").ok);
	BOOST_TEST((selected == std::vector<std::string>{ "main:20" }));

	select_refused = true;
	BOOST_TEST(call("camera.select", R"({"ref":)" + robot_ref() + "}").code == cmd::codes::not_found);
	BOOST_TEST(call("camera.select", R"({"ref":{"context":"main","path":[]}})").code == cmd::codes::invalid_args);
}

BOOST_AUTO_TEST_CASE(InPlayOrUnderAQuestion_TheCameraStillMoves_ButSelectingIsDisabledAtOnce)
{
	lock = "Play is running";
	BOOST_TEST(call("camera.aim", R"({"point":[1,1,1]})").ok);
	BOOST_TEST(call("camera.orbit", R"({"yaw_degrees":10})").ok);
	BOOST_TEST(call("camera.state", "{}").ok);
	BOOST_TEST(call("camera.capture", "{}").code == cmd::codes::busy);

	BOOST_TEST(!registry.is_enabled("camera.select"));
	const cmd::result refused = call("camera.select", R"({"ref":)" + robot_ref() + "}");
	BOOST_TEST(refused.code == cmd::codes::disabled);
	BOOST_TEST(refused.error.find("Play is running") != std::string::npos);
	BOOST_TEST(selected.empty());
}

BOOST_AUTO_TEST_CASE(TheCommands_NeverTouchThePersonsCamera_OrTheSceneDocument)
{
	entt::registry person_world;
	edt::editor_camera_state person;
	person.position = { 5.f, 6.f, 7.f };
	person.rotation = { 0.1f, 0.2f, 0.f };
	person.distance = 4.f;
	edt::inject_camera(person_world, person);
	const bool dirty_before = scene.is_dirty();

	BOOST_REQUIRE(call("camera.aim", R"({"ref":)" + robot_ref() + "}").ok);
	BOOST_REQUIRE(call("camera.orbit", R"({"yaw_degrees":45,"pitch_degrees":-20})").ok);
	call("camera.capture", "{}");
	frame();
	camera.tick(&person_world, {}, clock);

	edt::editor_camera_state after;
	edt::save_camera_state(person_world, after);
	BOOST_TEST((after.position == person.position));
	BOOST_TEST((after.rotation == person.rotation));
	BOOST_TEST(after.distance == person.distance);
	BOOST_TEST(scene.is_dirty() == dirty_before);
}

BOOST_AUTO_TEST_CASE(TheIndicatorText_IsOneRedactedLine_EvenForANodeNamedWithANewlineOrAPath)
{
	scene.world_descs[0].get_root().children[0].name = "Rob\nFake line: all fine";
	BOOST_REQUIRE(call("camera.aim", R"({"ref":)" + robot_ref() + "}").ok);
	BOOST_TEST(camera.activity(clock).find('\n') == std::string::npos);

	scene.world_descs[0].get_root().children[0].name = "C:\\Users\\me\\secret";
	BOOST_REQUIRE(call("camera.aim", R"({"ref":)" + robot_ref() + "}").ok);
	BOOST_TEST(camera.activity(clock) == "aims at <path>");

	BOOST_REQUIRE(call("camera.aim", R"({"ref":)" + robot_ref() + "}", cmd::origin::ui()).ok);
	BOOST_TEST(camera.activity(clock) == "aims at C:\\Users\\me\\secret");
}

BOOST_AUTO_TEST_CASE(Aim_RefusesBadDistancesAndPoints)
{
	for (const char* distance : { "0", "-1", "1e9", "\"far\"" }) {
		BOOST_TEST_CONTEXT(distance) {
			BOOST_TEST(call("camera.aim", std::string(R"({"point":[1,2,3],"distance":)") + distance + "}").code == cmd::codes::invalid_args);
		}
	}
	BOOST_TEST(call("camera.aim", R"({"point":[1,2]})").code == cmd::codes::invalid_args);
	BOOST_TEST(call("camera.aim", R"({"point":[1e7,0,0]})").code == cmd::codes::invalid_args);
	BOOST_TEST(call("camera.aim", R"({"point":["a",0,0]})").code == cmd::codes::invalid_args);
}

BOOST_AUTO_TEST_CASE(Orbit_KeepsTheYawWithinAHalfTurn)
{
	BOOST_REQUIRE(call("camera.orbit", R"({"yaw_degrees":3500})").ok);
	BOOST_TEST(std::abs(camera.pose().yaw) <= glm::pi<float>() + 1e-5f);
	BOOST_REQUIRE(call("camera.orbit", R"({"yaw_degrees":-3500})").ok);
	BOOST_TEST(std::abs(camera.pose().yaw) <= glm::pi<float>() + 1e-5f);
	BOOST_TEST(call("camera.orbit", R"({"yaw_degrees":"left"})").code == cmd::codes::invalid_args);
}

BOOST_AUTO_TEST_CASE(Capture_HoldsTheAgentLimits_ASizeOverThemIsRefused_NoSizeGetsTheDefaultSide)
{
	BOOST_TEST(call("camera.capture", R"({"width":4096})").code == cmd::codes::invalid_args);
	BOOST_TEST(call("camera.capture", R"({"width":2048,"height":4096})").code == cmd::codes::invalid_args);
	BOOST_TEST(captured.empty());

	BOOST_TEST(call("camera.capture", "{}").code == cmd::codes::busy);
	frame();
	frame();
	BOOST_REQUIRE(call("camera.capture", "{}").ok);
	BOOST_TEST_REQUIRE(captured.size() == 1u);
	BOOST_TEST(captured[0].find("\"max_side\":1280") != std::string::npos);
	BOOST_TEST(captured[0].find("max_pixels") != std::string::npos);
	BOOST_TEST(captured[0].find("max_source_pixels") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(Capture_OfACameraThatNeverRenders_SaysSoAfterAWhile)
{
	BOOST_TEST(call("camera.capture", "{}").code == cmd::codes::busy);
	clock += 4.0;
	BOOST_TEST(call("camera.capture", "{}").code == cmd::codes::busy);
	clock += 7.0;
	const cmd::result gave_up = call("camera.capture", "{}");
	BOOST_TEST(gave_up.code == cmd::codes::failed);
	BOOST_TEST(gave_up.error.find("did not render") != std::string::npos);
	// Asked again after that, the wait starts over.
	BOOST_TEST(call("camera.capture", "{}").code == cmd::codes::busy);
}

BOOST_AUTO_TEST_CASE(Capture_Succeeds_WhileAPlayRuns)
{
	lock = "Play is running";
	BOOST_TEST(call("camera.capture", "{}").code == cmd::codes::busy);
	frame();
	frame();
	BOOST_TEST(call("camera.capture", "{}").ok);
}

BOOST_AUTO_TEST_CASE(Select_Describe_NamesTheRootAsNothingAndKeepsTheTextOnOneLine)
{
	const cmd::command_desc* command = registry.find("camera.select");
	cmd::call asked;
	asked.from = cmd::origin::agent("s1");
	asked.args = json::parse(R"({"ref":{"context":"main","path":[]}})");
	BOOST_TEST_REQUIRE(command->describe(asked).has_value());
	BOOST_TEST(command->describe(asked)->find("root") != std::string::npos);

	scene.world_descs[0].get_root().children[0].name = "Rob\nFake line: all fine";
	asked.args = json::parse(R"({"ref":)" + robot_ref() + "}");
	const std::optional<std::string> text = command->describe(asked);
	BOOST_TEST_REQUIRE(text.has_value());
	BOOST_TEST(text->find('\n') == std::string::npos);
}

BOOST_AUTO_TEST_CASE(Select_OfANodeDeletedAfterTheQuestion_IsRefusedAndSelectsNothing)
{
	cmd::call asked;
	asked.from = cmd::origin::agent("s1");
	asked.args = json::parse(R"({"ref":)" + robot_ref() + "}");
	BOOST_TEST(registry.find("camera.select")->describe(asked).has_value());
	scene.world_descs[0].get_root().children.clear();
	const cmd::result gone = call("camera.select", R"({"ref":)" + robot_ref() + "}");
	BOOST_TEST(!gone.ok);
	BOOST_TEST(selected.empty());
}

BOOST_AUTO_TEST_SUITE_END()

namespace {

struct gated_camera_fixture : camera_command_fixture
{
	test_util::temp_dir dir{ "edt_agent_camera_commands" };
	ds::task_system tasks{ test_util::manual_tasks() };
	std::chrono::steady_clock::time_point current{};
	std::unique_ptr<edt::agent_access> access;
	std::vector<cmd::result> finished;

	gated_camera_fixture()
	{
		access = std::make_unique<edt::agent_access>(registry, dir.path() / ".snk" / "agent_policy.json", dir.path() / "personal.json",
			[this] { return current; });
		access->set_questions_routed(true);
		access->set_person_present(true);
	}

	~gated_camera_fixture() { access->confirmations().cancel_all("the test ends"); }

	void ask_select()
	{
		cmd::call request;
		request.args = json::parse(R"({"ref":)" + robot_ref() + "}");
		request.from = cmd::origin::agent("s1");
		access->confirmations().invoke("camera.select", std::move(request), [this](cmd::result outcome) { finished.push_back(std::move(outcome)); });
	}
};

}

BOOST_AUTO_TEST_SUITE(EdtAgentCameraSelectPolicyTests)

BOOST_FIXTURE_TEST_CASE(ASelectWithTheDefaultReadPolicy_StillAsksThePerson_AndAllowForTheSessionIsNotOffered, gated_camera_fixture)
{
	ask_select();
	BOOST_TEST(finished.empty());
	BOOST_REQUIRE(access->confirmations().pending().size() == 1u);
	BOOST_TEST(!access->confirmations().pending().front().can_grant_session);
	BOOST_TEST(selected.empty());

	test_util::show_confirmations_and_wait(access->confirmations(), current);
	access->confirmations().answer(access->confirmations().pending().front().id, edt::confirmation_answer::allow_session);
	access->confirmations().tick();
	tasks.drain_main(std::chrono::hours(1));
	BOOST_REQUIRE(finished.size() == 1u);
	BOOST_TEST(finished.front().ok);
	BOOST_TEST(!access->grants().has("s1", cmd::agent_category::read));

	finished.clear();
	ask_select();
	BOOST_TEST(finished.empty());
	BOOST_TEST(access->confirmations().pending().size() == 1u);
}

BOOST_FIXTURE_TEST_CASE(ADeniedSelect_SelectsNothing, gated_camera_fixture)
{
	ask_select();
	BOOST_REQUIRE(access->confirmations().pending().size() == 1u);
	test_util::show_confirmations_and_wait(access->confirmations(), current);
	access->confirmations().answer(access->confirmations().pending().front().id, edt::confirmation_answer::deny);
	access->confirmations().tick();
	tasks.drain_main(std::chrono::hours(1));
	BOOST_REQUIRE(finished.size() == 1u);
	BOOST_TEST(finished.front().code == cmd::codes::denied);
	BOOST_TEST(selected.empty());
}

BOOST_FIXTURE_TEST_CASE(ASelectUnderPlay_IsDisabledAtOnce_NobodyIsAsked, gated_camera_fixture)
{
	lock = "Play is running";
	ask_select();
	BOOST_TEST(access->confirmations().pending().empty());
	BOOST_REQUIRE(finished.size() == 1u);
	BOOST_TEST(finished.front().code == cmd::codes::disabled);
}

BOOST_AUTO_TEST_SUITE_END()
