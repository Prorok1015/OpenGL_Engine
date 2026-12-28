#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "edt_light_shapes.h"
#include "edt_scene_document.h"
#include "edt_scene_editor.h"
#include "edt_viewport_lights.h"
#include <snk/editor/edt_editor_services.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/scn_local_lights.h>
#include <snk/scene/scn_model.h>
#include <entt/entity/registry.hpp>
#include <imgui.h>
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

// A camera ten metres in front of the origin, drawing over the whole of an 800 x 600 window.
struct icon_fixture
{
	icon_fixture()
	{
		context = ImGui::CreateContext();
		ImGuiIO& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.DisplaySize = ImVec2(800.f, 600.f);
		unsigned char* pixels = nullptr;
		int width = 0, height = 0;
		io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
	}

	~icon_fixture() { ImGui::DestroyContext(context); }

	template<class Light>
	entt::entity add(std::uint64_t id, const glm::vec3& at)
	{
		const entt::entity entity = world.create();
		world.emplace<Light>(entity);
		world.emplace<scn::world_transform>(entity, glm::translate(glm::mat4(1.f), at));
		world.emplace<scn::node_id_component>(entity, std::vector<std::uint64_t>{ id });
		return entity;
	}

	std::optional<std::vector<std::uint64_t>> frame(entt::entity primary)
	{
		std::optional<std::vector<std::uint64_t>> clicked;
		ImGui::NewFrame();
		ImGui::SetNextWindowPos(ImVec2(0.f, 0.f));
		ImGui::SetNextWindowSize(ImVec2(800.f, 600.f));
		if (ImGui::Begin("view", nullptr, ImGuiWindowFlags_NoDecoration)) {
			clicked = lights.draw({ world, primary, true, view, projection, { 0.f, 0.f }, { 800.f, 600.f }, colors }, {}, {});
		}
		ImGui::End();
		ImGui::EndFrame();
		return clicked;
	}

	std::optional<std::vector<std::uint64_t>> click(const glm::vec3& point, entt::entity primary = entt::null)
	{
		const glm::vec4 clip = projection * view * glm::vec4(point, 1.f);
		ImGui::GetIO().AddMousePosEvent((clip.x / clip.w + 1.f) * 400.f, (1.f - clip.y / clip.w) * 300.f);
		frame(primary);
		frame(primary);
		ImGui::GetIO().AddMouseButtonEvent(0, true);
		std::optional<std::vector<std::uint64_t>> clicked = frame(primary);
		ImGui::GetIO().AddMouseButtonEvent(0, false);
		frame(primary);
		return clicked;
	}

	entt::registry world;
	edt::viewport_lights lights;
	gui::theme_semantic_colors colors;
	const glm::mat4 view = glm::lookAt(glm::vec3{ 0, 0, 10 }, glm::vec3{ 0 }, glm::vec3{ 0, 1, 0 });
	const glm::mat4 projection = glm::perspective(glm::radians(60.f), 800.f / 600.f, 0.1f, 100.f);
	ImGuiContext* context = nullptr;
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

BOOST_FIXTURE_TEST_CASE(ANewNode_IsNamedInWords_AndNumberedFromTheSecond, light_fixture)
{
	editor->create_entity("point_light_desc");
	editor->create_entity("point_light_desc");
	const auto& children = world().get_root().children;
	BOOST_REQUIRE_EQUAL(children.size(), 4u);
	BOOST_TEST(children[2].name == "Point light");
	BOOST_TEST(children[3].name == "Point light 2");
	BOOST_TEST(children[3].components.contains("point_light_desc"));
}

BOOST_FIXTURE_TEST_CASE(ANewNode_GoesWhereTheViewSays_ButASunDoesNot, light_fixture)
{
	editor->placement = [] { return std::optional<glm::vec3>{ glm::vec3{ 1.f, 2.f, 3.f } }; };
	editor->create_entity("point_light_desc");
	editor->create_entity("directional_light_desc");
	const auto& children = world().get_root().children;
	BOOST_REQUIRE_EQUAL(children.size(), 4u);
	BOOST_TEST(children[2].has_transform);
	BOOST_TEST((children[2].position == glm::vec3{ 1.f, 2.f, 3.f }));
	BOOST_TEST(!children[3].has_transform);

	editor->move_node(children[2].node_id, { 4.f, 5.f, 6.f });
	BOOST_TEST((world().get_root().children[2].position == glm::vec3{ 4.f, 5.f, 6.f }));
}

BOOST_AUTO_TEST_CASE(APlacedInstance_KeepsTheTurnAndTheSizeOfThePrefabsRoot)
{
	edt::scene_editor::prefab_node root;
	root.position = { 9.f, 9.f, 9.f };
	root.rotation = { 0.f, 1.f, 0.f };
	root.scale = { 0.5f, 0.5f, 0.5f };
	edt::scene_editor::prefab_node node;
	edt::scene_editor::place_node(node, { 1.f, 0.f, -2.f }, &root);
	BOOST_TEST(node.has_transform);
	BOOST_TEST((node.position == glm::vec3{ 1.f, 0.f, -2.f }));
	BOOST_TEST((node.rotation == root.rotation));
	BOOST_TEST((node.scale == root.scale));
}

BOOST_FIXTURE_TEST_CASE(AClickOnTheIconOfALight_NamesItsNode, icon_fixture)
{
	const entt::entity point = add<scn::point_light>(0xa1, { -2, 0, 0 });
	add<scn::spot_light>(0xa2, { 2, 0, 0 });
	add<scn::directional_light>(0xa3, { 0, 2, 0 });

	BOOST_CHECK(click({ -2, 0, 0 }) == (std::vector<std::uint64_t>{ 0xa1 }));
	BOOST_CHECK(click({ 2, 0, 0 }) == (std::vector<std::uint64_t>{ 0xa2 }));
	BOOST_CHECK(!click({ 0, -2, 0 }).has_value());
	// A directional light is marked only while selected, and the selected node has its transform gizmo there.
	BOOST_CHECK(!click({ 0, 2, 0 }).has_value());
	BOOST_CHECK(!click({ -2, 0, 0 }, point).has_value());
}

BOOST_AUTO_TEST_SUITE_END()
