#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "edt_light_shapes.h"
#include "edt_scene_document.h"
#include "edt_scene_editor.h"
#include <snk/editor/edt_editor_services.h>
#include <glm/gtc/matrix_transform.hpp>
#include <cmath>
#include <memory>
#include <vector>

// #2043: the outlines and handles of the lights in the Scene view, and the write of a drag.

namespace {

namespace shapes = edt::light_shapes;

// A ray from the eye through `point`.
scn::ray through(const glm::vec3& eye, const glm::vec3& point)
{
	return { eye, point - eye };
}

struct light_fixture : test_util::scene_env
{
	light_fixture()
	{
		auto rig = put("lamp.prefab.desc", R"({"__type":"prefab_desc","__version":5,"children":[
			{"__id":"00000000000000a1","name":"bulb","components":{"light":{"__type":"spot_light_desc","__version":1,"range":4}}}]})");
		load<scn::prefab_desc>(rig);
		state.world_descs.emplace_back();
		state.world_names.push_back("w");
		world().deserialize(*descs, parse_migrated(R"({"__type":"prefab_desc","__version":5,"children":[
			{"__id":"00000000000000b1","name":"own","components":{"light":{"__type":"point_light_desc","__version":1,"range":3}}},
			{"__id":"00000000000000c1","name":"instance","components":{"model":"memory://t/lamp.prefab.desc"}}]})"));
		pump();
		services.base_descs = descs.get();
		services.base_assembler = assembler.get();
		editor = std::make_unique<edt::scene_editor>(state, services);
	}

	scn::world_desc& world() { return state.world_descs[0]; }

	edt::editor_services services;
	edt::scene_document state;
	std::unique_ptr<edt::scene_editor> editor;
};

}

BOOST_AUTO_TEST_SUITE(EdtLightGizmoTests)

BOOST_AUTO_TEST_CASE(ADragOfARadiusOrARange_IsWhereTheMousePoints_AndKeepsItsLimits)
{
	const glm::vec3 eye{ 0, 0, 10 };
	const auto radius = shapes::dragged_radius(through(eye, { 3, 4, 0 }), glm::vec3{ 0 }, { 0, 0, -1 });
	BOOST_REQUIRE(radius);
	BOOST_TEST(std::abs(*radius - 5.f) < 1e-4f);

	const auto range = shapes::dragged_range(through(eye, { 0, -7, 0 }), glm::vec3{ 0 }, { 0, -1, 0 });
	BOOST_REQUIRE(range);
	BOOST_TEST(std::abs(*range - 7.f) < 1e-4f);
	// Past the apex, and along the axis.
	BOOST_TEST(*shapes::dragged_range(through(eye, { 0, 3, 0 }), glm::vec3{ 0 }, { 0, -1, 0 }) == shapes::k_min_range);
	BOOST_TEST(!shapes::dragged_range({ { 0, 5, 0 }, { 0, -1, 0 } }, glm::vec3{ 0 }, { 0, -1, 0 }).has_value());
}

BOOST_AUTO_TEST_CASE(ADragOfAnAngle_GivesTheAngleOfTheHandleItStartedFrom)
{
	const glm::vec3 apex{ 1, 2, 3 }, axis{ 0, -1, 0 }, eye{ 1, 1, 12 };
	const glm::vec3 side = shapes::side_of(axis, eye - apex, { 1, 0, 0 });
	BOOST_TEST(std::abs(glm::dot(side, axis)) < 1e-5f);
	for (const float angle : { 5.f, 30.f, 80.f }) {
		for (const float signed_angle : { angle, -angle }) {
			const glm::vec3 knob = shapes::cone_point(apex, axis, side, 6.f, signed_angle);
			const auto dragged = shapes::dragged_angle(through(eye, knob), apex, axis, side);
			BOOST_REQUIRE(dragged);
			BOOST_TEST(std::abs(*dragged - angle) < 0.01f);
		}
	}
	// Behind the apex: no wider than the shader takes.
	BOOST_TEST(*shapes::dragged_angle(through(eye, apex + glm::vec3{ 1, 3, 0 }), apex, axis, side) == shapes::k_max_angle);
}

BOOST_FIXTURE_TEST_CASE(AChangeOfALight_IsWrittenToItsComponent_OrAsAnOverrideOfTheInstance, light_fixture)
{
	const std::uint64_t before = state.desc_generation;
	BOOST_TEST(editor->on_light_changed({ { 0xb1ull }, 8.f, std::nullopt, std::nullopt }));
	BOOST_TEST(state.desc_generation != before);
	const auto& own = world().get_root().children[0].components.at("light").overrides;
	BOOST_TEST(own.at("range").to_number<double>() == 8.0);
	BOOST_TEST(!own.contains("outer_angle"));

	BOOST_TEST(editor->on_light_changed({ { 0xc1ull, 0xa1ull }, std::nullopt, std::nullopt, 45.f }));
	const auto& records = world().get_root().children[1].overrides;
	BOOST_REQUIRE_EQUAL(records.size(), 1u);
	BOOST_TEST(records[0].component == "light");
	BOOST_TEST(records[0].path.empty());
	const auto& changed = records[0].value.as_object();
	BOOST_REQUIRE_EQUAL(changed.size(), 1u);
	BOOST_TEST(changed.at("outer_angle").to_number<double>() == 45.0);

	BOOST_TEST(!editor->on_light_changed({ { 0xdeadull }, 1.f, std::nullopt, std::nullopt }));
}

BOOST_AUTO_TEST_SUITE_END()
