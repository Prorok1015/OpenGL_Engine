#include <boost/test/unit_test.hpp>
#include "rnd_pipeline_call_fixture.hpp"
#include "edt_camera_redirect.h"
#include <snk/render/rnd_compiled_pipeline.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/level/scn_view_problems.h>

#include <algorithm>
#include <cstring>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Cameras that draw into a render target a texture desc describes, several of them into one: an atlas (EPIC-85 section 3.1, #1624).

namespace
{
	namespace drv = rnd::driver;
	using namespace test_util;

	const res::tag k_atlas = res::tag::make("targets/atlas.desc");
	constexpr glm::ivec4 k_left{ 0, 0, 256, 256 };
	constexpr glm::ivec4 k_right{ 256, 0, 256, 256 };
	constexpr std::string_view k_clear_pass = "clear new render target";

	struct sized_target_fixture : pipeline_call_fixture
	{
		void store_target(glm::ivec2 size, std::string_view format = "RGBA8", std::string_view usage = R"(["color_target","sampled"])",
			std::uint32_t mip_levels = 1)
		{
			auto& resources = storage.require<res::resource_system>();
			BOOST_REQUIRE(resources.store(k_atlas, to_bytes(std::format(R"({{"__type":"texture_2d_desc","name":"atlas","header":{{"usage":{},)"
				R"("data":{{"extent":{{"width":{},"height":{}}},"format":"{}","mip_levels":{}}}}}}})", usage, size.x, size.y, format, mip_levels))));
			resources.signal_changed(k_atlas);
		}

		scn::world_context& add_view(std::string_view name, int layer, const glm::ivec4& viewport, const res::tag& target,
			scn::camera_clear clear = scn::camera_clear::all)
		{
			auto& world = add_world(name);
			add_camera(world, layer, viewport, target, clear);
			const res::tag box = res::tag::make("shapes/box.geom.desc");
			add_mesh(world, "opaque", box, 24, 36, make_material("opaque", scn::pass_queue::OPAQUE, "shaders/scene.shader.desc"));
			add_mesh(world, "transparent", box, 24, 36,
				make_material("transparent", scn::pass_queue::TRANSPARENT, "shaders/mix_opaque_trans_scene.shader.desc"));
			return world;
		}

		static std::vector<std::string> rows(const scn::world_context& world)
		{
			const auto* problems = world.state().ctx().find<scn::view_problems>();
			return problems ? problems->rows : std::vector<std::string>{};
		}

		static std::size_t views_of(const recorded_frame& frame)
		{
			return static_cast<std::size_t>(std::ranges::count(frame.passes, std::string{ "prepass" }, &recorded_pass::name));
		}
	};

	glm::vec2 input_size(const recorded_draw& quad)
	{
		glm::vec2 size{ -1.f };
		constexpr std::size_t offset = sizeof(glm::vec3);
		BOOST_REQUIRE(quad.geometry.small_vertices.size() >= offset + sizeof(size));
		std::memcpy(&size, quad.geometry.small_vertices.data() + offset, sizeof(size));
		return size;
	}

	glm::vec2 first_texel(const recorded_draw& quad)
	{
		glm::vec2 texel{ -1.f };
		constexpr std::size_t offset = sizeof(glm::vec3) * 2;
		BOOST_REQUIRE(quad.geometry.small_vertices.size() >= offset + sizeof(texel));
		std::memcpy(&texel, quad.geometry.small_vertices.data() + offset, sizeof(texel));
		return texel;
	}

	std::string copy_pass(std::string_view name, std::string_view from, std::string_view to)
	{
		return std::format(R"({{"name":"{}","primitive":"fullscreen","shader":{{"vertex":"engine://shaders/composition.vert",)"
			R"("fragment":"engine://shaders/composition.frag"}},"inputs":["{}","{}"],)"
			R"("targets":{{"color":[{{"name":"{}","load":"clear"}}]}}}})", name, from, from, to);
	}

	std::vector<const recorded_pass*> passes_named(const recorded_frame& frame, std::string_view name, std::size_t count)
	{
		std::vector<const recorded_pass*> found;
		for (const recorded_pass& pass : frame.passes) {
			if (pass.name == name) found.push_back(&pass);
		}
		BOOST_REQUIRE_EQUAL(found.size(), count);
		return found;
	}
}

BOOST_FIXTURE_TEST_SUITE(RndSizedTargetTests, sized_target_fixture)

BOOST_AUTO_TEST_CASE(TwoWorldsInOneTarget_EachDrawsAndClearsItsRectangleOnly)
{
	store_target({ 512, 256 });
	auto& left = add_view("left", 0, k_left, k_atlas);
	auto& right = add_view("right", 0, k_right, k_atlas);

	const recorded_frame frame = capture_frame(6);	// with no validation error
	BOOST_TEST(rows(left).empty());
	BOOST_TEST(rows(right).empty());
	BOOST_REQUIRE_EQUAL(views_of(frame), 2u);

	glm::ivec4 viewport{ 0 };
	std::vector<res::tag> depths;
	std::size_t resolves = 0;
	for (const recorded_pass& pass : frame.passes) {
		if (pass.name == "prepass") {
			viewport = depths.empty() ? k_left : k_right;
			BOOST_REQUIRE(pass.depth.has_value());
			depths.push_back(pass.depth->target);
			BOOST_CHECK((pass.depth->load == drv::load_op::clear));
		}
		BOOST_TEST_CONTEXT("pass " << pass.name << " of the view at " << viewport.x) {
			BOOST_CHECK(!pass.backbuffer);
			for (const recorded_color_attachment& color : pass.colors) {
				BOOST_CHECK((color.size == glm::ivec2{ 512, 256 }));
			}
			if (pass.depth) {
				BOOST_CHECK((pass.depth->size == glm::ivec2{ 512, 256 }));
			}
			const bool clears = std::ranges::any_of(pass.colors, [](const auto& color) { return color.load == drv::load_op::clear; })
				|| (pass.depth && pass.depth->load == drv::load_op::clear);
			if (clears) {
				BOOST_CHECK((pass.render_area == viewport));
			}
			for (const recorded_draw& draw : pass.draws) {
				BOOST_CHECK((draw.viewport == viewport));
			}
			if (pass.name == "compose") {
				++resolves;
				BOOST_REQUIRE_EQUAL(pass.draws.size(), 1u);
				BOOST_CHECK((first_texel(pass.draws[0]) == glm::vec2(viewport.x, viewport.y)));
			}
		}
	}
	BOOST_TEST(resolves == 2u);
	BOOST_REQUIRE_EQUAL(depths.size(), 2u);
	BOOST_CHECK(depths[0] == depths[1]);
}

// #2038: a shadow map is drawn at its own size and read whole, the camera's passes keep the camera's rectangle. The
// frame runs with the validation layer on: a depth target that a later pass reads has to be made as a sampled one.
BOOST_AUTO_TEST_CASE(AFixedDepthTarget_IsDrawnAtItsSize_ReadByALaterPass_AndTheViewKeepsItsOwn)
{
	const res::tag pipeline{ res::tag::memory, "fixture_pipelines/shadow.pipeline.desc" };
	auto& resources = storage.require<res::resource_system>();
	BOOST_REQUIRE(resources.store(pipeline, to_bytes(std::string{ R"({"__type":"pipeline_desc","__version":1,"targets":{)"
		R"("shadow":{"format":"D32F","size":"fixed","resolution":64,"sampler":{"filter":"linear","compare":true}},)"
		R"("depth":{"format":"D32","size":"view","camera":"depth_target"}},"passes":[)"
		R"({"name":"map","__parent":"engine://passes/depth_prepass.pass.desc","targets":{"depth":{"name":"shadow","load":"clear"}}},)"
		R"({"name":"prepass","__parent":"engine://passes/depth_prepass.pass.desc"},)"
		R"({"name":"read","primitive":"fullscreen","shader":{"vertex":"engine://shaders/composition.vert",)"
		R"("fragment":"engine://shaders/composition.frag"},"inputs":["shadow","depth"],)"
		R"("targets":{"color":[{"name":"view.color","load":"camera"}]}},)"
		R"({"name":"opaque","__parent":"engine://passes/opaque_screen.pass.desc","when":{"view":{"target_is_texture":false}}}]})" })));

	const glm::ivec4 rect{ 100, 50, 300, 200 };
	auto& world = add_view("shadowed", 0, rect, {});
	auto& reg = world.state();
	for (const entt::entity camera : reg.view<scn::camera_component>()) {
		reg.emplace<scn::camera_pipeline>(camera).pipeline = pipeline;
	}

	const recorded_frame frame = capture_frame(4);

	const auto pass_named = [&](std::string_view name) -> const recorded_pass& {
		const auto found = std::ranges::find(frame.passes, name, &recorded_pass::name);
		BOOST_REQUIRE_MESSAGE(found != frame.passes.end(), "no pass " << name);
		BOOST_REQUIRE(!found->draws.empty());
		return *found;
	};
	const glm::ivec4 map{ 0, 0, 64, 64 };
	BOOST_CHECK((pass_named("map").render_area == map));
	BOOST_CHECK((pass_named("map").draws[0].viewport == map));
	BOOST_CHECK((first_texel(pass_named("read").draws[0]) == glm::vec2(0.f)));
	BOOST_CHECK((pass_named("opaque").render_area == rect));
	BOOST_CHECK((pass_named("opaque").draws[0].viewport == rect));
}

// #2045: made for the view's rectangle, not for the texture two views share, with every side rounded up; the whole of it is
// drawn and read, and a pass back into the view keeps the view's place.
BOOST_AUTO_TEST_CASE(AScaledTarget_IsAPartOfTheViewsRectangle_DrawnWhole)
{
	store_target({ 512, 256 });
	const res::tag pipeline{ res::tag::memory, "fixture_pipelines/scaled.pipeline.desc" };
	BOOST_REQUIRE(storage.require<res::resource_system>().store(pipeline, to_bytes(std::format(
		R"({{"__type":"pipeline_desc","__version":1,"targets":{{"scene":{{"format":"RGBA16F","size":"view"}},)"
		R"("half":{{"format":"RGBA16F","size":"scaled","scale":0.5}},"small":{{"format":"RGBA16F","size":"scaled","scale":0.1,"of":"half"}}}},)"
		R"("passes":[{{"name":"scene","primitive":"clear","targets":{{"color":[{{"name":"scene","load":"clear"}}]}}}},{},{},{}]}})",
		copy_pass("down", "scene", "half"), copy_pass("further", "half", "small"), copy_pass("back", "small", "view.color")))));
	const glm::ivec4 left{ 0, 0, 200, 101 };
	const glm::ivec4 right{ 256, 10, 256, 200 };
	for (const auto& [name, rect] : { std::pair{ "left", left }, std::pair{ "right", right } }) {
		auto& reg = add_view(name, 0, rect, k_atlas).state();
		for (const entt::entity camera : reg.view<scn::camera_component>()) {
			reg.emplace<scn::camera_pipeline>(camera).pipeline = pipeline;
		}
	}

	const recorded_frame frame = capture_frame(4);

	struct expected { glm::ivec4 rect; glm::ivec2 half; glm::ivec2 small; };
	std::size_t views = 0;
	const auto down = passes_named(frame, "down", 2);
	const auto further = passes_named(frame, "further", 2);
	const auto back = passes_named(frame, "back", 2);
	for (const expected& each : { expected{ left, { 100, 51 }, { 10, 6 } }, expected{ right, { 128, 100 }, { 13, 10 } } }) {
		BOOST_TEST_CONTEXT("the view at " << each.rect.x) {
			const recorded_draw& halved = down[views]->draws.at(0);
			BOOST_CHECK((down[views]->colors.at(0).size == each.half));
			BOOST_CHECK((halved.viewport == glm::ivec4{ 0, 0, each.half }));
			BOOST_CHECK((first_texel(halved) == glm::vec2{ each.rect.x, each.rect.y }));
			BOOST_CHECK((input_size(halved) == glm::vec2{ each.rect.z, each.rect.w }));

			const recorded_draw& smaller = further[views]->draws.at(0);
			BOOST_CHECK((further[views]->colors.at(0).size == each.small));
			BOOST_CHECK((first_texel(smaller) == glm::vec2{ 0.f }));
			BOOST_CHECK((input_size(smaller) == glm::vec2{ each.half }));

			const recorded_draw& shown = back[views]->draws.at(0);
			BOOST_CHECK((shown.viewport == each.rect));
			BOOST_CHECK((input_size(shown) == glm::vec2{ each.small }));
		}
		++views;
	}
}

// #2045: the same rows for views of any height, but no more than the view has, and a chain that starts from them.
BOOST_AUTO_TEST_CASE(AFixedHeightTarget_HasItsRowsInEveryView_AndSoHaveThePartsOfIt)
{
	store_target({ 512, 256 });
	const res::tag pipeline{ res::tag::memory, "fixture_pipelines/rows.pipeline.desc" };
	BOOST_REQUIRE(storage.require<res::resource_system>().store(pipeline, to_bytes(std::format(
		R"({{"__type":"pipeline_desc","__version":1,"targets":{{"scene":{{"format":"RGBA16F","size":"view"}},)"
		R"("rows":{{"format":"RGBA16F","size":"fixed_height","height":40}},"half":{{"format":"RGBA16F","size":"scaled","scale":0.5,"of":"rows"}}}},)"
		R"("passes":[{{"name":"scene","primitive":"clear","targets":{{"color":[{{"name":"scene","load":"clear"}}]}}}},{},{},{}]}})",
		copy_pass("down", "scene", "rows"), copy_pass("further", "rows", "half"), copy_pass("back", "half", "view.color")))));
	struct expected { std::string_view name; glm::ivec4 rect; glm::ivec2 rows; glm::ivec2 half; };
	const std::vector<expected> views{ { "low", { 0, 0, 200, 101 }, { 80, 40 }, { 40, 20 } },
		{ "high", { 256, 10, 256, 200 }, { 52, 40 }, { 26, 20 } }, { "lower_than_the_target", { 0, 110, 100, 30 }, { 100, 30 }, { 50, 15 } } };
	for (const expected& each : views) {
		auto& reg = add_view(each.name, 0, each.rect, k_atlas).state();
		for (const entt::entity camera : reg.view<scn::camera_component>()) {
			reg.emplace<scn::camera_pipeline>(camera).pipeline = pipeline;
		}
	}

	const recorded_frame frame = capture_frame(4);

	const auto down = passes_named(frame, "down", views.size());
	const auto further = passes_named(frame, "further", views.size());
	for (std::size_t i = 0; i < views.size(); ++i) {
		BOOST_TEST_CONTEXT(views[i].name) {
			const recorded_draw& first = down[i]->draws.at(0);
			BOOST_CHECK((down[i]->colors.at(0).size == views[i].rows));
			BOOST_CHECK((first.viewport == glm::ivec4{ 0, 0, views[i].rows }));
			BOOST_CHECK((input_size(first) == glm::vec2{ views[i].rect.z, views[i].rect.w }));
			BOOST_CHECK((further[i]->colors.at(0).size == views[i].half));
			BOOST_CHECK((input_size(further[i]->draws.at(0)) == glm::vec2{ views[i].rows }));
		}
	}
}

// The frame runs with the validation layer on: the map is bound in set 0 of the passes that read it, and not in the one
// that draws it.
BOOST_AUTO_TEST_CASE(TheDefaultPipeline_DrawsAShadowMapOnlyForALightThatCasts)
{
	auto& world = add_view("lit", 0, { 0, 0, 300, 200 }, {});
	auto& reg = world.state();
	const entt::entity light = reg.create();
	auto& sun = reg.emplace<scn::directional_light>(light);
	sun.direction = { 0.f, -1.f, -1.f, 0.f };
	const auto shadow_passes = [](const recorded_frame& frame) {
		return std::ranges::count(frame.passes, std::string{ "shadow_map" }, &recorded_pass::name);
	};
	BOOST_TEST(shadow_passes(capture_frame(4)) == 0);

	reg.get<scn::directional_light>(light).cast_shadows = true;
	const recorded_frame lit = capture_frame(4);

	BOOST_TEST_REQUIRE(shadow_passes(lit) == 1);
	const auto map = std::ranges::find(lit.passes, std::string{ "shadow_map" }, &recorded_pass::name);
	BOOST_TEST(!map->draws.empty());
	BOOST_REQUIRE(map->depth.has_value());
	const std::string map_name{ map->depth->target.view() };

	// How many passes of each name read the map.
	const auto readers = [&](const recorded_frame& frame, std::string_view name) {
		return std::ranges::count_if(frame.passes, [&](const recorded_pass& pass) {
			return pass.name == name && std::ranges::find(pass.bound_textures, map_name) != pass.bound_textures.end();
		});
	};
	BOOST_TEST(readers(lit, "opaque_screen") == 1);
	BOOST_TEST(readers(lit, "transparent") == 1);
	BOOST_TEST(readers(lit, "shadow_map") == 0);
	BOOST_TEST(readers(lit, "prepass") == 0);

	add_camera(world, 1, { 300, 0, 300, 200 }, {}, scn::camera_clear::all);
	const recorded_frame two = capture_frame(4);
	BOOST_TEST(shadow_passes(two) == 2);
	BOOST_TEST(readers(two, "opaque_screen") == 2);
	BOOST_TEST(readers(two, "transparent") == 2);
	BOOST_TEST(readers(two, "shadow_map") == 0);

	reg.get<scn::directional_light>(light).cast_shadows = false;
	const recorded_frame dark = capture_frame(4);
	BOOST_TEST(shadow_passes(dark) == 0);
	BOOST_TEST(readers(dark, "opaque_screen") == 0);
	BOOST_TEST(readers(dark, "transparent") == 0);
}

BOOST_AUTO_TEST_CASE(ATargetIsClearedOnceWhenItIsMade_AndKeptAfter)
{
	store_target({ 512, 256 });
	add_view("left", 0, k_left, k_atlas);
	std::size_t cleared = 0;
	for (int i = 0; i < 10; ++i) {
		const recorded_frame frame = capture_frame(0);
		cleared += static_cast<std::size_t>(std::ranges::count(frame.passes, std::string{ k_clear_pass }, &recorded_pass::name));
	}
	BOOST_TEST(cleared == 1u);

	const auto& textures = storage.require<rnd::render_system>().get_texture_manager();
	const std::uint64_t generation = textures.generation();
	capture_frame(3);
	BOOST_TEST(textures.generation() == generation);
}

// #1626: the levels are made from the picture of every view of the target.
BOOST_AUTO_TEST_CASE(TheMipsOfATarget_AreBuiltOnceAFrame_AfterItsLastView)
{
	constexpr std::uint32_t more_than_the_chain = 99;
	store_target({ 512, 256 }, "RGBA8", R"(["color_target","sampled"])", more_than_the_chain);
	add_view("left", 0, k_left, k_atlas);
	auto& right = add_view("right", 1, k_right, k_atlas);
	add_view("other", 2, k_left, res::tag(res::tag::memory, "__other_rt"));

	const recorded_frame frame = capture_frame(6);
	const auto& textures = storage.require<rnd::render_system>().get_texture_manager();
	const rnd::texture_id atlas = textures.id_of(k_atlas);
	BOOST_TEST(textures.info(atlas).data.mip_levels == 10u);
	BOOST_TEST(views_of(frame) == 3u);
	BOOST_REQUIRE_EQUAL(frame.mipmaps.size(), 1u);
	// The recorder is under the validating driver, which has handles of its own.
	BOOST_CHECK(frame.mipmaps[0].texture == validating_driver()->inner_handle(textures.binding(atlas).handle));
	std::vector<std::size_t> views;
	for (std::size_t i = 0; i < frame.passes.size(); ++i) {
		if (frame.passes[i].name == "prepass") views.push_back(i);
	}
	BOOST_TEST(frame.mipmaps[0].passes_before == views.at(2));

	right.set_extract(false);
	BOOST_TEST(capture_frame().mipmaps.size() == 1u);
	storage.require<scn::context_manager>().for_each([](scn::world_context& world) { world.set_extract(false); });
	BOOST_TEST(capture_frame().mipmaps.empty());
}

BOOST_AUTO_TEST_CASE(TheMipsOfATarget_CountInItsBytes)
{
	store_target({ 512, 256 });
	add_view("left", 0, k_left, k_atlas);
	capture_frame(6);
	const auto& textures = storage.require<rnd::render_system>().get_texture_manager();
	const std::uint64_t flat = textures.stats().bytes;
	store_target({ 512, 256 }, "RGBA8", R"(["color_target","sampled"])", 2);
	capture_frame(6);
	BOOST_TEST(textures.stats().bytes == flat + 256u * 128u * 4u);
}

BOOST_AUTO_TEST_CASE(ViewsThatDrewNothing_LeaveTheMipsAsTheyWere)
{
	store_target({ 512, 256 }, "RGBA8", R"(["color_target","sampled"])", 2);
	add_view("left", 0, k_left, k_atlas);
	BOOST_TEST(capture_frame(6).mipmaps.size() == 1u);

	rnd::compiled_pipeline broken;
	broken.problems.emplace_back();
	BOOST_TEST(!storage.require<rnd::render_system>().set_pipeline(broken).empty());
	const recorded_frame frame = capture_frame();
	BOOST_TEST(views_of(frame) == 0u);
	BOOST_TEST(frame.mipmaps.empty());
}

BOOST_AUTO_TEST_CASE(ANewTargetWithMips_HasThemFromItsClearOn)
{
	store_target({ 512, 256 }, "RGBA8", R"(["color_target","sampled"])", 2);
	add_view("left", 0, k_left, k_atlas);
	for (int i = 0; i < 10; ++i) {
		const recorded_frame frame = capture_frame(0);
		const auto cleared = std::ranges::find(frame.passes, std::string{ k_clear_pass }, &recorded_pass::name);
		if (cleared == frame.passes.end()) continue;
		BOOST_REQUIRE(!frame.mipmaps.empty());
		BOOST_TEST(frame.mipmaps[0].passes_before == static_cast<std::size_t>(cleared - frame.passes.begin()) + 1);
		return;
	}
	BOOST_ERROR("the target was not made");
}

BOOST_AUTO_TEST_CASE(ATargetOfOneLevel_OrWithoutADesc_GetsNoMips)
{
	store_target({ 512, 256 });
	add_view("described", 0, k_left, k_atlas);
	add_view("plain", 1, k_left, res::tag(res::tag::memory, "__plain_rt"));
	const recorded_frame frame = capture_frame(6);
	BOOST_TEST(views_of(frame) == 2u);
	BOOST_TEST(frame.mipmaps.empty());
}

BOOST_AUTO_TEST_CASE(ANewSizeInTheFile_MakesTheTargetAgain)
{
	store_target({ 512, 256 });
	add_view("left", 0, k_left, k_atlas);
	BOOST_REQUIRE_EQUAL(views_of(capture_frame(6)), 1u);
	const auto& textures = storage.require<rnd::render_system>().get_texture_manager();
	const rnd::texture_id id = textures.id_of(k_atlas);
	BOOST_TEST(textures.info(id).data.extent.width == 512u);

	store_target({ 1024, 512 });
	BOOST_TEST(views_of(capture_frame(6)) == 1u);
	BOOST_TEST(textures.info(id).data.extent.width == 1024u);
	BOOST_TEST(textures.info(id).data.extent.height == 512u);
}

BOOST_AUTO_TEST_CASE(ADescThatIsNoTarget_LeavesTheCameraOutUntilTheFileIsRight)
{
	struct bad_desc { std::string_view what; glm::ivec2 size; std::string_view format; std::string_view usage; };
	const bad_desc cases[]{
		{ "a depth format", { 512, 256 }, "D32", R"(["color_target","sampled"])" },
		{ "not sampled", { 512, 256 }, "RGBA8", R"(["color_target"])" },
		{ "no size", { 0, 256 }, "RGBA8", R"(["color_target","sampled"])" },
	};
	auto& world = add_view("left", 0, k_left, k_atlas);
	for (const bad_desc& bad : cases) {
		BOOST_TEST_CONTEXT(bad.what) {
			store_target(bad.size, bad.format, bad.usage);
			BOOST_TEST(views_of(capture_frame(6)) == 0u);
			BOOST_TEST(rows(world).size() == 1u);
			const auto& textures = storage.require<rnd::render_system>().get_texture_manager();
			BOOST_TEST(textures.has_failed(textures.id_of(k_atlas)));
		}
	}

	store_target({ 512, 256 });
	BOOST_TEST(views_of(capture_frame(6)) == 1u);
	BOOST_TEST(rows(world).empty());
}

BOOST_AUTO_TEST_CASE(AMissingDescAndAViewportOutsideTheTarget_AreProblems)
{
	auto& world = add_view("right", 0, k_right, k_atlas);
	BOOST_TEST(views_of(capture_frame(6)) == 0u);
	BOOST_TEST(rows(world).size() == 1u);

	auto& reg = world.state();
	const entt::entity camera = reg.view<scn::camera_component>().front();
	const entt::entity monitor = reg.create();
	reg.emplace<scn::name_component>(monitor, scn::name_component{ "monitor" });
	reg.emplace<scn::name_component>(camera, scn::name_component{ "eye" });
	reg.emplace<scn::parent_component>(camera, scn::parent_component{ monitor });
	store_target({ 511, 256 });
	BOOST_TEST(views_of(capture_frame(6)) == 0u);
	BOOST_REQUIRE_EQUAL(rows(world).size(), 1u);
	for (const std::string_view part : { std::string_view{ "monitor/eye" }, k_atlas.view(), std::string_view{ "{256, 0, 256, 256}" }, std::string_view{ "511x256" } }) {
		BOOST_TEST_CONTEXT(part) {
			BOOST_TEST(rows(world)[0].find(part) != std::string::npos);
		}
	}
}

BOOST_AUTO_TEST_CASE(AViewportThatEndsAtTheEdgeOfTheTarget_IsDrawn)
{
	auto& world = add_view("right", 0, k_right, k_atlas);
	store_target({ 512, 256 });
	BOOST_TEST(views_of(capture_frame(6)) == 1u);
	BOOST_TEST(rows(world).empty());
}

// A desc describes a colour target: as a depth or an OIT target it would be a validation error in every frame.
BOOST_AUTO_TEST_CASE(ACamerasOwnDepthOrOitTarget_MayNotNameADesc)
{
	store_target({ 512, 256 });
	auto& atlas = add_view("atlas", 0, k_left, k_atlas);
	auto& texture = add_view("texture", 1, k_left, res::tag(res::tag::memory, "__own_targets_rt"));
	auto& window = add_view("window", 2, k_left, {});
	const auto camera_of = [](scn::world_context& world) -> scn::camera_component& {
		auto& reg = world.state();
		return reg.get<scn::camera_component>(reg.view<scn::camera_component>().front());
	};
	camera_of(texture).depth_target = k_atlas;
	camera_of(window).tp_accum_target = k_atlas;

	BOOST_TEST(views_of(capture_frame(6)) == 1u);	// with no validation error
	BOOST_TEST(rows(atlas).empty());
	BOOST_REQUIRE_EQUAL(rows(texture).size(), 1u);
	BOOST_TEST(rows(texture)[0].find("depth_target") != std::string::npos);
	BOOST_REQUIRE_EQUAL(rows(window).size(), 1u);
	BOOST_TEST(rows(window)[0].find("tp_accum_target") != std::string::npos);

	camera_of(texture).depth_target = res::tag{};
	camera_of(window).tp_accum_target = res::tag{};
	BOOST_TEST(views_of(capture_frame()) == 3u);
	BOOST_TEST(rows(texture).empty());
	BOOST_TEST(rows(window).empty());
}

BOOST_AUTO_TEST_CASE(ADescribedTarget_IsNotGivenForAUsageItLacks)
{
	store_target({ 512, 256 });
	add_view("atlas", 0, k_left, k_atlas);
	capture_frame(6);
	auto& textures = storage.require<rnd::render_system>().get_texture_manager();
	using usage = drv::texture_usage;
	const auto ensure = [&](drv::texture_header::TYPE format, usage wanted) {
		return rnd::render_targets::ensure(textures, k_atlas, { 64, 64 }, format, wanted);
	};
	BOOST_CHECK(!ensure(drv::texture_header::TYPE::D32, usage::depth_target));
	BOOST_CHECK(ensure(drv::texture_header::TYPE::RGBA8, usage::color_target | usage::sampled) == textures.binding(textures.id_of(k_atlas)).handle);
	BOOST_TEST(textures.info(textures.id_of(k_atlas)).data.extent.width == 512u);
}

// Without a desc the target is as large as its view: views of one rectangle are layers, the first of others is drawn.
BOOST_AUTO_TEST_CASE(ATargetWithoutADesc_IsSharedByViewsOfOneViewport)
{
	const res::tag shared(res::tag::memory, "__shared_rt");
	auto& below = add_view("below", 0, k_left, shared);
	auto& layer = add_view("layer", 1, k_left, shared, scn::camera_clear::depth);
	auto& beside = add_view("beside", 2, k_right, shared);

	BOOST_TEST(views_of(capture_frame()) == 2u);
	BOOST_TEST(rows(below).empty());
	BOOST_TEST(rows(layer).empty());
	BOOST_TEST(rows(beside).size() == 1u);
}

// The editor turns the window's cameras into texture cameras: a split screen keeps both halves, each in a target of its own.
BOOST_AUTO_TEST_CASE(ASplitScreenRedirectedByTheEditor_DrawsBothHalves)
{
	auto& left = add_view("left", 0, k_left, {});
	auto& right = add_view("right", 0, k_right, {});
	edt::camera_redirector redirector;
	redirector.begin_frame();
	BOOST_TEST(redirector.redirect(left.state(), "level") == 1u);
	BOOST_TEST(redirector.redirect(right.state(), "level") == 1u);

	BOOST_TEST(views_of(capture_frame()) == 2u);
	BOOST_TEST(rows(left).empty());
	BOOST_TEST(rows(right).empty());
}

BOOST_AUTO_TEST_SUITE_END()

// One engine per case, so without the suite's fixture.
BOOST_AUTO_TEST_SUITE(RndSharedTargetTests)

BOOST_AUTO_TEST_CASE(OverlappingViewports_AreAProblemOnOneLayerWithFullClearsOnly)
{
	struct above_case { std::string_view what; int layer; scn::camera_clear clear; std::size_t rows; };
	const above_case cases[]{
		{ "the same layer, both clear", 0, scn::camera_clear::all, 1u },
		{ "a higher layer", 1, scn::camera_clear::all, 0u },
		{ "the colour is kept", 0, scn::camera_clear::depth, 0u },
	};
	for (const above_case& c : cases) {
		BOOST_TEST_CONTEXT(c.what) {
			sized_target_fixture fx;
			fx.store_target({ 512, 256 });
			fx.add_view("below", 0, k_left, k_atlas);
			auto& above = fx.add_view("above", c.layer, { 128, 0, 256, 256 }, k_atlas, c.clear);
			BOOST_TEST(sized_target_fixture::views_of(fx.capture_frame(6)) == 2u);
			BOOST_TEST(sized_target_fixture::rows(above).size() == c.rows);
		}
	}
}

BOOST_AUTO_TEST_SUITE_END()
