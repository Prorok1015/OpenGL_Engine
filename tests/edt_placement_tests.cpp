#include <boost/test/unit_test.hpp>
#include "edt_placement.h"
#include "edt_scene_document.h"
#include "test_quad_geometry.hpp"
#include "test_scene_env.hpp"
#include <snk/render/geom/rnd_geometry_desc.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/scn_geometry_holds.h>
#include <snk/scene/scn_model.h>
#include <glm/gtc/matrix_transform.hpp>
#include <entt/entt.hpp>

// #2090: where a node made in the editor goes.

namespace {

struct placement_env : test_util::scene_env
{
	placement_env()
	{
		descs->register_desc<rnd::geometry_desc>("geometry_desc");
		geometry = require_loaded<rnd::geometry_desc>(put("quad.geom.desc", test_util::quad_geometry_json(1.f)));
		BOOST_REQUIRE(geometry.is_ready());
		scn::geometry_holds::attach(reg, rs.get());
	}
	~placement_env() { descs->unregister_desc("geometry_desc"); }

	// A square from -1 to 1 facing +Z, scaled by `size`.
	void node_mesh(std::uint64_t id, glm::vec3 position, float size = 1.f)
	{
		const auto entity = reg.create();
		const glm::mat4 place = glm::scale(glm::translate(glm::mat4{ 1.f }, position), glm::vec3{ size });
		reg.emplace<scn::world_transform>(entity, scn::world_transform{ place });
		reg.emplace<scn::renderable>(entity);
		reg.emplace<scn::mesh_component>(entity, scn::mesh_component{ scn::mesh_view{ 0, 4, 0, 6 } });
		reg.emplace<scn::geometry_component>(entity, scn::geometry_component{ .geom_tag = geometry.get_tag() });
		reg.emplace<scn::node_id_component>(entity, scn::node_id_component{ { id } });
	}

	// The camera at (0, 0, 10) looking down -Z, the middle of a square image.
	static edt::pick_point camera()
	{
		edt::pick_point point;
		point.view = glm::lookAt(glm::vec3{ 0.f, 0.f, 10.f }, glm::vec3{ 0.f }, glm::vec3{ 0.f, 1.f, 0.f });
		point.projection = glm::perspective(glm::radians(60.f), 1.f, 0.1f, 1000.f);
		point.pixel = { 50.f, 50.f };
		point.image_size = { 100.f, 100.f };
		return point;
	}

	entt::registry reg;
	res::res_handle<rnd::geometry_desc> geometry;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtPlacement, placement_env)

BOOST_AUTO_TEST_CASE(WithNothingUnderThePixel_ANodeGoesAStepInFrontOfTheCamera)
{
	const auto position = edt::placement_position(reg, camera());
	BOOST_REQUIRE(position);
	BOOST_TEST(glm::distance(*position, glm::vec3{ 0.f, 0.f, 10.f - edt::k_placement_distance }) < 0.2f);
}

BOOST_AUTO_TEST_CASE(OnASurface_ANodeStopsShortOfIt)
{
	node_mesh(1, { 0.f, 0.f, 0.f });
	const auto position = edt::placement_position(reg, camera());
	BOOST_REQUIRE(position);
	BOOST_TEST(glm::distance(*position, glm::vec3{ 0.f, 0.f, edt::k_placement_clearance }) < 0.01f);
}

BOOST_AUTO_TEST_CASE(TheBoxOfANode_IsThatOfItsOwnMeshes)
{
	node_mesh(1, { 0.f, 0.f, 0.f }, 2.f);
	node_mesh(2, { 50.f, 0.f, 0.f });
	const auto bounds = edt::node_bounds(reg, 1);
	BOOST_REQUIRE(bounds);
	BOOST_TEST((bounds->min == glm::vec3{ -2.f, -2.f, 0.f }));
	BOOST_TEST((bounds->max == glm::vec3{ 2.f, 2.f, 0.f }));
	BOOST_TEST(!edt::node_bounds(reg, 3).has_value());
}

BOOST_AUTO_TEST_CASE(AModelTooBigForTheView_IsMovedAwayAndASmallOneStays)
{
	const ds::aabb3 small{ { -1.f, -1.f, -1.f }, { 1.f, 1.f, 1.f } };
	BOOST_TEST(!edt::fitted_position(small, glm::vec3{ 0.f }, camera()).has_value());

	const ds::aabb3 big{ { -20.f, -20.f, -20.f }, { 20.f, 20.f, 20.f } };
	const auto moved = edt::fitted_position(big, glm::vec3{ 0.f }, camera());
	BOOST_REQUIRE(moved);
	BOOST_TEST(moved->x == 0.f);
	// The sphere around it, of radius 34.6, is seen whole by 60 degrees from at least twice as far.
	BOOST_TEST(10.f - moved->z > 69.f);
}

BOOST_AUTO_TEST_CASE(InAWideView_TheFitIsMadeForItsHeight)
{
	edt::pick_point wide = camera();
	wide.projection = glm::perspective(glm::radians(60.f), 2.f, 0.1f, 1000.f);
	const ds::aabb3 big{ { -20.f, -20.f, -20.f }, { 20.f, 20.f, 20.f } };
	const auto moved = edt::fitted_position(big, glm::vec3{ 0.f }, wide);
	BOOST_REQUIRE(moved);
	BOOST_TEST(10.f - moved->z > 69.f);
}

BOOST_AUTO_TEST_CASE(AFit_IsDropped_OnceTheNodeOrTheWorldIsNotAsItWasLeft)
{
	edt::scene_document scene;
	for (const char* name : { "w0", "w1" }) {
		scene.world_descs.emplace_back();
		scene.world_names.emplace_back(name);
	}
	scene.active_world_idx = 0;
	scn::prefab_desc::prefab_node node;
	node.node_id = 7;
	node.position = { 1.f, 2.f, 3.f };
	scene.world_descs[0].get_root().children.push_back(node);

	BOOST_TEST(!edt::fit_of(scene, 8).has_value());
	const auto fit = edt::fit_of(scene, 7);
	BOOST_REQUIRE(fit);
	BOOST_TEST(edt::fit_still_wanted(*fit, scene));

	scene.set_edits_locked(true);
	BOOST_TEST(!edt::fit_still_wanted(*fit, scene));
	scene.set_edits_locked(false);

	scene.active_world_idx = 1;
	BOOST_TEST(!edt::fit_still_wanted(*fit, scene));
	scene.active_world_idx = 0;

	scene.world_descs[0].get_root().children[0].position.x = 4.f;
	BOOST_TEST(!edt::fit_still_wanted(*fit, scene));
	scene.world_descs[0].get_root().children.clear();
	BOOST_TEST(!edt::fit_still_wanted(*fit, scene));
}

BOOST_AUTO_TEST_SUITE_END()
