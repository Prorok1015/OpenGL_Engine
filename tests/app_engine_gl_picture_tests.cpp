#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include <snk/driver/rnd_driver_interface.h>
#include <snk/render/rnd_compiled_pipeline.h>
#include <snk/render/rnd_extractor_interface.h>
#include <snk/render/rnd_frame_assembler.h>
#include <snk/render/rnd_material_desc.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/scene/level/scn_world_display.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_model.h>
#include <snk/window/wnd_window_system.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <format>
#include <functional>
#include <memory>
#include <memory_resource>
#include <string>
#include <string_view>
#include <vector>

// The engine's shaders on a real GL driver, checked by the colours of the picture (#1623). The null backend runs no GLSL, so
// a uv rect with its offset and scale swapped would pass everywhere else. Needs a display with GL 4.5, so it is off by
// default: CI runs it by name under Xvfb and Mesa's software renderer (job Linux Clang Debug).

namespace {

namespace tt = boost::unit_test;
using color = std::array<int, 3>;

constexpr int k_side = 128;
constexpr int k_cells = 4;
constexpr int k_cell_pixels = 16;

// An atlas of 4x4 cells: red grows with the column, green with the row, blue names the atlas.
color cell_color(int column, int row, int blue)
{
	return { 40 + column * 60, 40 + row * 60, blue };
}

struct gl_picture_fixture : test_util::null_engine_fixture
{
	using quad_edit = std::function<void(rnd::per_draw_params&)>;

	struct per_draw_extractor final : rnd::extractor_interface
	{
		struct edit
		{
			glm::vec3 position;
			quad_edit apply;
		};
		std::vector<edit> edits;

		void extract(rnd::frame_context& context) override
		{
			for (rnd::render_packet_t& packet : context.data.require<std::pmr::vector<rnd::render_packet_t>>()) {
				for (rnd::draw_call_t& draw : packet.opaque_draws) {
					for (const edit& wanted : edits) {
						if (glm::vec3{ draw.transform[3] } != wanted.position) continue;
						rnd::per_draw_params own;
						wanted.apply(own);
						draw.per_draw.index = static_cast<std::uint32_t>(packet.per_draw.size());
						packet.per_draw.push_back(own);
					}
				}
			}
		}
	};

	gl_picture_fixture() : null_engine_fixture(true, {}, {}, test_util::fixture_window::real)
	{
		const auto window = storage.require<wnd::window_system>().get_active_window();
		BOOST_REQUIRE_MESSAGE(window && window->gl_surface_ptr(), "no window with a GL surface: run under a display");
		world = &storage.require<scn::context_manager>().create_context("level", "picture", scn::context_kind::level);
		auto& reg = world->state();
		const entt::entity camera = reg.create();
		reg.emplace<scn::local_transform>(camera);
		reg.emplace<scn::world_transform>(camera);
		auto& cam = reg.emplace<scn::camera_component>(camera);
		cam.projection = scn::camera_projection::ortho;
		cam.ortho_size = 2.f;
		cam.near_distance = 0.1f;
		cam.far_distance = 10.f;
		cam.m_viewport = scn::viewport{ glm::ivec4{ 0, 0, k_side, k_side } };
		cam.color_targets.push_back(target);
		storage.require<rnd::frame_assembler>().add_extractor(per_draw);
	}

	rnd::texture_manager& textures() { return storage.require<rnd::render_system>().get_texture_manager(); }

	res::tag atlas(std::string_view name, int blue, const std::function<int(int column, int row)>& alpha = {})
	{
		constexpr int side = k_cells * k_cell_pixels;
		std::vector<unsigned char> pixels;
		pixels.reserve(static_cast<std::size_t>(side) * side * 4);
		for (int y = 0; y < side; ++y) {
			for (int x = 0; x < side; ++x) {
				const int column = x / k_cell_pixels;
				const int row = y / k_cell_pixels;
				for (const int channel : cell_color(column, row, blue)) pixels.push_back(static_cast<unsigned char>(channel));
				pixels.push_back(static_cast<unsigned char>(alpha ? alpha(column, row) : 255));
			}
		}
		const res::tag tag{ res::tag::memory, name };
		BOOST_REQUIRE(textures().generate(tag, { side, side }, rnd::driver::texture_header::TYPE::RGBA8, std::move(pixels)).is_valid());
		return tag;
	}

	scn::material_desc material(std::vector<std::string> defines, std::string_view shader = "shaders/scene.shader.desc")
	{
		scn::material_desc out;
		out.queue = scn::pass_queue::OPAQUE;
		out.defines = std::move(defines);
		out.shader = storage.require<res::resource_system>().require<rnd::shader_desc>(res::tag::make(shader));
		return out;
	}

	// A quad that fills a quarter of the picture, its uv from the bottom left to the top right corner.
	entt::entity add_quad(glm::vec3 position, scn::material_desc desc) { return add_quad(position, pin_material(std::move(desc))); }

	res::tag pin_material(scn::material_desc desc)
	{
		const res::tag tag{ res::tag::memory, "gl_picture/material" + std::to_string(m_materials++) + ".desc" };
		storage.require<res::resource_system>().pin_resource(tag, std::move(desc));
		return tag;
	}

	entt::entity add_quad(glm::vec3 position, const res::tag& tag)
	{
		auto& rs = storage.require<res::resource_system>();
		// plane.geom.desc lies in xz with v along z.
		const glm::mat4 transform{ glm::vec4{ 1.f, 0.f, 0.f, 0.f }, glm::vec4{ 0.f, 0.f, -1.f, 0.f }, glm::vec4{ 0.f, 1.f, 0.f, 0.f },
			glm::vec4{ position, 1.f } };
		auto& reg = world->state();
		const entt::entity e = reg.create();
		reg.emplace<scn::name_component>(e, scn::name_component{ "quad" });
		reg.emplace<scn::local_transform>(e, scn::local_transform{ transform });
		reg.emplace<scn::world_transform>(e, scn::world_transform{ transform });
		reg.emplace<scn::renderable>(e);
		reg.emplace<scn::geometry_component>(e, scn::geometry_component{ res::tag::make("shapes/plane.geom.desc") });
		reg.emplace<scn::mesh_component>(e, scn::mesh_component{ scn::mesh_view{ 0, 4, 0, 6 } });
		reg.emplace<scn::material_desc_component>(e, scn::material_desc_component{ rs.require<scn::material_desc>(tag), true });
		return e;
	}

	// A world whose camera sees the same square as the picture's, and draws it into `viewport` of `texture`.
	scn::world_context& add_shown_world(std::string_view name, const res::tag& texture, const glm::ivec4& viewport)
	{
		auto& shown = storage.require<scn::context_manager>().create_context("level", name, scn::context_kind::level);
		auto& reg = shown.state();
		const entt::entity camera = reg.create();
		reg.emplace<scn::local_transform>(camera);
		reg.emplace<scn::world_transform>(camera);
		auto& cam = reg.emplace<scn::camera_component>(camera);
		cam.projection = scn::camera_projection::ortho;
		cam.ortho_size = 2.f;
		cam.near_distance = 0.1f;
		cam.far_distance = 10.f;
		cam.m_viewport = scn::viewport{ viewport };
		cam.color_targets.push_back(texture);
		return shown;
	}

	void draw()
	{
		constexpr int frames = 8;
		BOOST_REQUIRE_EQUAL(run_frames(frames), frames);
		BOOST_TEST(validating_driver()->state().total() == 0u);
		const rnd::driver::texture_handle picture = textures().binding(textures().id_of(target)).handle;
		BOOST_REQUIRE(static_cast<bool>(picture));
		m_pixels = storage.require<rnd::render_system>().get_driver()->read_texture(picture, { 0, 0, k_side, k_side });
		BOOST_REQUIRE_EQUAL(m_pixels.size(), static_cast<std::size_t>(k_side) * k_side * 4);
	}

	// The picture at `uv` of the quad at `position`.
	void check_at(glm::vec3 position, glm::vec2 uv, color expected)
	{
		const glm::vec2 at = (glm::vec2{ position } + uv - 0.5f + 1.f) * 0.5f * static_cast<float>(k_side);
		const std::size_t pixel = (static_cast<std::size_t>(at.y) * k_side + static_cast<std::size_t>(at.x)) * 4;
		color found{};
		for (std::size_t i = 0; i < found.size(); ++i) found[i] = std::to_integer<int>(m_pixels[pixel + i]);
		constexpr int tolerance = 2;
		const bool same = std::ranges::equal(found, expected, [](int a, int b) { return std::abs(a - b) <= tolerance; });
		BOOST_TEST(same, "uv " << uv.x << ", " << uv.y << ": " << found[0] << ' ' << found[1] << ' ' << found[2] << ", expected "
			<< expected[0] << ' ' << expected[1] << ' ' << expected[2]);
	}

	const res::tag target{ res::tag::memory, "gl_picture/target" };
	scn::world_context* world = nullptr;
	std::shared_ptr<per_draw_extractor> per_draw = std::make_shared<per_draw_extractor>();

private:
	std::vector<std::byte> m_pixels;
	int m_materials = 0;
};

// Two columns from 1 and one row from 2: no other reading of the four numbers gives these cells.
constexpr glm::vec4 k_two_by_one{ 0.25f, 0.5f, 0.5f, 0.25f };
// One column from 3 and two rows from 0.
constexpr glm::vec4 k_one_by_two{ 0.75f, 0.f, 0.25f, 0.5f };

constexpr glm::vec3 k_bottom_left{ -0.5f, -0.5f, -2.f };
constexpr glm::vec3 k_bottom_right{ 0.5f, -0.5f, -2.f };
constexpr glm::vec3 k_top_left{ -0.5f, 0.5f, -2.f };
constexpr glm::vec3 k_top_right{ 0.5f, 0.5f, -2.f };

}

BOOST_FIXTURE_TEST_SUITE(AppEngineGlPictureTests, gl_picture_fixture)

BOOST_AUTO_TEST_CASE(UvRects_TheTextureOfADraw_ItsTint_AndACutout_AsTheShadersReadThem, * tt::disabled())
{
	const res::tag first = atlas("gl_picture/first", 20);
	const res::tag second = atlas("gl_picture/second", 220);
	const res::tag holed = atlas("gl_picture/holed", 120, [](int column, int) { return column == 2 ? 0 : 255; });

	// The material's own region of slot 0.
	scn::material_desc region = material({ "USE_TXM_AS_DIFFUSE" });
	region.samplers_textures.push_back(first);
	region.sampler_uv_rects.push_back(k_two_by_one);
	add_quad(k_bottom_left, region);

	// The same material with another texture, region and tint for the draw.
	add_quad(k_bottom_right, region);
	per_draw->edits.push_back({ k_bottom_right, [&](rnd::per_draw_params& own) {
		own.texture = textures().id_of(second);
		own.uv_rect = k_one_by_two;
		own.tint = { 0.5f, 1.f, 0.25f, 1.f };
	} });

	// Slots 1 and 2, which only light would show: a shader that draws them, the left half slot 1, the right half slot 2.
	auto& rs = storage.require<res::resource_system>();
	BOOST_REQUIRE(rs.store(res::tag::make("shaders/__maps__.frag"), test_util::to_bytes(std::string{
		"#version 450 core\n#include \"pipline_struct_lib.glsl\"\n#include \"phong_model_lib.frag\"\nin PiplineStruct PS;\n"
		"SNK_TEX(2, 2) uniform sampler2D normalTxm;\nout vec4 fragColor;\nvoid main()\n{\n"
		"    vec4 normal = texture(normalTxm, samplerUv(2, PS.UV));\n"
		"    fragColor = vec4(PS.UV.x < 0.5 ? getMaterialSpecular(PS.UV).rgb : normal.rgb, 1.0);\n}\n" })));
	BOOST_REQUIRE(rs.store(res::tag::make("shaders/__maps__.shader.desc"), test_util::to_bytes(std::string{
		R"({"__type":"shader_desc","__version":1,"vertex":"res://shaders/scene.vert","fragment":"res://shaders/__maps__.frag"})" })));
	scn::material_desc maps = material({ "USE_SPECULAR_MAP" }, "shaders/__maps__.shader.desc");
	for (const res::tag& map : { first, first, second }) maps.samplers_textures.push_back(map);
	for (const glm::vec4& rect : { rnd::whole_uv_rect, k_two_by_one, k_one_by_two }) maps.sampler_uv_rects.push_back(rect);
	add_quad(k_top_left, maps);

	// A cutout by the draw's texture before a green quad: the material's own map has no hole, so a prepass that read it
	// would keep the green out.
	scn::material_desc cutout = material({ "USE_TXM_AS_DIFFUSE" });
	cutout.samplers_textures.push_back(first);
	cutout.set_uniform("alpha_cutoff", json::value(0.5f));
	add_quad(k_top_right, cutout);
	per_draw->edits.push_back({ k_top_right, [&](rnd::per_draw_params& own) {
		own.texture = textures().id_of(holed);
		own.uv_rect = k_two_by_one;
	} });
	scn::material_desc green = material({});
	green.set_uniform("albedo", json::array{ 0.f, 1.f, 0.f, 1.f });
	add_quad(k_top_right + glm::vec3{ 0.f, 0.f, -1.f }, green);

	draw();
	BOOST_TEST_CONTEXT("the material's region of slot 0") {
		check_at(k_bottom_left, { 0.25f, 0.5f }, cell_color(1, 2, 20));
		check_at(k_bottom_left, { 0.75f, 0.5f }, cell_color(2, 2, 20));
	}
	BOOST_TEST_CONTEXT("the draw's texture, region and tint") {
		const color low = cell_color(3, 0, 220);
		const color high = cell_color(3, 1, 220);
		check_at(k_bottom_right, { 0.5f, 0.25f }, { low[0] / 2, low[1], low[2] / 4 });
		check_at(k_bottom_right, { 0.5f, 0.75f }, { high[0] / 2, high[1], high[2] / 4 });
	}
	BOOST_TEST_CONTEXT("the regions of slots 1 and 2") {
		check_at(k_top_left, { 0.25f, 0.5f }, cell_color(1, 2, 20));
		check_at(k_top_left, { 0.75f, 0.25f }, cell_color(3, 0, 220));
		check_at(k_top_left, { 0.75f, 0.75f }, cell_color(3, 1, 220));
	}
	BOOST_TEST_CONTEXT("the cutout") {
		check_at(k_top_right, { 0.25f, 0.5f }, cell_color(1, 2, 120));
		check_at(k_top_right, { 0.75f, 0.5f }, { 0, 255, 0 });
	}
}

// Two monitors of one material, each with a region of one atlas, in another row and column (#1624): the right world, the right way up. The null backend
// cannot tell a picture from its mirror image.
BOOST_AUTO_TEST_CASE(TwoMonitors_ShowTheirWorldsUprightFromOneAtlas, * tt::disabled())
{
	const res::tag screens = res::tag::make("gl_picture/screens.desc");
	BOOST_REQUIRE(storage.require<res::resource_system>().store(screens, test_util::to_bytes(std::string{
		R"({"__type":"texture_2d_desc","name":"screens","header":{"usage":["color_target","sampled"],"min":"nearest","mag":"nearest",)"
		R"("data":{"extent":{"width":128,"height":128},"format":"RGBA8"}}})" })));
	auto& left = add_shown_world("left", screens, { 0, 0, 64, 64 });
	auto& right = add_shown_world("right", screens, { 64, 64, 64, 64 });
	const auto colored = [&](boost::json::array albedo) {
		scn::material_desc out = material({});
		out.set_uniform("albedo", std::move(albedo));
		return out;
	};
	scn::world_context* const picture = world;
	world = &left;
	add_quad(k_bottom_left, colored({ 1.f, 0.f, 0.f, 1.f }));
	world = &right;
	add_quad(k_top_left, colored({ 0.f, 1.f, 0.f, 1.f }));
	add_quad(k_bottom_right, colored({ 0.f, 0.f, 1.f, 1.f }));
	world = picture;

	scn::material_desc monitor = material({ "USE_TXM_AS_DIFFUSE" });
	monitor.samplers_textures.push_back(atlas("gl_picture/off", 20));
	const res::tag shared = pin_material(monitor);
	const auto show = [&](glm::vec3 position, std::string name) {
		scn::world_display display;
		display.world = std::move(name);
		world->state().emplace<scn::world_display>(add_quad(position, shared), std::move(display));
	};
	show(k_bottom_left, "left");
	show(k_top_right, "right");

	draw();
	constexpr color black{ 0, 0, 0 };
	BOOST_TEST_CONTEXT("the left world") {
		check_at(k_bottom_left, { 0.25f, 0.25f }, { 255, 0, 0 });
		check_at(k_bottom_left, { 0.25f, 0.75f }, black);
		check_at(k_bottom_left, { 0.75f, 0.25f }, black);
	}
	BOOST_TEST_CONTEXT("the right world") {
		check_at(k_top_right, { 0.25f, 0.75f }, { 0, 255, 0 });
		check_at(k_top_right, { 0.75f, 0.25f }, { 0, 0, 255 });
		check_at(k_top_right, { 0.25f, 0.25f }, black);
	}
}

// A monitor four times smaller than its target (#1626). Of every four columns of the shown picture the middle two are red:
// linear filtering of level 0 would read those two and give full red, a lower level holds their average with the black ones.
BOOST_AUTO_TEST_CASE(ASmallMonitor_ReadsTheMipsOfItsTarget, * tt::disabled())
{
	const res::tag screen = res::tag::make("gl_picture/mipped.desc");
	BOOST_REQUIRE(storage.require<res::resource_system>().store(screen, test_util::to_bytes(std::string{
		R"({"__type":"texture_2d_desc","name":"mipped","header":{"usage":["color_target","sampled"],"min":"linear_mipmap_nearest",)"
		R"("mag":"linear","data":{"extent":{"width":256,"height":256},"format":"RGBA8","mip_levels":9}}})" })));
	constexpr int side = 128;
	std::vector<unsigned char> stripes;
	stripes.reserve(static_cast<std::size_t>(side) * side * 4);
	for (int y = 0; y < side; ++y) {
		for (int x = 0; x < side; ++x) {
			const bool red = x % 4 == 1 || x % 4 == 2;
			for (const int channel : { red ? 255 : 0, 0, 0, 255 }) stripes.push_back(static_cast<unsigned char>(channel));
		}
	}
	const res::tag striped{ res::tag::memory, "gl_picture/stripes" };
	BOOST_REQUIRE(textures().generate(striped, { side, side }, rnd::driver::texture_header::TYPE::RGBA8, std::move(stripes)).is_valid());

	scn::world_context* const picture = world;
	world = &add_shown_world("striped", screen, { 0, 0, 256, 256 });
	scn::material_desc one_to_one = material({ "USE_TXM_AS_DIFFUSE" });
	one_to_one.samplers_textures.push_back(striped);
	add_quad(k_bottom_left, one_to_one);
	world = picture;

	scn::material_desc monitor = material({ "USE_TXM_AS_DIFFUSE" });
	monitor.samplers_textures.push_back(atlas("gl_picture/off", 20));
	scn::world_display display;
	display.world = "striped";
	world->state().emplace<scn::world_display>(add_quad(k_bottom_left, monitor), std::move(display));

	draw();
	check_at(k_bottom_left, { 0.25f, 0.25f }, { 128, 0, 0 });
	check_at(k_bottom_left, { 0.75f, 0.75f }, { 0, 0, 0 });
}

// A UI camera (#1624): y runs down from the top of its rect, and a half transparent premultiplied colour lies over an opaque one.
BOOST_AUTO_TEST_CASE(TheUiPipeline_DrawsAnOrthoRectWithYDown_Premultiplied, * tt::disabled())
{
	auto& rs = storage.require<res::resource_system>();
	const auto handle = rs.require_sync<rnd::pipeline_desc>(rs.engine_file("pipelines/ui.pipeline.desc"));
	BOOST_REQUIRE(handle.get_sync());
	BOOST_TEST(storage.require<rnd::render_system>().set_pipeline(
		rnd::compile_pipeline(rs, storage.require<desc::desc_system>(), handle)).empty());

	const auto ui_material = [&](std::string_view name, std::string_view color, scn::pass_queue queue) {
		BOOST_REQUIRE(rs.store(res::tag::make(std::format("shaders/{}.frag", name)), test_util::to_bytes(std::format(
			"#version 450 core\nout vec4 fragColor;\nvoid main()\n{{\n    fragColor = vec4({});\n}}\n", color))));
		const std::string shader = std::format("shaders/{}.shader.desc", name);
		BOOST_REQUIRE(rs.store(res::tag::make(shader), test_util::to_bytes(std::format(
			R"({{"__type":"shader_desc","__version":1,"vertex":"res://shaders/scene.vert","fragment":"res://shaders/{}.frag","passes":{{"ui":{{}}}}}})", name))));
		scn::material_desc out = material({}, shader);
		out.queue = queue;
		return out;
	};
	auto& reg = world->state();
	reg.emplace<scn::camera_pipeline>(reg.view<scn::camera_component>().front()).rect = scn::ortho_rect{ 0.f, 2.f, 0.f, 2.f };
	const auto at_ui = [](glm::vec2 center) { return glm::vec3{ center.x, -center.y, -2.f }; };
	const scn::material_desc green = ui_material("__ui_green__", "0.0, 1.0, 0.0, 1.0", scn::pass_queue::OPAQUE);
	add_quad(at_ui({ 0.5f, 0.5f }), green);
	add_quad(at_ui({ 1.5f, 1.5f }), green);
	add_quad(at_ui({ 0.5f, 0.5f }), ui_material("__ui_red__", "0.5, 0.0, 0.0, 0.5", scn::pass_queue::TRANSPARENT));

	draw();
	check_at(k_top_left, { 0.5f, 0.5f }, { 128, 128, 0 });
	check_at(k_bottom_right, { 0.5f, 0.5f }, { 0, 255, 0 });
	check_at(k_bottom_left, { 0.5f, 0.5f }, { 0, 0, 0 });
}

// A fullscreen pass's params reach the shader at the slots PASS_PARAM_<name> names, beside its one input (#1622).
BOOST_AUTO_TEST_CASE(PassParams_AsAFullscreenShaderReadsThem, * tt::disabled())
{
	auto& rs = storage.require<res::resource_system>();
	BOOST_REQUIRE(rs.store(res::tag::make("shaders/__params__.frag"), test_util::to_bytes(std::string{
		"#version 450 core\nin vec2 texel;\nlayout (location = 0) out vec4 frag;\nSNK_TEX(1, 0) uniform sampler2D source;\n"
		"SNK_UBO(1, 0) uniform PassParams { vec4 pass_params[16]; };\nvoid main()\n{\n"
		"    vec3 scaled = texelFetch(source, ivec2(texel), 0).rgb * pass_params[PASS_PARAM_gain].x;\n"
		"    bool left = texel.x < float(textureSize(source, 0).x) * 0.5;\n"
		"    frag = vec4(left ? pass_params[PASS_PARAM_tint].rgb : scaled, 1.0);\n}\n" })));
	const res::tag tag = res::tag::make("pipelines/__params__.pipeline.desc");
	BOOST_REQUIRE(rs.store(tag, test_util::to_bytes(std::string{
		R"({"__type":"pipeline_desc","__version":1,"targets":{"ping":{"format":"RGBA8","size":"view"}},"passes":[)"
		R"({"__type":"pass_desc","__version":1,"name":"source","primitive":"clear",)"
		R"("targets":{"color":[{"name":"ping","load":"clear","clear_value":[0.8,0.6,0.4,1.0]}]}},)"
		R"({"__type":"pass_desc","__version":1,"name":"tinted","primitive":"fullscreen",)"
		R"("shader":{"vertex":"res://shaders/composition.vert","fragment":"res://shaders/__params__.frag"},)"
		R"("inputs":[{"name":"ping"}],"params":{"tint":[0.2,0.4,0.6],"gain":0.5},)"
		R"("targets":{"color":[{"name":"view.color","load":"clear"}]}}]})" })));
	const auto handle = rs.require_sync<rnd::pipeline_desc>(tag);
	BOOST_REQUIRE(handle.get_sync());
	const rnd::compiled_pipeline pipeline = rnd::compile_pipeline(rs, storage.require<desc::desc_system>(), handle);
	BOOST_REQUIRE(pipeline.ok());
	BOOST_TEST(storage.require<rnd::render_system>().set_pipeline(pipeline).empty());

	draw();
	check_at({ 0.f, 0.f, 0.f }, { 0.f, 0.5f }, { 51, 102, 153 });
	check_at({ 0.f, 0.f, 0.f }, { 1.f, 0.5f }, { 102, 76, 51 });
}

BOOST_AUTO_TEST_SUITE_END()
