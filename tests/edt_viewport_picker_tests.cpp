#include <boost/test/unit_test.hpp>
#include "edt_viewport_picker.h"
#include "test_quad_geometry.hpp"
#include "test_scene_env.hpp"
#include <snk/render/geom/rnd_geometry_desc.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/scn_geometry_holds.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_spatial.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <glm/gtc/matrix_transform.hpp>
#include <entt/entt.hpp>
#include <cmath>
#include <limits>

// #1189: the pixel of the editor camera's image -> the node under it, over the engine's raycast.

namespace {

struct picker_env : test_util::scene_env
{
	picker_env()
	{
		descs->register_desc<rnd::geometry_desc>("geometry_desc");
		geometry = require_loaded<rnd::geometry_desc>(put("quad.geom.desc", test_util::quad_geometry_json(1.f)));
		BOOST_REQUIRE(geometry.is_ready());
		scn::geometry_holds::attach(reg, rs.get());
	}
	~picker_env() { descs->unregister_desc("geometry_desc"); }

	// A unit-radius square at `position`, facing +Z.
	entt::entity mesh_at(glm::vec3 position, bool visible = true)
	{
		const auto entity = reg.create();
		reg.emplace<scn::world_transform>(entity, scn::world_transform{ glm::translate(glm::mat4{ 1.f }, position) });
		if (visible) {
			reg.emplace<scn::renderable>(entity);
		}
		reg.emplace<scn::mesh_component>(entity, scn::mesh_component{ scn::mesh_view{ 0, 4, 0, 6 } });
		reg.emplace<scn::geometry_component>(entity, scn::geometry_component{ .geom_tag = geometry.get_tag() });
		return entity;
	}

	entt::entity node_mesh_at(glm::vec3 position, std::uint64_t id)
	{
		const auto entity = mesh_at(position);
		reg.emplace<scn::node_id_component>(entity, scn::node_id_component{ { id } });
		return entity;
	}

	// The camera at (0, 0, 10) looking down -Z, a 100 x 50 image.
	edt::pick_point at_pixel(glm::vec2 pixel) const
	{
		edt::pick_point point;
		point.view = glm::lookAt(glm::vec3{ 0.f, 0.f, 10.f }, glm::vec3{ 0.f }, glm::vec3{ 0.f, 1.f, 0.f });
		point.projection = glm::perspective(glm::radians(60.f), 2.f, 0.1f, 100.f);
		point.pixel = pixel;
		point.image_size = { 100.f, 50.f };
		return point;
	}

	edt::pick_box box_of(glm::vec2 a, glm::vec2 b) const
	{
		const edt::pick_point camera = at_pixel({ 0.f, 0.f });
		return { camera.view, camera.projection, a, b, camera.image_size };
	}

	entt::registry reg;
	res::res_handle<rnd::geometry_desc> geometry;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtViewportPicker, picker_env)

BOOST_AUTO_TEST_CASE(TheMiddleOfTheImage_PicksTheNodeInFrontOfTheCamera)
{
	const auto node = node_mesh_at({ 0.f, 0.f, 0.f }, 7);
	const auto picked = edt::pick_node(reg, at_pixel({ 50.f, 25.f }));
	BOOST_REQUIRE(picked);
	BOOST_TEST((picked->entity == node));
	BOOST_TEST(picked->path == std::vector<std::uint64_t>{ 7 });
}

BOOST_AUTO_TEST_CASE(ACornerOfTheImage_MissesAndPicksNothing)
{
	node_mesh_at({ 0.f, 0.f, 0.f }, 7);
	BOOST_TEST(!edt::pick_node(reg, at_pixel({ 2.f, 2.f })).has_value());
}

BOOST_AUTO_TEST_CASE(OfTwoOverlappingNodes_TheNearerToTheCameraWins)
{
	node_mesh_at({ 0.f, 0.f, -3.f }, 1);
	const auto near_node = node_mesh_at({ 0.f, 0.f, 3.f }, 2);
	const auto picked = edt::pick_node(reg, at_pixel({ 50.f, 25.f }));
	BOOST_REQUIRE(picked);
	BOOST_TEST((picked->entity == near_node));
	BOOST_TEST(picked->path == std::vector<std::uint64_t>{ 2 });
}

BOOST_AUTO_TEST_CASE(AUiElement_IsPickedOverWhatIsBehindItsPlane_NotOverWhatIsInFront)
{
	const auto element = reg.create();
	reg.emplace<scn::world_root_component>(element);
	reg.emplace<scn::node_id_component>(element, scn::node_id_component{ { 3 } });
	reg.emplace<scn::ui_rect>(element, scn::ui_rect{ { -2.f, -2.f }, { 2.f, 2.f } });
	// An element that draws nothing is a container, which gives way to any mesh.
	reg.emplace<scn::ui_image>(element);
	node_mesh_at({ 0.f, 0.f, -3.f }, 1);

	const auto over_far = edt::pick_node(reg, at_pixel({ 50.f, 25.f }));
	BOOST_REQUIRE(over_far);
	BOOST_TEST((over_far->entity == element));

	const auto near_node = node_mesh_at({ 0.f, 0.f, 3.f }, 2);
	const auto under_near = edt::pick_node(reg, at_pixel({ 50.f, 25.f }));
	BOOST_REQUIRE(under_near);
	BOOST_TEST((under_near->entity == near_node));
}

BOOST_AUTO_TEST_CASE(AContainer_GivesWayToAMesh_UnderTheCursorAndInTheBox)
{
	const auto container = reg.create();
	reg.emplace<scn::world_root_component>(container);
	reg.emplace<scn::node_id_component>(container, scn::node_id_component{ { 3 } });
	reg.emplace<scn::ui_rect>(container, scn::ui_rect{ { -2.f, -2.f }, { 2.f, 2.f } });
	const auto nothing_behind = edt::pick_node(reg, at_pixel({ 50.f, 25.f }));
	BOOST_REQUIRE(nothing_behind);
	BOOST_TEST((nothing_behind->entity == container));

	const auto mesh = node_mesh_at({ 0.f, 0.f, -3.f }, 1);
	const auto clicked = edt::pick_node(reg, at_pixel({ 50.f, 25.f }));
	BOOST_REQUIRE(clicked);
	BOOST_TEST((clicked->entity == mesh));
	const auto boxed = edt::pick_nodes_in_box(reg, box_of({ 30.f, 10.f }, { 70.f, 40.f }));
	BOOST_REQUIRE(boxed);
	BOOST_REQUIRE(boxed->size() == 1u);
	BOOST_TEST(((*boxed)[0].entity == mesh));
}

BOOST_AUTO_TEST_CASE(ABox_TakesMeshesAndDrawnElementsTogether)
{
	const auto picture = reg.create();
	reg.emplace<scn::world_root_component>(picture);
	reg.emplace<scn::node_id_component>(picture, scn::node_id_component{ { 3 } });
	reg.emplace<scn::ui_rect>(picture, scn::ui_rect{ { -2.f, -2.f }, { 2.f, 2.f } });
	reg.emplace<scn::ui_image>(picture);
	node_mesh_at({ 0.f, 0.f, -3.f }, 1);

	const auto boxed = edt::pick_nodes_in_box(reg, box_of({ 30.f, 10.f }, { 70.f, 40.f }));
	BOOST_REQUIRE(boxed);
	BOOST_TEST(boxed->size() == 2u);
}

BOOST_AUTO_TEST_CASE(AHiddenMesh_IsNotPicked_TheOneBehindItIs)
{
	const auto behind = node_mesh_at({ 0.f, 0.f, -3.f }, 1);
	const auto hidden = node_mesh_at({ 0.f, 0.f, 3.f }, 2);
	reg.remove<scn::renderable>(hidden);
	const auto picked = edt::pick_node(reg, at_pixel({ 50.f, 25.f }));
	BOOST_REQUIRE(picked);
	BOOST_TEST((picked->entity == behind));
}

BOOST_AUTO_TEST_CASE(AMeshThatIsNoNode_BelongsToItsNearestAncestorThatIs)
{
	const auto root = reg.create();
	reg.emplace<scn::node_id_component>(root, scn::node_id_component{ { 4, 9 } });
	const auto part = mesh_at({ 0.f, 0.f, 0.f });
	reg.emplace<scn::parent_component>(part, scn::parent_component{ root });
	const auto picked = edt::pick_node(reg, at_pixel({ 50.f, 25.f }));
	BOOST_REQUIRE(picked);
	BOOST_TEST((picked->entity == root));
	BOOST_TEST(picked->path == (std::vector<std::uint64_t>{ 4, 9 }));
}

BOOST_AUTO_TEST_CASE(AnEditorsOwnMesh_WithNoNodeAbove_IsSeenThrough)
{
	const auto behind = node_mesh_at({ 0.f, 0.f, -3.f }, 1);
	mesh_at({ 0.f, 0.f, 3.f });
	const auto picked = edt::pick_node(reg, at_pixel({ 50.f, 25.f }));
	BOOST_REQUIRE(picked);
	BOOST_TEST((picked->entity == behind));
}

BOOST_AUTO_TEST_CASE(ARotatedAndScaledNode_IsPickedWhereItIs_AndMissedBesideIt)
{
	const auto node = reg.create();
	glm::mat4 matrix = glm::translate(glm::mat4{ 1.f }, glm::vec3{ 4.f, 0.f, 0.f });
	matrix = glm::rotate(matrix, glm::radians(30.f), glm::vec3{ 0.f, 0.f, 1.f });
	matrix = glm::scale(matrix, glm::vec3{ 0.5f, 2.f, 1.f });
	reg.emplace<scn::world_transform>(node, scn::world_transform{ matrix });
	reg.emplace<scn::renderable>(node);
	reg.emplace<scn::mesh_component>(node, scn::mesh_component{ scn::mesh_view{ 0, 4, 0, 6 } });
	reg.emplace<scn::geometry_component>(node, scn::geometry_component{ .geom_tag = geometry.get_tag() });
	reg.emplace<scn::node_id_component>(node, scn::node_id_component{ { 3 } });

	// The camera's image at z = 0 spans x in [-5.77 * 2, 5.77 * 2]: x = 4 is at 50 + 4 / (2 * 5.77) * 50 px.
	const float center_x = 50.f + 4.f / (2.f * 10.f * std::tan(glm::radians(30.f))) * 50.f;
	BOOST_TEST(edt::pick_node(reg, at_pixel({ center_x, 25.f })).has_value());
	BOOST_TEST(!edt::pick_node(reg, at_pixel({ center_x + 25.f, 25.f })).has_value());
}

BOOST_AUTO_TEST_CASE(AMeshWhoseGeometryIsNotLoaded_IsNotPicked)
{
	const auto entity = reg.create();
	reg.emplace<scn::world_transform>(entity);
	reg.emplace<scn::renderable>(entity);
	reg.emplace<scn::mesh_component>(entity, scn::mesh_component{ scn::mesh_view{ 0, 4, 0, 6 } });
	reg.emplace<scn::geometry_component>(entity, scn::geometry_component{ .geom_tag = tag_of("missing.geom.desc") });
	reg.emplace<scn::node_id_component>(entity, scn::node_id_component{ { 5 } });
	BOOST_TEST(!edt::pick_node(reg, at_pixel({ 50.f, 25.f })).has_value());
}

BOOST_AUTO_TEST_CASE(AnEmptyImageOrASingularMatrix_PicksNothing)
{
	node_mesh_at({ 0.f, 0.f, 0.f }, 7);
	edt::pick_point empty = at_pixel({ 50.f, 25.f });
	empty.image_size = { 0.f, 50.f };
	BOOST_TEST(!edt::pick_node(reg, empty).has_value());
	edt::pick_point singular = at_pixel({ 50.f, 25.f });
	singular.view = glm::mat4{ 0.f };
	BOOST_TEST(!edt::pick_node(reg, singular).has_value());
}

BOOST_AUTO_TEST_CASE(TheTopOfTheImageIsUp_APixelNearTheTopPicksTheMeshAbove_NearTheBottomTheOneBelow)
{
	const auto above = node_mesh_at({ 0.f, 4.5f, 0.f }, 1);
	const auto below = node_mesh_at({ 0.f, -4.5f, 0.f }, 2);
	const auto top = edt::pick_node(reg, at_pixel({ 50.f, 5.5f }));
	const auto bottom = edt::pick_node(reg, at_pixel({ 50.f, 44.5f }));
	BOOST_REQUIRE(top);
	BOOST_REQUIRE(bottom);
	BOOST_TEST((top->entity == above));
	BOOST_TEST((bottom->entity == below));
}

BOOST_AUTO_TEST_CASE(ANodeBehindANonNodeIntermediate_ResolvesThroughTheChain_AndTheNearestNodeWins)
{
	const auto root = reg.create();
	reg.emplace<scn::node_id_component>(root, scn::node_id_component{ { 1 } });
	const auto middle = reg.create();
	reg.emplace<scn::parent_component>(middle, scn::parent_component{ root });
	const auto leaf = mesh_at({ 0.f, 0.f, 0.f });
	reg.emplace<scn::parent_component>(leaf, scn::parent_component{ middle });
	const auto picked = edt::pick_node(reg, at_pixel({ 50.f, 25.f }));
	BOOST_REQUIRE(picked);
	BOOST_TEST((picked->entity == root));

	reg.emplace<scn::node_id_component>(middle, scn::node_id_component{ { 1, 2 } });
	const auto nearer = edt::pick_node(reg, at_pixel({ 50.f, 25.f }));
	BOOST_REQUIRE(nearer);
	BOOST_TEST((nearer->entity == middle));
}

BOOST_AUTO_TEST_CASE(AParentCycle_IsAMiss_AndDoesNotHang)
{
	const auto a = mesh_at({ 0.f, 0.f, 0.f });
	const auto b = reg.create();
	reg.emplace<scn::parent_component>(a, scn::parent_component{ b });
	reg.emplace<scn::parent_component>(b, scn::parent_component{ a });
	BOOST_TEST(!edt::pick_node(reg, at_pixel({ 50.f, 25.f })).has_value());
}

BOOST_AUTO_TEST_CASE(AHelperMeshUnderARealNode_IsNotPicked_TheMeshBehindIs)
{
	const auto real = node_mesh_at({ 0.f, 0.f, -3.f }, 2);
	const auto owner = reg.create();
	reg.emplace<scn::node_id_component>(owner, scn::node_id_component{ { 1 } });
	const auto icon = mesh_at({ 0.f, 0.f, 3.f });
	reg.emplace<scn::parent_component>(icon, scn::parent_component{ owner });

	const auto with_icon_picked = edt::pick_node(reg, at_pixel({ 50.f, 25.f }));
	BOOST_REQUIRE(with_icon_picked);
	BOOST_TEST((with_icon_picked->entity == owner));

	reg.emplace<scn::spatial_layers>(icon, scn::spatial_layers{ scn::spatial_mask{ edt::k_editor_helper_layer } });
	const auto picked = edt::pick_node(reg, at_pixel({ 50.f, 25.f }));
	BOOST_REQUIRE(picked);
	BOOST_TEST((picked->entity == real));
}

BOOST_AUTO_TEST_CASE(ASceneWithoutASpatialWorld_PicksNothing)
{
	entt::registry empty;
	BOOST_TEST(!edt::pick_node(empty, at_pixel({ 50.f, 25.f })).has_value());
}

BOOST_AUTO_TEST_CASE(WhatLiesBetweenTheEyeAndTheNearPlane_IsNotHit_WhatLiesJustPastItIs)
{
	node_mesh_at({ 0.f, 0.f, 9.95f }, 1);
	BOOST_TEST(!edt::pick_node(reg, at_pixel({ 50.f, 25.f })).has_value());
	const auto past = node_mesh_at({ 0.f, 0.f, 9.8f }, 2);
	const auto picked = edt::pick_node(reg, at_pixel({ 50.f, 25.f }));
	BOOST_REQUIRE(picked);
	BOOST_TEST((picked->entity == past));
}

BOOST_AUTO_TEST_CASE(ANonFinitePixelImageOrMatrix_AndAPixelOutsideTheImage_PickNothing)
{
	node_mesh_at({ 0.f, 0.f, 0.f }, 7);
	const float nan = std::numeric_limits<float>::quiet_NaN();
	BOOST_TEST(!edt::pick_node(reg, at_pixel({ nan, 25.f })).has_value());
	BOOST_TEST(!edt::pick_node(reg, at_pixel({ 50.f, std::numeric_limits<float>::infinity() })).has_value());
	edt::pick_point bad_image = at_pixel({ 50.f, 25.f });
	bad_image.image_size = { nan, 50.f };
	BOOST_TEST(!edt::pick_node(reg, bad_image).has_value());
	edt::pick_point bad_matrix = at_pixel({ 50.f, 25.f });
	bad_matrix.projection[1][1] = nan;
	BOOST_TEST(!edt::pick_node(reg, bad_matrix).has_value());
	BOOST_TEST(!edt::pick_node(reg, at_pixel({ -1.f, 25.f })).has_value());
	BOOST_TEST(!edt::pick_node(reg, at_pixel({ 100.f, 25.f })).has_value());
	BOOST_TEST(!edt::pick_node(reg, at_pixel({ 50.f, 50.f })).has_value());
	BOOST_TEST(edt::pick_node(reg, at_pixel({ 50.f, 25.f })).has_value());
}

// The box of #1327: the camera sees x in [-11.5, 11.5] at the plane z = 0, so a mesh at x = -6 is in the left half of the 100 x 50 image and one at
// x = +6 in the right half.
BOOST_AUTO_TEST_CASE(ABox_PicksTheNodesItTouches_InEntityOrder_AndOnlyThose)
{
	const auto left = node_mesh_at({ -6.f, 0.f, 0.f }, 1);
	const auto right = node_mesh_at({ 6.f, 0.f, 0.f }, 2);
	const auto in_box = [this](glm::vec2 a, glm::vec2 b) {
		auto nodes = edt::pick_nodes_in_box(reg, box_of(a, b));
		BOOST_REQUIRE(nodes.has_value());
		return std::move(*nodes);
	};

	const auto left_half = in_box({ 0.f, 0.f }, { 50.f, 50.f });
	BOOST_REQUIRE(left_half.size() == 1u);
	BOOST_TEST((left_half[0].entity == left));
	BOOST_TEST(left_half[0].path == std::vector<std::uint64_t>{ 1 });

	const auto both = in_box({ 0.f, 0.f }, { 100.f, 50.f });
	BOOST_REQUIRE(both.size() == 2u);
	BOOST_TEST((both[0].entity == left));
	BOOST_TEST((both[1].entity == right));

	BOOST_TEST(in_box({ 50.f, 0.f }, { 0.f, 50.f }).size() == 1u);
	BOOST_TEST(in_box({ 40.f, 0.f }, { 60.f, 50.f }).empty());
}

BOOST_AUTO_TEST_CASE(ABoxPartlyOutsideTheImage_IsClampedToIt)
{
	const auto left = node_mesh_at({ -6.f, 0.f, 0.f }, 1);
	node_mesh_at({ 6.f, 0.f, 0.f }, 2);
	const auto picked = edt::pick_nodes_in_box(reg, box_of({ -30.f, -30.f }, { 40.f, 90.f }));
	BOOST_REQUIRE(picked.has_value());
	BOOST_REQUIRE(picked->size() == 1u);
	BOOST_TEST(((*picked)[0].entity == left));
	BOOST_TEST(!edt::pick_nodes_in_box(reg, box_of({ 200.f, 0.f }, { 300.f, 50.f })).has_value());
}

BOOST_AUTO_TEST_CASE(ABox_SkipsAHiddenMesh_AndAHelperMesh)
{
	const auto shown = node_mesh_at({ -6.f, 0.f, 0.f }, 1);
	const auto hidden = node_mesh_at({ -6.f, 0.f, 1.f }, 2);
	reg.remove<scn::renderable>(hidden);
	const auto icon = node_mesh_at({ -6.f, 0.f, 2.f }, 3);
	reg.emplace<scn::spatial_layers>(icon, scn::spatial_layers{ scn::spatial_mask{ edt::k_editor_helper_layer } });
	const auto picked = edt::pick_nodes_in_box(reg, box_of({ 0.f, 0.f }, { 50.f, 50.f }));
	BOOST_REQUIRE(picked.has_value());
	BOOST_REQUIRE(picked->size() == 1u);
	BOOST_TEST(((*picked)[0].entity == shown));
}

BOOST_AUTO_TEST_CASE(TwoPartsOfOneNode_AreOneNode_AndAMeshWithoutANodeAbove_IsLeftOut)
{
	const auto root = reg.create();
	reg.emplace<scn::node_id_component>(root, scn::node_id_component{ { 4, 9 } });
	for (const float x : { -7.f, -5.f }) {
		const auto part = mesh_at({ x, 0.f, 0.f });
		reg.emplace<scn::parent_component>(part, scn::parent_component{ root });
	}
	mesh_at({ 6.f, 0.f, 0.f });
	const auto picked = edt::pick_nodes_in_box(reg, box_of({ 0.f, 0.f }, { 100.f, 50.f }));
	BOOST_REQUIRE(picked.has_value());
	BOOST_REQUIRE(picked->size() == 1u);
	BOOST_TEST(((*picked)[0].entity == root));
	BOOST_TEST(((*picked)[0].path == std::vector<std::uint64_t>{ 4, 9 }));
}

BOOST_AUTO_TEST_CASE(AnEntityInsideAPrefabInstance_ComesWithItsFullPath_NotTheInstanceRoots)
{
	const auto instance = reg.create();
	reg.emplace<scn::node_id_component>(instance, scn::node_id_component{ { 4, 9 } });
	const auto inner = mesh_at({ -6.f, 0.f, 0.f });
	reg.emplace<scn::node_id_component>(inner, scn::node_id_component{ { 4, 9, 77 } });
	reg.emplace<scn::parent_component>(inner, scn::parent_component{ instance });
	const auto picked = edt::pick_nodes_in_box(reg, box_of({ 0.f, 0.f }, { 50.f, 50.f }));
	BOOST_REQUIRE(picked.has_value());
	BOOST_REQUIRE(picked->size() == 1u);
	BOOST_TEST(((*picked)[0].entity == inner));
	BOOST_TEST(((*picked)[0].path == std::vector<std::uint64_t>{ 4, 9, 77 }));
}

BOOST_AUTO_TEST_CASE(ABoxWithNoAreaANonFiniteValueOrNoImage_GivesNoAnswer)
{
	node_mesh_at({ -6.f, 0.f, 0.f }, 1);
	BOOST_TEST(!edt::pick_nodes_in_box(reg, box_of({ 10.f, 10.f }, { 10.f, 40.f })).has_value());
	BOOST_TEST(!edt::pick_nodes_in_box(reg, box_of({ 10.f, 10.f }, { 40.f, 10.f })).has_value());
	BOOST_TEST(!edt::pick_nodes_in_box(reg, box_of({ std::nanf(""), 0.f }, { 50.f, 50.f })).has_value());
	edt::pick_box no_image = box_of({ 0.f, 0.f }, { 50.f, 50.f });
	no_image.image_size = { 0.f, 0.f };
	BOOST_TEST(!edt::pick_nodes_in_box(reg, no_image).has_value());
	edt::pick_box singular = box_of({ 0.f, 0.f }, { 50.f, 50.f });
	singular.projection = glm::mat4{ 0.f };
	BOOST_TEST(!edt::pick_nodes_in_box(reg, singular).has_value());
}

BOOST_AUTO_TEST_CASE(ARealBoxThatTouchesNothing_IsAnEmptyAnswer_NotNoAnswer)
{
	entt::registry nothing;
	const auto none = edt::pick_nodes_in_box(nothing, box_of({ 0.f, 0.f }, { 50.f, 50.f }));
	BOOST_REQUIRE(none.has_value());
	BOOST_TEST(none->empty());
}

BOOST_AUTO_TEST_CASE(ADragThatCameBackToItsStart_ClampsToNoArea_AndIsNoAnswer)
{
	node_mesh_at({ -6.f, 0.f, 0.f }, 1);
	BOOST_TEST(!edt::pick_nodes_in_box(reg, box_of({ 120.f, 20.f }, { 140.f, 40.f })).has_value());
	BOOST_TEST(!edt::pick_nodes_in_box(reg, box_of({ 100.f, 20.f }, { 100.f, 20.f })).has_value());
	BOOST_TEST(!edt::pick_nodes_in_box(reg, box_of({ 300.f, 20.f }, { 300.f, 20.f })).has_value());
}

BOOST_AUTO_TEST_SUITE_END()
