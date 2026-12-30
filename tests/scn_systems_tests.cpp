#include <boost/test/unit_test.hpp>
#include "scn_bone_problem_rows.h"
#include "test_scene_env.hpp"
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_transform_system.h>
#include <snk/scene/scn_spatial.h>
#include <snk/scene/scn_geometry_holds.h>
#include <snk/render/geom/rnd_geometry_desc.h>
#include "test_quad_geometry.hpp"
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/scn_animation_collection_desc.h>
#include <snk/scene/scn_animation_job.h>
#include <snk/scene/scn_skinning_desc.h>
#include <snk/scene/scn_skin_weights_desc.h>
#include <snk/render/skinning/rnd_skinning_manager.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_timeline_player.h>
#include <snk/scene/scn_camera_controller_system.h>
#include <snk/scene/scn_camera_controller_component.hpp>
#include <snk/scene/scn_mesh_nodes.hpp>
#include <snk/input/inp_events.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <random>

// The REAL transform / animation / camera systems, scheduled by scn::context_set exactly like at
// runtime (no copies of the system code). Headless: only registries and a system_factory.

namespace {

using test_util::stat_component;

// Stands in for game code that despawns a prefab tree mid-frame with a bare reg.destroy (#543).
struct despawn_request { entt::entity root = entt::null; };

void destroy_tree(entt::registry& reg, entt::entity e)
{
	if (auto* kids = reg.try_get<scn::children_component>(e)) {
		for (auto child : std::vector(kids->children)) destroy_tree(reg, child);
	}
	reg.destroy(e);
}

void despawn_system(entt::registry& reg)
{
	auto* request = reg.ctx().find<despawn_request>();
	if (!request || request->root == entt::null) return;
	destroy_tree(reg, request->root);
	request->root = entt::null;
}

struct systems_fixture : test_util::scene_env
{
	systems_fixture() : lvl("level", nullptr)
	{
		scn::init_transform_system(sf);
		scn::init_animation_system(sf);
		scn::init_timeline_system(sf);
		scn::init_mouse_controller_system(sf);
		sf.register_system<&despawn_system>("test::despawn",
			{ .phase = ecs::phase::update, .after = { "scn::timeline_trs" }, .run_in_edit = true });
	}

	scn::world_context& make_world(std::vector<std::string> systems)
	{
		auto& w = lvl.create_context("w", 0);
		lvl.add_systems(w, systems, sf);
		return w;
	}

	void step(float seconds) { lvl.update(std::chrono::duration<float>(seconds)); }

	// The level clamps one frame's delta to 0.25 s; longer spans are played as several frames.
	void run_for(float seconds)
	{
		while (seconds > 0.0f) {
			const float frame = std::min(seconds, 0.25f);
			step(frame);
			seconds -= frame;
		}
	}

	// adds the components every hierarchy node needs and links it under `parent`
	static entt::entity node(entt::registry& reg, entt::entity parent, glm::vec3 local_pos)
	{
		auto e = reg.create();
		reg.emplace<scn::local_transform>(e, glm::translate(glm::mat4(1.0f), local_pos));
		reg.emplace<scn::world_transform>(e);
		reg.emplace<scn::depth_level>(e);
		if (parent != entt::null) {
			reg.emplace<scn::parent_component>(e, parent);
			if (auto* kids = reg.try_get<scn::children_component>(parent)) kids->children.push_back(e);
			else reg.emplace<scn::children_component>(parent, std::vector{ e });
		}
		return e;
	}

	static glm::vec3 world_pos(entt::registry& reg, entt::entity e) { return glm::vec3(reg.get<scn::world_transform>(e).world[3]); }

	static void emit_hierarchy(entt::registry& reg, entt::entity e) { reg.ctx().emplace<ecs::event<scn::hierarchy_updated>>().emit(e); }
	static void emit_transform(entt::registry& reg, entt::entity e) { reg.ctx().emplace<ecs::event<scn::transform_updated>>().emit(e); }

	// Outlives the worlds whose timeline players bind against it.
	scn::component_catalog catalog;
	scn::context_set lvl;
	ecs::system_factory sf;
};

}

BOOST_FIXTURE_TEST_SUITE(ScnSystemsTests, systems_fixture)

// #1626: the gizmo, an animation and game code all move a node through transform_updated.
BOOST_AUTO_TEST_CASE(AMovedNode_AsksTheCamerasOfItsWorldForARedraw)
{
	auto& reg = make_world({ "scn::depth_system", "scn::transform_system" }).state();
	const entt::entity camera = reg.create();
	reg.emplace<scn::camera_pipeline>(camera);
	const entt::entity node = reg.create();
	reg.emplace<scn::local_transform>(node);
	reg.emplace<scn::world_transform>(node);
	step(0.1f);
	reg.get<scn::camera_pipeline>(camera).redraw = false;
	step(0.1f);
	BOOST_TEST(!reg.get<scn::camera_pipeline>(camera).redraw);

	reg.get<scn::local_transform>(node).local[3].x = 2.f;
	emit_transform(reg, node);
	step(0.1f);
	BOOST_TEST(reg.get<scn::world_transform>(node).world[3].x == 2.f);
	BOOST_TEST(reg.get<scn::camera_pipeline>(camera).redraw);
}

// #2237: a prefab imported before names the bones of one mesh, while its weights number the bones of the file.
BOOST_AUTO_TEST_CASE(ASkeletonNamingFewerBonesThanItsNodesNumber_GrowsToThem_AndAnUnplacedBoneIsNamed)
{
	auto& reg = make_world({ "scn::animation_system_matrix" }).state();
	const entt::entity root = reg.create();
	reg.emplace<scn::skeleton_component>(root, scn::skeleton_component{ .bone_count = 1 });
	reg.emplace<scn::bone_matrices_component>(root).matrices.assign(1, glm::mat4{ 1.f });
	const auto bone = [&](int index) {
		const entt::entity entity = reg.create();
		reg.emplace<scn::bone_component>(entity, scn::bone_component{ .index = index });
		reg.emplace<scn::parent_component>(entity, root);
		reg.emplace<scn::world_transform>(entity, scn::world_transform{ glm::translate(glm::mat4{ 1.f }, glm::vec3(index, 0, 0)) });
		return entity;
	};
	bone(0);
	bone(2);

	step(0.016f);

	const auto& matrices = reg.get<scn::bone_matrices_component>(root).matrices;
	BOOST_REQUIRE_EQUAL(matrices.size(), 3u);
	BOOST_TEST(matrices[2][3].x == 2.f);
	BOOST_TEST(reg.get<scn::skeleton_component>(root).bone_count == 3);
	BOOST_TEST(!reg.ctx().find<scn::bone_place_problems>());

	bone(-1);
	bone(1'000'000);
	step(0.016f);

	BOOST_TEST(reg.get<scn::bone_matrices_component>(root).matrices.size() == 3u);
	const auto* problems = reg.ctx().find<scn::bone_place_problems>();
	BOOST_REQUIRE(problems);
	BOOST_REQUIRE_EQUAL(problems->rows.size(), 1u);
	BOOST_TEST(problems->rows[0].starts_with("2 bone(s)"), problems->rows[0]);

	// A palette longer than the growth limit still takes its bones.
	reg.get<scn::bone_matrices_component>(root).matrices.resize(5000, glm::mat4{ 1.f });
	bone(4500);
	step(0.016f);
	BOOST_TEST(reg.get<scn::bone_matrices_component>(root).matrices[4500][3].x == 4500.f);
	BOOST_TEST(reg.ctx().get<scn::bone_place_problems>().rows[0].starts_with("2 bone(s)"));
}

// ---------------------------------------------------------------- depth + transform systems

BOOST_AUTO_TEST_CASE(DepthSystem_AssignsDepthFromParentChain)
{
	auto& reg = make_world({ "scn::depth_system" }).state();
	auto root = node(reg, entt::null, {});
	auto child = node(reg, root, {});
	auto grandchild = node(reg, child, {});
	emit_hierarchy(reg, root);

	step(0.016f);

	BOOST_TEST(reg.get<scn::depth_level>(root).value == 0u);
	BOOST_TEST(reg.get<scn::depth_level>(child).value == 1u);
	BOOST_TEST(reg.get<scn::depth_level>(grandchild).value == 2u);
	BOOST_TEST(reg.ctx().get<ecs::event<scn::hierarchy_updated>>().size() == 0u); // event consumed
}

BOOST_AUTO_TEST_CASE(DepthSystem_ReparentedSubtreeIsRecomputedFromTheEvent)
{
	auto& reg = make_world({ "scn::depth_system" }).state();
	auto a = node(reg, entt::null, {});
	auto b = node(reg, a, {});
	auto c = node(reg, b, {});
	emit_hierarchy(reg, a);
	step(0.016f);
	BOOST_REQUIRE(reg.get<scn::depth_level>(c).value == 2u);

	// move `c` directly under `a`
	auto& old_kids = reg.get<scn::children_component>(b).children;
	old_kids.clear();
	reg.get<scn::parent_component>(c).parent = a;
	reg.get<scn::children_component>(a).children.push_back(c);
	emit_hierarchy(reg, c);
	step(0.016f);

	BOOST_TEST(reg.get<scn::depth_level>(c).value == 1u);
}

BOOST_AUTO_TEST_CASE(DepthSystem_AddsDepthComponentWhenMissing)
{
	auto& reg = make_world({ "scn::depth_system" }).state();
	auto root = node(reg, entt::null, {});
	auto child = reg.create(); // no depth_level yet
	reg.emplace<scn::parent_component>(child, root);
	reg.emplace<scn::children_component>(root, std::vector{ child });
	emit_hierarchy(reg, root);
	step(0.016f);
	BOOST_REQUIRE(reg.all_of<scn::depth_level>(child));
	BOOST_TEST(reg.get<scn::depth_level>(child).value == 1u);
}

BOOST_AUTO_TEST_CASE(TransformSystem_WorldIsParentWorldTimesLocalDownTheWholeChain)
{
	auto& reg = make_world({ "scn::depth_system", "scn::transform_system" }).state();
	auto root = node(reg, entt::null, { 1, 0, 0 });
	auto child = node(reg, root, { 0, 2, 0 });
	auto grandchild = node(reg, child, { 0, 0, 3 });
	emit_hierarchy(reg, root);
	for (auto e : { root, child, grandchild }) emit_transform(reg, e);

	step(0.016f);

	BOOST_TEST((world_pos(reg, root) == glm::vec3{ 1, 0, 0 }));
	BOOST_TEST((world_pos(reg, child) == glm::vec3{ 1, 2, 0 }));
	BOOST_TEST((world_pos(reg, grandchild) == glm::vec3{ 1, 2, 3 }));
	BOOST_TEST(reg.ctx().get<ecs::event<scn::transform_updated>>().size() == 0u);
}

BOOST_AUTO_TEST_CASE(TransformSystem_MovingParentPropagatesToDescendants)
{
	auto& reg = make_world({ "scn::depth_system", "scn::transform_system" }).state();
	auto root = node(reg, entt::null, {});
	auto child = node(reg, root, { 0, 1, 0 });
	emit_hierarchy(reg, root);
	emit_transform(reg, root);
	step(0.016f);
	BOOST_REQUIRE((world_pos(reg, child) == glm::vec3{ 0, 1, 0 }));

	reg.get<scn::local_transform>(root).local = glm::translate(glm::mat4(1.0f), glm::vec3{ 10, 0, 0 });
	emit_transform(reg, root); // only the parent is reported
	step(0.016f);

	BOOST_TEST((world_pos(reg, child) == glm::vec3{ 10, 1, 0 }));
}

BOOST_AUTO_TEST_CASE(TransformSystem_TellsTheSpatialWorld_SoARayFindsAChildWhereItsParentTookIt)
{
	descs->register_desc<rnd::geometry_desc>("geometry_desc");
	const auto geometry = require_loaded<rnd::geometry_desc>(put("quad.geom.desc", test_util::quad_geometry_json()));
	BOOST_REQUIRE(geometry.is_ready());
	auto& reg = make_world({ "scn::depth_system", "scn::transform_system" }).state();
	auto root = node(reg, entt::null, {});
	auto child = node(reg, root, { 0, 0, -3 });
	reg.emplace<scn::renderable>(child);
	reg.emplace<scn::mesh_component>(child, scn::mesh_component{ scn::mesh_view{ 0, 4, 0, 6 } });
	reg.emplace<scn::geometry_component>(child, scn::geometry_component{ .geom_tag = geometry.get_tag() });
	// The set made without resources holds nothing by itself: hold what the mesh draws, as an assembly does.
	scn::geometry_holds::of(reg).hold(child, geometry);
	emit_hierarchy(reg, root);
	emit_transform(reg, root);
	step(0.016f);

	const scn::ray at_origin{ { 0.f, 0.f, 2.f }, { 0.f, 0.f, -1.f } };
	const scn::ray at_ten{ { 10.f, 0.f, 2.f }, { 0.f, 0.f, -1.f } };
	BOOST_REQUIRE(scn::raycast_closest(reg, at_origin));
	BOOST_REQUIRE(!scn::raycast_closest(reg, at_ten));

	reg.get<scn::local_transform>(root).local = glm::translate(glm::mat4(1.0f), glm::vec3{ 10, 0, 0 });
	emit_transform(reg, root); // only the parent is reported
	step(0.016f);

	BOOST_TEST(!scn::raycast_closest(reg, at_origin));
	const auto hit = scn::raycast_closest(reg, at_ten);
	BOOST_REQUIRE(hit);
	BOOST_TEST((hit->entity == child));
	descs->unregister_desc("geometry_desc");
}

BOOST_AUTO_TEST_CASE(TransformSystem_ParentRotationAndScaleAffectChildPosition)
{
	auto& reg = make_world({ "scn::depth_system", "scn::transform_system" }).state();
	auto root = node(reg, entt::null, {});
	reg.get<scn::local_transform>(root).local =
		glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3{ 0, 0, 1 }) * glm::scale(glm::mat4(1.0f), glm::vec3{ 2.0f });
	auto child = node(reg, root, { 1, 0, 0 });
	emit_hierarchy(reg, root);
	emit_transform(reg, root);
	step(0.016f);

	auto p = world_pos(reg, child);
	BOOST_TEST(std::abs(p.x) < 1e-5f);
	BOOST_TEST(p.y == 2.0f, boost::test_tools::tolerance(1e-5f)); // local +X scaled by 2 and rotated onto +Y
}

BOOST_AUTO_TEST_CASE(TransformSystem_ChildEventAloneUsesCurrentParentWorld)
{
	auto& reg = make_world({ "scn::depth_system", "scn::transform_system" }).state();
	auto root = node(reg, entt::null, { 5, 0, 0 });
	auto child = node(reg, root, { 0, 1, 0 });
	emit_hierarchy(reg, root);
	emit_transform(reg, root);
	step(0.016f);

	reg.get<scn::local_transform>(child).local = glm::translate(glm::mat4(1.0f), glm::vec3{ 0, 7, 0 });
	emit_transform(reg, child);
	step(0.016f);
	BOOST_TEST((world_pos(reg, child) == glm::vec3{ 5, 7, 0 }));
}

// ---------------------------------------------------------------- each node once, from the shallow ones down (#2005)

struct moving_tree_fixture : systems_fixture
{
	moving_tree_fixture() : reg(make_world({ "scn::depth_system", "scn::transform_system" }).state()) {}

	entt::entity add(entt::entity parent)
	{
		const entt::entity e = node(reg, parent, {});
		turn(e);
		nodes.push_back(e);
		return e;
	}

	void turn(entt::entity e)
	{
		std::uniform_real_distribution<float> at(-2.0f, 2.0f);
		reg.get<scn::local_transform>(e).local = glm::rotate(glm::translate(glm::mat4(1.0f), { at(random), at(random), at(random) }),
			at(random), glm::normalize(glm::vec3(at(random), at(random), 2.5f)));
	}

	void settle()
	{
		emit_hierarchy(reg, nodes.front());
		emit_transform(reg, nodes.front());
		step(0.016f);
	}

	// `nodes` lists every parent before its children.
	bool as_multiplied_down_the_tree()
	{
		std::vector<glm::mat4> expected(nodes.size());
		for (std::size_t i = 0; i < nodes.size(); ++i) {
			const auto* parent = reg.try_get<scn::parent_component>(nodes[i]);
			const glm::mat4 above = parent ? expected[static_cast<std::size_t>(std::ranges::find(nodes, parent->parent) - nodes.begin())] : glm::mat4(1.0f);
			expected[i] = above * reg.get<scn::local_transform>(nodes[i]).local;
			if (std::memcmp(&expected[i], &reg.get<scn::world_transform>(nodes[i]).world, sizeof(glm::mat4)) != 0) return false;
		}
		return true;
	}

	entt::registry& reg;
	std::vector<entt::entity> nodes;
	std::mt19937 random{ 2005 };
};

BOOST_FIXTURE_TEST_CASE(TransformSystem_ParentAndChildMoved_InAnyOrderAndTwice_GiveTheSameBits, moving_tree_fixture)
{
	const entt::entity root = add(entt::null);
	const entt::entity child = add(root);
	const entt::entity grandchild = add(child);
	add(grandchild);
	settle();
	BOOST_TEST(as_multiplied_down_the_tree());

	std::vector<entt::entity> moved{ root, child, grandchild };
	std::ranges::sort(moved);
	do {
		for (const entt::entity e : moved) turn(e);
		for (int twice = 0; twice < 2; ++twice) {
			for (const entt::entity e : moved) emit_transform(reg, e);
		}
		step(0.016f);
		BOOST_TEST(as_multiplied_down_the_tree());
	} while (std::ranges::next_permutation(moved).found);
}

BOOST_FIXTURE_TEST_CASE(TransformSystem_RandomMovesInARandomTree_GiveTheBitsOfThePlainProduct, moving_tree_fixture)
{
	add(entt::null);
	for (std::size_t i = 1; i < 200; ++i) {
		// Mostly under a recent node: long chains with branches.
		const std::size_t back = std::min<std::size_t>(i, 1 + random() % (random() % 4 == 0 ? i : 2));
		add(nodes[i - back]);
	}
	settle();
	BOOST_TEST(as_multiplied_down_the_tree());

	for (int frame = 0; frame < 60; ++frame) {
		const std::size_t moves = 1 + random() % (frame % 3 == 0 ? nodes.size() : 5);
		for (std::size_t i = 0; i < moves; ++i) {
			const entt::entity e = nodes[random() % nodes.size()];
			turn(e);
			emit_transform(reg, e);
		}
		step(0.016f);
		BOOST_TEST_CONTEXT("frame " << frame) { BOOST_TEST(as_multiplied_down_the_tree()); }
	}
}

// Nothing but a hierarchy event refreshes depth_level: it can be stale, missing or broken.
BOOST_FIXTURE_TEST_CASE(TransformSystem_WrongDepths_LoseNoMove_AndTakeNoMemoryByTheirValue, moving_tree_fixture)
{
	add(entt::null);
	for (std::size_t i = 1; i < 12; ++i) add(nodes[i - 1]);
	settle();

	const auto move_all = [&] {
		for (const entt::entity e : nodes) {
			turn(e);
			emit_transform(reg, e);
		}
		step(0.016f);
		return as_multiplied_down_the_tree();
	};
	const auto depth = [&](std::size_t i) -> std::uint32_t& { return reg.get<scn::depth_level>(nodes[i]).value; };

	for (std::size_t i = 0; i < nodes.size(); ++i) depth(i) = static_cast<std::uint32_t>(nodes.size() - i);
	BOOST_TEST(move_all());
	depth(0) = std::numeric_limits<std::uint32_t>::max();
	depth(5) = std::numeric_limits<std::uint32_t>::max() - 1;
	BOOST_TEST(move_all());
	reg.remove<scn::depth_level>(nodes[0]);
	reg.remove<scn::depth_level>(nodes[7]);
	BOOST_TEST(move_all());
}

BOOST_FIXTURE_TEST_CASE(TransformSystem_ANodeAtTheIndexOfADestroyedOne_IsRecomputedOnItsOwn, moving_tree_fixture)
{
	const entt::entity root = add(entt::null);
	const entt::entity gone = add(root);
	settle();
	reg.destroy(gone);
	nodes.pop_back();
	const entt::entity fresh = add(root);
	BOOST_REQUIRE(entt::to_entity(fresh) == entt::to_entity(gone));
	emit_transform(reg, gone);
	emit_transform(reg, fresh);
	step(0.016f);
	BOOST_TEST(as_multiplied_down_the_tree());
}

// ---------------------------------------------------------------- entities destroyed before phase::transform (#543)

BOOST_AUTO_TEST_CASE(TransformSystem_SkipsEntityDestroyedAfterItsEvent)
{
	auto& reg = make_world({ "scn::depth_system", "scn::transform_system" }).state();
	auto root = node(reg, entt::null, { 1, 0, 0 });
	auto child = node(reg, root, { 0, 1, 0 });
	auto other = node(reg, entt::null, { 0, 0, 4 });
	emit_hierarchy(reg, root);
	emit_hierarchy(reg, other);
	step(0.016f);

	emit_transform(reg, child);
	emit_transform(reg, other);
	reg.destroy(child);
	step(0.016f);

	BOOST_TEST((world_pos(reg, other) == glm::vec3{ 0, 0, 4 }));
	BOOST_TEST(reg.ctx().get<ecs::event<scn::transform_updated>>().size() == 0u);
}

BOOST_AUTO_TEST_CASE(DepthSystem_SkipsEntityDestroyedAfterItsEvent)
{
	auto& reg = make_world({ "scn::depth_system" }).state();
	auto gone = reg.create(); // no depth_level yet: the system would add one
	auto kept = node(reg, entt::null, {});
	emit_hierarchy(reg, gone);
	emit_hierarchy(reg, kept);
	reg.destroy(gone);
	step(0.016f);

	BOOST_TEST(!reg.storage<scn::depth_level>().contains(gone)); // no component left behind for a dead id
	BOOST_TEST(reg.get<scn::depth_level>(kept).value == 0u);
}

BOOST_AUTO_TEST_CASE(TransformSystem_SkipsAndUnlinksDestroyedChildStillListedByItsParent)
{
	auto& reg = make_world({ "scn::depth_system", "scn::transform_system" }).state();
	auto root = node(reg, entt::null, { 1, 0, 0 });
	auto gone = node(reg, root, { 0, 1, 0 });
	auto kept = node(reg, root, { 0, 2, 0 });
	emit_hierarchy(reg, root);
	step(0.016f);

	reg.destroy(gone); // bare destroy: `root` still lists it
	emit_transform(reg, root);
	step(0.016f);

	BOOST_TEST((world_pos(reg, kept) == glm::vec3{ 1, 2, 0 }));
	BOOST_TEST((reg.get<scn::children_component>(root).children == std::vector{ kept }));
}

BOOST_AUTO_TEST_CASE(DepthSystem_SkipsAndUnlinksDestroyedChildStillListedByItsParent)
{
	auto& reg = make_world({ "scn::depth_system" }).state();
	auto root = node(reg, entt::null, {});
	auto gone = node(reg, root, {});
	auto kept = node(reg, root, {});
	reg.destroy(gone);
	emit_hierarchy(reg, root);
	step(0.016f);

	BOOST_TEST(reg.get<scn::depth_level>(kept).value == 1u);
	BOOST_TEST((reg.get<scn::children_component>(root).children == std::vector{ kept }));
}

BOOST_AUTO_TEST_CASE(TransformSystem_StaleChildHandleDoesNotReachTheEntityThatReusedItsIndex)
{
	auto& reg = make_world({ "scn::depth_system", "scn::transform_system" }).state();
	auto root = node(reg, entt::null, { 1, 0, 0 });
	auto gone = node(reg, root, { 0, 1, 0 });
	emit_hierarchy(reg, root);
	step(0.016f);

	reg.destroy(gone); // bare destroy: `root` still lists the old handle
	auto fresh = reg.create();
	BOOST_REQUIRE(entt::to_entity(fresh) == entt::to_entity(gone)); // EnTT hands the index out again
	const glm::mat4 untouched = glm::translate(glm::mat4(1.0f), glm::vec3{ 7, 7, 7 });
	reg.emplace<scn::local_transform>(fresh, glm::translate(glm::mat4(1.0f), glm::vec3{ 0, 5, 0 }));
	reg.emplace<scn::world_transform>(fresh).world = untouched;
	emit_hierarchy(reg, root);
	emit_transform(reg, root);
	step(0.016f);

	BOOST_TEST((reg.get<scn::world_transform>(fresh).world == untouched)); // not treated as root's child
	BOOST_TEST(reg.get<scn::children_component>(root).children.empty());
	BOOST_TEST(!reg.all_of<scn::depth_level>(fresh));
}

BOOST_AUTO_TEST_CASE(TransformSystem_KeepsLiveChildWithoutTransformInItsParentsList)
{
	auto& reg = make_world({ "scn::depth_system", "scn::transform_system" }).state();
	auto root = node(reg, entt::null, {});
	auto bare = reg.create(); // alive, but no local/world transform
	reg.emplace<scn::parent_component>(bare, root);
	reg.emplace<scn::children_component>(root, std::vector{ bare });
	emit_hierarchy(reg, root);
	emit_transform(reg, root);
	step(0.016f);

	BOOST_TEST((reg.get<scn::children_component>(root).children == std::vector{ bare }));
}

// ---------------------------------------------------------------- animation systems

struct anim_fixture : systems_fixture
{
	anim_fixture() : anim_fixture(false) {}

	explicit anim_fixture(bool with_despawn)
	{
		scn::register_engine_components(catalog);
		std::vector<std::string> systems{ "scn::timeline", "scn::timeline_trs",
			"scn::depth_system", "scn::transform_system", "scn::animation_system_matrix" };
		if (with_despawn) systems.insert(systems.begin() + 2, "test::despawn");
		auto& world = make_world(std::move(systems));
		reg = &world.state();
		scn::node_index::get(*reg);
		scn::attach_timeline_services(*reg, { &catalog, rs.get(), descs.get(), nullptr });

		root = node(*reg, entt::null, {});
		bone = add_model(root, 1);
		reg->emplace<scn::bone_component>(bone, scn::bone_component{ glm::translate(glm::mat4(1.0f), glm::vec3{ 0, 0, 1 }), 1 });
		reg->emplace<scn::bone_matrices_component>(root).matrices.resize(2, glm::mat4(0.0f));
		emit_hierarchy(*reg, root);
		emit_transform(*reg, root);
	}

	// A bone under `model`, which plays the clip that moves it.
	entt::entity add_model(entt::entity model, std::uint64_t id)
	{
		const entt::entity moved = node(*reg, model, {});
		reg->emplace<scn::node_id_component>(model, scn::node_id_component{ { id } });
		reg->emplace<scn::node_id_component>(moved, scn::node_id_component{ { id, 0xb } });
		reg->emplace<scn::animation_collection_component>(model, scn::animation_collection_component{ { walk } });
		BOOST_REQUIRE(scn::play_timeline(*reg, model, walk.timeline.get_tag()));
		return moved;
	}

	// 0 to 10 along x in a second.
	const scn::animation_clip_ref walk = clip("Walk", 1.0f, R"([{"target":["000000000000000b"],"component":"transform","path":"/position",
		"type":"vec3","times":[0.0,1.0],"values":[0,0,0,10,0,0]}])");
	entt::registry* reg = nullptr;
	entt::entity root = entt::null;
	entt::entity bone = entt::null;
};

// #2241: each model has a skeleton of its own, wherever the node it stands on is.
struct placed_models : systems_fixture
{
	struct model
	{
		entt::entity root, bone, mesh;
	};

	placed_models()
	{
		reg = &make_world({ "scn::depth_system", "scn::transform_system", "scn::animation_system_matrix" }).state();
		anchor = node(*reg, entt::null, {});
		reg->emplace<scn::scene_anchor_component>(anchor);
		group = node(*reg, anchor, {});
	}

	model place(entt::entity parent, const char* instance_of, const char* skinning, float x)
	{
		model placed;
		placed.root = node(*reg, parent, { x, 0, 0 });
		reg->emplace<scn::prefab_instance>(placed.root, scn::prefab_instance{ res::tag{ instance_of }, {}, res::tag{ "res://level.desc" } });
		// As the model's skin_weights_desc leaves it, before its meshes are assembled.
		reg->emplace<scn::skeleton_component>(placed.root, scn::skeleton_component{ .skinning_tag = res::tag{ skinning } });
		placed.bone = node(*reg, placed.root, {});
		reg->emplace<scn::bone_component>(placed.bone, scn::bone_component{ .index = 0 });
		placed.mesh = node(*reg, placed.root, {});
		skin(placed.mesh, skinning);
		return placed;
	}

	void skin(entt::entity mesh, const char* skinning)
	{
		scn::skinning_desc desc;
		desc.skinning_tag = res::tag{ skinning };
		desc.bone_count = 1;
		scn::assemble_skinning(*reg, mesh, desc, "mesh");
	}

	void frame(entt::entity from)
	{
		emit_hierarchy(*reg, from);
		emit_transform(*reg, from);
		step(0.016f);
	}

	// Where the matrices the mesh is drawn with put its bone.
	float drawn_at(entt::entity mesh) const
	{
		const auto skeleton = reg->get<scn::skinning_component>(mesh).skeleton_entity;
		return reg->get<scn::bone_matrices_component>(skeleton).matrices[0][3].x;
	}

	entt::registry* reg = nullptr;
	entt::entity anchor = entt::null;
	entt::entity group = entt::null;
};

BOOST_FIXTURE_TEST_CASE(Anim_TwoModelsUnderOneNode_PoseEachBySelf, placed_models)
{
	const model first = place(group, "res://hero.desc", "res://hero.desc", 1.f);
	const model second = place(group, "res://hero.desc", "res://hero.desc", 2.f);
	frame(anchor);

	BOOST_TEST(drawn_at(first.mesh) == 1.f);
	BOOST_TEST(drawn_at(second.mesh) == 2.f);
}

BOOST_FIXTURE_TEST_CASE(Anim_AModelInsideAnother_LeavesItsBones, placed_models)
{
	const model hero = place(group, "res://hero.desc", "res://hero.desc", 1.f);
	const model pet = place(hero.bone, "res://pet.desc", "res://pet.desc", 4.f);
	frame(anchor);

	BOOST_TEST(drawn_at(hero.mesh) == 1.f);
	BOOST_TEST(drawn_at(pet.mesh) == 5.f);
}

BOOST_FIXTURE_TEST_CASE(Anim_AModelHungElsewhereInPlay_KeepsItsSkeleton, placed_models)
{
	const model first = place(group, "res://hero.desc", "res://hero.desc", 1.f);
	const model second = place(group, "res://hero.desc", "res://hero.desc", 2.f);
	frame(anchor);
	const entt::entity cart = node(*reg, anchor, { 10, 0, 0 });
	std::erase(reg->get<scn::children_component>(group).children, first.root);
	reg->get<scn::parent_component>(first.root).parent = cart;
	reg->emplace<scn::children_component>(cart, std::vector{ first.root });
	frame(anchor);

	BOOST_TEST(drawn_at(first.mesh) == 11.f);
	BOOST_TEST(drawn_at(second.mesh) == 2.f);
}

BOOST_FIXTURE_TEST_CASE(Anim_ModelsOfAWorldWithoutAnAnchor_PoseEachBySelf, placed_models)
{
	reg->remove<scn::scene_anchor_component>(anchor);
	const model first = place(anchor, "res://hero.desc", "res://hero.desc", 1.f);
	const model second = place(anchor, "res://hero.desc", "res://hero.desc", 2.f);
	frame(anchor);

	BOOST_TEST(drawn_at(first.mesh) == 1.f);
	BOOST_TEST(drawn_at(second.mesh) == 2.f);
}

BOOST_FIXTURE_TEST_CASE(Anim_AModelInsideAnotherWithoutItsMesh_LeavesTheBonesOfTheOther, placed_models)
{
	const model hero = place(group, "res://hero.desc", "res://hero.desc", 1.f);
	// The pet's skinned mesh was removed: its root keeps the skeleton of its weights and has no palette.
	const entt::entity pet = node(*reg, hero.bone, { 4, 0, 0 });
	reg->emplace<scn::skeleton_component>(pet, scn::skeleton_component{ .skinning_tag = res::tag{ "res://pet.desc" } });
	const entt::entity bone = node(*reg, pet, {});
	reg->emplace<scn::bone_component>(bone, scn::bone_component{ .index = 0 });
	// What hangs under a model is that model's, with a palette or without one: a bone of the hero put there too.
	const entt::entity hung = node(*reg, node(*reg, bone, {}), { 7, 0, 0 });
	reg->emplace<scn::bone_component>(hung, scn::bone_component{ .index = 0 });
	// The newest bone is walked first: made again, the hero's writes before the others, and a write of theirs would stay.
	reg->remove<scn::bone_component>(hero.bone);
	reg->emplace<scn::bone_component>(hero.bone, scn::bone_component{ .index = 0 });
	frame(anchor);

	BOOST_TEST(drawn_at(hero.mesh) == 1.f);
}

// A model taken out of its prefab and given another body: the tag of the mesh is not the tag of the root.
BOOST_FIXTURE_TEST_CASE(Anim_AnUnpackedModelWithAnotherBody_KeepsItsPaletteWhereItsBonesLook, placed_models)
{
	const entt::entity root = node(*reg, group, { 3, 0, 0 });
	reg->emplace<scn::skeleton_component>(root, scn::skeleton_component{ .skinning_tag = res::tag{ "res://old.desc" } });
	const entt::entity bone = node(*reg, root, {});
	reg->emplace<scn::bone_component>(bone, scn::bone_component{ .index = 0 });
	const entt::entity mesh = node(*reg, root, {});
	skin(mesh, "res://new.desc");
	frame(anchor);

	BOOST_TEST((reg->get<scn::skinning_component>(mesh).skeleton_entity == root));
	BOOST_TEST(drawn_at(mesh) == 3.f);
}

// A variant writes the weights under the key of its parent's: one component on the node, the variant's.
BOOST_FIXTURE_TEST_CASE(Anim_AVariantWithWeightsOfItsOwn_GivesTheNodeItsTag, systems_fixture)
{
	const auto weighted = [](std::string_view head, std::string_view tag) {
		return std::format(R"({{"__type":"prefab_desc","__version":5,{}"components":{{"skin_weights_desc":)"
			R"({{"__type":"skin_weights_desc","tag":"{}","weights":[[0,1065353216]]}}}}}})", head, tag);
	};
	put("model.prefab.desc", weighted("", "memory://a.skin").c_str());
	const auto variant = load<scn::prefab_desc>(put("variant.prefab.desc",
		weighted(R"("__parent":"memory://t/model.prefab.desc","__layer":2,)", "memory://b.skin").c_str()));
	entt::registry reg;
	const entt::entity root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *variant, "variant", res::tag{ "memory://t/variant.prefab.desc" });

	BOOST_REQUIRE(reg.all_of<scn::skeleton_component>(root));
	BOOST_TEST(reg.get<scn::skeleton_component>(root).skinning_tag.view() == "memory://b.skin");
}

BOOST_FIXTURE_TEST_CASE(Anim_AnotherModelOnTheSameNode_GivesItsMeshesItsOwnSkeleton, placed_models)
{
	rnd::skinning_manager skins;
	const entt::entity root = node(*reg, group, {});
	for (const char* model : { "res://old.desc", "res://new.desc" }) {
		scn::skin_weights_desc weights;
		weights.registration_tag = res::tag{ model };
		weights.weights = { { 1u }, { 0u } };
		scn::assemble_skin_weights(skins, *reg, root, weights, "model");
	}
	const entt::entity under = node(*reg, node(*reg, root, {}), {});
	reg->emplace<scn::prefab_instance>(under, scn::prefab_instance{ res::tag{ "res://part.desc" }, {}, res::tag{ "res://new.desc" } });
	skin(under, "res://new.desc");

	BOOST_TEST((reg->get<scn::skinning_component>(under).skeleton_entity == root));
}

// A prefab around the model is what an instance names there, not the model the weights number.
BOOST_FIXTURE_TEST_CASE(Anim_AModelInAPrefabOfItsOwn_PosesEachBySelf, placed_models)
{
	const model first = place(group, "res://enemy.desc", "res://hero.desc", 1.f);
	const model second = place(group, "res://enemy.desc", "res://hero.desc", 2.f);
	frame(anchor);

	BOOST_TEST(drawn_at(first.mesh) == 1.f);
	BOOST_TEST(drawn_at(second.mesh) == 2.f);
}

BOOST_FIXTURE_TEST_CASE(Anim_AMeshThatIsAPrefabInsideItsModel_UsesTheSkeletonOfTheModel, placed_models)
{
	const model hero = place(group, "res://hero.desc", "res://hero.desc", 1.f);
	const entt::entity cloak = node(*reg, hero.root, {});
	reg->emplace<scn::prefab_instance>(cloak, scn::prefab_instance{ res::tag{ "res://cloak.desc" }, {}, res::tag{ "res://hero.desc" } });
	skin(cloak, "res://hero.desc");
	frame(anchor);

	BOOST_TEST((reg->get<scn::skinning_component>(cloak).skeleton_entity == hero.root));
	BOOST_TEST(drawn_at(cloak) == 1.f);
}

BOOST_FIXTURE_TEST_CASE(Anim_AClipMovesTheLocalAndTheWorldTransformOfItsBone, anim_fixture)
{
	run_for(0.5f); // halfway
	BOOST_TEST((glm::vec3(reg->get<scn::local_transform>(bone).local[3]) == glm::vec3{ 5, 0, 0 }));
	BOOST_TEST((world_pos(*reg, bone) == glm::vec3{ 5, 0, 0 })); // transform system ran after it in the same frame
}

BOOST_FIXTURE_TEST_CASE(Anim_BoneMatrixIsWorldTimesOffsetAtItsIndex, anim_fixture)
{
	run_for(0.5f);
	const auto& m = reg->get<scn::bone_matrices_component>(root).matrices;
	BOOST_REQUIRE(m.size() == 2u);
	BOOST_TEST((glm::vec3(m[1][3]) == glm::vec3{ 5, 0, 1 })); // world (5,0,0) * offset translate(0,0,1)
	BOOST_TEST(m[0][3][3] == 0.0f);                           // index 0 has no bone: untouched
}

BOOST_FIXTURE_TEST_CASE(Anim_BonesOfAChainFillTheirOwnSkeleton_AlsoAfterTheChainMoved, anim_fixture)
{
	const entt::entity tip = node(*reg, node(*reg, bone, {}), {});
	reg->emplace<scn::bone_component>(tip, scn::bone_component{ glm::mat4(1.0f), 0 });
	const entt::entity other = node(*reg, entt::null, {});
	reg->emplace<scn::bone_matrices_component>(other).matrices.resize(2, glm::mat4(0.0f));
	step(0.1f);
	const auto written = [this](entt::entity skeleton, std::size_t index) {
		return reg->get<scn::bone_matrices_component>(skeleton).matrices[index][3][3] == 1.0f;
	};
	BOOST_TEST(written(root, 0));
	BOOST_TEST(written(root, 1));
	BOOST_TEST(!written(other, 0));
	BOOST_TEST(!written(other, 1));

	reg->get<scn::bone_matrices_component>(root).matrices.assign(2, glm::mat4(0.0f));
	reg->get<scn::parent_component>(bone).parent = other;
	step(0.1f);
	BOOST_TEST(!written(root, 0));
	BOOST_TEST(!written(root, 1));
	BOOST_TEST(written(other, 0));
	BOOST_TEST(written(other, 1));
}

// A pool is walked from the component added last: with the bone next to the root added last, the bones below it end their
// climb at a bone whose root is known.
BOOST_FIXTURE_TEST_CASE(Anim_BonesWalkedFromTheRootDown_FillTheirSkeleton, anim_fixture)
{
	reg->remove<scn::bone_component>(bone);
	const entt::entity upper = node(*reg, root, {});
	const entt::entity middle = node(*reg, upper, {});
	const entt::entity lower = node(*reg, middle, {});
	reg->emplace<scn::bone_component>(lower, scn::bone_component{ glm::mat4(1.0f), 2 });
	reg->emplace<scn::bone_component>(middle, scn::bone_component{ glm::mat4(1.0f), 1 });
	reg->emplace<scn::bone_component>(upper, scn::bone_component{ glm::mat4(1.0f), 0 });
	const auto walked = reg->view<const scn::bone_component, const scn::world_transform>();
	BOOST_REQUIRE((std::vector<entt::entity>(walked.begin(), walked.end()) == std::vector{ upper, middle, lower }));

	auto& matrices = reg->get<scn::bone_matrices_component>(root).matrices;
	matrices.assign(3, glm::mat4(0.0f));
	step(0.1f);
	for (std::size_t index = 0; index < 3; ++index) {
		BOOST_TEST(matrices[index][3][3] == 1.0f, "bone " << index);
	}
}

// #2237
BOOST_FIXTURE_TEST_CASE(Anim_APaletteGrowsToTheNumberOfItsBone, anim_fixture)
{
	reg->get<scn::bone_component>(bone).index = 7;
	run_for(0.5f);
	const auto& m = reg->get<scn::bone_matrices_component>(root).matrices;
	BOOST_REQUIRE(m.size() == 8u);
	BOOST_TEST((glm::vec3(m[7][3]) == glm::vec3{ 5, 0, 1 }));
}

// Each model finds the bones below itself, wherever it stands: a model inside another node plays too (#1474).
BOOST_FIXTURE_TEST_CASE(Anim_TwoModelsOfOneClip_MoveTheirOwnBones_AlsoInsideAnotherNode, anim_fixture)
{
	const entt::entity holder = node(*reg, entt::null, { 0, 3, 0 });
	const entt::entity other_root = node(*reg, holder, {});
	const entt::entity other_bone = add_model(other_root, 2);
	reg->get<scn::timeline_player>(other_root).speed = 0.5f;
	emit_hierarchy(*reg, holder);
	emit_transform(*reg, holder);

	run_for(0.5f);
	BOOST_TEST((world_pos(*reg, bone) == glm::vec3{ 5, 0, 0 }));
	BOOST_TEST((world_pos(*reg, other_bone) == glm::vec3{ 2.5f, 3, 0 }));
}

// #1475: the bones of a model on their way from one clip to another.
struct skeleton_blend_fixture : anim_fixture
{
	skeleton_blend_fixture()
	{
		hand = node(*reg, bone, {});
		reg->emplace<scn::node_id_component>(hand, scn::node_id_component{ { 1, 0xb, 0xc } });
		reg->emplace<scn::bone_component>(hand, scn::bone_component{ glm::mat4(1.0f), 0 });
		emit_hierarchy(*reg, root);
		emit_transform(*reg, root);
		BOOST_REQUIRE(scn::play_timeline(*reg, root, rest.timeline.get_tag()));
		step(0.1f);
	}

	static glm::mat4 turned(float degrees, const glm::vec3& axis) { return glm::rotate(glm::mat4(1.0f), glm::radians(degrees), axis); }

	static bool same_pose(const glm::mat4& a, const glm::mat4& b)
	{
		for (glm::length_t column = 0; column < 4; ++column) {
			for (glm::length_t row = 0; row < 4; ++row) {
				if (std::fabs(a[column][row] - b[column][row]) > 1e-4f) return false;
			}
		}
		return true;
	}

	const std::vector<glm::mat4>& matrices() const { return reg->get<scn::bone_matrices_component>(root).matrices; }

	const scn::animation_clip_ref rest = clip("Rest", 1.0f, R"([{"target":["000000000000000b"],"component":"transform","path":"/rotation",
		"type":"quat","times":[0.0],"values":[1,0,0,0]},{"target":["000000000000000b","000000000000000c"],"component":"transform",
		"path":"/rotation","type":"quat","times":[0.0],"values":[1,0,0,0]}])");
	// The arm a quarter turn about z, the hand about x.
	const scn::animation_clip_ref bent = clip("Bent", 1.0f, R"([{"target":["000000000000000b"],"component":"transform","path":"/rotation",
		"type":"quat","times":[0.0],"values":[0.70710678,0,0,0.70710678]},{"target":["000000000000000b","000000000000000c"],
		"component":"transform","path":"/rotation","type":"quat","times":[0.0],"values":[0.70710678,0.70710678,0,0]}])");
	entt::entity hand = entt::null;
};

BOOST_FIXTURE_TEST_CASE(Anim_HalfwayThroughABlend_EachBoneIsHalfwayBetweenTheClips, skeleton_blend_fixture)
{
	BOOST_REQUIRE(scn::play_timeline(*reg, root, bent.timeline.get_tag(), 1.0f, 0.4f));
	step(0.2f);
	const glm::mat4 arm = turned(45.0f, { 0, 0, 1 });
	const glm::mat4 fingers = turned(45.0f, { 1, 0, 0 });
	BOOST_TEST(same_pose(reg->get<scn::local_transform>(bone).local, arm));
	BOOST_TEST(same_pose(reg->get<scn::local_transform>(hand).local, fingers));
	BOOST_TEST(same_pose(matrices()[1], arm * reg->get<scn::bone_component>(bone).offset));
	BOOST_TEST(same_pose(matrices()[0], arm * fingers));

	step(0.2f);
	BOOST_TEST(same_pose(matrices()[0], turned(90.0f, { 0, 0, 1 }) * turned(90.0f, { 1, 0, 0 })));
}

BOOST_AUTO_TEST_CASE(Anim_TheBonesOfABlend_AreTheSameHoweverTheFramesAreCut)
{
	skeleton_blend_fixture whole;
	skeleton_blend_fixture cut;
	for (skeleton_blend_fixture* one : { &whole, &cut }) {
		BOOST_REQUIRE(scn::play_timeline(*one->reg, one->root, one->bent.timeline.get_tag(), 1.0f, 0.5f));
	}
	whole.step(0.2f);
	for (int i = 0; i < 10; ++i) cut.step(0.02f);
	BOOST_TEST(skeleton_blend_fixture::same_pose(whole.matrices()[0], cut.matrices()[0]));
	BOOST_TEST(skeleton_blend_fixture::same_pose(whole.matrices()[1], cut.matrices()[1]));
}

struct anim_despawn_fixture : anim_fixture
{
	anim_despawn_fixture() : anim_fixture(true) {}
};

// The demo crash (#543): the animation queues the bone's transform_updated in `update`, game code destroys the
// bone later in the same phase, and phase::transform then consumes the queue and walks the parent's children.
BOOST_FIXTURE_TEST_CASE(Anim_GameDespawnsAnimatedNodeInTheFrameItWasAnimated, anim_despawn_fixture)
{
	run_for(0.25f);
	reg->ctx().emplace<despawn_request>().root = bone;
	emit_transform(*reg, root);
	step(0.1f);

	BOOST_TEST(!reg->valid(bone));
	BOOST_TEST(reg->get<scn::children_component>(root).children.empty());

	reg->get<scn::local_transform>(root).local = glm::translate(glm::mat4(1.0f), glm::vec3{ 3, 0, 0 });
	emit_transform(*reg, root);
	step(0.1f);
	BOOST_TEST((world_pos(*reg, root) == glm::vec3{ 3, 0, 0 }));
}

// Only the queue path: nothing reports the parent in that frame, so its list is not walked.
BOOST_FIXTURE_TEST_CASE(Anim_GameDespawnsAnimatedNodeInTheFrameItWasAnimated_QueueOnly, anim_despawn_fixture)
{
	run_for(0.25f);
	reg->ctx().emplace<despawn_request>().root = bone;
	step(0.1f);

	BOOST_TEST(!reg->valid(bone));
	BOOST_TEST(reg->get<scn::children_component>(root).children.size() == 1u); // still listed: no walk this frame
	BOOST_TEST(reg->ctx().get<ecs::event<scn::transform_updated>>().size() == 0u);
}

// ---------------------------------------------------------------- camera controller

struct camera_fixture : systems_fixture
{
	camera_fixture()
	{
		auto& world = make_world({ "scn::update_camera_matrix_system", "inp::clear_input_state" });
		reg = &world.state();
		state = &reg->ctx().emplace<inp::input_state>();
		reg->ctx().emplace<inp::input_focus>();
		cam = reg->create();
		reg->emplace<scn::local_transform>(cam);
		reg->emplace<scn::mouse_controller_component>(cam);
	}

	scn::mouse_controller_component& ctl() { return reg->get<scn::mouse_controller_component>(cam); }
	std::size_t events() { return reg->ctx().emplace<ecs::event<scn::transform_updated>>().size(); }
	glm::vec3 cam_pos() { return glm::vec3(reg->get<scn::local_transform>(cam).local[3]); }

	entt::registry* reg = nullptr;
	inp::input_state* state = nullptr;
	entt::entity cam = entt::null;
};

BOOST_FIXTURE_TEST_CASE(Camera_LeftDragPansAlongGroundAndEmitsTransformUpdate, camera_fixture)
{
	state->mouse[(int)inp::MOUSE_BUTTONS::LEFT] = true;
	state->mouse_dir = { 0.1f, 0.2f };
	step(0.016f);

	BOOST_TEST(ctl().is_moving);
	BOOST_TEST(ctl().position.x == 0.3f, boost::test_tools::tolerance(1e-5f));  // dir.x * speed(3)
	BOOST_TEST(ctl().position.z == 0.6f, boost::test_tools::tolerance(1e-5f));  // dir.y -> world Z
	BOOST_TEST(cam_pos().z == 0.6f + 2.0f, boost::test_tools::tolerance(1e-5f)); // + orbit distance 2 along local Z
	BOOST_TEST(events() == 1u);
}

BOOST_FIXTURE_TEST_CASE(Camera_RightDragRotatesAndClampsPitch, camera_fixture)
{
	state->mouse[(int)inp::MOUSE_BUTTONS::RIGHT] = true;
	state->mouse_dir = { 0.5f, 0.25f };
	step(0.016f);
	BOOST_TEST(ctl().rotation.y == 0.5f * glm::radians(90.0f), boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(ctl().rotation.x == 0.25f * glm::radians(90.0f), boost::test_tools::tolerance(1e-5f));

	state->mouse_dir = { 0.0f, 100.0f }; // absurd drag
	step(0.016f);
	BOOST_TEST(ctl().rotation.x == glm::radians(90.0f), boost::test_tools::tolerance(1e-5f)); // pitch clamped
}

BOOST_FIXTURE_TEST_CASE(Camera_PanFollowsCurrentYaw, camera_fixture)
{
	ctl().rotation.y = glm::radians(90.0f);
	state->mouse[(int)inp::MOUSE_BUTTONS::LEFT] = true;
	state->mouse_dir = { 1.0f, 0.0f };
	step(0.016f);
	// +X drag rotated by 90 degrees about Y ends up along -Z
	BOOST_TEST(std::abs(ctl().position.x) < 1e-5f);
	BOOST_TEST(ctl().position.z == -3.0f, boost::test_tools::tolerance(1e-5f));
}

// The camera runs before the transform phase, so this frame's move is already in the world matrix.
struct camera_world_fixture : systems_fixture
{
	camera_world_fixture()
	{
		auto& world = make_world({ "scn::depth_system", "scn::transform_system", "scn::update_camera_matrix_system" });
		reg = &world.state();
		state = &reg->ctx().emplace<inp::input_state>();
		reg->ctx().emplace<inp::input_focus>();
		cam = node(*reg, entt::null, { 0, 0, 0 });
		reg->emplace<scn::mouse_controller_component>(cam);
	}

	entt::registry* reg = nullptr;
	inp::input_state* state = nullptr;
	entt::entity cam = entt::null;
};

BOOST_FIXTURE_TEST_CASE(Camera_WorldMatrixReflectsThisFramesMove, camera_world_fixture)
{
	emit_hierarchy(*reg, cam);
	step(0.016f);

	state->mouse[(int)inp::MOUSE_BUTTONS::LEFT] = true;
	state->mouse_dir = { 0.1f, 0.2f };
	step(0.016f);

	const glm::vec3 local = glm::vec3(reg->get<scn::local_transform>(cam).local[3]);
	BOOST_TEST(local.z == 0.6f + 2.0f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST((world_pos(*reg, cam) == local)); // not the previous frame's matrix
}

BOOST_FIXTURE_TEST_CASE(Camera_ScrollUpZoomsInAndClampsAtZero, camera_fixture)
{
	state->scroll = { 0.0f, 1.0f };
	step(0.016f);
	BOOST_TEST(ctl().distance == 0.0f); // 2 - 1*3 clamped to 0
	BOOST_TEST(events() == 1u);
}

BOOST_FIXTURE_TEST_CASE(Camera_ScrollDownZoomOutNotifiesTransformSystem, camera_fixture)
{
	state->scroll = { 0.0f, -1.0f };
	step(0.016f);
	BOOST_TEST(ctl().distance == 5.0f);   // 2 + 3 (this part works)
	BOOST_TEST(events() == 1u);           // but no event was emitted
}

BOOST_FIXTURE_TEST_CASE(Camera_IdleFrameRebuildsMatrixWithoutEvent, camera_fixture)
{
	step(0.016f);
	BOOST_TEST(events() == 0u);
	BOOST_TEST(cam_pos().z == 2.0f, boost::test_tools::tolerance(1e-5f));
}

BOOST_FIXTURE_TEST_CASE(Camera_InactiveFocusIgnoresInput, camera_fixture)
{
	reg->ctx().get<inp::input_focus>().active = false;
	state->mouse[(int)inp::MOUSE_BUTTONS::LEFT] = true;
	state->mouse_dir = { 1.0f, 1.0f };
	step(0.016f);
	BOOST_TEST(ctl().position.x == 0.0f);
	BOOST_TEST(events() == 0u);
}

BOOST_FIXTURE_TEST_CASE(Camera_ClearInputSystemResetsFrameDeltasButKeepsButtons, camera_fixture)
{
	state->mouse[(int)inp::MOUSE_BUTTONS::LEFT] = true;
	state->scroll = { 0, 1 };
	state->mouse_dir = { 1, 1 };
	step(0.016f);
	BOOST_TEST((state->scroll == glm::vec2{ 0 }));
	BOOST_TEST((state->mouse_dir == glm::vec2{ 0 }));
	BOOST_TEST(state->mouse[(int)inp::MOUSE_BUTTONS::LEFT]);
}

// Bug #545 (F11): a game camera carried a mouse controller, so every drag that reaches the world moved it too.
BOOST_FIXTURE_TEST_CASE(Camera_ABuiltGameCameraIsNotMovedByTheMouse, camera_fixture)
{
	const auto game = reg->create();
	reg->emplace<scn::local_transform>(game, glm::translate(glm::mat4(1.0f), glm::vec3(0.f, 5.f, 0.f)));
	reg->emplace<scn::world_transform>(game);
	reg->emplace<scn::depth_level>(game);
	scn::assemble_camera(*reg, game, scn::camera_desc{}, "game");

	state->mouse[(int)inp::MOUSE_BUTTONS::LEFT] = true;
	state->mouse_dir = { 0.1f, 0.2f };
	step(0.016f);

	BOOST_TEST(ctl().position.x == 0.3f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(!reg->all_of<scn::mouse_controller_component>(game));
	BOOST_TEST((glm::vec3(reg->get<scn::local_transform>(game).local[3]) == glm::vec3(0.f, 5.f, 0.f)));
}

BOOST_AUTO_TEST_SUITE_END()
