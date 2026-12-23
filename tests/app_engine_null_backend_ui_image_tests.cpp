#include <boost/test/unit_test.hpp>
#include "rnd_pipeline_call_fixture.hpp"
#include "ui_image_scene.hpp"
#include <snk/render/rnd_extractor_interface.h>
#include <snk/render/rnd_frame_assembler.h>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_spatial.h>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// The draws of the ui_images (#1636, US-67-H): one mesh and at most two materials however many elements, the clip rect of
// each view, the order of the tree.

namespace {

using namespace test_util;

constexpr unsigned int k_nine_slice_indices = 54;
constexpr glm::ivec4 k_view{ 0, 0, 200, 100 };

// Covers {0, 0}..{width, height} of the layout, one unit a pixel of `view`.
scn::camera_component& add_ui_camera(pipeline_call_fixture& fx, scn::world_context& world, const glm::ivec4& view, int layer = 0, glm::vec2 from = {})
{
	auto& reg = world.state();
	auto& cam = fx.add_camera(world, layer, view);
	cam.projection = scn::camera_projection::ortho;
	cam.ortho_size = static_cast<float>(view.w);
	const glm::vec3 centre{ from.x + static_cast<float>(view.z) * 0.5f, -(from.y + static_cast<float>(view.w) * 0.5f), 1.f };
	reg.get<scn::world_transform>(entt::to_entity(reg.storage<scn::camera_component>(), cam)).world = glm::translate(glm::mat4{ 1.f }, centre);
	return cam;
}

const recorded_pass& pass_of(const recorded_frame& frame, std::string_view name)
{
	const auto found = std::ranges::find(frame.passes, name, &recorded_pass::name);
	BOOST_REQUIRE_MESSAGE(found != frame.passes.end(), "no pass " << name);
	return *found;
}

bool defines(const recorded_draw& draw, std::string_view name)
{
	return std::ranges::find(draw.pipeline.shader.defines, name) != draw.pipeline.shader.defines.end();
}

// Where the draws of the last frame's first packet stand.
struct transform_probe final : rnd::extractor_interface
{
	std::vector<glm::mat4> seen;

	void extract(rnd::frame_context& context) override
	{
		seen.clear();
		for (const rnd::draw_call_t& draw : context.data.require<std::pmr::vector<rnd::render_packet_t>>().at(0).transparent_draws) {
			seen.push_back(draw.transform);
		}
	}
};

struct ui_image_fixture : pipeline_call_fixture
{
	ui_image_fixture() : world(add_world("ui")), ui(world.state()) {}

	scn::world_context& world;
	ui_elements ui;
};

}

BOOST_FIXTURE_TEST_SUITE(AppEngineNullBackendUiImageTests, ui_image_fixture)

BOOST_AUTO_TEST_CASE(a_hundred_panels_share_a_mesh_and_two_materials)
{
	add_ui_camera(*this, world, k_view);
	for (int i = 0; i < 100; ++i) {
		const float x = static_cast<float>(i);
		ui.add({ x, 0.f, x + 20.f, 20.f + x * 0.5f }, scn::ui_image{ .color = { x * 0.01f, 0.f, 0.f, 1.f }, .border = glm::vec4{ 2.f },
			.premultiplied = i % 2 == 1 });
	}
	const recorded_frame frame = capture_frame();
	const recorded_pass& pass = pass_of(frame, "transparent");
	BOOST_REQUIRE_EQUAL(pass.draws.size(), 100u);
	std::size_t premultiplied = 0;
	for (const recorded_draw& draw : pass.draws) {
		BOOST_TEST(draw.index_count == k_nine_slice_indices);
		BOOST_TEST((draw.geometry == pass.draws.front().geometry));
		BOOST_TEST(draw.pipeline.shader.vertex_title.starts_with("ui_image"));
		premultiplied += defines(draw, "PREMULTIPLIED_TEXTURE") ? 1u : 0u;
	}
	BOOST_TEST(premultiplied == 50u);
	BOOST_TEST(pass.bound_pipelines.size() == 2u);
}

BOOST_AUTO_TEST_CASE(each_view_clips_in_its_own_pixels)
{
	add_ui_camera(*this, world, k_view, 0);
	add_ui_camera(*this, world, k_view, 1, { 10.f, 5.f });
	ui.add({ 0.f, 0.f, 200.f, 100.f }, {}, scn::ui_clip_rect{ { 20.f, 10.f }, { 80.f, 40.f } });
	ui.add({ 0.f, 0.f, 200.f, 100.f }, {});
	// Outside its container, and in one with nothing left: not drawn.
	ui.add({ 0.f, 50.f, 200.f, 100.f }, {}, scn::ui_clip_rect{ { 20.f, 10.f }, { 80.f, 40.f } });
	ui.add({ 0.f, 0.f, 200.f, 100.f }, {}, scn::ui_clip_rect{ { 20.f, 40.f }, { 80.f, 40.f } });

	const recorded_frame frame = capture_frame();
	std::vector<glm::ivec4> scissors;
	for (const recorded_pass& pass : frame.passes) {
		if (pass.name != "transparent") continue;
		BOOST_REQUIRE_EQUAL(pass.draws.size(), 2u);
		for (const recorded_draw& draw : pass.draws) {
			BOOST_REQUIRE(draw.scissor.has_value());
			if (*draw.scissor != k_view) scissors.push_back(*draw.scissor);
		}
	}
	// From the bottom left: 10..40 from the top of 100 is 60..90.
	BOOST_REQUIRE_EQUAL(scissors.size(), 2u);
	BOOST_TEST((scissors[0] == glm::ivec4{ 20, 60, 60, 30 }));
	BOOST_TEST((scissors[1] == glm::ivec4{ 10, 65, 60, 30 }));
}

BOOST_AUTO_TEST_CASE(the_ui_pass_draws_the_tree_in_order_with_one_premultiplied_output)
{
	use_ui_pipeline(storage);
	add_ui_camera(*this, world, k_view);
	// The materials alternate, so an order by material would not be the tree's.
	const entt::entity first = ui.add({ 0.f, 0.f, 10.f, 10.f }, { .premultiplied = true });
	ui.add({ 0.f, 0.f, 20.f, 10.f }, {});
	ui.add({ 0.f, 0.f, 30.f, 10.f }, {}, {}, first);
	ui.add({ 0.f, 0.f, 40.f, 10.f }, { .premultiplied = true }, {}, first);

	const recorded_frame frame = capture_frame();
	const recorded_pass& pass = pass_of(frame, "ui");
	BOOST_REQUIRE_EQUAL(pass.draws.size(), 4u);
	std::vector<bool> premultiplied;
	for (const recorded_draw& draw : pass.draws) {
		premultiplied.push_back(defines(draw, "PREMULTIPLIED_TEXTURE"));
		BOOST_TEST(defines(draw, "UI_PASS"));
	}
	const std::vector<bool> expected{ true, false, true, false };
	BOOST_TEST(premultiplied == expected);
}

BOOST_AUTO_TEST_CASE(hidden_culled_and_empty_images_are_not_drawn)
{
	add_ui_camera(*this, world, k_view);
	auto& reg = world.state();
	const auto drawn = [&] {
		const recorded_frame frame = capture_frame();
		const auto pass = std::ranges::find(frame.passes, "transparent", &recorded_pass::name);
		return pass == frame.passes.end() ? std::size_t{ 0 } : pass->draws.size();
	};
	const entt::entity panel = ui.add({ 0.f, 0.f, 10.f, 10.f }, {});
	ui.add({ 0.f, 0.f, 0.f, 10.f }, {});
	BOOST_TEST(drawn() == 1u);

	scn::set_visible(reg, panel, false);
	BOOST_TEST(drawn() == 0u);
	scn::set_visible(reg, panel, true);
	BOOST_TEST(drawn() == 1u);

	const entt::entity camera = reg.view<scn::camera_component>().front();
	scn::camera_pipeline view;
	view.cull_mask = scn::spatial_mask::from_raw(4u);
	reg.emplace<scn::camera_pipeline>(camera, view);
	BOOST_TEST(drawn() == 0u);
	reg.emplace<scn::spatial_layers>(panel, scn::spatial_layers{ scn::spatial_mask::from_raw(6u) });
	BOOST_TEST(drawn() == 1u);
}

BOOST_AUTO_TEST_CASE(an_image_outside_a_layout_stands_where_its_node_does)
{
	add_camera(world, 0, k_view);
	auto& reg = world.state();
	const entt::entity sign = reg.create();
	reg.emplace<scn::ui_image>(sign, scn::ui_image{ .size = { 2.f, 1.f } });
	reg.emplace<scn::world_transform>(sign, scn::world_transform{ glm::translate(glm::mat4{ 1.f }, glm::vec3{ 0.f, 0.f, -5.f }) });
	const auto probe = std::make_shared<transform_probe>();
	storage.require<rnd::frame_assembler>().add_extractor(probe);
	const recorded_frame frame = capture_frame();
	BOOST_TEST(pass_of(frame, "transparent").draws.size() == 1u);
	BOOST_REQUIRE_EQUAL(probe->seen.size(), 1u);
	const glm::mat4 expected = glm::scale(glm::translate(glm::mat4{ 1.f }, glm::vec3{ 0.f, 0.f, -5.f }), glm::vec3{ 2.f, 1.f, 1.f });
	BOOST_TEST((probe->seen.front() == expected));

	// A laid element stands where its rect is, whatever its node's transform.
	reg.emplace<scn::ui_rect>(sign, scn::ui_rect{ { 30.f, 40.f }, { 130.f, 90.f } });
	capture_frame();
	BOOST_REQUIRE_EQUAL(probe->seen.size(), 1u);
	const glm::mat4 laid = glm::scale(glm::translate(glm::mat4{ 1.f }, glm::vec3{ 30.f, -40.f, 0.f }), glm::vec3{ 100.f, 50.f, 1.f });
	BOOST_TEST((probe->seen.front() == laid));
}

BOOST_AUTO_TEST_CASE(a_clip_moves_with_the_view_of_an_offset_camera)
{
	use_ui_pipeline(storage);
	add_ui_camera(*this, world, { 8, 12, 200, 100 });
	ui.add({ 0.f, 0.f, 200.f, 100.f }, {}, scn::ui_clip_rect{ { 20.f, 10.f }, { 80.f, 40.f } });
	const recorded_frame frame = capture_frame();
	const recorded_pass& pass = pass_of(frame, "ui");
	BOOST_REQUIRE_EQUAL(pass.draws.size(), 1u);
	BOOST_REQUIRE(pass.draws.front().scissor.has_value());
	BOOST_TEST((*pass.draws.front().scissor == glm::ivec4{ 28, 72, 60, 30 }));
}

BOOST_AUTO_TEST_CASE(a_mesh_is_under_the_image_of_its_node)
{
	use_ui_pipeline(storage);
	add_ui_camera(*this, world, k_view);
	auto& reg = world.state();
	const entt::entity node = ui.add({ 0.f, 0.f, 10.f, 10.f }, {});
	// The same queue and depth: the order of the packet alone would be the materials'.
	const auto material = make_material("under_an_image", scn::pass_queue::TRANSPARENT, "shaders/ui_image.shader.desc");
	reg.emplace<scn::name_component>(node, scn::name_component{ "mesh" });
	reg.emplace<scn::world_transform>(node);
	reg.emplace<scn::renderable>(node);
	reg.emplace<scn::geometry_component>(node, scn::geometry_component{ res::tag::make("shapes/box.geom.desc") });
	reg.emplace<scn::mesh_component>(node, scn::mesh_component{ scn::mesh_view{ 0, 24, 0, 36 } });
	reg.emplace<scn::material_desc_component>(node, scn::material_desc_component{ material, true });

	const recorded_frame frame = capture_frame();
	const recorded_pass& pass = pass_of(frame, "ui");
	BOOST_REQUIRE_EQUAL(pass.draws.size(), 2u);
	BOOST_TEST(pass.draws[0].index_count == 36u);
	BOOST_TEST(pass.draws[1].index_count == k_nine_slice_indices);
}

BOOST_AUTO_TEST_CASE(a_changed_or_repaired_engine_material_is_taken)
{
	auto& rs = storage.require<res::resource_system>();
	const res::tag tag{ "res://materials/ui_image.material.desc" };
	const auto store = [&](std::string_view text) {
		BOOST_REQUIRE(rs.store(tag, to_bytes(text)));
		rs.signal_changed(tag);
	};
	const auto material_with = [](std::string_view define) {
		return std::format(R"({{"__type":"material_desc","__version":3,"defines":["{}"],"samplers":["res://textures/white.txm.desc"],
			"shader":"res://shaders/ui_image.shader.desc","queue":"transparent","render_mode":"TRIANGLE"}})", define);
	};
	store("not a desc");
	add_ui_camera(*this, world, k_view);
	ui.add({ 0.f, 0.f, 10.f, 10.f }, {});
	const recorded_frame broken = capture_frame(4);
	BOOST_TEST(std::ranges::none_of(broken.passes, [](const recorded_pass& pass) { return pass.name == "transparent" && !pass.draws.empty(); }));

	const auto drawn_with = [&](std::string_view define) {
		const recorded_frame frame = capture_frame(4);
		const recorded_pass& pass = pass_of(frame, "transparent");
		BOOST_REQUIRE_EQUAL(pass.draws.size(), 1u);
		return defines(pass.draws.front(), define);
	};
	store(material_with("REPAIRED_1636"));
	BOOST_TEST(drawn_with("REPAIRED_1636"));
	store(material_with("CHANGED_1636"));
	BOOST_TEST(drawn_with("CHANGED_1636"));
	// A file broken while the engine runs: the last one that loaded draws.
	store("not a desc");
	BOOST_TEST(drawn_with("CHANGED_1636"));
}

BOOST_AUTO_TEST_SUITE_END()
