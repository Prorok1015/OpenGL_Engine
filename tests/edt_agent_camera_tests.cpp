#include <boost/test/unit_test.hpp>
#include "edt_agent_camera.h"
#include "edt_editor_camera.h"
#include "edt_scene_document.h"
#include "test_scene_env.hpp"
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/level/scn_world_snapshot.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_camera_controller_component.hpp>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/scn_model.h>
#include <entt/entt.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <vector>

// The agent's camera (#1513): rendered on demand, its pose is editor state, the person's camera is never touched.

namespace {

// One frame of the loop: the render pass of the frame, then the UI stage the camera ticks in.
void run(edt::agent_camera& camera, entt::registry* shown, double now, std::vector<entt::registry*> all = {})
{
	camera.note_frame_rendered();
	camera.tick(shown, all, now);
}

glm::ivec2 viewport_of(entt::registry& reg)
{
	const entt::entity cam = edt::agent_camera::find(reg);
	return reg.get<scn::camera_component>(cam).m_viewport.size;
}

}

BOOST_AUTO_TEST_SUITE(EdtAgentCameraTests)

BOOST_AUTO_TEST_CASE(NoEntityIsMade_UntilTheCameraIsNeeded)
{
	entt::registry reg;
	edt::agent_camera camera;
	run(camera, &reg, 100.0);
	BOOST_TEST((edt::agent_camera::find(reg) == entt::null));
	run(camera, nullptr, 100.0);

	camera.wake(100.0);
	run(camera, &reg, 100.0);
	BOOST_TEST((edt::agent_camera::find(reg) != entt::null));
}

BOOST_AUTO_TEST_CASE(TheCameraRendersOnlyWhileWarmOrShown_ThenItsViewportIsEmpty)
{
	entt::registry reg;
	edt::agent_camera camera;
	camera.wake(100.0);
	run(camera, &reg, 100.0);
	BOOST_TEST((viewport_of(reg) == edt::agent_camera::k_capture_size));
	run(camera, &reg, 100.0 + edt::agent_camera::k_warm_seconds - 0.1);
	BOOST_TEST((viewport_of(reg) == edt::agent_camera::k_capture_size));

	run(camera, &reg, 100.0 + edt::agent_camera::k_warm_seconds + 0.1);
	BOOST_TEST((viewport_of(reg) == glm::ivec2{ 0 }));

	camera.request_view({ 400, 300 });
	run(camera, &reg, 200.0);
	BOOST_TEST((viewport_of(reg) == glm::ivec2{ 400, 300 }));
	run(camera, &reg, 200.0);
	BOOST_TEST((viewport_of(reg) == glm::ivec2{ 0 }));
}

BOOST_AUTO_TEST_CASE(ThePoseIsOnTheEntity_AndAFollowingPoseReplacesIt)
{
	entt::registry reg;
	edt::agent_camera camera;
	edt::agent_camera_pose pose;
	pose.target = { 1.f, 2.f, 3.f };
	pose.yaw = 0.7f;
	pose.pitch = -0.3f;
	pose.distance = 9.f;
	camera.set_pose(pose, 10.0);
	run(camera, &reg, 10.0);
	const entt::entity cam = edt::agent_camera::find(reg);
	BOOST_TEST_REQUIRE((cam != entt::null));
	BOOST_TEST((reg.get<scn::world_transform>(cam).world == edt::agent_camera_matrix(pose)));
	BOOST_TEST((reg.get<scn::local_transform>(cam).local == edt::agent_camera_matrix(pose)));
	// The pivot is `distance` in front of the camera.
	const glm::mat4 world = reg.get<scn::world_transform>(cam).world;
	const glm::vec3 eye = glm::vec3(world[3]);
	const glm::vec3 forward = -glm::vec3(world[2]);
	const glm::vec3 pivot = eye + forward * pose.distance;
	BOOST_TEST(pivot.x == 1.f, boost::test_tools::tolerance(1e-4f));
	BOOST_TEST(pivot.y == 2.f, boost::test_tools::tolerance(1e-4f));
	BOOST_TEST(pivot.z == 3.f, boost::test_tools::tolerance(1e-4f));

	pose.yaw = 1.2f;
	camera.set_pose(pose, 11.0);
	run(camera, &reg, 11.0);
	BOOST_TEST((reg.get<scn::world_transform>(cam).world == edt::agent_camera_matrix(pose)));
}

BOOST_AUTO_TEST_CASE(ARebuiltWorld_GetsTheCameraBackWithTheSamePose)
{
	edt::agent_camera camera;
	edt::agent_camera_pose pose;
	pose.target = { 4.f, 0.f, -2.f };
	camera.set_pose(pose, 10.0);
	{
		entt::registry first;
		run(camera, &first, 10.0);
		BOOST_TEST((edt::agent_camera::find(first) != entt::null));
	}
	entt::registry second;
	run(camera, &second, 10.5);
	const entt::entity cam = edt::agent_camera::find(second);
	BOOST_TEST_REQUIRE((cam != entt::null));
	BOOST_TEST((second.get<scn::world_transform>(cam).world == edt::agent_camera_matrix(pose)));
}

BOOST_AUTO_TEST_CASE(OnlyTheShownWorldsCameraRenders_AfterAWorldSwitchOrPlay)
{
	entt::registry edit_world, play_world;
	edt::agent_camera camera;
	camera.wake(10.0);
	run(camera, &edit_world, 10.0, { &edit_world, &play_world });
	BOOST_TEST((viewport_of(edit_world) == edt::agent_camera::k_capture_size));

	// Play starts: the viewport shows the play registry from now on.
	run(camera, &play_world, 10.1, { &edit_world, &play_world });
	BOOST_TEST((viewport_of(play_world) == edt::agent_camera::k_capture_size));
	BOOST_TEST((viewport_of(edit_world) == glm::ivec2{ 0 }));

	// Stop: back to the edit registry.
	run(camera, &edit_world, 10.2, { &edit_world, &play_world });
	BOOST_TEST((viewport_of(edit_world) == edt::agent_camera::k_capture_size));
	BOOST_TEST((viewport_of(play_world) == glm::ivec2{ 0 }));
}

BOOST_AUTO_TEST_CASE(ACaptureAfterSleep_WaitsForAFrameRenderedAfterWaking)
{
	entt::registry reg;
	edt::agent_camera camera;
	camera.set_pose({}, 10.0);
	run(camera, &reg, 10.0);
	run(camera, &reg, 10.02);
	BOOST_TEST(camera.pose_rendered());

	run(camera, &reg, 10.0 + edt::agent_camera::k_warm_seconds + 1.0);
	BOOST_TEST(camera.take_slept());
	BOOST_TEST(!camera.take_slept());
	BOOST_TEST(!camera.pose_rendered());

	camera.wake(30.0);
	BOOST_TEST(!camera.pose_rendered());
	run(camera, &reg, 30.0);
	BOOST_TEST(!camera.pose_rendered());
	run(camera, &reg, 30.02);
	BOOST_TEST(camera.pose_rendered());
}

BOOST_AUTO_TEST_CASE(AResizedViewport_IsNotACapturableFrameUntilItRenderedAtTheNewSize)
{
	entt::registry reg;
	edt::agent_camera camera;
	camera.set_pose({}, 10.0);
	camera.request_view({ 800, 600 });
	run(camera, &reg, 10.0);
	camera.request_view({ 800, 600 });
	run(camera, &reg, 10.02);
	BOOST_TEST(camera.pose_rendered());

	// The viewport stops showing it: the size falls back to the capture size, and the last frame was of the other size.
	run(camera, &reg, 10.04);
	BOOST_TEST((viewport_of(reg) == edt::agent_camera::k_capture_size));
	BOOST_TEST(!camera.pose_rendered());
	run(camera, &reg, 10.06);
	BOOST_TEST(camera.pose_rendered());
}

BOOST_AUTO_TEST_CASE(TheCameraIsNotANodeOfTheScene_ItHasNoNodeId)
{
	entt::registry reg;
	edt::agent_camera camera;
	camera.wake(1.0);
	run(camera, &reg, 1.0);
	const entt::entity cam = edt::agent_camera::find(reg);
	BOOST_TEST_REQUIRE((cam != entt::null));
	BOOST_TEST(!reg.all_of<scn::node_id_component>(cam));
}

BOOST_AUTO_TEST_CASE(AFrameTheRendererDidNotDraw_IsNotAPictureOfThePose)
{
	entt::registry reg;
	edt::agent_camera camera;
	camera.set_pose({}, 10.0);
	camera.tick(&reg, {}, 10.0);
	camera.tick(&reg, {}, 10.02);
	camera.tick(&reg, {}, 10.04);
	BOOST_TEST(!camera.pose_rendered());
	camera.note_frame_rendered();
	camera.tick(&reg, {}, 10.06);
	BOOST_TEST(camera.pose_rendered());
}

BOOST_AUTO_TEST_CASE(APoseSetWhileAnotherWorldWasShown_ReachesTheWorldComingBack)
{
	entt::registry edit_world, play_world;
	edt::agent_camera camera;
	edt::agent_camera_pose first;
	first.target = { 1.f, 0.f, 0.f };
	camera.set_pose(first, 10.0);
	run(camera, &edit_world, 10.0, { &edit_world, &play_world });
	run(camera, &edit_world, 10.02, { &edit_world, &play_world });
	BOOST_TEST(camera.pose_rendered());

	// Play: a new pose is set while the play registry is shown.
	edt::agent_camera_pose second;
	second.target = { 0.f, 5.f, 0.f };
	run(camera, &play_world, 10.1, { &edit_world, &play_world });
	camera.set_pose(second, 10.1);
	run(camera, &play_world, 10.12, { &edit_world, &play_world });

	// Stop: the edit registry gets the pose, and its first picture is still to come.
	run(camera, &edit_world, 10.2, { &edit_world, &play_world });
	const entt::entity cam = edt::agent_camera::find(edit_world);
	BOOST_TEST_REQUIRE((cam != entt::null));
	BOOST_TEST((edit_world.get<scn::world_transform>(cam).world == edt::agent_camera_matrix(second)));
	BOOST_TEST(!camera.pose_rendered());
	run(camera, &edit_world, 10.22, { &edit_world, &play_world });
	BOOST_TEST(camera.pose_rendered());
}

BOOST_AUTO_TEST_CASE(ACaptureNeedsAFrameRenderedWithThePose)
{
	entt::registry reg;
	edt::agent_camera camera;
	camera.set_pose({}, 10.0);
	BOOST_TEST(!camera.pose_rendered());
	run(camera, &reg, 10.0);
	BOOST_TEST(!camera.pose_rendered());
	run(camera, &reg, 10.02);
	BOOST_TEST(camera.pose_rendered());
	edt::agent_camera_pose moved;
	moved.yaw = 2.f;
	camera.set_pose(moved, 10.1);
	BOOST_TEST(!camera.pose_rendered());
}

BOOST_AUTO_TEST_CASE(TheAgentsCamera_NeverTouchesThePersonsCamera_OrTheSceneDocument)
{
	entt::registry reg;
	edt::editor_camera_state person;
	person.position = { 5.f, 6.f, 7.f };
	person.rotation = { 0.1f, 0.2f, 0.f };
	person.distance = 4.f;
	edt::inject_camera(reg, person);
	edt::set_editor_camera_input(reg, true);
	edt::scene_document scene;
	const bool dirty_before = scene.is_dirty();

	edt::agent_camera camera;
	edt::agent_camera_pose pose;
	pose.target = { 10.f, 0.f, 0.f };
	camera.set_pose(pose, 1.0);
	camera.request_view({ 200, 100 });
	run(camera, &reg, 1.0);
	camera.note_activity("aim", 1.0);

	edt::editor_camera_state after;
	edt::save_camera_state(reg, after);
	BOOST_TEST((after.position == person.position));
	BOOST_TEST((after.rotation == person.rotation));
	BOOST_TEST(after.distance == person.distance);
	for (auto ent : reg.view<edt::editor_camera_tag, scn::mouse_controller_component>())
		BOOST_TEST(reg.get<scn::mouse_controller_component>(ent).input_enabled);
	BOOST_TEST(scene.is_dirty() == dirty_before);
}

BOOST_AUTO_TEST_CASE(TheActivityLabel_FadesAfterAFewSeconds)
{
	edt::agent_camera camera;
	BOOST_TEST(camera.activity(5.0).empty());
	camera.note_activity("aimed at Robot", 5.0);
	BOOST_TEST(camera.activity(5.0 + edt::agent_camera::k_activity_seconds - 0.1) == "aimed at Robot");
	BOOST_TEST(camera.activity(5.0 + edt::agent_camera::k_activity_seconds + 0.1).empty());
}

BOOST_FIXTURE_TEST_CASE(TheCameraIsEditorOnly_ALevelSnapshotNeverWritesIt, test_util::scene_env)
{
	scn::component_catalog catalog;
	scn::component_catalog layer{ &catalog };
	scn::register_engine_components(catalog);
	edt::register_camera_components(layer);

	scn::world_context source{ 1, "main" };
	entt::registry& reg = source.state();
	edt::agent_camera camera;
	camera.wake(1.0);
	run(camera, &reg, 1.0);
	BOOST_TEST_REQUIRE((edt::agent_camera::find(reg) != entt::null));

	scn::snapshot_report report;
	const boost::json::object snapshot = scn::capture_world(source, layer, *descs, report);
	BOOST_TEST(report.entities == 0u);
	BOOST_TEST(scn::unregistered_storages(reg, layer).empty());
}

BOOST_AUTO_TEST_SUITE_END()
