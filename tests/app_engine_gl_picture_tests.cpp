#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include "ui_image_scene.hpp"
#include "rnd_test_fonts.hpp"
#include "sky_scene.hpp"
#include "text_golden.hpp"
#include <snk/common/logger/engine_log_sinks.h>
#include <snk/render/text/rnd_glyph_atlas_feeder.h>
#include <snk/render/text/rnd_glyph_rasterizer.h>
#include <snk/render/text/rnd_text_services.h>
#include <snk/scene/scn_particles.h>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_debug_draw.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/scn_text_effects.h>
#include <snk/scene/ui/scn_ui_grid.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/driver/rnd_driver_interface.h>
#include <snk/render/rnd_color_space.h>
#include <snk/render/rnd_compiled_pipeline.h>
#include <snk/render/rnd_extractor_interface.h>
#include <snk/render/rnd_frame_assembler.h>
#include <snk/render/rnd_material_desc.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/resource/res_system.h>
#include <snk/resource/resources/res_resource_text.h>
#include <snk/scene/level/scn_camera_marks.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_embedded_world.h>
#include <snk/scene/level/scn_view_problems.h>
#include <snk/scene/level/scn_world_display.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_local_lights.h>
#include <snk/scene/scn_material_params_override.h>
#include <snk/scene/scn_model.h>
#include <snk/window/wnd_window_system.h>
#include <glm/gtc/color_space.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <memory_resource>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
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
		bool mirrors_a_sky = false;

		void extract(rnd::frame_context& context) override
		{
			mirrors_a_sky = false;
			for (rnd::render_packet_t& packet : context.data.require<std::pmr::vector<rnd::render_packet_t>>()) {
				mirrors_a_sky = mirrors_a_sky || packet.lights.sky_mirror;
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

	// add_quad turns the plane's normal away from the camera, which the light of a shadow test must not: a quad of `width` by
	// `height` in the same place with the normal towards it.
	void face_the_camera(entt::entity quad, float width, float height)
	{
		glm::mat4& at = world->state().get<scn::world_transform>(quad).world;
		at = glm::mat4{ glm::vec4{ width, 0.f, 0.f, 0.f }, glm::vec4{ 0.f, 0.f, 1.f, 0.f }, glm::vec4{ 0.f, -height, 0.f, 0.f }, at[3] };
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

	// The camera of `view` is drawn by the engine's linear pipeline (#2042).
	scn::camera_component& use_linear(scn::world_context& view)
	{
		const entt::entity camera = view.state().view<scn::camera_component>().front();
		view.state().emplace<scn::camera_pipeline>(camera).pipeline =
			storage.require<res::resource_system>().engine_file("pipelines/linear.pipeline.desc");
		return view.state().get<scn::camera_component>(camera);
	}

	// A sky that starts to reflect loads its pictures again.
	void wait_for_the_mirror()
	{
		for (int tries = 0; tries < 2000 && !per_draw->mirrors_a_sky; ++tries) {
			BOOST_REQUIRE_EQUAL(run_frames(1), 1);
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
		BOOST_REQUIRE(per_draw->mirrors_a_sky);
	}

	void draw() { draw(target); }

	void draw(const res::tag& into)
	{
		constexpr int frames = 8;
		BOOST_REQUIRE_EQUAL(run_frames(frames), frames);
		BOOST_TEST(validating_driver()->state().total() == 0u);
		read_picture(into);
	}

	// The checks below are of this picture.
	void read_picture(const res::tag& from)
	{
		const rnd::driver::texture_handle picture = textures().binding(textures().id_of(from)).handle;
		BOOST_REQUIRE(static_cast<bool>(picture));
		m_pixels = storage.require<rnd::render_system>().get_driver()->read_texture(picture, { 0, 0, k_side, k_side });
		BOOST_REQUIRE_EQUAL(m_pixels.size(), static_cast<std::size_t>(k_side) * k_side * 4);
	}

	// Every glyph of the test font is a filled square in the atlas, so a text is opaque all over its glyph boxes: at
	// size S an "A" covers x 0.05S..0.45S and y -0.8S..-0.1S from the text's origin.
	struct square_rasterizer : rnd::glyph_rasterizer_interface
	{
		batch_result rasterize(std::span<const std::byte>, std::uint32_t, std::span<const rnd::glyph_request> requests,
			std::stop_token) const override
		{
			batch_result result;
			for (const rnd::glyph_request& request : requests) {
				rnd::glyph_raster raster;
				raster.request = request;
				// The box of the test font's "A" at the atlas's 48 px em, without a field around it.
				raster.size = { 19, 34 };
				raster.offset = { 2, 34 };
				raster.pixels.assign(19 * 34, std::uint8_t{ 255 });
				result.rasters.push_back(std::move(raster));
			}
			return result;
		}
	};

	// The same letters with the distance field around them that a real rasterizer makes.
	struct field_rasterizer : rnd::glyph_rasterizer_interface
	{
		batch_result rasterize(std::span<const std::byte>, std::uint32_t, std::span<const rnd::glyph_request> requests,
			std::stop_token) const override
		{
			constexpr glm::ivec2 box{ 19, 34 };
			constexpr int spread = rnd::sdf_spread_px;
			batch_result result;
			for (const rnd::glyph_request& request : requests) {
				rnd::glyph_raster raster;
				raster.request = request;
				raster.size = box + 2 * spread;
				raster.offset = { 2 - spread, 34 + spread };
				for (int y = 0; y < raster.size.y; ++y) {
					for (int x = 0; x < raster.size.x; ++x) {
						const glm::vec2 half = glm::vec2{ box } * 0.5f;
						const glm::vec2 out = glm::abs(glm::vec2{ x, y } + 0.5f - static_cast<float>(spread) - half) - half;
						const float distance = glm::length(glm::max(out, 0.f)) + std::min(std::max(out.x, out.y), 0.f);
						const float field = std::clamp(0.5f - distance * 0.5f / static_cast<float>(spread), 0.f, 1.f);
						raster.pixels.push_back(static_cast<std::uint8_t>(field * 255.f + 0.5f));
					}
				}
				result.rasters.push_back(std::move(raster));
			}
			return result;
		}
	};

	res::tag use_square_font()
	{
		auto& rs = storage.require<res::resource_system>();
		const res::tag font{ "memory://t/a.tfont" };
		if (!m_fonts) {
			m_fonts = true;
			rs.registrate_adapter<test_fonts::tfont_adapter>(test_fonts::tfont_adapter::INFO);
			std::shared_ptr<rnd::glyph_rasterizer_interface> rasterizer = std::make_shared<square_rasterizer>();
			if (letters_with_field) rasterizer = std::make_shared<field_rasterizer>();
			storage.require<rnd::text_services>().set_glyph_rasterizer(rasterizer,
				[](rnd::glyph_atlas_feeder::batch_work work, rnd::glyph_atlas_feeder::batch_done done) {
					done(work(std::stop_token{}));
				});
			memory_files->files[font] = test_util::to_bytes("glyph 65 600\nglyph 66 450\n");
		}
		return font;
	}

	entt::entity add_text(glm::vec3 origin, scn::text_component text)
	{
		text.font = use_square_font();
		auto& reg = world->state();
		const entt::entity e = reg.create();
		reg.emplace<scn::text_component>(e, std::move(text));
		glm::mat4 at{ 1.f };
		at[3] = glm::vec4{ origin, 1.f };
		reg.emplace<scn::world_transform>(e, scn::world_transform{ at });
		return e;
	}

	color pixel_at(glm::vec2 point) const
	{
		const glm::vec2 at = (point + 1.f) * 0.5f * static_cast<float>(k_side);
		const std::size_t pixel = (static_cast<std::size_t>(at.y) * k_side + static_cast<std::size_t>(at.x)) * 4;
		color found{};
		for (std::size_t i = 0; i < found.size(); ++i) found[i] = std::to_integer<int>(m_pixels[pixel + i]);
		return found;
	}

	void check_point(glm::vec2 point, color expected) const
	{
		const color found = pixel_at(point);
		const bool same = std::ranges::equal(found, expected, [](int a, int b) { return std::abs(a - b) <= 2; });
		BOOST_TEST(same, "at " << point.x << ", " << point.y << ": " << found[0] << ' ' << found[1] << ' ' << found[2]
			<< ", expected " << expected[0] << ' ' << expected[1] << ' ' << expected[2]);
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

	// The colour and the alpha `x` pixels from the left and `y` from the top.
	void check_pixel(int x, int y, const std::array<int, 4>& expected)
	{
		const std::size_t pixel = (static_cast<std::size_t>(k_side - 1 - y) * k_side + static_cast<std::size_t>(x)) * 4;
		std::array<int, 4> found{};
		for (std::size_t i = 0; i < found.size(); ++i) found[i] = std::to_integer<int>(m_pixels[pixel + i]);
		constexpr int tolerance = 2;
		const bool same = std::ranges::equal(found, expected, [](int a, int b) { return std::abs(a - b) <= tolerance; });
		BOOST_TEST(same, "pixel " << x << ", " << y << ": " << found[0] << ' ' << found[1] << ' ' << found[2] << ' ' << found[3]
			<< ", expected " << expected[0] << ' ' << expected[1] << ' ' << expected[2] << ' ' << expected[3]);
	}

	// The camera covers a layout of the picture's size, one unit a pixel, and the UI pipeline draws it.
	void show_ui()
	{
		test_util::use_ui_pipeline(storage);
		auto& reg = world->state();
		const entt::entity camera = reg.view<scn::camera_component>().front();
		reg.get<scn::camera_component>(camera).ortho_size = static_cast<float>(k_side);
		reg.get<scn::world_transform>(camera).world = glm::translate(glm::mat4{ 1.f }, glm::vec3{ k_side * 0.5f, k_side * -0.5f, 1.f });
	}

	res::tag one_colour(std::string_view name, const std::array<unsigned char, 4>& colour)
	{
		const res::tag tag{ res::tag::memory, name };
		std::vector<unsigned char> pixels;
		for (int i = 0; i < 4; ++i) pixels.insert(pixels.end(), colour.begin(), colour.end());
		BOOST_REQUIRE(textures().generate(tag, { 2, 2 }, rnd::driver::texture_header::TYPE::RGBA8, std::move(pixels)).is_valid());
		return tag;
	}

	const res::tag target{ res::tag::memory, "gl_picture/target" };
	scn::world_context* world = nullptr;
	// Before the first text.
	bool letters_with_field = false;
	std::shared_ptr<per_draw_extractor> per_draw = std::make_shared<per_draw_extractor>();

private:
	std::vector<std::byte> m_pixels;
	int m_materials = 0;
	bool m_fonts = false;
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

// #1935: the passes are debug groups of the GL, whose messages filled the Console with the names of the passes.
BOOST_AUTO_TEST_CASE(ADrawnFrame_WritesNoPassNamesToTheLog, * tt::disabled())
{
	add_quad(k_bottom_left, material({}));
	std::vector<std::string> lines;
	const engine::log_sink_handle sink = engine::add_log_sink([&lines](std::string_view category, engine::log_level, std::string_view message) {
		if (category == "opengl/debug") lines.emplace_back(message);
	});
	draw();
	for (const std::string& line : lines) {
		BOOST_TEST(line.find("opaque") == std::string::npos, line);
		BOOST_TEST(line.find("prepass") == std::string::npos, line);
	}
}

// #1877: a cube seen from the side of the light and from the side away from it, which gets the ambient light alone.
BOOST_AUTO_TEST_CASE(OppositeFacesOfACube_AreLitByTheSideTheLightComesFrom, * tt::disabled())
{
	auto& reg = world->state();
	scn::material_desc white = material({ "LIGHTS_ENABLED" });
	white.set_uniform("albedo", json::array{ 1.f, 1.f, 1.f, 1.f });
	const entt::entity cube = add_quad({ 0.f, 0.f, -2.f }, white);
	const glm::mat4 at = glm::translate(glm::mat4{ 1.f }, glm::vec3{ 0.f, 0.f, -2.f });
	reg.get<scn::local_transform>(cube).local = at;
	reg.get<scn::world_transform>(cube).world = at;
	reg.get<scn::geometry_component>(cube).geom_tag = res::tag::make("shapes/box.geom.desc");
	reg.get<scn::mesh_component>(cube).mesh = scn::mesh_view{ 0, 24, 0, 36 };
	reg.emplace<scn::directional_light>(reg.create(), scn::directional_light{ .direction = { 0.f, 0.f, -1.f, 0.f },
		.diffuse = { 0.5f, 0.5f, 0.5f, 1.f }, .ambient = { 0.25f, 0.25f, 0.25f, 1.f }, .specular = glm::vec4{ 0.f } });

	const res::tag back{ res::tag::memory, "gl_picture/back" };
	scn::camera_component from_behind = reg.get<scn::camera_component>(reg.view<scn::camera_component>().front());
	from_behind.color_targets.clear();
	from_behind.color_targets.push_back(back);
	const entt::entity camera = reg.create();
	reg.emplace<scn::local_transform>(camera);
	const glm::mat4 beyond = glm::translate(glm::mat4{ 1.f }, glm::vec3{ 0.f, 0.f, -4.f });
	reg.emplace<scn::world_transform>(camera, scn::world_transform{ glm::rotate(beyond, glm::radians(180.f), glm::vec3{ 0.f, 1.f, 0.f }) });
	reg.emplace<scn::camera_component>(camera, std::move(from_behind));

	draw();
	BOOST_TEST_CONTEXT("the face to the light") { check_point({ 0.f, 0.f }, { 191, 191, 191 }); }
	read_picture(back);
	BOOST_TEST_CONTEXT("the face away from it") { check_point({ 0.f, 0.f }, { 64, 64, 64 }); }
}

// #2043: in a world without a directional light. The lamp hangs one unit before the first quad: 0.75 of albedo, less the
// little its range takes; the second is sqrt(3) away and turned from it.
BOOST_AUTO_TEST_CASE(APointLight_FadesWithTheDistance_AndASpotLightsItsConeAlone, * tt::disabled())
{
	auto& reg = world->state();
	scn::material_desc white = material({ "LIGHTS_ENABLED" });
	white.set_uniform("albedo", json::array{ 0.75f, 0.75f, 0.75f, 1.f });
	face_the_camera(add_quad(k_bottom_left, white), 1.f, 1.f);
	face_the_camera(add_quad(k_top_right, white), 1.f, 1.f);
	// The alpha test cuts out neither of them (#2072).
	white.set_uniform("albedo", json::array{ 0.75f, 0.75f, 0.75f, 0.9f });
	face_the_camera(add_quad(k_bottom_right, white), 1.f, 1.f);
	const entt::entity lamp = reg.create();
	const glm::mat4 before{ glm::translate(glm::mat4{ 1.f }, k_bottom_left + glm::vec3{ 0.f, 0.f, 1.f }) };
	reg.emplace<scn::world_transform>(lamp, scn::world_transform{ before });
	reg.emplace<scn::point_light>(lamp, scn::point_light{ .range = 4.f });

	draw();
	BOOST_TEST_CONTEXT("before the lamp") { check_point(glm::vec2{ k_bottom_left }, { 190, 190, 190 }); }
	BOOST_TEST_CONTEXT("further from it") { check_point(glm::vec2{ k_top_right }, { 34, 34, 34 }); }
	BOOST_TEST_CONTEXT("alpha 0.9, sqrt(2) from it") { check_point(glm::vec2{ k_bottom_right }, { 66, 66, 66 }); }

	reg.remove<scn::point_light>(lamp);
	reg.emplace<scn::spot_light>(lamp, scn::spot_light{ .color = { 1.f, 0.f, 0.f, 1.f }, .range = 4.f });
	draw();
	BOOST_TEST_CONTEXT("in the cone") { check_point(glm::vec2{ k_bottom_left }, { 190, 0, 0 }); }
	BOOST_TEST_CONTEXT("out of the cone") { check_point(glm::vec2{ k_top_right }, { 0, 0, 0 }); }

	// With no light in view a lit thing is black over what is behind it, not gone.
	scn::material_desc green = material({});
	green.set_uniform("albedo", json::array{ 0.f, 1.f, 0.f, 1.f });
	add_quad(k_bottom_left + glm::vec3{ 0.f, 0.f, -1.f }, green);
	reg.get<scn::world_transform>(lamp).world[3].z = 100.f;
	draw();
	BOOST_TEST_CONTEXT("the lamp out of view") { check_point(glm::vec2{ k_bottom_left }, { 0, 0, 0 }); }
}

// #2043: what is cut out by the texture stays cut out in a world without a directional light.
BOOST_AUTO_TEST_CASE(ACutoutUnderALampAlone_LetsWhatIsBehindItThrough, * tt::disabled())
{
	auto& reg = world->state();
	scn::material_desc holed = material({ "LIGHTS_ENABLED", "USE_TXM_AS_DIFFUSE" });
	holed.samplers_textures.push_back(atlas("gl_picture/lamp_holed", 120, [](int column, int) { return column < 2 ? 0 : 255; }));
	face_the_camera(add_quad(k_bottom_left, holed), 1.f, 1.f);
	scn::material_desc green = material({});
	green.set_uniform("albedo", json::array{ 0.f, 1.f, 0.f, 1.f });
	add_quad(k_bottom_left + glm::vec3{ 0.f, 0.f, -1.f }, green);
	const entt::entity lamp = reg.create();
	reg.emplace<scn::world_transform>(lamp, scn::world_transform{ glm::translate(glm::mat4{ 1.f }, k_bottom_left + glm::vec3{ 0.f, 0.f, 1.f }) });
	reg.emplace<scn::point_light>(lamp);

	draw();
	const auto is_green = [this](float x) { return pixel_at(glm::vec2{ k_bottom_left } + glm::vec2{ x, 0.1f }) == color{ 0, 255, 0 }; };
	BOOST_TEST(is_green(-0.25f));
	BOOST_TEST(!is_green(0.25f));
}

// #2043: the lamp hangs where its light goes from the middle of the quad straight to the camera, sqrt(1.125) from it.
BOOST_AUTO_TEST_CASE(APointLight_HasAHighlightWhereItIsMirrored, * tt::disabled())
{
	auto& reg = world->state();
	const res::tag shine{ res::tag::memory, "gl_picture/shine" };
	BOOST_REQUIRE(textures().generate(shine, { 1, 1 }, rnd::driver::texture_header::TYPE::RGBA8, { 200, 100, 50, 255 }).is_valid());
	scn::material_desc black = material({ "LIGHTS_ENABLED", "USE_SPECULAR_MAP" });
	black.set_uniform("albedo", json::array{ 0.f, 0.f, 0.f, 1.f });
	black.samplers_textures = { shine, shine };
	face_the_camera(add_quad(k_bottom_left, black), 1.f, 1.f);
	const entt::entity lamp = reg.create();
	reg.emplace<scn::world_transform>(lamp, scn::world_transform{ glm::translate(glm::mat4{ 1.f }, glm::vec3{ -0.75f, -0.75f, -1.f }) });
	reg.emplace<scn::point_light>(lamp, scn::point_light{ .range = 4.f });

	draw();
	BOOST_TEST_CONTEXT("in the highlight") { check_point(glm::vec2{ k_bottom_left }, { 176, 88, 44 }); }
	BOOST_TEST_CONTEXT("beside it") { check_point({ -0.1f, -0.1f }, { 0, 0, 0 }); }
}

// #2043: the light times the weight of the transparent pass went out of the range of its target, and the surface was white.
BOOST_AUTO_TEST_CASE(ATransparentSurfaceByABrightLamp_KeepsTheColourOfItsLight, * tt::disabled())
{
	auto& reg = world->state();
	face_the_camera(add_quad(k_bottom_left, res::tag::make("materials/transparent.mat.desc")), 1.f, 1.f);
	const entt::entity lamp = reg.create();
	reg.emplace<scn::world_transform>(lamp, scn::world_transform{ glm::translate(glm::mat4{ 1.f }, k_bottom_left + glm::vec3{ 0.f, 0.f, 1.f }) });
	reg.emplace<scn::point_light>(lamp, scn::point_light{ .color = { 1.f, 0.f, 0.f, 1.f }, .intensity = 100.f });

	draw();
	// The target holds no more than 1: a full red, half see-through.
	check_point(glm::vec2{ k_bottom_left }, { 128, 0, 0 });
}

// #2038: a face the light grazes (N.L 0.15) has no stripes and a card above it still shades it, with the texels of a short and
// of the default shadow distance, at the origin and 500 m from it.
BOOST_AUTO_TEST_CASE(AFaceTheLightGrazes_HasNoStripes_AndIsShadedByWhatStandsAboveIt, * tt::disabled())
{
	auto& reg = world->state();
	scn::material_desc white = material({ "LIGHTS_ENABLED" });
	white.set_uniform("albedo", json::array{ 1.f, 1.f, 1.f, 1.f });
	const entt::entity face = add_quad({ 0.f, 0.f, -2.f }, white);
	const entt::entity card = add_quad({ -0.5f, 0.5f, -1.95f }, white);
	face_the_camera(face, 2.f, 2.f);
	face_the_camera(card, 0.5f, 0.25f);
	const entt::entity camera = reg.view<scn::camera_component>().front();
	// Past the default shadow distance, which then decides the size of a texel.
	reg.get<scn::camera_component>(camera).far_distance = 100.f;
	const entt::entity sun = reg.create();
	auto& light = reg.emplace<scn::directional_light>(sun, scn::directional_light{ .direction = { 0.98869f, 0.f, -0.15f, 0.f },
		.diffuse = { 0.5f, 0.5f, 0.5f, 1.f }, .ambient = { 0.25f, 0.25f, 0.25f, 1.f }, .specular = glm::vec4{ 0.f },
		.cast_shadows = true });

	glm::vec3 placed_at{ 0.f };
	const auto move_to = [&](const glm::vec3& origin) {
		for (const entt::entity e : { face, card, camera }) {
			reg.get<scn::world_transform>(e).world[3] += glm::vec4{ origin - placed_at, 0.f };
		}
		placed_at = origin;
	};
	struct setup { float distance; float origin; };
	for (const setup each : { setup{ 3.f, 0.f }, setup{ 30.f, 0.f }, setup{ 30.f, 500.f } }) {
		light.shadow_distance = each.distance;
		move_to({ each.origin, each.origin * 0.3f, -each.origin });
		draw();
		BOOST_TEST_CONTEXT("shadow distance " << each.distance << " at " << each.origin) {
			for (const float x : { -0.85f, -0.45f, -0.05f, 0.35f, 0.75f }) {
				for (const float y : { -0.8f, -0.4f, 0.f }) check_point({ x, y }, { 83, 83, 83 });
			}
			check_point({ 0.6f, 0.5f }, { 83, 83, 83 });
			BOOST_TEST_CONTEXT("in the card's shadow") { check_point({ -0.15f, 0.5f }, { 64, 64, 64 }); }
		}
	}
}

// #2038: a card lying 2 mm above a table keeps its shadow: on a flat face the lookup is hardly lifted off it.
BOOST_AUTO_TEST_CASE(ACardLyingOnATable_ShadesIt, * tt::disabled())
{
	auto& reg = world->state();
	scn::material_desc white = material({ "LIGHTS_ENABLED" });
	white.set_uniform("albedo", json::array{ 1.f, 1.f, 1.f, 1.f });
	face_the_camera(add_quad({ 0.f, 0.f, -2.f }, white), 1.f, 1.f);
	// The card ends at the middle of the picture and throws 8 mm of shadow to the right of it.
	const entt::entity card = add_quad({ -0.25f, 0.f, -1.998f }, white);
	face_the_camera(card, 0.5f, 0.5f);
	reg.get<scn::camera_component>(reg.view<scn::camera_component>().front()).ortho_size = 0.1f;
	reg.emplace<scn::directional_light>(reg.create(), scn::directional_light{ .direction = { 0.970143f, 0.f, -0.242536f, 0.f },
		.diffuse = { 0.5f, 0.5f, 0.5f, 1.f }, .ambient = { 0.25f, 0.25f, 0.25f, 1.f }, .specular = glm::vec4{ 0.f },
		.cast_shadows = true, .shadow_distance = 3.f });

	draw();
	BOOST_TEST_CONTEXT("the lit table") { check_point({ 0.6f, 0.f }, { 95, 95, 95 }); }
	// 4 mm past the edge of the card, x of the picture being 5 cm a unit: between the ambient 64 and the lit 95.
	BOOST_TEST(pixel_at({ 0.08f, 0.f })[0] <= 80);
}

// #2040: a particle is a round dot of its colour that faces the camera, as large as its size says.
BOOST_AUTO_TEST_CASE(AParticle_IsARoundDotOfItsColour, * tt::disabled())
{
	auto& reg = world->state();
	const entt::entity node = reg.create();
	auto& transform = reg.emplace<scn::world_transform>(node);
	transform.world[3] = glm::vec4{ k_bottom_left, 1.f };
	auto& emitter = reg.emplace<scn::particle_emitter>(node);
	emitter.rate = 0.f;
	emitter.burst = 1;
	emitter.speed = { 0.f, 0.f };
	emitter.lifetime = { 100.f, 100.f };
	emitter.size = { 0.8f, 0.8f };
	emitter.color_start = emitter.color_end = glm::vec4{ 1.f, 0.f, 0.f, 1.f };

	draw();
	BOOST_TEST_CONTEXT("the middle") { check_point(glm::vec2{ k_bottom_left }, { 255, 0, 0 }); }
	// The corner of the quad is outside the dot: what is behind stays.
	BOOST_TEST(pixel_at(glm::vec2{ k_bottom_left } + glm::vec2{ 0.36f, 0.36f })[0] < 128);
}

// #2044: the numbers are of the formulas of glTF 2.0, computed apart from the shader. The eye is at (0.5, 0.5, 2) from the quad.
BOOST_AUTO_TEST_CASE(AMetalRoughSurface_IsLitAsAPhongOne_AndItsHighlightIsAsWideAsItIsRough, * tt::disabled())
{
	auto& reg = world->state();
	const entt::entity quad = add_quad(k_bottom_left, material({}, "shaders/pbr.shader.desc"));
	face_the_camera(quad, 1.f, 1.f);
	const auto wear = [&](json::array albedo, float metallic, float roughness) {
		scn::material_desc made = material({}, "shaders/pbr.shader.desc");
		made.set_uniform("albedo", std::move(albedo));
		made.set_uniform("metallic", json::value(metallic));
		made.set_uniform("roughness", json::value(roughness));
		reg.replace<scn::material_desc_component>(quad, scn::material_desc_component{
			storage.require<res::resource_system>().require<scn::material_desc>(pin_material(std::move(made))), true });
	};
	const entt::entity sun = reg.create();
	const auto shine = [&](const glm::vec3& from, float diffuse, float ambient) {
		reg.emplace_or_replace<scn::directional_light>(sun, scn::directional_light{ .direction = glm::vec4{ -from, 0.f },
			.diffuse = { diffuse, diffuse, diffuse, 1.f }, .ambient = { ambient, ambient, ambient, 1.f }, .specular = glm::vec4{ 0.f } });
	};
	const json::array gold{ 1.f, 0.6f, 0.2f, 1.f };
	const glm::vec2 middle{ k_bottom_left };

	wear({ 1.f, 1.f, 1.f, 1.f }, 0.f, 1.f);
	shine({ 0.f, 0.f, 1.f }, 0.8f, 0.f);
	draw();
	BOOST_TEST_CONTEXT("matte white, 204 with phong") { check_point(middle, { 198, 198, 198 }); }

	for (const auto& [roughness, expected] : { std::pair{ 0.5f, color{ 92, 56, 19 } }, std::pair{ 1.f, color{ 57, 34, 11 } } }) {
		BOOST_TEST_CONTEXT("a metal of roughness " << roughness << " in an ambient light alone") {
			wear(gold, 1.f, roughness);
			shine({ 0.f, 0.f, 1.f }, 0.f, 0.5f);
			draw();
			check_point(middle, expected);
		}
	}

	struct lobe { float roughness; color mirrored; color beside; };
	for (const lobe& each : { lobe{ 0.7f, { 139, 83, 28 }, { 101, 61, 20 } }, lobe{ 1.f, { 32, 19, 6 }, { 29, 17, 6 } } }) {
		BOOST_TEST_CONTEXT("a metal of roughness " << each.roughness) {
			wear(gold, 1.f, each.roughness);
			shine({ -0.5f, -0.5f, 2.f }, 0.5f, 0.f);
			draw();
			BOOST_TEST_CONTEXT("mirrored") { check_point(middle, each.mirrored); }
			shine({ -1.6f, -0.5f, 2.f }, 0.5f, 0.f);
			draw();
			BOOST_TEST_CONTEXT("beside the mirror") { check_point(middle, each.beside); }
		}
	}

	reg.remove<scn::directional_light>(sun);
	reg.emplace<scn::world_transform>(sun, scn::world_transform{ glm::translate(glm::mat4{ 1.f }, k_bottom_left + glm::vec3{ 0.f, 0.f, 1.f }) });
	reg.emplace<scn::point_light>(sun, scn::point_light{ .color = { 0.8f, 0.8f, 0.8f, 1.f }, .range = 4.f });
	wear({ 1.f, 1.f, 1.f, 1.f }, 0.f, 1.f);
	draw();
	BOOST_TEST_CONTEXT("matte white by a lamp, 202 with phong") { check_point(middle, { 196, 196, 196 }); }
}

// Every map at once, each in its slot and channel: rough in G and metal in B (the other way round the red would be 39),
// occlusion in R, which halves the ambient light.
BOOST_AUTO_TEST_CASE(TheMapsOfAMetalRoughMaterial_MultiplyItsNumbers, * tt::disabled())
{
	auto& reg = world->state();
	const auto map = [&](const char* name, std::vector<unsigned char> texel) {
		const res::tag tag{ res::tag::memory, std::string{ "gl_picture/pbr_" } + name };
		BOOST_REQUIRE(textures().generate(tag, { 1, 1 }, rnd::driver::texture_header::TYPE::RGBA8, std::move(texel)).is_valid());
		return tag;
	};
	scn::material_desc mapped = material({ "USE_BASE_COLOR_MAP", "USE_METALLIC_ROUGHNESS_MAP", "USE_EMISSIVE_MAP", "USE_OCCLUSION_MAP" },
		"shaders/pbr.shader.desc");
	mapped.samplers_textures = { map("base", { 255, 153, 51, 255 }), {}, {}, map("metal_rough", { 0, 128, 255, 255 }), map("emissive", { 0, 0, 255, 255 }),
		map("occlusion", { 128, 0, 0, 255 }) };
	mapped.set_uniform("emissive", json::array{ 1.f, 1.f, 0.4f, 1.f });
	face_the_camera(add_quad(k_bottom_left, mapped), 1.f, 1.f);
	reg.emplace<scn::directional_light>(reg.create(), scn::directional_light{ .direction = { 0.f, 0.f, -1.f, 0.f },
		.diffuse = glm::vec4{ 0.f }, .ambient = { 0.5f, 0.5f, 0.5f, 1.f }, .specular = glm::vec4{ 0.f } });

	draw();
	check_point(glm::vec2{ k_bottom_left }, { 46, 28, 111 });
}

// The alpha of the material cuts, whatever light falls on it, and the prepass cuts the same: here no light at all.
BOOST_AUTO_TEST_CASE(ACutoutMetalRoughMaterial_LetsWhatIsBehindItThrough_AndABlendedOneHalfOfIt, * tt::disabled())
{
	scn::material_desc holed = material({ "USE_BASE_COLOR_MAP" }, "shaders/pbr.shader.desc");
	holed.samplers_textures.push_back(atlas("gl_picture/pbr_holed", 120, [](int column, int) { return column < 2 ? 0 : 255; }));
	holed.set_uniform("alpha_cutoff", json::value(0.5f));
	face_the_camera(add_quad(k_bottom_left, holed), 1.f, 1.f);
	scn::material_desc glass = material({}, "shaders/pbr_mix.shader.desc");
	glass.queue = scn::pass_queue::MIX;
	glass.set_uniform("albedo", json::array{ 1.f, 1.f, 1.f, 0.5f });
	face_the_camera(add_quad(k_bottom_right, glass), 1.f, 1.f);
	for (const glm::vec3& place : { k_bottom_left, k_bottom_right }) {
		add_quad(place + glm::vec3{ 0.f, 0.f, -0.5f }, res::tag::make("materials/unlit.mat.desc"));
	}

	draw();
	BOOST_TEST_CONTEXT("the hole") { check_point(glm::vec2{ k_bottom_left } + glm::vec2{ -0.25f, 0.1f }, { 191, 191, 191 }); }
	BOOST_TEST_CONTEXT("beside it") { check_point(glm::vec2{ k_bottom_left } + glm::vec2{ 0.25f, 0.1f }, { 0, 0, 0 }); }
	BOOST_TEST_CONTEXT("half black") { check_point(glm::vec2{ k_bottom_right }, { 96, 96, 96 }); }
}

// Pictures for a person to look at, uploaded by CI from ui_scene_review/.
struct lighting
{
	// Of the sun.
	float ambient = 0.f;
	float sky = 0.f;
	float reflection = 0.f;
};
// As the first scene of a new project is lit, and by its sky in place of that ambient.
constexpr lighting k_by_sun{ .ambient = 0.25f };
constexpr lighting k_by_sky{ .sky = 0.2f };

struct review_fixture : gl_picture_fixture
{
	entt::entity add_shape(std::string_view geometry, const scn::mesh_view& mesh, const glm::mat4& at, scn::material_desc worn)
	{
		auto& reg = world->state();
		const entt::entity shape = add_quad(glm::vec3{ at[3] }, std::move(worn));
		reg.get<scn::world_transform>(shape).world = at;
		reg.get<scn::geometry_component>(shape).geom_tag = res::tag::make(geometry);
		reg.get<scn::mesh_component>(shape).mesh = mesh;
		return shape;
	}

	scn::material_desc painted(json::array albedo, scn::material_desc worn)
	{
		worn.set_uniform("albedo", std::move(albedo));
		return worn;
	}

	// Before a grey wall, from the left phong, then the metal/rough material of roughness 1 to 0.12; from the top white, red and
	// gold metal. Returns where they are on a picture of 7.5 by 4.5.
	std::vector<glm::vec2> place_balls()
	{
		// Far off, so that every ball is seen from nearly the same side.
		constexpr float k_away = -30.f;
		face_the_camera(add_quad({ 0.f, 0.f, k_away - 5.f }, painted({ 0.24f, 0.24f, 0.25f, 1.f }, material({}, "shaders/unlit.shader.desc"))), 8.f, 5.f);
		struct row { json::array albedo; float metallic; };
		const std::array rows{ row{ { 0.8f, 0.8f, 0.8f, 1.f }, 0.f }, row{ { 0.8f, 0.2f, 0.15f, 1.f }, 0.f }, row{ { 1.f, 0.77f, 0.34f, 1.f }, 1.f } };
		std::vector<glm::vec2> places;
		float y = 1.45f;
		for (const row& each : rows) {
			float x = -3.125f;
			const auto place = [&](scn::material_desc worn) {
				places.push_back({ x, y });
				add_shape("shapes/sphere.geom.desc", scn::mesh_view{ 0, 323, 0, 1584 },
					glm::scale(glm::translate(glm::mat4{ 1.f }, glm::vec3{ x, y, k_away }), glm::vec3{ 1.12f }), painted(each.albedo, std::move(worn)));
				x += 1.25f;
			};
			place(material({ "LIGHTS_ENABLED" }));
			for (const float roughness : { 1.f, 0.75f, 0.5f, 0.3f, 0.12f }) {
				scn::material_desc worn = material({}, "shaders/pbr.shader.desc");
				worn.set_uniform("metallic", json::value(each.metallic));
				worn.set_uniform("roughness", json::value(roughness));
				place(std::move(worn));
			}
			y -= 1.45f;
		}
		return places;
	}

	scn::camera_component& balls_camera(const glm::ivec2& size)
	{
		auto& reg = world->state();
		auto& camera = reg.get<scn::camera_component>(reg.view<scn::camera_component>().front());
		camera.m_viewport = scn::viewport{ glm::ivec4{ 0, 0, size } };
		camera.ortho_size = 4.5f;
		camera.far_distance = 40.f;
		return camera;
	}

	// The top row first.
	test_util::text_golden::picture snap(const glm::ivec2& size)
	{
		constexpr int frames = 8;
		BOOST_REQUIRE_EQUAL(run_frames(frames), frames);
		BOOST_TEST(validating_driver()->state().total() == 0u);
		const rnd::driver::texture_handle drawn = textures().binding(textures().id_of(target)).handle;
		BOOST_REQUIRE(static_cast<bool>(drawn));
		const std::vector<std::byte> rows_up = storage.require<rnd::render_system>().get_driver()->read_texture(drawn, { 0, 0, size });
		const std::size_t row_bytes = static_cast<std::size_t>(size.x) * 4;
		BOOST_REQUIRE_EQUAL(rows_up.size(), row_bytes * size.y);
		test_util::text_golden::picture shown{ .size = size, .rgba = std::vector<std::byte>(rows_up.size()) };
		for (int line = 0; line < size.y; ++line) {
			std::memcpy(shown.rgba.data() + row_bytes * line, rows_up.data() + row_bytes * (size.y - 1 - line), row_bytes);
		}
		return shown;
	}

	// The fixture has a sky of one colour in place of the engine's pictures (mount_repo_res); a person has to see the real one.
	void use_the_real_sky()
	{
		auto& rs = storage.require<res::resource_system>();
		for (const char* face : { "right", "left", "top", "bottom", "front", "back" }) {
			const std::string name = std::string{ "skybox/" } + face + ".jpg";
			std::ifstream file(std::filesystem::path{ SNK_CORE_RES_DIR } / name, std::ios::binary);
			const std::string picture{ std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
			BOOST_REQUIRE_MESSAGE(picture.size() > 10000u, name << " is no picture of a sky");
			BOOST_REQUIRE(rs.store(res::tag::make(name), test_util::to_bytes(picture)));
		}
	}

	// The scene lit as `left` and as `right` side by side, in the display pipeline (top) and in the linear one.
	void keep_both_lights(const char* name, const glm::ivec2& size, const lighting& left, const lighting& right)
	{
		auto& reg = world->state();
		const entt::entity camera = reg.view<scn::camera_component>().front();
		use_the_real_sky();
		const entt::entity sky = test_util::add_sky(*world, storage.require<res::resource_system>(), res::tag::make("skybox/sky_material.desc"), 0.f);
		const entt::entity sun = reg.create();
		test_util::text_golden::picture sheet{ .size = size * 2, .rgba = std::vector<std::byte>(static_cast<std::size_t>(size.x) * size.y * 16) };
		for (const bool linear : { false, true }) {
			if (linear) {
				reg.emplace<scn::camera_pipeline>(camera).pipeline = storage.require<res::resource_system>().engine_file("pipelines/linear.pipeline.desc");
			}
			for (const bool on_the_right : { false, true }) {
				const lighting& lit = on_the_right ? right : left;
				reg.emplace_or_replace<scn::directional_light>(sun, scn::directional_light{ .direction = { -0.5f, -0.8f, -0.2f, 0.f },
					.diffuse = { 0.9f, 0.9f, 0.9f, 1.f }, .ambient = { lit.ambient, lit.ambient, lit.ambient, 1.f }, .specular = glm::vec4{ 0.f }, .cast_shadows = true });
				reg.patch<scn::sky_component>(sky, [&](scn::sky_component& changed) { changed.ambient = lit.sky; changed.reflection = lit.reflection; });
				if (lit.reflection > 0.f) wait_for_the_mirror();
				const auto shown = snap(size);
				const std::size_t row_bytes = static_cast<std::size_t>(size.x) * 4;
				for (int line = 0; line < size.y; ++line) {
					const std::size_t to = (static_cast<std::size_t>(line + (linear ? size.y : 0)) * 2 + (on_the_right ? 1 : 0)) * row_bytes;
					std::memcpy(sheet.rgba.data() + to, shown.rgba.data() + row_bytes * line, row_bytes);
				}
				const std::size_t middle = (static_cast<std::size_t>(size.y / 2) * size.x + size.x / 2) * 4;
				BOOST_TEST(std::to_integer<int>(shown.rgba[middle]) > 20, "nothing in the middle");
			}
		}
		test_util::text_golden::write_png(std::filesystem::path("ui_scene_review") / name, sheet);
	}
};

BOOST_FIXTURE_TEST_CASE(TheBallsOfTheMetalRoughMaterial_AreKeptForReview, review_fixture, * tt::disabled())
{
	const glm::ivec2 size{ 1200, 720 };
	use_linear(*world);
	balls_camera(size);
	const std::vector<glm::vec2> places = place_balls();
	auto& reg = world->state();
	reg.emplace<scn::directional_light>(reg.create(), scn::directional_light{ .direction = { -0.5f, -0.7f, -0.8f, 0.f },
		.diffuse = { 0.95f, 0.95f, 0.95f, 1.f }, .ambient = { 0.5f, 0.5f, 0.5f, 1.f }, .specular = glm::vec4{ 0.f } });
	const auto shown = snap(size);
	test_util::text_golden::write_png(std::filesystem::path("ui_scene_review") / "material_balls.png", shown);

	for (const glm::vec2& at : places) {
		const glm::ivec2 pixel{ (at / glm::vec2{ 7.5f, -4.5f } + 0.5f) * glm::vec2{ size } };
		const int red = std::to_integer<int>(shown.rgba[(static_cast<std::size_t>(pixel.y) * size.x + pixel.x) * 4]);
		BOOST_TEST(red > 75, "no ball at " << at.x << ", " << at.y << ": red " << red);
	}
}

// #2043: for the owner's choice of the light of a new project.
BOOST_FIXTURE_TEST_CASE(TheBallsUnderTheSky_AreKeptForReview, review_fixture, * tt::disabled())
{
	const glm::ivec2 size{ 800, 480 };
	balls_camera(size);
	place_balls();
	keep_both_lights("sky_balls.png", size, k_by_sun, k_by_sky);
}

// #2185: the same balls without and with what they mirror of the sky.
BOOST_FIXTURE_TEST_CASE(TheBallsThatMirrorTheSky_AreKeptForReview, review_fixture, * tt::disabled())
{
	const glm::ivec2 size{ 800, 480 };
	balls_camera(size);
	place_balls();
	keep_both_lights("sky_reflection_balls.png", size, k_by_sky, { .sky = 0.2f, .reflection = 1.f });
}

// The first scene of a new project without its sparks: the numbers are those of its level.
BOOST_FIXTURE_TEST_CASE(TheFirstSceneUnderTheSky_IsKeptForReview, review_fixture, * tt::disabled())
{
	const glm::ivec2 size{ 800, 480 };
	auto& reg = world->state();
	const entt::entity eye = reg.view<scn::camera_component>().front();
	auto& camera = reg.get<scn::camera_component>(eye);
	camera.projection = scn::camera_projection::perspective;
	camera.fov = 45.f;
	camera.far_distance = 100.f;
	camera.m_viewport = scn::viewport{ glm::ivec4{ 0, 0, size } };
	const glm::mat4 one{ 1.f };
	const auto turned = [&one](const glm::vec3& at, float yaw) {
		return glm::rotate(glm::translate(one, at), glm::radians(yaw), glm::vec3{ 0.f, 1.f, 0.f });
	};
	reg.get<scn::world_transform>(eye).world = glm::rotate(turned({ 1.375f, 1.5f, -0.625f }, 30.25f), glm::radians(-28.25f), glm::vec3{ 1.f, 0.f, 0.f });

	scn::material_desc grey = *storage.require<res::resource_system>()
		.require_sync<scn::material_desc>(res::tag::make("materials/default_lit.mat.desc")).get_sync();
	add_shape("shapes/plane.geom.desc", scn::mesh_view{ 0, 4, 0, 6 },
		glm::scale(glm::translate(one, glm::vec3{ 0.f, -1.125f, -3.f }), glm::vec3{ 6.f, 1.f, 6.f }), std::move(grey));
	const json::array orange{ 1.f, 0.55f, 0.12f, 1.f };
	add_shape("shapes/box.geom.desc", scn::mesh_view{ 0, 24, 0, 36 }, turned({ 0.f, 0.f, -3.f }, 20.f), painted(orange, material({ "LIGHTS_ENABLED" })));
	add_shape("shapes/sphere.geom.desc", scn::mesh_view{ 0, 323, 0, 1584 },
		glm::scale(glm::translate(one, glm::vec3{ -0.6875f, -0.9375f, -2.375f }), glm::vec3{ 0.375f }), painted(orange, material({}, "shaders/unlit.shader.desc")));
	keep_both_lights("sky_first_scene.png", size, k_by_sun, k_by_sky);
}

// #2039, #2071: the engine's transparent material lets half of what is behind it through, and the light a face turns to
// changes its colour, not how much it lets through.
BOOST_AUTO_TEST_CASE(TheTransparentMaterial_IsDrawnHalfOverWhatIsBehindIt, * tt::disabled())
{
	add_quad({ -0.5f, -0.5f, -2.5f }, res::tag::make("materials/unlit.mat.desc"));
	face_the_camera(add_quad(k_bottom_left, res::tag::make("materials/transparent.mat.desc")), 1.f, 1.f);
	// Only the transparent path reads the material's alpha so: a lit opaque material a little under 1 stays drawn.
	scn::material_desc solid = material({ "LIGHTS_ENABLED" });
	solid.set_uniform("albedo", boost::json::array{ 0.75f, 0.75f, 0.75f, 0.9f });
	face_the_camera(add_quad(k_bottom_right, std::move(solid)), 1.f, 1.f);
	auto& reg = world->state();

	draw();
	// Without a light it is black, and half of the unlit 0.75 is left.
	BOOST_TEST_CONTEXT("no light") { check_point(glm::vec2{ k_bottom_left }, { 96, 96, 96 }); }

	reg.emplace<scn::directional_light>(reg.create(), scn::directional_light{ .direction = { 0.f, 0.f, -1.f, 0.f },
		.diffuse = { 0.5f, 0.5f, 0.5f, 1.f }, .ambient = { 0.25f, 0.25f, 0.25f, 1.f }, .specular = glm::vec4{ 0.f } });
	draw();
	// Half of 0.75 * 0.75 over half of 0.75.
	BOOST_TEST_CONTEXT("facing the light") { check_point(glm::vec2{ k_bottom_left }, { 167, 167, 167 }); }
	BOOST_TEST_CONTEXT("opaque of alpha 0.9") { check_point(glm::vec2{ k_bottom_right }, { 143, 143, 143 }); }
}

// #2042: the numbers of EPIC-86 section 7.2. What light does not change keeps its colour; the light adds up as light does.
BOOST_AUTO_TEST_CASE(TheLinearPipeline_AddsLightAndBlendsInLinearColour, * tt::disabled())
{
	auto& reg = world->state();
	use_linear(*world);
	add_quad(k_bottom_left, res::tag::make("materials/unlit.mat.desc"));
	add_quad(k_top_left + glm::vec3{ 0.f, 0.f, -0.5f }, res::tag::make("materials/unlit.mat.desc"));
	face_the_camera(add_quad(k_top_left, res::tag::make("materials/transparent.mat.desc")), 1.f, 1.f);
	scn::material_desc white = material({ "LIGHTS_ENABLED" });
	white.set_uniform("albedo", json::array{ 1.f, 1.f, 1.f, 1.f });
	face_the_camera(add_quad(k_bottom_right, white), 1.f, 1.f);
	const entt::entity sun = reg.create();
	const auto shine = [&](float diffuse, float ambient) {
		reg.emplace_or_replace<scn::directional_light>(sun, scn::directional_light{ .direction = { 0.f, 0.f, -1.f, 0.f },
			.diffuse = { diffuse, diffuse, diffuse, 1.f }, .ambient = { ambient, ambient, ambient, 1.f }, .specular = glm::vec4{ 0.f } });
	};

	shine(0.f, 0.f);
	draw();
	BOOST_TEST_CONTEXT("unlit 0.75") { check_point(glm::vec2{ k_bottom_left }, { 191, 191, 191 }); }
	BOOST_TEST_CONTEXT("half black over it") { check_point(glm::vec2{ k_top_left }, { 140, 140, 140 }); }
	BOOST_TEST_CONTEXT("nothing drawn") { check_pixel(96, 32, { 0, 0, 0, 0 }); }
	shine(0.5f, 0.f);
	draw();
	BOOST_TEST_CONTEXT("a light of 0.5") { check_point(glm::vec2{ k_bottom_right }, { 128, 128, 128 }); }
	shine(0.5f, 0.5f);
	draw();
	BOOST_TEST_CONTEXT("and an ambient of 0.5") { check_point(glm::vec2{ k_bottom_right }, { 175, 175, 175 }); }
	shine(1.f, 1.f);
	draw();
	BOOST_TEST_CONTEXT("twice white") { check_point(glm::vec2{ k_bottom_right }, { 252, 252, 252 }); }
}

struct linear_picture_fixture : gl_picture_fixture
{
	// A second view of the same square over the picture's.
	scn::world_context& add_layer(scn::camera_clear clear, bool linear)
	{
		auto& above = add_shown_world("above", target, { 0, 0, k_side, k_side });
		auto& camera = linear ? use_linear(above) : above.state().get<scn::camera_component>(above.state().view<scn::camera_component>().front());
		camera.layer = 1;
		camera.clear = clear;
		return above;
	}

	void in_world(scn::world_context& other, const std::function<void()>& make)
	{
		scn::world_context* const kept = std::exchange(world, &other);
		make();
		world = kept;
	}

	void add_red_spark(const glm::vec3& place, float red = 0.2f, float glow = 1.f)
	{
		auto& reg = world->state();
		const entt::entity node = reg.create();
		reg.emplace<scn::world_transform>(node).world[3] = glm::vec4{ place, 1.f };
		auto& emitter = reg.emplace<scn::particle_emitter>(node);
		emitter.rate = 0.f;
		emitter.burst = 1;
		emitter.speed = { 0.f, 0.f };
		emitter.lifetime = { 100.f, 100.f };
		emitter.size = { 0.8f, 0.8f };
		emitter.color_start = emitter.color_end = glm::vec4{ red, 0.f, 0.f, 1.f };
		emitter.blend = scn::particles::blend_mode::additive;
		emitter.glow = glow;
	}

	scn::material_desc unlit(float red, float green, float blue)
	{
		scn::material_desc out = material({}, "shaders/unlit.shader.desc");
		out.set_uniform("albedo", json::array{ red, green, blue, 1.f });
		return out;
	}

	void check_layers(bool lower_linear, bool upper_linear)
	{
		if (lower_linear) use_linear(*world);
		for (const glm::vec3& place : { k_bottom_left, k_bottom_right, k_top_left }) add_quad(place, unlit(0.75f, 0.75f, 0.75f));
		in_world(add_layer(scn::camera_clear::depth, upper_linear), [&] {
			add_quad(k_bottom_left, unlit(0.f, 0.75f, 0.f));
			face_the_camera(add_quad(k_bottom_right, res::tag::make("materials/transparent.mat.desc")), 1.f, 1.f);
		});
		draw();
		BOOST_TEST_CONTEXT("opaque above") { check_point(glm::vec2{ k_bottom_left }, { 0, 191, 0 }); }
		BOOST_TEST_CONTEXT("half black above") { check_point(glm::vec2{ k_bottom_right }, { 96, 96, 96 }); }
		BOOST_TEST_CONTEXT("nothing above") { check_point(glm::vec2{ k_top_left }, { 191, 191, 191 }); }
	}

	// The engine's linear pipeline with `edit` applied to its JSON, for the camera of the picture.
	void use_edited(std::string_view name, const std::function<void(json::object&)>& edit)
	{
		auto& rs = storage.require<res::resource_system>();
		const auto file = rs.require_sync<res::text_resource>(rs.engine_file("pipelines/linear.pipeline.desc")).get_sync();
		BOOST_REQUIRE(file);
		json::object pipeline = json::parse(std::string{ file->str() }).as_object();
		edit(pipeline);
		const res::tag tag = res::tag::make(std::format("pipelines/__{}__.pipeline.desc", name));
		BOOST_REQUIRE(rs.store(tag, test_util::to_bytes(json::serialize(pipeline))));
		auto& reg = world->state();
		reg.emplace_or_replace<scn::camera_pipeline>(reg.view<scn::camera_component>().front()).pipeline = tag;
	}

	static json::object& pass_of(json::object& pipeline, std::string_view name)
	{
		for (json::value& pass : pipeline.at("passes").as_array()) {
			if (pass.at("name").as_string() == name) return pass.as_object();
		}
		throw std::runtime_error("no pass " + std::string{ name });
	}
};

struct bloom_picture_fixture : linear_picture_fixture
{
	void use_bloom(double strength)
	{
		use_edited("bloom", [strength](json::object& pipeline) {
			pipeline.at("settings").at("bloom").as_object()["default"] = strength;
		});
	}

	// 25 times as bright as white.
	scn::material_desc burning(float emissive = 4.f)
	{
		scn::material_desc out = unlit(0.f, 0.f, 0.f);
		out.set_uniform("emissive", json::array{ emissive, emissive, emissive, 1.f });
		return out;
	}

	void add_fire(const glm::vec3& place) { face_the_camera(add_quad(place, burning()), 0.25f, 0.25f); }

	// The picture in a window of `size`, its rows from the bottom.
	std::vector<std::byte> drawn_view(const glm::ivec2& size)
	{
		auto& reg = world->state();
		reg.get<scn::camera_component>(reg.view<scn::camera_component>().front()).m_viewport = scn::viewport{ glm::ivec4{ 0, 0, size } };
		constexpr int frames = 8;
		BOOST_REQUIRE_EQUAL(run_frames(frames), frames);
		BOOST_TEST(validating_driver()->state().total() == 0u);
		const rnd::driver::texture_handle drawn = textures().binding(textures().id_of(target)).handle;
		BOOST_REQUIRE(static_cast<bool>(drawn));
		std::vector<std::byte> pixels = storage.require<rnd::render_system>().get_driver()->read_texture(drawn, { 0, 0, size });
		BOOST_REQUIRE_EQUAL(pixels.size(), static_cast<std::size_t>(size.x) * size.y * 4);
		return pixels;
	}

	static int red_of(const std::vector<std::byte>& pixels, const glm::ivec2& size, const glm::ivec2& at)
	{
		return std::to_integer<int>(pixels[(static_cast<std::size_t>(at.y) * size.x + at.x) * 4]);
	}

	struct look
	{
		double strength;
		double threshold;
	};

	// The scene with each of the looks, from left to right: for a person to look at, uploaded by CI from ui_scene_review/. As a rule
	// without bloom, with a weak one, and with a weak one that starts at 1.5.
	void keep_for_review(const std::string& name, const std::vector<look>& looks = { { 0.0, 1.0 }, { 0.25, 1.0 }, { 0.25, 1.5 } })
	{
		constexpr glm::ivec2 size{ 480, 360 };
		auto& reg = world->state();
		reg.get<scn::camera_component>(reg.view<scn::camera_component>().front()).ortho_size = 3.f;
		test_util::text_golden::picture shown{ .size = { size.x * static_cast<int>(looks.size()), size.y }, .rgba = {} };
		const std::size_t row = static_cast<std::size_t>(size.x) * 4;
		shown.rgba.resize(row * looks.size() * size.y);
		std::size_t column = 0;
		for (const look& each : looks) {
			use_edited(std::format("review{}", column), [&each](json::object& pipeline) {
				pipeline.at("settings").at("bloom").as_object()["default"] = each.strength;
				pass_of(pipeline, "bloom_down1").at("params").as_object()["threshold"] = each.threshold;
			});
			const std::vector<std::byte> rows_up = drawn_view(size);
			for (int line = 0; line < size.y; ++line) {
				std::memcpy(shown.rgba.data() + (row * looks.size() * line + row * column), rows_up.data() + row * (size.y - 1 - line), row);
			}
			++column;
		}
		test_util::text_golden::write_png(std::filesystem::path("ui_scene_review") / (name + ".png"), shown);
	}

	void shine(float diffuse, float ambient)
	{
		auto& reg = world->state();
		reg.emplace<scn::directional_light>(reg.create(), scn::directional_light{ .direction = { 0.f, 0.f, -1.f, 0.f },
			.diffuse = { diffuse, diffuse, diffuse, 1.f }, .ambient = { ambient, ambient, ambient, 1.f }, .specular = glm::vec4{ 0.f } });
	}

	void add_plate(const glm::vec3& place, const glm::vec2& size, const glm::vec3& colour, bool lit)
	{
		scn::material_desc look = lit ? material({ "LIGHTS_ENABLED" }) : unlit(0.f, 0.f, 0.f);
		look.set_uniform("albedo", json::array{ colour.r, colour.g, colour.b, 1.f });
		face_the_camera(add_quad(place, std::move(look)), size.x, size.y);
	}

	// An effect of the engine as it is a second after its start. The world's time has to stand.
	void add_effect(std::string_view file, const glm::vec3& place, const std::function<void(scn::particle_emitter&)>& change = {})
	{
		auto& rs = storage.require<res::resource_system>();
		const auto text = rs.require_sync<res::text_resource>(rs.engine_file(file)).get_sync();
		BOOST_REQUIRE(text);
		const json::value prefab = json::parse(std::string{ text->str() });
		scn::particle_emitter_desc desc;
		desc.deserialize(storage.require<desc::desc_system>(), prefab.at("components").at("particles").as_object());
		auto& reg = world->state();
		const entt::entity node = reg.create();
		reg.emplace<scn::world_transform>(node).world[3] = glm::vec4{ place, 1.f };
		scn::assemble_particle_emitter(reg, node, desc, "effect");
		auto& emitter = reg.get<scn::particle_emitter>(node);
		emitter.prewarm = 1.f;
		if (change) change(emitter);
	}

	std::vector<color> grid() const
	{
		std::vector<color> out;
		for (float y = -0.95f; y < 1.f; y += 0.1f) {
			for (float x = -0.95f; x < 1.f; x += 0.1f) out.push_back(pixel_at({ x, y }));
		}
		return out;
	}
};

// #2045: only light above white glows.
BOOST_FIXTURE_TEST_CASE(APictureNoBrighterThanWhite_IsTheSameWithBloom, bloom_picture_fixture, * tt::disabled())
{
	add_quad(k_bottom_left, unlit(1.f, 1.f, 1.f));
	add_quad(k_bottom_right, unlit(0.75f, 0.2f, 0.f));
	face_the_camera(add_quad(k_bottom_right + glm::vec3{ -0.3f, 0.3f, 0.5f }, res::tag::make("materials/transparent.mat.desc")), 1.f, 1.f);
	use_linear(*world);
	draw();
	const std::vector<color> without = grid();
	use_bloom(1.0);
	draw();
	BOOST_TEST((grid() == without));
}

BOOST_FIXTURE_TEST_CASE(AFire_GlowsAllAround_AndLessTheFartherFromIt, bloom_picture_fixture, * tt::disabled())
{
	constexpr float pixel = 2.f / static_cast<float>(k_side);
	add_fire({ 0.f, 0.f, -2.f });
	use_linear(*world);
	draw();
	BOOST_TEST_CONTEXT("without bloom") { check_point({ 16.5f * pixel, 0.f }, { 0, 0, 0 }); }
	use_bloom(0.25);
	draw();
	int nearer = 255;
	for (const float distance : { 12.5f, 20.5f, 32.5f, 48.5f }) {
		BOOST_TEST_CONTEXT(distance << " pixels from the middle") {
			const float at = distance * pixel;
			const float half = 0.5f * pixel;
			const int right = pixel_at({ at, half })[0];
			BOOST_TEST(right < nearer);
			BOOST_TEST(right > 10);
			for (const glm::vec2& side : { glm::vec2{ -at, half }, glm::vec2{ half, at }, glm::vec2{ half, -at } }) {
				BOOST_TEST(std::abs(pixel_at(side)[0] - right) <= 2);
			}
			nearer = right;
		}
	}
}

// The picture of a window twice as high is the same picture: its glow takes the same share of it.
BOOST_FIXTURE_TEST_CASE(TheGlow_TakesTheSameShareOfAnyWindow, bloom_picture_fixture, * tt::disabled())
{
	face_the_camera(add_quad({ 0.f, 0.f, -2.f }, burning()), 0.2f, 0.2f);
	use_bloom(0.25);
	constexpr std::array shares{ 0.08f, 0.1f, 0.125f };
	std::array<int, shares.size()> wanted{};
	for (const int height : { 1080, 720, 1440 }) {
		const glm::ivec2 size{ height, height };
		const std::vector<std::byte> pixels = drawn_view(size);
		for (std::size_t i = 0; i < shares.size(); ++i) {
			const int found = red_of(pixels, size, { height / 2 + static_cast<int>(height * shares[i]), height / 2 });
			if (height == 1080) wanted[i] = found;
			BOOST_TEST(found > 20);
			BOOST_TEST(std::abs(found - wanted[i]) <= 4, height << " rows, " << shares[i] << " of them from the middle: " << found << ", not " << wanted[i]);
		}
	}
}

// In 1080 rows the first copy is half of the picture, as the look was chosen: the size of the window changes nothing there.
BOOST_FIXTURE_TEST_CASE(TheGlowIn1080Rows_IsThatOfAHalvedPicture, bloom_picture_fixture, * tt::disabled())
{
	add_fire({ 0.11f, 0.07f, -2.f });
	face_the_camera(add_quad({ -0.3f, 0.2f, -2.f }, burning()), 0.013f, 0.013f);
	constexpr glm::ivec2 size{ 641, 1080 };
	use_bloom(1.0);
	const std::vector<std::byte> shown = drawn_view(size);

	auto& rs = storage.require<res::resource_system>();
	const auto file = rs.require_sync<res::text_resource>(rs.engine_file("shaders/bloom_down.frag")).get_sync();
	BOOST_REQUIRE(file);
	std::string halving{ file->str() };
	const std::string_view measured = "round(vec2(abs(dFdx(texel.x)), abs(dFdy(texel.y))) * 64.0) / 64.0";
	const std::size_t at = halving.find(measured);
	BOOST_REQUIRE(at != std::string::npos);
	halving.replace(at, measured.size(), "vec2(2.0)");
	BOOST_REQUIRE(rs.store(res::tag::make("shaders/__halving__.frag"), test_util::to_bytes(halving)));
	use_edited("halved", [](json::object& pipeline) {
		pipeline.at("settings").at("bloom").as_object()["default"] = 1.0;
		json::object& first = pipeline.at("targets").at("bloom1").as_object();
		first.erase("height");
		first["size"] = "scaled";
		first["scale"] = 0.5;
		pass_of(pipeline, "bloom_down1")["shader"] = json::object{ { "vertex", "engine://shaders/composition.vert" },
			{ "fragment", "res://shaders/__halving__.frag" } };
	});
	BOOST_TEST((drawn_view(size) == shown));
	use_edited("without", [](json::object&) {});
	BOOST_TEST((drawn_view(size) != shown));
}

// Two by two pixels of light. In 2160 rows samples that pass some pixels by would lose it at every other place. In 900 the copy is
// no whole part of the window, and the glow changes the most.
BOOST_FIXTURE_TEST_CASE(ASmallSparkInALargeWindow_GlowsWhereverItIs, bloom_picture_fixture, * tt::disabled())
{
	const entt::entity spark = add_quad({ 0.f, 0.f, -2.f }, burning(8.f));
	use_bloom(1.0);
	struct window { int height; float allowed; };
	for (const window& each : { window{ 2160, 1.45f }, window{ 900, 1.6f } }) {
		const glm::ivec2 size{ 256, each.height };
		const float pixel = 2.f / static_cast<float>(size.y);
		int least = std::numeric_limits<int>::max();
		int most = 0;
		for (int moved = 0; moved < 5; ++moved) {
			world->state().get<scn::world_transform>(spark).world[3] = glm::vec4{ glm::vec2{ static_cast<float>(moved) * pixel }, -2.f, 1.f };
			face_the_camera(spark, 2.f * pixel, 2.f * pixel);
			const std::vector<std::byte> pixels = drawn_view(size);
			int light = 0;
			for (int y = -40; y < 40; ++y) {
				for (int x = -40; x < 40; ++x) light += red_of(pixels, size, size / 2 + glm::ivec2{ x, y });
			}
			least = std::min(least, light);
			most = std::max(most, light);
		}
		BOOST_TEST_MESSAGE("the light of the spark in " << each.height << " rows: " << least << " to " << most);
		BOOST_TEST(least > 50000);
		BOOST_TEST(static_cast<float>(most) < each.allowed * static_cast<float>(least), each.height << " rows: " << least << " to " << most);
	}
}

BOOST_FIXTURE_TEST_CASE(TheGlow_IsDrawnInAViewOfAnyShape, bloom_picture_fixture, * tt::disabled())
{
	face_the_camera(add_quad({ 0.f, 0.f, -2.f }, burning()), 4.f, 1.2f);
	use_bloom(1.0);
	for (const glm::ivec2& size : { glm::ivec2{ 1, 1 }, glm::ivec2{ 3, 2 }, glm::ivec2{ 2, 900 }, glm::ivec2{ 900, 2 }, glm::ivec2{ 200, 700 },
			glm::ivec2{ 5, 5 }, glm::ivec2{ 128, 128 } }) {
		BOOST_TEST_CONTEXT(size.x << " by " << size.y) {
			const std::vector<std::byte> pixels = drawn_view(size);
			BOOST_TEST(red_of(pixels, size, size / 2) > 200);
			// Black without the glow: the fire ends at 0.8 of the height.
			if (size.y >= 128) BOOST_TEST(red_of(pixels, size, { size.x / 2, size.y * 84 / 100 }) > 20);
		}
	}
}

BOOST_FIXTURE_TEST_CASE(AWhiteSurfaceUnderABrightSun_IsKeptForReview, bloom_picture_fixture, * tt::disabled())
{
	shine(1.6f, 0.45f);
	add_plate({ 0.f, 0.f, -4.f }, { 4.f, 3.f }, { 0.3f, 0.3f, 0.3f }, false);
	add_plate({ 0.f, -0.2f, -3.f }, { 2.4f, 1.6f }, { 1.f, 1.f, 1.f }, true);
	add_plate({ -0.6f, -0.2f, -2.f }, { 0.6f, 0.8f }, { 0.8f, 0.2f, 0.15f }, true);
	add_plate({ 0.6f, -0.2f, -2.f }, { 0.6f, 0.8f }, { 0.2f, 0.35f, 0.8f }, true);
	keep_for_review("bloom_white_surface");
}

BOOST_FIXTURE_TEST_CASE(ACardTable_IsKeptForReview, bloom_picture_fixture, * tt::disabled())
{
	shine(0.9f, 0.25f);
	add_plate({ 0.f, 0.f, -4.f }, { 4.f, 3.f }, { 0.35f, 0.22f, 0.14f }, true);
	for (const float x : { -1.2f, 0.f, 1.2f }) {
		add_plate({ x, 0.f, -3.f }, { 0.9f, 1.4f }, { 0.92f, 0.75f, 0.24f }, false);
		add_plate({ x, 0.f, -2.5f }, { 0.8f, 1.3f }, { 0.95f, 0.93f, 0.88f }, true);
		add_plate({ x, 0.2f, -2.f }, { 0.65f, 0.7f }, { 0.25f, 0.45f, 0.6f }, true);
	}
	keep_for_review("bloom_card_table");
}

// A fire, the engine's sparks and a lamp beside a card. Without bloom, 0.25, 0.5 and 1.
BOOST_FIXTURE_TEST_CASE(AFireSparksAndALamp_AreKeptForReview, bloom_picture_fixture, * tt::disabled())
{
	storage.require<scn::context_manager>().set_time_scale("level", 0.f);
	shine(0.9f, 0.25f);
	add_plate({ 0.f, 0.f, -4.f }, { 4.f, 3.f }, { 0.13f, 0.14f, 0.2f }, false);
	add_plate({ 0.f, -1.3f, -3.5f }, { 4.f, 0.4f }, { 0.35f, 0.22f, 0.14f }, true);
	add_plate({ 1.55f, -0.5f, -3.f }, { 0.6f, 0.9f }, { 0.95f, 0.93f, 0.88f }, true);
	scn::material_desc bulb = unlit(0.f, 0.f, 0.f);
	bulb.set_uniform("emissive", json::array{ 2.4f, 2.f, 1.4f, 1.f });
	face_the_camera(add_quad({ 1.05f, 0.35f, -2.5f }, std::move(bulb)), 0.25f, 0.25f);
	auto& reg = world->state();
	const entt::entity lamp = reg.create();
	reg.emplace<scn::world_transform>(lamp, scn::world_transform{ glm::translate(glm::mat4{ 1.f }, glm::vec3{ 1.05f, 0.35f, -2.2f }) });
	reg.emplace<scn::point_light>(lamp, scn::point_light{ .color = { 1.f, 0.85f, 0.6f, 1.f }, .range = 4.f });
	add_effect("particles/sparks.prefab.desc", { -0.1f, -1.1f, -2.f });
	add_effect("particles/sparks.prefab.desc", { -1.3f, -1.1f, -2.f }, [](scn::particle_emitter& fire) {
		fire.rate = 120.f;
		fire.cone_angle = 12.f;
		fire.speed = { 0.4f, 1.1f };
		fire.lifetime = { 0.5f, 1.f };
		fire.gravity = { 0.f, 1.5f, 0.f };
		fire.size = { 0.35f, 0.05f };
		fire.color_end = { 1.f, 0.15f, 0.02f, 0.f };
	});
	keep_for_review("bloom_fire", { { 0.0, 1.5 }, { 0.25, 1.5 }, { 0.5, 1.5 }, { 1.0, 1.5 } });
	for (const auto [entity, runtime] : world->state().view<scn::particle_runtime>().each()) {
		BOOST_TEST(runtime.emitter.living().size() > 50u);
	}
}

// The number of the project reaches the shader of a pipeline that is already built.
BOOST_FIXTURE_TEST_CASE(TheBloomOfTheProject_IsDrawnAsItIsSet, bloom_picture_fixture, * tt::disabled())
{
	add_fire({ 0.f, 0.f, -2.f });
	use_linear(*world);
	const auto glow_at = [&](std::optional<float> strength) {
		rnd::set_project_bloom(strength);
		draw();
		return pixel_at({ 0.4f, 0.f })[0];
	};
	const int weak = glow_at(0.25f);
	BOOST_TEST(weak > 20);
	BOOST_TEST(glow_at(0.75f) > weak + 20);
	BOOST_TEST(glow_at(0.f) == 0);
	BOOST_TEST(glow_at(std::nullopt) == 0);
}

BOOST_FIXTURE_TEST_CASE(TwoViewsOfOneTexture_DoNotGlowIntoEachOther, bloom_picture_fixture, * tt::disabled())
{
	const res::tag halves = res::tag::make("gl_picture/bloom_halves.desc");
	BOOST_REQUIRE(storage.require<res::resource_system>().store(halves, test_util::to_bytes(std::string{
		R"({"__type":"texture_2d_desc","name":"halves","header":{"usage":["color_target","sampled"],)"
		R"("data":{"extent":{"width":128,"height":128},"format":"RGBA8"}}})" })));
	auto& reg = world->state();
	auto& left = reg.get<scn::camera_component>(reg.view<scn::camera_component>().front());
	left.m_viewport = scn::viewport{ glm::ivec4{ 0, 0, k_side / 2, k_side } };
	left.color_targets[0] = halves;
	use_bloom(1.0);
	add_fire({ 0.35f, 0.f, -2.f });
	in_world(add_shown_world("right", halves, { k_side / 2, 0, k_side / 2, k_side }), [&] { use_bloom(1.0); });
	draw(halves);
	BOOST_TEST(pixel_at({ -0.4f, 0.f })[0] > 100);
	for (const int x : { k_side / 2, k_side / 2 + 2, k_side - 1 }) {
		BOOST_TEST_CONTEXT("column " << x) { check_pixel(x, k_side / 2, { 0, 0, 0, 0 }); }
	}
}

BOOST_FIXTURE_TEST_CASE(AFireOfAnUpperLayer_GlowsOverTheLowerOne, bloom_picture_fixture, * tt::disabled())
{
	use_linear(*world);
	face_the_camera(add_quad({ 0.f, 0.f, -2.5f }, unlit(0.5f, 0.5f, 0.5f)), 2.f, 2.f);
	in_world(add_layer(scn::camera_clear::depth, true), [&] {
		use_bloom(0.25);
		add_fire({ 0.f, 0.f, -2.f });
	});
	draw();
	BOOST_TEST(pixel_at({ 0.2f, 0.f })[0] > pixel_at({ 0.8f, 0.f })[0] + 20);
	for (const color& found : grid()) BOOST_TEST(found[0] >= 126);
}

// A shader that divides by nothing spoils its own pixels, not the picture around them.
BOOST_FIXTURE_TEST_CASE(PixelsThatAreNoNumbers_DoNotSpread, bloom_picture_fixture, * tt::disabled())
{
	auto& rs = storage.require<res::resource_system>();
	const auto broken = [&](std::string_view name, std::string_view value) {
		const std::string path = std::format("shaders/__broken_{}__", name);
		BOOST_REQUIRE(rs.store(res::tag::make(path + ".frag"), test_util::to_bytes(std::format(
			"#version 450 core\nout vec4 frag;\nvoid main() {{ frag = vec4(vec3(uintBitsToFloat({}u)), 1.0); }}\n", value))));
		BOOST_REQUIRE(rs.store(res::tag::make(path + ".shader.desc"), test_util::to_bytes(std::format(
			R"({{"__type":"shader_desc","__version":1,"vertex":"res://shaders/scene.vert","fragment":"res://{}.frag"}})", path))));
		return material({}, path + ".shader.desc");
	};
	face_the_camera(add_quad({ -0.5f, 0.f, -2.f }, broken("nan", "0x7FC00000")), 0.25f, 0.25f);
	face_the_camera(add_quad({ 0.5f, 0.f, -2.f }, broken("infinity", "0x7F800000")), 0.25f, 0.25f);
	use_bloom(1.0);
	draw();
	for (const float middle : { -0.5f, 0.5f }) {
		for (const glm::vec2& beside : { glm::vec2{ 0.15f, 0.f }, glm::vec2{ -0.15f, 0.f }, glm::vec2{ 0.f, 0.3f }, glm::vec2{ 0.f, -0.8f } }) {
			check_point(glm::vec2{ middle, 0.f } + beside, { 0, 0, 0 });
		}
	}
}

// What is laid over the finished picture is no light of the scene.
BOOST_FIXTURE_TEST_CASE(ALayerOverTheFinishedPicture_DoesNotGlow, bloom_picture_fixture, * tt::disabled())
{
	use_bloom(1.0);
	in_world(add_layer(scn::camera_clear::depth, false), [&] { add_fire({ 0.f, 0.f, -2.f }); });
	draw();
	check_point({ 0.05f, 0.05f }, { 255, 255, 255 });
	check_point({ 0.2f, 0.f }, { 0, 0, 0 });
}

// #1788: a mirrored object, whose triangles go the other way round on the screen, shows the sides that any other shows.
BOOST_FIXTURE_TEST_CASE(AMirroredObject_IsCulledFromTheSideAnyOtherIs, linear_picture_fixture, * tt::disabled())
{
	// Not brighter: the tone curve changes a full green.
	const res::tag green = pin_material(unlit(0.f, 0.5f, 0.f));
	face_the_camera(add_quad(k_bottom_left, green), 1.f, 1.f);
	face_the_camera(add_quad(k_bottom_right, green), -1.f, 1.f);
	add_quad(k_top_left, green);
	glm::mat4& mirrored_away = world->state().get<scn::world_transform>(add_quad(k_top_right, green)).world;
	mirrored_away[0] = -mirrored_away[0];

	auto& reg = world->state();
	glm::mat4& camera = reg.get<scn::world_transform>(reg.view<scn::camera_component>().front()).world;
	struct culled { const char* cull; bool faces; bool backs; };
	for (const culled& each : { culled{ "none", true, true }, culled{ "back", true, false }, culled{ "front", false, true },
			culled{ "front_and_back", false, false } }) {
		use_edited(std::format("cull_{}", each.cull), [&each](json::object& pipeline) {
			pass_of(pipeline, "opaque").at("state").as_object()["cull"] = each.cull;
		});
		for (const float side : { 1.f, -1.f }) {
			camera[0].x = side;
			draw();
			BOOST_TEST_CONTEXT("cull " << each.cull << (side < 0.f ? ", a mirrored camera" : "")) {
				const color faces = each.faces ? color{ 0, 128, 0 } : color{ 0, 0, 0 };
				const color backs = each.backs ? color{ 0, 128, 0 } : color{ 0, 0, 0 };
				for (const glm::vec3& place : { k_bottom_left, k_bottom_right }) check_point(glm::vec2{ place }, faces);
				for (const glm::vec3& place : { k_top_left, k_top_right }) check_point(glm::vec2{ place }, backs);
			}
		}
	}
}

// #2042: the layers of one picture, each with its own pipeline: they meet as finished pictures.
BOOST_FIXTURE_TEST_CASE(ALinearLayer_LiesOverALinearOneByItsAlpha, linear_picture_fixture, * tt::disabled()) { check_layers(true, true); }
BOOST_FIXTURE_TEST_CASE(ALinearLayer_LiesOverADisplayOneByItsAlpha, linear_picture_fixture, * tt::disabled()) { check_layers(false, true); }
BOOST_FIXTURE_TEST_CASE(ADisplayLayer_LiesOverALinearOneByItsAlpha, linear_picture_fixture, * tt::disabled()) { check_layers(true, false); }

// Twice white on the monitor goes through Neutral once, as beside it: twice it would be 242.
BOOST_FIXTURE_TEST_CASE(TheWorldOnAMonitorOfALinearScene_HasTheCurveOnce, linear_picture_fixture, * tt::disabled())
{
	auto& rs = storage.require<res::resource_system>();
	const res::tag linear = rs.engine_file("pipelines/linear.pipeline.desc");
	storage.require<rnd::render_system>().set_default_pipeline(linear);
	const res::tag content = res::tag::make("levels/__monitor_world__.prefab.desc");
	BOOST_REQUIRE(rs.store(content, test_util::to_bytes(std::string{ R"({"__type":"prefab_desc","__version":5,"children":[
		{"__id":"00000000000000c1","name":"cam","components":{"camera":{"__type":"camera_desc","__version":2,
			"color_targets":["memory://__monitor_rt"],"viewport":[0,0,64,64]}}}]})" })));
	scn::material_desc bright = unlit(1.f, 1.f, 1.f);
	bright.set_uniform("emissive", json::array{ 1.f, 1.f, 1.f, 1.f });
	add_quad(k_bottom_right, bright);
	scn::material_desc screen = material({ "USE_TXM_AS_DIFFUSE" });
	screen.samplers_textures.push_back(res::tag::make("textures/white.txm.desc"));
	const entt::entity monitor = add_quad(k_bottom_left, screen);
	auto& reg = world->state();
	scn::embedded_world inner;
	inner.content = content;
	inner.name = "inner";
	reg.emplace<scn::embedded_world>(monitor, std::move(inner));
	reg.emplace<scn::world_display>(monitor);
	draw();
	scn::world_context* const shown = storage.require<scn::context_manager>().get_set("level").embedded_world_of(*world, monitor);
	BOOST_REQUIRE(shown);
	in_world(*shown, [&] { add_quad({ 0.f, 0.f, -1.f }, bright); });
	draw();
	BOOST_TEST_CONTEXT("beside the monitor") { check_point(glm::vec2{ k_bottom_right }, { 252, 252, 252 }); }
	BOOST_TEST_CONTEXT("on it") { check_point(glm::vec2{ k_bottom_left }, { 252, 252, 252 }); }
}

// A camera that clears nothing goes on with the depth of the layer below.
BOOST_FIXTURE_TEST_CASE(ALinearLayerThatClearsNothing_IsHiddenByTheOneBelow, linear_picture_fixture, * tt::disabled())
{
	use_linear(*world);
	for (const glm::vec3& place : { k_bottom_left, k_bottom_right }) add_quad(place, unlit(0.75f, 0.75f, 0.75f));
	in_world(add_layer(scn::camera_clear::none, true), [&] {
		add_quad(k_bottom_left + glm::vec3{ 0.f, 0.f, -1.f }, unlit(0.f, 0.75f, 0.f));
		add_quad(k_bottom_right + glm::vec3{ 0.f, 0.f, 1.f }, unlit(0.f, 0.75f, 0.f));
	});
	draw();
	BOOST_TEST_CONTEXT("behind the quad below") { check_point(glm::vec2{ k_bottom_left }, { 191, 191, 191 }); }
	BOOST_TEST_CONTEXT("before it") { check_point(glm::vec2{ k_bottom_right }, { 0, 191, 0 }); }
}

BOOST_FIXTURE_TEST_CASE(TwoLinearViewsBesideEachOther_KeepToTheirHalves, linear_picture_fixture, * tt::disabled())
{
	// Only a texture with a desc is larger than the view that draws into it.
	const res::tag halves = res::tag::make("gl_picture/halves.desc");
	BOOST_REQUIRE(storage.require<res::resource_system>().store(halves, test_util::to_bytes(std::string{
		R"({"__type":"texture_2d_desc","name":"halves","header":{"usage":["color_target","sampled"],)"
		R"("data":{"extent":{"width":128,"height":128},"format":"RGBA8"}}})" })));
	const glm::vec3 middle{ 0.f, 0.f, -2.f };
	auto& left = use_linear(*world);
	left.m_viewport = scn::viewport{ glm::ivec4{ 0, 0, k_side / 2, k_side } };
	left.color_targets[0] = halves;
	add_quad(middle, unlit(0.75f, 0.75f, 0.75f));
	auto& right = add_shown_world("right", halves, { k_side / 2, 0, k_side / 2, k_side });
	use_linear(right);
	in_world(right, [&] { add_quad(middle, unlit(0.f, 0.75f, 0.f)); });
	draw(halves);
	check_pixel(k_side / 4, k_side / 2, { 191, 191, 191, 255 });
	check_pixel(k_side * 3 / 4, k_side / 2, { 0, 191, 0, 255 });
	check_pixel(k_side / 4, 4, { 0, 0, 0, 0 });
}

// Twice white by each curve: cut, Neutral at half the exposure (1.0), ACES. And a colour past every range is no black.
BOOST_FIXTURE_TEST_CASE(TheCurveAndTheExposure_AreParamsOfThePass, linear_picture_fixture, * tt::disabled())
{
	auto& reg = world->state();
	scn::material_desc white = material({ "LIGHTS_ENABLED" });
	white.set_uniform("albedo", json::array{ 1.f, 1.f, 1.f, 1.f });
	face_the_camera(add_quad(k_bottom_left, white), 1.f, 1.f);
	scn::material_desc blinding = material({}, "shaders/unlit.shader.desc");
	blinding.set_uniform("albedo", json::array{ 1.f, 1.f, 1.f, 1.f });
	blinding.set_uniform("emissive", json::array{ 1e6f, 1e6f, 1e6f, 1.f });
	add_quad(k_bottom_right, blinding);
	reg.emplace<scn::directional_light>(reg.create(), scn::directional_light{ .direction = { 0.f, 0.f, -1.f, 0.f },
		.diffuse = glm::vec4{ 1.f }, .ambient = glm::vec4{ 1.f }, .specular = glm::vec4{ 0.f } });
	struct setting { const char* name; int curve; double exposure; int shown; };
	for (const setting& each : { setting{ "cut", 0, 1.0, 255 }, setting{ "neutral", 1, 0.5, 243 }, setting{ "aces", 2, 1.0, 245 } }) {
		BOOST_TEST_CONTEXT(each.name) {
			use_edited(each.name, [&](json::object& pipeline) {
				pass_of(pipeline, "tonemap_texture")["params"] = json::object{ { "curve", each.curve }, { "exposure", each.exposure } };
			});
			draw();
			check_point(glm::vec2{ k_bottom_left }, { each.shown, each.shown, each.shown });
			BOOST_TEST(pixel_at(glm::vec2{ k_bottom_right })[0] >= 250);
		}
	}
}

struct sky_picture_fixture : linear_picture_fixture
{
	entt::entity add_sky(std::string_view name, const test_util::sky_colors& colors, float ambient, int channels = 4)
	{
		auto& rs = storage.require<res::resource_system>();
		const res::tag sky = test_util::store_sky(rs, name, colors, channels);
		BOOST_REQUIRE(sky.is_valid());
		return test_util::add_sky(*world, rs, sky, ambient);
	}

	scn::material_desc white(scn::material_desc worn, float alpha = 1.f)
	{
		worn.set_uniform("albedo", json::array{ 1.f, 1.f, 1.f, alpha });
		return worn;
	}

	entt::entity add_mirrored_sky(std::string_view name, const test_util::sky_colors& colors, float reflection)
	{
		const entt::entity sky = add_sky(name, colors, 0.f);
		world->state().get<scn::sky_component>(sky).reflection = reflection;
		return sky;
	}

	// Of what it mirrors, a white metal of k_smooth shows this looked at straight on.
	static constexpr float k_smooth = 0.05f;
	static constexpr float k_mirrored_share = 1.f - 0.55f * k_smooth;

	scn::material_desc metal(float roughness)
	{
		scn::material_desc worn = white(material({}, "shaders/pbr.shader.desc"));
		worn.set_uniform("metallic", json::value(1.f));
		worn.set_uniform("roughness", json::value(roughness));
		return worn;
	}
};

// #2043: the light of a sky is measured as any other: a white matte surface under a sky of one colour has it.
BOOST_FIXTURE_TEST_CASE(AWhiteSurfaceUnderASkyOfOneColour_HasThatColour, sky_picture_fixture, * tt::disabled())
{
	face_the_camera(add_quad(k_bottom_left, white(material({ "LIGHTS_ENABLED" }))), 1.f, 1.f);
	scn::material_desc rough = white(material({}, "shaders/pbr.shader.desc"));
	rough.set_uniform("metallic", json::value(0.f));
	rough.set_uniform("roughness", json::value(1.f));
	face_the_camera(add_quad(k_bottom_right, std::move(rough)), 1.f, 1.f);
	const color sky{ 102, 153, 204 };
	add_sky("plain", test_util::sky_of({ 102, 153, 204 }), 1.f);

	draw();
	BOOST_TEST_CONTEXT("the sky") { check_point({ 0.5f, 0.5f }, sky); }
	BOOST_TEST_CONTEXT("phong") { check_point(glm::vec2{ k_bottom_left }, sky); }
	BOOST_TEST_CONTEXT("metal/rough") { check_point(glm::vec2{ k_bottom_right }, sky); }
	use_linear(*world);
	draw();
	BOOST_TEST_CONTEXT("phong, linear") { check_point(glm::vec2{ k_bottom_left }, sky); }
	BOOST_TEST_CONTEXT("metal/rough, linear") { check_point(glm::vec2{ k_bottom_right }, sky); }
}

// #2181: a grey picture may have one channel, which the driver alone would show as red.
BOOST_FIXTURE_TEST_CASE(ASkyOfOneChannel_IsGrey_AsIsItsLight, sky_picture_fixture, * tt::disabled())
{
	face_the_camera(add_quad(k_bottom_left, white(material({ "LIGHTS_ENABLED" }))), 1.f, 1.f);
	add_sky("grey", test_util::sky_of({ 153, 0, 0 }), 1.f, 1);
	const color grey{ 153, 153, 153 };
	const auto check = [&] {
		draw();
		BOOST_TEST_CONTEXT("the sky") { check_point({ 0.5f, 0.5f }, grey); }
		BOOST_TEST_CONTEXT("its light") { check_point(glm::vec2{ k_bottom_left }, grey); }
	};
	check();
	use_linear(*world);
	BOOST_TEST_CONTEXT("linear") { check(); }
}

// The camera goes round with a quad before it and sees the sky beside it: what a side is lit with is compared with what is seen there.
BOOST_FIXTURE_TEST_CASE(EverySideOfAThing_IsLitByTheSkySeenThere, sky_picture_fixture, * tt::disabled())
{
	add_sky("six", { { { 204, 51, 51 }, { 51, 204, 51 }, { 51, 51, 204 }, { 204, 204, 51 }, { 51, 204, 204 }, { 204, 51, 204 } } }, 1.f);
	const entt::entity quad = add_quad(k_bottom_left, white(material({ "LIGHTS_ENABLED" })));
	face_the_camera(quad, 1.f, 1.f);
	auto& reg = world->state();
	const glm::mat4 before_the_camera = reg.get<scn::world_transform>(quad).world;
	const entt::entity eye = reg.view<scn::camera_component>().front();
	auto& camera = reg.get<scn::camera_component>(eye);
	camera.projection = scn::camera_projection::perspective;
	camera.fov = 90.f;

	std::array<color, 6> lit{};
	std::array<color, 6> seen{};
	for (std::size_t side = 0; side < 6; ++side) {
		glm::vec3 normal{ 0.f };
		normal[static_cast<glm::length_t>(side / 2)] = side % 2 == 0 ? 1.f : -1.f;
		const glm::vec3 up = side / 2 == 1 ? glm::vec3{ 0.f, 0.f, 1.f } : glm::vec3{ 0.f, 1.f, 0.f };
		const glm::mat4 turn{ glm::vec4{ glm::cross(up, normal), 0.f }, glm::vec4{ up, 0.f }, glm::vec4{ normal, 0.f }, glm::vec4{ 0.f, 0.f, 0.f, 1.f } };
		reg.get<scn::world_transform>(eye).world = turn;
		reg.get<scn::world_transform>(quad).world = turn * before_the_camera;
		draw();
		lit[side] = pixel_at({ -0.25f, -0.25f });
		// The camera looks away from where the quad does.
		seen[side ^ 1u] = pixel_at({ 0.5f, 0.5f });
	}
	const auto light_of = [](const color& shown) { return rnd::linear_of(glm::vec3{ shown[0], shown[1], shown[2] } / 255.f); };
	for (std::size_t side = 0; side < 6; ++side) {
		BOOST_TEST_CONTEXT("side " << side) {
			// The form factors of a cube: the face before the surface and each of the four beside it.
			glm::vec3 expected = light_of(seen[side]) * 0.5541f;
			for (std::size_t other = 0; other < 6; ++other) {
				if (other / 2 != side / 2) expected += light_of(seen[other]) * 0.1115f;
			}
			expected = glm::convertLinearToSRGB(expected) * 255.f;
			for (std::size_t channel = 0; channel < 3; ++channel) {
				const float wanted = expected[static_cast<glm::length_t>(channel)];
				BOOST_TEST(std::abs(static_cast<float>(lit[side][channel]) - wanted) <= 3.f, "channel " << channel << ": " << lit[side][channel] << ", expected " << wanted);
			}
		}
	}
}

// Seen from the +X side a surface turned to +Z mirrors what is at -X, which is red here; it is turned to green.
BOOST_FIXTURE_TEST_CASE(ASmoothMetal_ShowsTheSkyItMirrors_AndARoughOneThatOfItsNormal, sky_picture_fixture, * tt::disabled())
{
	add_sky("two", { { { 220, 0, 0 }, {}, {}, {}, {}, { 0, 220, 0 } } }, 1.f);
	auto& reg = world->state();
	const entt::entity eye = reg.view<scn::camera_component>().front();
	auto& camera = reg.get<scn::camera_component>(eye);
	camera.projection = scn::camera_projection::perspective;
	camera.fov = 45.f;
	reg.get<scn::world_transform>(eye).world = glm::translate(
		glm::rotate(glm::mat4{ 1.f }, glm::radians(60.f), glm::vec3{ 0.f, 1.f, 0.f }), glm::vec3{ 0.f, 0.f, 2.f });
	const auto shown = [&](float roughness) {
		const entt::entity quad = add_quad(glm::vec3{ 0.f }, metal(roughness));
		face_the_camera(quad, 1.f, 1.f);
		draw();
		reg.destroy(quad);
		return pixel_at({ 0.f, 0.f });
	};
	const color smooth = shown(0.1f);
	const color rough = shown(1.f);
	BOOST_TEST(smooth[0] > smooth[1] + 20, "smooth: " << smooth[0] << ' ' << smooth[1]);
	BOOST_TEST(rough[1] > rough[0] + 20, "rough: " << rough[0] << ' ' << rough[1]);
}

// #2185
BOOST_FIXTURE_TEST_CASE(ASmoothMetal_IsAsBrightAsTheSkyItMirrors, sky_picture_fixture, * tt::disabled())
{
	face_the_camera(add_quad(k_bottom_left, metal(k_smooth)), 1.f, 1.f);
	add_mirrored_sky("mirrored", test_util::sky_of({ 102, 153, 204 }), 1.f);
	const glm::vec3 sky = glm::vec3{ 102.f, 153.f, 204.f };
	const auto check = [this](const glm::vec3& expected) {
		check_point(glm::vec2{ k_bottom_left }, { static_cast<int>(expected.x + 0.5f), static_cast<int>(expected.y + 0.5f), static_cast<int>(expected.z + 0.5f) });
	};

	draw();
	check(sky * k_mirrored_share);
	use_linear(*world);
	draw();
	BOOST_TEST_CONTEXT("linear") { check(glm::convertLinearToSRGB(rnd::linear_of(sky / 255.f) * k_mirrored_share) * 255.f); }
}

// The camera looks along -Z or -X at a small mirror turned to show the direction `mirrored`, then along that direction at the sky itself.
BOOST_FIXTURE_TEST_CASE(ASmoothMetal_ShowsWhatOneSeesInTheDirectionItMirrors, sky_picture_fixture, * tt::disabled())
{
	add_mirrored_sky("six", { { { 204, 51, 51 }, { 51, 204, 51 }, { 51, 51, 204 }, { 204, 204, 51 }, { 51, 204, 204 }, { 204, 51, 204 } } }, 1.f);
	auto& reg = world->state();
	const entt::entity eye = reg.view<scn::camera_component>().front();
	auto& camera = reg.get<scn::camera_component>(eye);
	camera.projection = scn::camera_projection::perspective;
	camera.fov = 45.f;
	const entt::entity mirror = add_quad(glm::vec3{ 0.f }, metal(k_smooth));

	const auto turned_to = [](const glm::vec3& z) {
		const glm::vec3 beside = glm::normalize(glm::cross(std::abs(z.y) < 0.9f ? glm::vec3{ 0.f, 1.f, 0.f } : glm::vec3{ 1.f, 0.f, 0.f }, z));
		return glm::mat4{ glm::vec4{ beside, 0.f }, glm::vec4{ glm::cross(z, beside), 0.f }, glm::vec4{ z, 0.f }, glm::vec4{ 0.f, 0.f, 0.f, 1.f } };
	};
	struct look { glm::vec3 along; glm::vec3 mirrored; };
	// Off the middle of the faces, so that a direction with two axes swapped or one turned round is another face.
	const std::array looks{
		look{ { 0.f, 0.f, -1.f }, { 0.9f, 0.3f, 0.2f } }, look{ { 0.f, 0.f, -1.f }, { -0.9f, 0.3f, 0.2f } },
		look{ { 0.f, 0.f, -1.f }, { 0.2f, 0.9f, 0.3f } }, look{ { 0.f, 0.f, -1.f }, { 0.2f, -0.9f, 0.3f } },
		look{ { 0.f, 0.f, -1.f }, { 0.3f, 0.2f, 0.9f } }, look{ { -1.f, 0.f, 0.f }, { 0.2f, 0.3f, -0.9f } } };
	for (const look& each : looks) {
		const glm::vec3 mirrored = glm::normalize(each.mirrored);
		// face_the_camera turns the quad's normal to +Z.
		reg.get<scn::world_transform>(mirror).world = glm::mat4{ 1.f };
		face_the_camera(mirror, 1.f, 1.f);
		glm::mat4 at = turned_to(glm::normalize(mirrored - each.along)) * reg.get<scn::world_transform>(mirror).world;
		at[3] = glm::vec4{ each.along * 1.5f, 1.f };
		reg.get<scn::world_transform>(mirror).world = at;
		reg.get<scn::world_transform>(eye).world = turned_to(-each.along);
		draw();
		const color shown = pixel_at({ 0.f, 0.f });
		reg.get<scn::world_transform>(eye).world = turned_to(-mirrored);
		draw();
		const color seen = pixel_at({ 0.f, 0.f });
		// The rest is the share a mirror keeps and what it adds at a slant.
		const bool same = std::ranges::equal(shown, seen, [](int a, int b) { return std::abs(a - b) <= 12; });
		BOOST_TEST(same, "mirrored " << mirrored.x << ' ' << mirrored.y << ' ' << mirrored.z << ": " << shown[0] << ' ' << shown[1] << ' ' << shown[2]
			<< ", seen there " << seen[0] << ' ' << seen[1] << ' ' << seen[2]);
	}
}

BOOST_FIXTURE_TEST_CASE(TheRougherAMetal_TheNearerToTheMeanOfTheSkyItIs, sky_picture_fixture, * tt::disabled())
{
	// The camera looks along -Z, the quad mirrors what is at +Z: the face that is read for -Z, the last.
	add_mirrored_sky("one_side", { { {}, {}, {}, {}, {}, { 220, 0, 0 } } }, 1.f);
	const auto shown = [&](float roughness) {
		const entt::entity quad = add_quad(k_bottom_left, metal(roughness));
		face_the_camera(quad, 1.f, 1.f);
		draw();
		world->state().destroy(quad);
		return pixel_at(glm::vec2{ k_bottom_left })[0];
	};
	const int smooth = shown(k_smooth);
	const int half = shown(0.5f);
	const int rough = shown(1.f);
	BOOST_TEST(smooth > 200, smooth);
	BOOST_TEST(half < smooth, half);
	BOOST_TEST(rough < half - 10, rough);
	BOOST_TEST(rough > 40, rough);
}

BOOST_FIXTURE_TEST_CASE(ASkyThatDoesNotReflect_LeavesThePictureAsItWas, sky_picture_fixture, * tt::disabled())
{
	auto& reg = world->state();
	const entt::entity sky = add_sky("not_mirrored", { { { 204, 51, 51 }, { 51, 204, 51 }, { 51, 51, 204 }, { 204, 204, 51 }, { 51, 204, 204 }, { 204, 51, 204 } } }, 0.5f);
	face_the_camera(add_quad(k_bottom_left, metal(0.1f)), 1.f, 1.f);
	face_the_camera(add_quad(k_bottom_right, white(material({ "LIGHTS_ENABLED" }))), 1.f, 1.f);
	const auto points = [this] { return std::array{ pixel_at(glm::vec2{ k_bottom_left }), pixel_at(glm::vec2{ k_bottom_right }) }; };
	draw();
	const auto before = points();
	reg.patch<scn::sky_component>(sky, [](scn::sky_component& changed) { changed.reflection = 1.f; });
	wait_for_the_mirror();
	draw();
	const auto mirrored = points();
	BOOST_TEST((mirrored[0] != before[0]));
	BOOST_TEST((mirrored[1] == before[1]), "phong mirrors nothing");
	reg.patch<scn::sky_component>(sky, [](scn::sky_component& changed) { changed.reflection = 0.f; });
	draw();
	BOOST_TEST((points() == before));
}

// The sky lights what is seen through as it does the rest, and does not change what is seen through or cut out.
BOOST_FIXTURE_TEST_CASE(GlassAndACutout_AreLitByTheSky_AndLetThroughAsMuchAsBefore, sky_picture_fixture, * tt::disabled())
{
	auto& reg = world->state();
	const entt::entity sky = add_sky("white", test_util::sky_of({ 255, 255, 255 }), 0.f);
	for (const glm::vec3& place : { k_bottom_left, k_bottom_right }) {
		add_quad(place + glm::vec3{ 0.f, 0.f, -0.5f }, res::tag::make("materials/unlit.mat.desc"));
	}
	face_the_camera(add_quad(k_bottom_left, res::tag::make("materials/transparent.mat.desc")), 1.f, 1.f);
	scn::material_desc glass = white(material({}, "shaders/pbr_mix.shader.desc"), 0.5f);
	glass.queue = scn::pass_queue::MIX;
	glass.set_uniform("metallic", json::value(0.f));
	glass.set_uniform("roughness", json::value(1.f));
	face_the_camera(add_quad(k_bottom_right, std::move(glass)), 1.f, 1.f);
	scn::material_desc holed = material({ "LIGHTS_ENABLED", "USE_TXM_AS_DIFFUSE" });
	holed.samplers_textures.push_back(atlas("gl_picture/sky_holed", 120, [](int column, int) { return column < 2 ? 0 : 255; }));
	face_the_camera(add_quad(k_top_left, holed), 1.f, 1.f);
	add_quad(k_top_left + glm::vec3{ 0.f, 0.f, -1.f }, unlit(0.f, 1.f, 0.f));

	const auto check = [&](const color& phong, const color& pbr) {
		draw();
		BOOST_TEST_CONTEXT("phong glass") { check_point(glm::vec2{ k_bottom_left }, phong); }
		BOOST_TEST_CONTEXT("metal/rough glass") { check_point(glm::vec2{ k_bottom_right }, pbr); }
		const auto is_green = [this](float x) { return pixel_at(glm::vec2{ k_top_left } + glm::vec2{ x, 0.1f }) == color{ 0, 255, 0 }; };
		BOOST_TEST(is_green(-0.25f));
		BOOST_TEST(!is_green(0.25f));
	};
	check({ 96, 96, 96 }, { 96, 96, 96 });
	reg.patch<scn::sky_component>(sky, [](scn::sky_component& changed) { changed.ambient = 0.5f; });
	check({ 143, 143, 143 }, { 159, 159, 159 });
}

struct sky_worlds_fixture : sky_picture_fixture
{
	// Two worlds on one texture, as on two monitors, and a third over the first with an empty background: it has no sky of its own.
	// Half of the light of its sky is on the thing of each, or mirrored by it.
	void check_worlds(bool mirrored);
};

void sky_worlds_fixture::check_worlds(bool mirrored)
{
	const res::tag halves = res::tag::make("gl_picture/sky_halves.desc");
	BOOST_REQUIRE(storage.require<res::resource_system>().store(halves, test_util::to_bytes(std::string{
		R"({"__type":"texture_2d_desc","name":"sky_halves","header":{"usage":["color_target","sampled"],)"
		R"("data":{"extent":{"width":128,"height":128},"format":"RGBA8"}}})" })));
	const glm::ivec4 left_half{ 0, 0, k_side / 2, k_side };
	const auto add_white = [&](const glm::vec3& place, float height) {
		face_the_camera(add_quad(place, mirrored ? metal(k_smooth) : white(material({ "LIGHTS_ENABLED" }))), 0.6f, height);
	};
	const auto add_own_sky = [&](std::string_view name, const test_util::sky_color& its) {
		if (mirrored) add_mirrored_sky(name, test_util::sky_of(its), 0.5f);
		else add_sky(name, test_util::sky_of(its), 0.5f);
	};
	const int lit = mirrored ? static_cast<int>(100.f * k_mirrored_share + 0.5f) : 100;
	auto& left = world->state().get<scn::camera_component>(world->state().view<scn::camera_component>().front());
	left.m_viewport = scn::viewport{ left_half };
	left.color_targets[0] = halves;
	add_white({ 0.f, 0.f, -2.f }, 0.6f);
	add_own_sky("left", { 200, 0, 0 });
	in_world(add_shown_world("right", halves, { k_side / 2, 0, k_side / 2, k_side }), [&] {
		add_white({ 0.f, 0.f, -2.f }, 0.6f);
		add_own_sky("right", { 0, 0, 200 });
	});
	auto& above = add_shown_world("above", halves, left_half);
	auto& upper = above.state().get<scn::camera_component>(above.state().view<scn::camera_component>().front());
	upper.layer = 1;
	upper.clear = scn::camera_clear::depth;
	in_world(above, [&] { add_white({ 0.f, -0.75f, -2.f }, 0.3f); });

	draw(halves);
	check_pixel(k_side / 4, k_side / 2, { lit, 0, 0, 255 });
	check_pixel(k_side * 3 / 4, k_side / 2, { 0, 0, lit, 255 });
	BOOST_TEST_CONTEXT("the sky of the left world") { check_pixel(k_side / 4, 8, { 200, 0, 0, 255 }); }
	BOOST_TEST_CONTEXT("the layer over it") { check_pixel(k_side / 4, k_side * 7 / 8, { 0, 0, 0, 255 }); }
}

BOOST_FIXTURE_TEST_CASE(EveryWorldOfAPicture_IsLitByItsOwnSky, sky_worlds_fixture, * tt::disabled()) { check_worlds(false); }
BOOST_FIXTURE_TEST_CASE(EveryWorldOfAPicture_MirrorsItsOwnSky, sky_worlds_fixture, * tt::disabled()) { check_worlds(true); }

// #2040: an additive particle adds its light: 0.033 of red to the 0.523 of the quad, 197 on the screen.
BOOST_FIXTURE_TEST_CASE(AnAdditiveParticle_AddsItsLightInALinearView, linear_picture_fixture, * tt::disabled())
{
	use_linear(*world);
	add_quad(k_bottom_left + glm::vec3{ 0.f, 0.f, -0.5f }, res::tag::make("materials/unlit.mat.desc"));
	add_red_spark(k_bottom_left);
	draw();
	check_point(glm::vec2{ k_bottom_left }, { 197, 191, 191 });
}

// #2123: glow multiplies the light: 0.132 of red in place of 0.033.
BOOST_FIXTURE_TEST_CASE(AGlowingParticle_AddsMoreLightInALinearView, linear_picture_fixture, * tt::disabled())
{
	use_linear(*world);
	add_quad(k_bottom_left + glm::vec3{ 0.f, 0.f, -0.5f }, res::tag::make("materials/unlit.mat.desc"));
	add_red_spark(k_bottom_left, 0.2f, 4.f);
	draw();
	check_point(glm::vec2{ k_bottom_left }, { 212, 191, 191 });
}

// The neutral curve turns what is far brighter than white towards white: at glow 1 the green here is 165.
BOOST_FIXTURE_TEST_CASE(AGlowingParticle_IsNotCutAtWhite, linear_picture_fixture, * tt::disabled())
{
	use_linear(*world);
	add_quad(k_bottom_left + glm::vec3{ 0.f, 0.f, -0.5f }, res::tag::make("materials/unlit.mat.desc"));
	add_red_spark(k_bottom_left, 1.f, 8.f);
	draw();
	check_point(glm::vec2{ k_bottom_left }, { 254, 197, 197 });
}

// The usual view has no room above white.
BOOST_FIXTURE_TEST_CASE(AGlowingParticle_LooksAsAnyOtherInAUsualView, linear_picture_fixture, * tt::disabled())
{
	add_quad(k_bottom_left + glm::vec3{ 0.f, 0.f, -0.5f }, res::tag::make("materials/unlit.mat.desc"));
	add_red_spark(k_bottom_left, 0.2f, 4.f);
	draw();
	check_point(glm::vec2{ k_bottom_left }, { 242, 191, 191 });
}

// The scene of the upper layer is empty under the particle: its light is added to the lower layer in screen numbers.
BOOST_FIXTURE_TEST_CASE(AnAdditiveParticle_OfAnUpperLinearLayer_AddsOverItsEmptyBackground, linear_picture_fixture, * tt::disabled())
{
	use_linear(*world);
	add_quad(k_bottom_left, unlit(0.75f, 0.75f, 0.75f));
	in_world(add_layer(scn::camera_clear::depth, true), [&] { add_red_spark(k_bottom_left); });
	draw();
	check_point(glm::vec2{ k_bottom_left }, { 242, 191, 191 });
}

// Over an empty background the thin glass has an alpha near nothing: the spark's light is not divided by it.
BOOST_FIXTURE_TEST_CASE(AnAdditiveParticle_InThinSmokeOfAnUpperLayer_StaysBright, linear_picture_fixture, * tt::disabled())
{
	use_linear(*world);
	add_quad(k_bottom_left, unlit(0.75f, 0.75f, 0.75f));
	in_world(add_layer(scn::camera_clear::depth, true), [&] {
		scn::material_desc smoke = *storage.require<res::resource_system>()
			.require_sync<scn::material_desc>(res::tag::make("materials/transparent.mat.desc")).get_sync();
		smoke.set_uniform("albedo", json::array{ 0.75f, 0.75f, 0.75f, 0.02f });
		face_the_camera(add_quad(k_bottom_left + glm::vec3{ 0.f, 0.f, -0.5f }, std::move(smoke)), 1.f, 1.f);
		add_red_spark(k_bottom_left, 0.8f);
	});
	draw();
	const auto pixel = pixel_at(glm::vec2{ k_bottom_left });
	BOOST_TEST(pixel[0] >= 250);
	// The smoke is black without a light: a fiftieth of the green behind it is gone.
	BOOST_TEST(pixel[1] >= 184);
	BOOST_TEST(pixel[1] <= 190);
}

// 0.5 is 0.214 of light, twice that by the intensity, and 174 on the screen.
BOOST_FIXTURE_TEST_CASE(ALampOfALinearView_DecodesItsColourAndNotItsIntensity, linear_picture_fixture, * tt::disabled())
{
	use_linear(*world);
	auto& reg = world->state();
	scn::material_desc white = material({ "LIGHTS_ENABLED" });
	white.set_uniform("albedo", json::array{ 1.f, 1.f, 1.f, 1.f });
	face_the_camera(add_quad(k_bottom_left, white), 1.f, 1.f);
	const entt::entity lamp = reg.create();
	reg.emplace<scn::world_transform>(lamp, scn::world_transform{ glm::translate(glm::mat4{ 1.f }, k_bottom_left + glm::vec3{ 0.f, 0.f, 1.f }) });
	reg.emplace<scn::point_light>(lamp, scn::point_light{ .color = glm::vec4{ 0.5f }, .intensity = 2.f, .range = 4.f });
	draw();
	check_point(glm::vec2{ k_bottom_left }, { 174, 174, 174 });
}

BOOST_FIXTURE_TEST_CASE(ACutoutOfALinearView_LetsWhatIsBehindItThrough, linear_picture_fixture, * tt::disabled())
{
	use_linear(*world);
	scn::material_desc holed = material({ "USE_TXM_AS_DIFFUSE" });
	holed.samplers_textures.push_back(atlas("gl_picture/linear_holed", 120, [](int column, int) { return column < 2 ? 0 : 255; }));
	add_quad(k_bottom_left, holed);
	add_quad(k_bottom_left + glm::vec3{ 0.f, 0.f, -1.f }, unlit(0.f, 0.75f, 0.f));
	draw();
	check_at(k_bottom_left, { 0.25f, 0.6f }, { 0, 191, 0 });
	check_at(k_bottom_left, { 0.625f, 0.625f }, cell_color(2, 2, 120));
}

// The sky fills the view: a layer below is hidden whatever alpha its picture has.
BOOST_FIXTURE_TEST_CASE(TheSkyOfALinearLayer_HidesTheOneBelow, linear_picture_fixture, * tt::disabled())
{
	use_linear(*world);
	add_quad(k_bottom_left, unlit(0.75f, 0.f, 0.f));
	const auto add_sky = [this] {
		auto& reg = world->state();
		const entt::entity sky = reg.create();
		reg.emplace<scn::local_transform>(sky);
		reg.emplace<scn::world_transform>(sky);
		reg.emplace<scn::renderable>(sky);
		reg.emplace<scn::sky_component>(sky);
		reg.emplace<scn::material_desc_component>(sky, scn::material_desc_component{
			storage.require<res::resource_system>().require<scn::material_desc>(res::tag::make("skybox/sky_material.desc")), true });
	};
	in_world(add_layer(scn::camera_clear::depth, true), add_sky);
	draw();
	draw();
	const color over_red = pixel_at(glm::vec2{ k_bottom_left });
	world->state().clear<scn::renderable>();
	draw();
	check_point(glm::vec2{ k_bottom_left }, over_red);
	check_pixel(k_side / 4, k_side * 3 / 4, { over_red[0], over_red[1], over_red[2], 255 });
}

// What a view of the window does: the pass writes the depth of the scene into the depth the lines are tested against. The window
// itself cannot be read back, so its depth stands in a texture here; the window's own program is built by the second camera.
BOOST_FIXTURE_TEST_CASE(TheDepthTheTonemapPassWrites_HidesLinesBehindThings, linear_picture_fixture, * tt::disabled())
{
	constexpr float pixel = 2.f / static_cast<float>(k_side);
	use_edited("own_depth", [](json::object& pipeline) {
		pipeline.at("targets").as_object()["shown"] = json::parse(R"({"format":"D32","size":"view"})");
		json::object& tonemap = pass_of(pipeline, "tonemap_texture");
		const json::object& screen = pass_of(pipeline, "tonemap_screen");
		for (const char* key : { "inputs", "state", "params" }) tonemap[key] = screen.at(key);
		tonemap["targets"] = json::parse(R"({"depth":{"name":"shown","load":"clear"}})");
		pass_of(pipeline, "debug_texture")["targets"] = json::parse(R"({"depth":{"name":"shown","load":"load"}})");
	});
	add_quad(k_bottom_left, unlit(0.75f, 0.75f, 0.75f));
	const auto patch = [&](const glm::vec3& corner) {
		scn::debug_draw::grid(world->state(), corner, { pixel, 0.f, 0.f }, { 0.f, 0.25f, 0.f }, { 16, 1 },
			{ .color = { 1.f, 0.f, 0.f, 1.f }, .seconds = 1e6f, .depth_test = true });
	};
	patch({ -0.625f, -0.625f, -5.f });
	patch({ -0.625f, -0.25f, -1.f });
	auto& window = add_shown_world("window", target, { 0, 0, k_side, k_side });
	use_linear(window).color_targets.clear();
	in_world(window, [&] { add_quad(k_bottom_left, unlit(0.75f, 0.75f, 0.75f)); });

	draw();
	BOOST_TEST_CONTEXT("behind the quad") { check_point({ -0.5f, -0.5f }, { 191, 191, 191 }); }
	BOOST_TEST_CONTEXT("before it") { check_point({ -0.5f, -0.1f }, { 255, 0, 0 }); }
	BOOST_TEST(storage.require<rnd::render_system>().shader_problems().empty());
}

// #2040: an additive particle adds its colour to what is behind it.
BOOST_AUTO_TEST_CASE(AnAdditiveParticle_AddsToWhatIsBehindIt, * tt::disabled())
{
	add_quad(k_bottom_left + glm::vec3{ 0.f, 0.f, -0.5f }, res::tag::make("materials/unlit.mat.desc"));
	auto& reg = world->state();
	const entt::entity node = reg.create();
	reg.emplace<scn::world_transform>(node).world[3] = glm::vec4{ k_bottom_left, 1.f };
	auto& emitter = reg.emplace<scn::particle_emitter>(node);
	emitter.rate = 0.f;
	emitter.burst = 1;
	emitter.speed = { 0.f, 0.f };
	emitter.lifetime = { 100.f, 100.f };
	emitter.size = { 0.8f, 0.8f };
	emitter.color_start = emitter.color_end = glm::vec4{ 0.2f, 0.f, 0.f, 1.f };
	emitter.blend = scn::particles::blend_mode::additive;

	draw();
	// 0.75 of the quad and 0.2 of the particle in red, the others as they were.
	check_point(glm::vec2{ k_bottom_left }, { 242, 191, 191 });
}

// #2039: the engine's unlit material keeps its colour under a light that leaves the lit one the ambient part alone.
BOOST_AUTO_TEST_CASE(AnUnlitMaterial_KeepsItsColour_WhereTheLitOneIsDark, * tt::disabled())
{
	add_quad(k_bottom_left, res::tag::make("materials/unlit.mat.desc"));
	add_quad(k_bottom_right, res::tag::make("materials/default_lit.mat.desc"));
	auto& reg = world->state();
	// Along the plane of the quads: nothing of it falls on them.
	reg.emplace<scn::directional_light>(reg.create(), scn::directional_light{ .direction = { 1.f, 0.f, 0.f, 0.f },
		.diffuse = { 0.5f, 0.5f, 0.5f, 1.f }, .ambient = { 0.25f, 0.25f, 0.25f, 1.f }, .specular = glm::vec4{ 0.f } });

	draw();
	BOOST_TEST_CONTEXT("unlit") { check_point(glm::vec2{ k_bottom_left }, { 191, 191, 191 }); }
	BOOST_TEST_CONTEXT("lit") { check_point(glm::vec2{ k_bottom_right }, { 48, 48, 48 }); }
}

// #2042: a project's shader that has a name snk_common.glsl took says so at its own line.
BOOST_AUTO_TEST_CASE(AProjectsShaderWithANameOfTheEngine_IsAProblemAtItsLine, * tt::disabled())
{
	auto& rs = storage.require<res::resource_system>();
	const std::array<std::pair<std::string, std::string>, 2> clashes{ {
		{ "__own_function__", "vec3 viewColor(vec3 color) { return color; }" }, { "__own_global__", "float linearView = 1.0;" } } };
	for (const auto& [name, line] : clashes) {
		BOOST_REQUIRE(rs.store(res::tag::make("shaders/" + name + ".frag"), test_util::to_bytes(
			"#version 450 core\n#include \"snk_common.glsl\"\n" + line + "\nout vec4 fragColor;\nvoid main() { fragColor = vec4(1.0); }\n")));
		BOOST_REQUIRE(rs.store(res::tag::make("shaders/" + name + ".shader.desc"), test_util::to_bytes(
			R"({"__type":"shader_desc","__version":1,"vertex":"res://shaders/scene.vert","fragment":"res://shaders/)" + name + R"(.frag"})")));
		add_quad(k_bottom_left, material({}, "shaders/" + name + ".shader.desc"));
	}
	draw();
	const auto problems = storage.require<rnd::render_system>().shader_problems();
	for (const auto& [name, line] : clashes) {
		BOOST_TEST(std::ranges::any_of(problems, [&](const rnd::shader_problem& problem) {
			return problem.file == res::tag::make("shaders/" + name + ".frag") && problem.line == 3;
		}), name);
	}
}

// #1676: a project's own shader reads its parameter with param_<name>(), the engine's common file included before the
// parameters or after them: of two objects of one material only the one with its own value changes.
BOOST_AUTO_TEST_CASE(AParameterOfAProjectsShader_IsTheObjectsOwn_InEitherIncludeOrder, * tt::disabled())
{
	auto& rs = storage.require<res::resource_system>();
	const auto common = rs.require_sync<res::text_resource>(res::tag::make("shaders/snk_common.glsl")).get_sync();
	BOOST_REQUIRE(common);
	const auto put = [&](const std::string& name, const std::string& text) {
		const res::tag tag{ "memory://gl_params/" + name };
		memory_files->files[tag] = test_util::to_bytes(text);
		return tag;
	};
	put("snk_common.glsl", common->str());
	const auto shader = [&](const std::string& name, const std::string& includes) {
		put(name + ".frag", "#version 450 core\n" + includes + "out vec4 fragColor;\nvoid main()\n{\n    float glow = param_glow();\n"
			"    fragColor = vec4(own_param_glow() ? 1.0 : 0.0, glow, tone, 1.0);\n}\n");
		put(name + ".shader.desc", R"({"__type":"shader_desc","__version":1,"vertex":"res://shaders/scene.vert","fragment":"memory://gl_params/)"
			+ name + R"(.frag","parameters":[{"name":"tone","type":"float","default":0.5},{"name":"glow","type":"float","default":0.25}]})");
		return res::tag{ "memory://gl_params/" + name + ".shader.desc" };
	};
	const std::string first = "#include \"snk_common.glsl\"\n";
	const std::string parameters = "#include \"snk_material_params.glsl\"\n";
	const auto pair = [&](const res::tag& desc, glm::vec3 plain_at, glm::vec3 own_at) {
		scn::material_desc made;
		made.queue = scn::pass_queue::OPAQUE;
		made.shader = rs.require<rnd::shader_desc>(desc);
		const res::tag shared = pin_material(std::move(made));
		add_quad(plain_at, shared);
		scn::material_params_override own;
		own.block = std::make_shared<const rnd::material_block>(rnd::layout_material_block({ { "glow", rnd::param_type::f32, 0 } }));
		own.mask = 1u;
		own.values[0].x = 0.75f;
		world->state().emplace<scn::material_params_override>(add_quad(own_at, shared), own);
	};
	pair(shader("common_first", first + parameters), k_bottom_left, k_bottom_right);
	pair(shader("common_last", parameters + first), k_top_left, k_top_right);

	draw();
	for (const glm::vec3& at : { k_bottom_left, k_top_left }) check_point(glm::vec2{ at }, { 0, 64, 128 });
	for (const glm::vec3& at : { k_bottom_right, k_top_right }) check_point(glm::vec2{ at }, { 255, 191, 128 });
}

// #1880: a sloping plane squeezed along the view faces the light more than it did, and is lit so, mirrored or not and by a
// normal map too; flattened to nothing along the view it faces the light whole.
BOOST_AUTO_TEST_CASE(ASlopingFace_ScaledUnevenly_IsLitByItsRealDirection, * tt::disabled())
{
	auto& reg = world->state();
	scn::material_desc white = material({ "LIGHTS_ENABLED" });
	white.set_uniform("albedo", json::array{ 1.f, 1.f, 1.f, 1.f });
	scn::material_desc mapped = material({ "LIGHTS_ENABLED", "USE_NORMAL_MAP" });
	mapped.set_uniform("albedo", json::array{ 1.f, 1.f, 1.f, 1.f });
	const res::tag straight = one_colour("gl_picture/straight_normal", { 128, 128, 255, 255 });
	for (int slot = 0; slot < 3; ++slot) mapped.samplers_textures.push_back(straight);
	const auto slope = [&](const glm::vec3& at, const glm::vec3& scale, const scn::material_desc& look) {
		const entt::entity e = add_quad(at, look);
		glm::mat4 placed = glm::scale(glm::translate(glm::mat4{ 1.f }, at), scale);
		placed = glm::rotate(placed, glm::radians(45.f), glm::vec3{ 1.f, 0.f, 0.f });
		reg.get<scn::local_transform>(e).local = placed;
		reg.get<scn::world_transform>(e).world = placed;
	};
	slope(k_bottom_left, { 1.f, 1.f, 0.25f }, white);
	slope(k_bottom_right, { 1.f, -1.f, 0.25f }, white);
	slope(k_top_left, { 1.f, 1.f, 0.25f }, mapped);
	slope(k_top_right, { 1.f, 1.f, 0.f }, white);
	reg.emplace<scn::directional_light>(reg.create(), scn::directional_light{ .direction = { 0.f, 0.f, -1.f, 0.f },
		.diffuse = { 0.5f, 0.5f, 0.5f, 1.f }, .ambient = { 0.25f, 0.25f, 0.25f, 1.f }, .specular = glm::vec4{ 0.f } });

	draw();
	// The plane's slope is 1 : 4 after the squeeze, so its normal is (0, 1, 4) / sqrt(17).
	const int sloping = static_cast<int>(std::lround(255.f * (0.25f + 0.5f * 4.f / std::sqrt(17.f))));
	BOOST_TEST_CONTEXT("squeezed") { check_point(glm::vec2{ k_bottom_left }, { sloping, sloping, sloping }); }
	BOOST_TEST_CONTEXT("squeezed and mirrored") { check_point(glm::vec2{ k_bottom_right }, { sloping, sloping, sloping }); }
	BOOST_TEST_CONTEXT("with a normal map") { check_point(glm::vec2{ k_top_left }, { sloping, sloping, sloping }); }
	BOOST_TEST_CONTEXT("flattened") { check_point(glm::vec2{ k_top_right }, { 191, 191, 191 }); }
}

// #1888: a camera as it is made by default tells a plate from one half a centimetre behind it, four units away. The pairs are mirrored:
// whichever plate is drawn last, one of them would show the plate behind.
BOOST_AUTO_TEST_CASE(ADefaultCamera_HidesAPlateRightBehindAnother, * tt::disabled())
{
	constexpr color red{ 255, 0, 0 };
	constexpr color green{ 0, 255, 0 };
	auto& reg = world->state();
	const auto plate = [&](float x, float z, const color& shown) {
		scn::material_desc look = material({});
		look.set_uniform("albedo", json::array{ shown[0] / 255.f, shown[1] / 255.f, 0.f, 1.f });
		const entt::entity e = add_quad({ x, 0.f, z }, look);
		constexpr float to_the_camera_and_tilted = 110.f;
		glm::mat4 at = glm::translate(glm::mat4{ 1.f }, glm::vec3{ x, 0.f, z });
		at = glm::rotate(at, glm::radians(to_the_camera_and_tilted), glm::vec3{ 1.f, 0.f, 0.f });
		at = glm::scale(at, glm::vec3{ 2.f, 1.f, 2.f });
		reg.get<scn::local_transform>(e).local = at;
		reg.get<scn::world_transform>(e).world = at;
	};
	constexpr float side = 1.2f;
	constexpr float distance = 4.f;
	constexpr float gap = 0.005f;
	plate(-side, -distance, green);
	plate(-side, -distance - gap, red);
	plate(side, -distance, red);
	plate(side, -distance - gap, green);

	const res::tag seen{ res::tag::memory, "gl_picture/default_camera" };
	scn::camera_component by_default;
	by_default.m_viewport = scn::viewport{ glm::ivec4{ 0, 0, k_side, k_side } };
	by_default.color_targets.push_back(seen);
	const entt::entity camera = reg.create();
	reg.emplace<scn::local_transform>(camera);
	reg.emplace<scn::world_transform>(camera);
	reg.emplace<scn::camera_component>(camera, std::move(by_default));

	draw();
	read_picture(seen);
	const auto wrong_around = [&](float x, const color& in_front) {
		constexpr int steps = 10;
		constexpr float reach = 0.7f;
		int wrong = 0;
		for (int row = -steps; row <= steps; ++row) {
			for (int column = -steps; column <= steps; ++column) {
				const glm::vec2 offset = glm::vec2{ column, row } * (reach / steps);
				wrong += pixel_at((glm::vec2{ x, 0.f } + offset) / distance) != in_front;
			}
		}
		return wrong;
	};
	BOOST_TEST(wrong_around(-side, green) == 0);
	BOOST_TEST(wrong_around(side, red) == 0);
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

// The HUD is laid over the scene upright, where its anchors say; where it is clear the scene shows through as it was.
BOOST_AUTO_TEST_CASE(AScreenDisplay_LiesUprightOverTheScene, * tt::disabled())
{
	scn::material_desc scene = material({ "USE_TXM_AS_DIFFUSE" });
	scene.samplers_textures.push_back(one_colour("gl_picture/scene", { 40, 80, 120, 255 }));
	const res::tag flat = pin_material(std::move(scene));
	for (const glm::vec3& corner : { k_bottom_left, k_bottom_right, k_top_left, k_top_right }) add_quad(corner, flat);
	auto& reg = world->state();
	// As the editor marks the camera it gave a texture.
	reg.emplace<scn::window_camera>(reg.view<scn::camera_component>().front());

	const res::tag hud{ res::tag::memory, "gl_picture/hud" };
	auto& shown = add_shown_world("hud", hud, { 0, 0, 64, 64 });
	{
		scn::material_desc picture = material({ "USE_TXM_AS_DIFFUSE" });
		picture.samplers_textures.push_back(one_colour("gl_picture/hud_top", { 200, 20, 20, 255 }));
		// The upper half of the HUD; the rest keeps the clear alpha of its target.
		scn::world_context* const room = std::exchange(world, &shown);
		add_quad(k_top_left, pin_material(picture));
		add_quad(k_top_right, pin_material(picture));
		world = room;
	}
	auto& shown_reg = shown.state();
	scn::camera_pipeline clear;
	clear.pipeline = res::tag::make("pipelines/__clear_hud__.pipeline.desc");
	BOOST_REQUIRE(storage.require<res::resource_system>().store(clear.pipeline, test_util::to_bytes(std::string{
		R"({"__type":"pipeline_desc","__version":1,"targets":{"depth":{"format":"D32","size":"view"}},"passes":[)"
		R"({"__type":"pass_desc","__version":1,"name":"hud","primitive":"draw","filter":{"queue":"opaque"},)"
		R"("state":{"depth":{"test":true,"write":true,"func":"less"}},)"
		R"("targets":{"color":[{"name":"view.color","load":"clear","clear_value":[0.0,0.0,0.0,0.0]}],"depth":{"name":"depth","load":"clear"}}}]})" })));
	shown_reg.emplace<scn::camera_pipeline>(shown_reg.view<scn::camera_component>().front(), clear);

	scn::world_display display;
	display.world = "hud";
	display.output = scn::display_output::screen;
	// The right half of the picture, down to its middle.
	display.anchors = scn::display_anchors{ .min = { 0.5f, 0.f }, .max = { 1.f, 0.5f } };
	reg.emplace<scn::world_display>(reg.create(), std::move(display));

	draw();
	const color scene_color = pixel_at({ -0.5f, -0.5f });
	check_point({ 0.5f, 0.9f }, { 200, 20, 20 });
	check_point({ 0.5f, 0.6f }, { 200, 20, 20 });
	check_point({ 0.5f, 0.4f }, scene_color);
	check_point({ 0.5f, 0.1f }, scene_color);
	check_point({ -0.5f, 0.9f }, scene_color);
	check_point({ 0.5f, -0.5f }, scene_color);
	BOOST_TEST(scene_color[2] > 0);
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

// #1636: the first scissor of the engine on a real driver. The rect is in the upper part and off centre: counted from the wrong
// corner it would show elsewhere.
BOOST_AUTO_TEST_CASE(AClipRect_CutsAPanelFromTheTopLeft, * tt::disabled())
{
	show_ui();
	test_util::ui_elements ui(world->state());
	ui.add({ 0.f, 0.f, 128.f, 128.f }, { .color = { 1.f, 0.f, 0.f, 1.f } }, scn::ui_clip_rect{ { 16.f, 8.f }, { 48.f, 40.f } });
	draw();
	const std::array<int, 4> red{ 255, 0, 0, 255 };
	const std::array<int, 4> none{ 0, 0, 0, 0 };
	check_pixel(16, 8, red);
	check_pixel(47, 39, red);
	check_pixel(15, 20, none);
	check_pixel(48, 20, none);
	check_pixel(30, 7, none);
	check_pixel(30, 40, none);
	check_pixel(30, 100, none);
}

// The corners keep their size in pixels whatever the element's; each shows its own corner cell of the picture.
BOOST_AUTO_TEST_CASE(ANineSlice_KeepsItsCorners_AndStretchesTheRest, * tt::disabled())
{
	show_ui();
	const res::tag picture = atlas("gl_picture/panel", 20);
	const scn::ui_image panel{ .texture = picture, .border = glm::vec4{ 8.f }, .uv_border = glm::vec4{ 0.25f } };
	test_util::ui_elements ui(world->state());
	ui.add({ 10.f, 20.f, 110.f, 90.f }, panel);
	// Narrower than its borders: they shrink to half each.
	ui.add({ 10.f, 100.f, 20.f, 110.f }, panel);
	// The picture's own left half, uncut.
	ui.add({ 60.f, 96.f, 124.f, 128.f }, { .texture = picture, .uv_rect = { 0.f, 0.f, 0.5f, 1.f } });
	draw();
	const auto cell = [](int column, int row) {
		const color c = cell_color(column, row, 20);
		return std::array<int, 4>{ c[0], c[1], c[2], 255 };
	};
	BOOST_TEST_CONTEXT("the corners") {
		check_pixel(12, 22, cell(0, 3));
		check_pixel(107, 22, cell(3, 3));
		check_pixel(12, 87, cell(0, 0));
		check_pixel(107, 87, cell(3, 0));
	}
	BOOST_TEST_CONTEXT("the sides and the middle") {
		check_pixel(30, 22, cell(1, 3));
		check_pixel(90, 22, cell(2, 3));
		check_pixel(12, 40, cell(0, 2));
		check_pixel(107, 75, cell(3, 1));
		check_pixel(30, 40, cell(1, 2));
		check_pixel(90, 75, cell(2, 1));
	}
	BOOST_TEST_CONTEXT("the small element") {
		check_pixel(11, 101, cell(0, 3));
		check_pixel(18, 108, cell(3, 0));
	}
	BOOST_TEST_CONTEXT("the region") {
		check_pixel(70, 100, cell(0, 3));
		check_pixel(110, 124, cell(1, 0));
	}
}

// One colour in three ways, over an opaque panel and over nothing: a tint, a picture with straight alpha and a premultiplied one.
BOOST_AUTO_TEST_CASE(Alpha_IsPremultipliedOnTheTarget_WhereverItComesFrom, * tt::disabled())
{
	show_ui();
	const res::tag straight = one_colour("gl_picture/straight", { 255, 0, 0, 128 });
	const res::tag multiplied = one_colour("gl_picture/multiplied", { 128, 0, 0, 128 });
	test_util::ui_elements ui(world->state());
	const entt::entity back = ui.add({ 0.f, 0.f, 128.f, 64.f }, { .color = { 0.f, 0.f, 1.f, 1.f } });
	for (const float y : { 0.f, 64.f }) {
		const auto add = [&](float x, scn::ui_image image) { ui.add({ x, y, x + 20.f, y + 20.f }, std::move(image), {}, back); };
		add(0.f, { .color = { 1.f, 0.f, 0.f, 0.5f } });
		add(30.f, { .texture = straight });
		add(60.f, { .texture = multiplied, .premultiplied = true });
	}
	draw();
	for (const int x : { 10, 40, 70 }) {
		check_pixel(x, 10, { 128, 0, 127, 255 });
		check_pixel(x, 74, { 128, 0, 0, 128 });
	}
	check_pixel(100, 10, { 0, 0, 255, 255 });
	check_pixel(100, 74, { 0, 0, 0, 0 });
}

// The same images in the default pipeline, over a mesh: the weighted transparency gives the same blend.
BOOST_AUTO_TEST_CASE(ImagesOnAMesh_BlendAsInTheUi, * tt::disabled())
{
	const res::tag straight = one_colour("gl_picture/straight", { 255, 0, 0, 128 });
	const res::tag multiplied = one_colour("gl_picture/multiplied", { 128, 0, 0, 128 });
	scn::material_desc green = material({});
	green.set_uniform("albedo", json::array{ 0.f, 1.f, 0.f, 1.f });
	add_quad(k_bottom_left, green);
	add_quad(k_bottom_right, green);
	auto& reg = world->state();
	const auto add_image = [&](glm::vec3 centre, const res::tag& texture, bool premultiplied) {
		const entt::entity e = reg.create();
		// From the node's origin right and down.
		reg.emplace<scn::world_transform>(e, scn::world_transform{ glm::translate(glm::mat4{ 1.f }, centre + glm::vec3{ -0.5f, 0.5f, 0.5f }) });
		reg.emplace<scn::ui_image>(e, scn::ui_image{ .texture = texture, .premultiplied = premultiplied, .size = { 1.f, 0.5f } });
	};
	add_image(k_bottom_left, straight, false);
	add_image(k_bottom_right, multiplied, true);
	draw();
	for (const glm::vec3 quad : { k_bottom_left, k_bottom_right }) {
		check_at(quad, { 0.5f, 0.75f }, { 128, 127, 0 });
		check_at(quad, { 0.5f, 0.25f }, { 0, 255, 0 });
	}
}

// A UI world with a half transparent and an opaque panel and nothing beside them, on a mesh over a blue one: what its target holds
// is premultiplied, so the material of the mesh does not multiply it again. The colours are those of the panels drawn over blue.
struct ui_monitor_fixture : gl_picture_fixture
{
	void draw_monitor();
};

void ui_monitor_fixture::draw_monitor()
{
	auto& rs = storage.require<res::resource_system>();
	const res::tag screen{ res::tag::memory, "gl_picture/hud" };
	auto& hud = add_shown_world("hud", screen, { 0, 0, 64, 64 });
	const entt::entity camera = hud.state().view<scn::camera_component>().front();
	hud.state().get<scn::world_transform>(camera).world = glm::translate(glm::mat4{ 1.f }, glm::vec3{ 0.f, 0.f, 1.f });
	auto& view = hud.state().emplace<scn::camera_pipeline>(camera);
	view.pipeline = rs.engine_file("pipelines/ui.pipeline.desc");
	view.rect = scn::ortho_rect{ 0.f, 64.f, 0.f, 64.f };
	test_util::ui_elements ui(hud.state());
	ui.add({ 0.f, 0.f, 32.f, 64.f }, { .color = { 1.f, 0.f, 0.f, 0.5f } });
	ui.add({ 32.f, 0.f, 64.f, 32.f }, { .color = { 0.f, 1.f, 0.f, 1.f } });

	scn::material_desc blue = material({});
	blue.set_uniform("albedo", json::array{ 0.f, 0.f, 1.f, 1.f });
	add_quad(k_bottom_left, blue);
	auto& reg = world->state();
	const entt::entity monitor = reg.create();
	// The unit square of the nine-slice, from the node's origin right and down.
	const glm::mat4 over = glm::translate(glm::mat4{ 1.f }, k_bottom_left + glm::vec3{ -0.5f, 0.5f, 0.5f });
	reg.emplace<scn::name_component>(monitor, scn::name_component{ "monitor" });
	reg.emplace<scn::world_transform>(monitor, scn::world_transform{ over });
	reg.emplace<scn::renderable>(monitor);
	reg.emplace<scn::geometry_component>(monitor, scn::geometry_component{ rs.engine_file("shapes/nine_slice.geom.desc") });
	reg.emplace<scn::mesh_component>(monitor, scn::mesh_component{ scn::mesh_view{ 0, 16, 0, 54 } });
	reg.emplace<scn::material_desc_component>(monitor, scn::material_desc_component{
		rs.require<scn::material_desc>(rs.engine_file("materials/ui_image_premultiplied.material.desc")), true });
	reg.emplace<scn::world_display>(monitor).world = "hud";

	draw();
	const auto* problems = reg.ctx().find<scn::view_problems>();
	BOOST_TEST((!problems || problems->rows.empty()));
}

// #2042: the target of the UI holds finished colours times their alpha. Over blue in linear colour half of each is 188; Neutral
// takes a pure 255 to 243 and gives a little of it to the other channels.
BOOST_FIXTURE_TEST_CASE(AUiWorldOnAMeshOfALinearView_IsDecodedWithoutItsAlpha, ui_monitor_fixture, * tt::disabled())
{
	use_linear(*world);
	draw_monitor();
	check_at(k_bottom_left, { 0.25f, 0.5f }, { 188, 0, 188 });
	check_at(k_bottom_left, { 0.75f, 0.75f }, { 30, 243, 30 });
	check_at(k_bottom_left, { 0.75f, 0.25f }, { 30, 30, 243 });
}

BOOST_FIXTURE_TEST_CASE(AUiWorldOnAMesh_BlendsAsItsPanelsWould, ui_monitor_fixture, * tt::disabled())
{
	draw_monitor();
	check_at(k_bottom_left, { 0.25f, 0.5f }, { 128, 0, 127 });
	check_at(k_bottom_left, { 0.75f, 0.75f }, { 0, 255, 0 });
	check_at(k_bottom_left, { 0.75f, 0.25f }, { 0, 0, 255 });
}

// A scrolled list in its container, laid out by the systems: the panels and the texts of the cards end at the same pixels.
BOOST_AUTO_TEST_CASE(AScrolledList_IsCutAtItsContainer_PanelsAndTextsAlike, * tt::disabled())
{
	auto& rs = storage.require<res::resource_system>();
	const res::tag font = use_square_font();
	BOOST_REQUIRE(rs.store(res::tag{ "memory://gl_picture/card.prefab.desc" }, test_util::to_bytes(std::format(
		R"({{"__type":"prefab_desc","__version":5,"components":{{"i":{{"__type":"ui_image_desc","color":[1,0,0,1]}},)"
		R"("t":{{"__type":"text_desc","text":"A","font":"{}","size":50,"color":[0,1,0,1]}}}}}})", font.view()))));
	BOOST_REQUIRE(rs.store(res::tag{ "memory://gl_picture/list.desc" }, test_util::to_bytes(std::string{
		R"({"__type":"level_desc","__version":2,"name":"list","worlds":[{"__type":"world_desc","__version":5,"name":"ui",)"
		R"("systems":["scn::ui_grid","scn::ui_layout"],"children":[)"
		R"({"name":"cam","components":{"camera":{"__type":"camera_desc","__version":2}}},)"
		R"({"name":"layout","components":{"root":{"__type":"ui_root_desc","size":[128,128]}},"children":[)"
		R"({"name":"list","components":{"a":{"__type":"ui_anchor_desc","offset_min":[16,16],"offset_max":[80,70]},)"
		R"("clip":{"__type":"ui_clip_desc"},"grid":{"__type":"ui_grid_desc","item_prefab":"memory://gl_picture/card.prefab.desc",)"
		R"("item_size":[64,40],"count":10,"columns":1}}}]}]}]})" })));
	auto& levels = storage.require<scn::context_manager>();
	BOOST_REQUIRE(levels.load_level(res::tag{ "memory://gl_picture/list.desc" }));
	levels.level_set().set_mode(ecs::run_mode::play);
	world = &levels.level_set().get("ui");
	auto& reg = world->state();
	const entt::entity camera = reg.view<scn::camera_component>().front();
	reg.emplace_or_replace<scn::world_transform>(camera);
	auto& cam = reg.get<scn::camera_component>(camera);
	cam.projection = scn::camera_projection::ortho;
	cam.near_distance = 0.1f;
	cam.far_distance = 10.f;
	cam.m_viewport = scn::viewport{ glm::ivec4{ 0, 0, k_side, k_side } };
	cam.color_targets.push_back(target);
	show_ui();

	constexpr int frames_to_load = 12;
	BOOST_REQUIRE_EQUAL(run_frames(frames_to_load), frames_to_load);
	BOOST_REQUIRE(!reg.view<scn::ui_scroll>().empty());
	reg.get<scn::ui_scroll>(reg.view<scn::ui_scroll>().front()).offset = 20.f;
	draw();

	// The first card is at y -4..36 with its glyph at 1..36, the second at 36..76 with its glyph at 41..76; the container ends
	// at 16 and 70. The glyphs are at x 18.5..38.5.
	const std::array<int, 4> panel{ 255, 0, 0, 255 };
	const std::array<int, 4> glyph{ 0, 255, 0, 255 };
	const std::array<int, 4> none{ 0, 0, 0, 0 };
	BOOST_TEST_CONTEXT("the top edge") {
		check_pixel(28, 16, glyph);
		check_pixel(60, 16, panel);
		check_pixel(28, 15, none);
		check_pixel(60, 15, none);
	}
	BOOST_TEST_CONTEXT("the bottom edge") {
		check_pixel(28, 69, glyph);
		check_pixel(60, 69, panel);
		check_pixel(28, 70, none);
		check_pixel(60, 70, none);
	}
	BOOST_TEST_CONTEXT("between the glyphs") {
		check_pixel(28, 38, panel);
	}
}

// The first compilation of the text shaders.
BOOST_AUTO_TEST_CASE(Texts_InTheirColours_DepthTestedAndCut, * tt::disabled())
{
	scn::material_desc green = material({});
	green.set_uniform("albedo", json::array{ 0.f, 1.f, 0.f, 1.f });
	add_quad(k_bottom_left, green);
	const auto label = [](glm::vec4 rgba, scn::text_render_mode mode) {
		scn::text_component text;
		text.text = "A";
		text.size = 0.5f;
		text.color = rgba;
		text.render_mode = mode;
		return text;
	};
	// Over the green quad (at z = -2): a cutout in front of it and one behind it.
	add_text({ -0.9f, -0.1f, -1.5f }, label({ 1.f, 0.f, 0.f, 1.f }, scn::text_render_mode::cutout));
	add_text({ -0.5f, -0.1f, -2.5f }, label({ 1.f, 0.f, 0.f, 1.f }, scn::text_render_mode::cutout));
	add_text({ 0.1f, 0.9f, -2.f }, label({ 0.f, 0.f, 1.f, 1.f }, scn::text_render_mode::blend));
	// The box ends in the middle of the glyph.
	scn::text_component cut = label({ 1.f, 1.f, 0.f, 1.f }, scn::text_render_mode::cutout);
	cut.size = 1.f;
	cut.box = { 0.25f, 0.f };
	cut.wrap = scn::text_wrap::none;
	cut.overflow = scn::text_overflow::clip;
	add_text({ 0.1f, -0.05f, -2.f }, cut);

	constexpr int frames_to_load = 12;
	BOOST_REQUIRE_EQUAL(run_frames(frames_to_load), frames_to_load);
	draw();
	const color background = pixel_at({ -0.95f, 0.95f });
	const color quad{ 0, 255, 0 };
	BOOST_TEST_CONTEXT("a cutout in front of the quad and one behind it") {
		check_point({ -0.775f, -0.325f }, { 255, 0, 0 });
		check_point({ -0.375f, -0.325f }, quad);
		check_point({ -0.95f, -0.95f }, quad);
	}
	BOOST_TEST_CONTEXT("a blend text") {
		check_point({ 0.225f, 0.675f }, { 0, 0, 255 });
		check_point({ 0.45f, 0.675f }, background);
	}
	BOOST_TEST_CONTEXT("overflow: clip: the glyph spans x 0.15..0.55, the box ends at 0.35") {
		check_point({ 0.25f, -0.5f }, { 255, 255, 0 });
		check_point({ 0.45f, -0.5f }, background);
	}
}

// #2042: a text and a picture of the scene keep their colours in a linear view, and their edges and tints blend linearly.
BOOST_AUTO_TEST_CASE(TextsAndImagesOfALinearView_KeepTheirColours, * tt::disabled())
{
	use_linear(*world);
	const auto label = [&](glm::vec3 origin, glm::vec4 rgba, scn::text_render_mode mode) {
		scn::text_component text;
		text.text = "A";
		text.size = 0.5f;
		text.color = rgba;
		text.render_mode = mode;
		add_text(origin, text);
	};
	label({ -0.9f, -0.1f, -1.5f }, { 0.5f, 0.25f, 0.75f, 1.f }, scn::text_render_mode::cutout);
	label({ -0.5f, -0.1f, -1.5f }, { 0.5f, 0.25f, 0.75f, 1.f }, scn::text_render_mode::blend);
	label({ 0.1f, -0.1f, -1.5f }, { 0.75f, 0.75f, 0.75f, 0.5f }, scn::text_render_mode::blend);
	auto& reg = world->state();
	const entt::entity image = reg.create();
	reg.emplace<scn::world_transform>(image, scn::world_transform{ glm::translate(glm::mat4{ 1.f }, k_top_left + glm::vec3{ -0.5f, 0.5f, 0.f }) });
	reg.emplace<scn::ui_image>(image, scn::ui_image{ .texture = one_colour("gl_picture/grey", { 191, 191, 191, 255 }), .size = { 1.f, 1.f } });

	constexpr int frames_to_load = 12;
	BOOST_REQUIRE_EQUAL(run_frames(frames_to_load), frames_to_load);
	draw();
	BOOST_TEST_CONTEXT("cutout") { check_point({ -0.775f, -0.325f }, { 128, 64, 191 }); }
	BOOST_TEST_CONTEXT("blend") { check_point({ -0.375f, -0.325f }, { 128, 64, 191 }); }
	// Over nothing the view keeps the colour times its alpha.
	BOOST_TEST_CONTEXT("half transparent") { check_point({ 0.225f, -0.325f }, { 96, 96, 96 }); }
	BOOST_TEST_CONTEXT("image") { check_point(glm::vec2{ k_top_left }, { 191, 191, 191 }); }
}

// ui.pipeline.desc draws the texts with their mode `ui` and premultiplied blending (#1636).
BOOST_AUTO_TEST_CASE(Texts_UnderTheUiMode_BlendTheirPremultipliedColour, * tt::disabled())
{
	const res::tag pipeline{ res::tag::memory, "gl_picture/ui.pipeline.desc" };
	BOOST_REQUIRE(storage.require<res::resource_system>().store(pipeline, test_util::to_bytes(std::string{
		R"({"__type":"pipeline_desc","__version":1,"targets":{},"passes":[{"__type":"pass_desc","__version":1,"name":"ui",)"
		R"("primitive":"draw","filter":{"queue":"all","sort":"hierarchy"},"shader":{"source":"shader_pass","shader_pass":"ui"},)"
		R"("state":{"blend":[{"src":"one","dst":"one_minus_src_alpha"}],"depth":{"test":false,"write":false,"func":"less"},)"
		R"("polygon":"fill"},"targets":{"color":[{"name":"view.color","load":"clear","clear_value":[0.0,0.0,1.0,1.0]}]},)"
		R"("when_empty":"run"}]})" })));
	auto& reg = world->state();
	for (const entt::entity camera : reg.view<scn::camera_component>()) {
		scn::camera_pipeline view;
		view.pipeline = pipeline;
		reg.emplace<scn::camera_pipeline>(camera, view);
	}
	scn::text_component half;
	half.text = "A";
	half.color = { 0.f, 1.f, 0.f, 0.5f };
	add_text({ -0.9f, 0.9f, -2.f }, half);
	scn::text_component cutout = half;
	cutout.color = { 1.f, 0.f, 0.f, 1.f };
	cutout.render_mode = scn::text_render_mode::cutout;
	add_text({ 0.1f, 0.9f, -2.f }, cutout);

	constexpr int frames_to_load = 12;
	BOOST_REQUIRE_EQUAL(run_frames(frames_to_load), frames_to_load);
	draw();
	check_point({ -0.65f, 0.45f }, { 0, 128, 128 });
	check_point({ 0.35f, 0.45f }, { 255, 0, 0 });
	check_point({ -0.65f, -0.5f }, { 0, 0, 255 });
}

// #1660. At size 64 the letters are 25 px wide and 45 px high; the "A" at {20, 10} covers x 23..48 and y 16..61. "BA" leaves 3 px
// between its letters, less than the outline.
BOOST_AUTO_TEST_CASE(TextEffects_InAUiView_AreUnderEveryLetter_AndCutByTheContainer, * tt::disabled())
{
	letters_with_field = true;
	show_ui();
	auto& reg = world->state();
	const auto label = [](std::string value, scn::text_render_mode mode) {
		scn::text_component text;
		text.text = std::move(value);
		text.size = 64.f;
		text.color = { 0.f, 1.f, 0.f, 1.f };
		text.render_mode = mode;
		return text;
	};
	const scn::text_effects red_outline{ .outline_width = 0.1f, .outline_color = { 1.f, 0.f, 0.f, 1.f },
		.shadow_offset = { 0.1f, 0.1f }, .shadow_color = { 0.f, 0.f, 1.f, 1.f } };
	const std::array<int, 4> letter{ 0, 255, 0, 255 };
	const std::array<int, 4> outline{ 255, 0, 0, 255 };
	const std::array<int, 4> shadow{ 0, 0, 255, 255 };
	const std::array<int, 4> none{ 0, 0, 0, 0 };
	constexpr int frames_to_load = 12;
	for (const scn::text_render_mode mode : { scn::text_render_mode::blend, scn::text_render_mode::cutout }) {
		BOOST_TEST_CONTEXT((mode == scn::text_render_mode::blend ? "blend" : "cutout")) {
			const entt::entity one = add_text({ 20.f, -10.f, 0.f }, label("A", mode));
			reg.emplace<scn::text_effects>(one, red_outline);
			BOOST_REQUIRE_EQUAL(run_frames(frames_to_load), frames_to_load);
			draw();
			check_pixel(35, 40, letter);
			check_pixel(20, 40, outline);
			check_pixel(51, 40, outline);
			check_pixel(58, 40, shadow);
			check_pixel(12, 40, none);
			check_pixel(66, 40, none);

			reg.emplace<scn::ui_clip_rect>(one, scn::ui_clip_rect{ { 30.f, 0.f }, { 54.f, 100.f } });
			draw();
			check_pixel(35, 40, letter);
			check_pixel(20, 40, none);
			check_pixel(51, 40, outline);
			check_pixel(58, 40, none);
			reg.destroy(one);

			const entt::entity two = add_text({ 20.f, -10.f, 0.f }, label("BA", mode));
			reg.emplace<scn::text_effects>(two, red_outline);
			BOOST_REQUIRE_EQUAL(run_frames(frames_to_load), frames_to_load);
			draw();
			check_pixel(46, 40, letter);
			check_pixel(52, 40, letter);
			reg.destroy(two);
		}
	}

	const entt::entity glowing = add_text({ 20.f, -10.f, 0.f }, label("A", scn::text_render_mode::blend));
	reg.emplace<scn::text_effects>(glowing, scn::text_effects{ .glow_radius = 0.125f, .glow_color = { 0.f, 0.f, 1.f, 1.f } });
	draw();
	const int at_letter = pixel_at({ 21.5f / k_side * 2.f - 1.f, 1.f - 40.5f / k_side * 2.f })[2];
	const int further = pixel_at({ 18.5f / k_side * 2.f - 1.f, 1.f - 40.5f / k_side * 2.f })[2];
	BOOST_TEST(at_letter > further);
	BOOST_TEST(further > 0);
	check_pixel(35, 40, letter);
	check_pixel(12, 40, none);
}

// #2042: the layers of a text keep their colours too, and the glow still falls off.
BOOST_AUTO_TEST_CASE(TextEffects_InALinearView_KeepTheirColours, * tt::disabled())
{
	use_linear(*world);
	letters_with_field = true;
	scn::text_component text;
	text.text = "A";
	text.size = 1.f;
	text.color = { 0.f, 0.75f, 0.f, 1.f };
	const entt::entity label = add_text({ -0.5f, 0.5f, -2.f }, text);
	auto& reg = world->state();
	reg.emplace<scn::text_effects>(label, scn::text_effects{ .outline_width = 0.1f, .outline_color = { 0.75f, 0.f, 0.f, 1.f },
		.shadow_offset = { 0.1f, 0.1f }, .shadow_color = { 0.f, 0.f, 0.75f, 1.f } });
	constexpr int frames_to_load = 12;
	BOOST_REQUIRE_EQUAL(run_frames(frames_to_load), frames_to_load);
	draw();
	BOOST_TEST_CONTEXT("letter") { check_point({ -0.25f, 0.05f }, { 0, 191, 0 }); }
	BOOST_TEST_CONTEXT("outline") { check_point({ -0.51f, 0.05f }, { 191, 0, 0 }); }
	BOOST_TEST_CONTEXT("shadow") { check_point({ 0.09f, 0.05f }, { 0, 0, 191 }); }

	reg.replace<scn::text_effects>(label, scn::text_effects{ .glow_radius = 0.125f, .glow_color = { 0.f, 0.f, 0.75f, 1.f } });
	draw();
	const int near_letter = pixel_at({ -0.47f, 0.05f })[2];
	const int further = pixel_at({ -0.53f, 0.05f })[2];
	BOOST_TEST(near_letter > further);
	BOOST_TEST(further > 0);
	BOOST_TEST(near_letter <= 191);
}

// #2042: a tint multiplies light, a nine-slice reads the cells it read, and both kinds of alpha blend alike.
BOOST_AUTO_TEST_CASE(ImagesOfALinearView_TintSliceAndBlend, * tt::disabled())
{
	use_linear(*world);
	auto& reg = world->state();
	const auto add_image = [&](glm::vec3 centre, scn::ui_image image) {
		const entt::entity e = reg.create();
		reg.emplace<scn::world_transform>(e, scn::world_transform{ glm::translate(glm::mat4{ 1.f }, centre + glm::vec3{ -0.5f, 0.5f, 0.5f }) });
		reg.emplace<scn::ui_image>(e, std::move(image));
	};
	add_image(k_top_left, { .texture = one_colour("gl_picture/linear_grey", { 191, 191, 191, 255 }), .color = { 0.5f, 1.f, 0.25f, 1.f } });
	add_image(k_top_right, { .texture = atlas("gl_picture/linear_panel", 20), .border = glm::vec4{ 0.1f }, .uv_border = glm::vec4{ 0.25f } });
	scn::material_desc green = material({}, "shaders/unlit.shader.desc");
	green.set_uniform("albedo", json::array{ 0.f, 0.75f, 0.f, 1.f });
	for (const glm::vec3& place : { k_bottom_left, k_bottom_right }) add_quad(place, green);
	add_image(k_bottom_left, { .texture = one_colour("gl_picture/linear_straight", { 255, 0, 0, 128 }) });
	add_image(k_bottom_right, { .texture = one_colour("gl_picture/linear_multiplied", { 128, 0, 0, 128 }), .premultiplied = true });

	draw();
	BOOST_TEST_CONTEXT("tint") { check_point(glm::vec2{ k_top_left }, { 94, 191, 45 }); }
	BOOST_TEST_CONTEXT("nine-slice") {
		check_at(k_top_right, { 0.05f, 0.95f }, cell_color(0, 3, 20));
		check_at(k_top_right, { 0.3f, 0.7f }, cell_color(1, 2, 20));
	}
	BOOST_TEST_CONTEXT("straight alpha") { check_point(glm::vec2{ k_bottom_left }, { 188, 139, 0 }); }
	BOOST_TEST_CONTEXT("premultiplied") { check_point(glm::vec2{ k_bottom_right }, { 188, 139, 0 }); }
}

// One draw with every layer, through the weighted transparency.
BOOST_AUTO_TEST_CASE(TextEffects_OfABlendText_InA3dView, * tt::disabled())
{
	letters_with_field = true;
	scn::text_component text;
	text.text = "A";
	text.size = 1.f;
	text.color = { 0.f, 1.f, 0.f, 1.f };
	const entt::entity label = add_text({ -0.5f, 0.5f, -2.f }, text);
	world->state().emplace<scn::text_effects>(label, scn::text_effects{ .outline_width = 0.1f, .outline_color = { 1.f, 0.f, 0.f, 1.f },
		.shadow_offset = { 0.1f, 0.1f }, .shadow_color = { 0.f, 0.f, 1.f, 1.f } });
	constexpr int frames_to_load = 12;
	BOOST_REQUIRE_EQUAL(run_frames(frames_to_load), frames_to_load);
	draw();
	check_point({ -0.25f, 0.05f }, { 0, 255, 0 });
	check_point({ -0.51f, 0.05f }, { 255, 0, 0 });
	check_point({ 0.09f, 0.05f }, { 0, 0, 255 });
	check_point({ -0.7f, 0.05f }, pixel_at({ -0.95f, 0.95f }));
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

// #2045: the shader is told where the view ends in its input. The two halves of one texture are drawn by a view each; what
// their shader finds left of its view is the end of the view, not the neighbour.
BOOST_AUTO_TEST_CASE(TheRectangleOfTheInput_AsAFullscreenShaderReadsIt, * tt::disabled())
{
	auto& rs = storage.require<res::resource_system>();
	BOOST_REQUIRE(rs.store(res::tag::make("shaders/__rect__.frag"), test_util::to_bytes(std::string{
		"#version 450 core\nin vec2 texel;\nflat in vec4 inputRect;\nlayout (location = 0) out vec4 frag;\n"
		"SNK_TEX(1, 0) uniform sampler2D source;\nvoid main()\n{\n"
		"    vec2 place = (texel - inputRect.xy) / inputRect.zw;\n"
		"    frag = vec4(place, inputRect.z == 64.0 && inputRect.w == 128.0 ? texelFetch(source, ivec2(inputRect.xy), 0).b : 0.0, 1.0);\n}\n" })));
	const res::tag tag = res::tag::make("pipelines/__rect__.pipeline.desc");
	BOOST_REQUIRE(rs.store(tag, test_util::to_bytes(std::string{
		R"({"__type":"pipeline_desc","__version":1,"targets":{"ping":{"format":"RGBA8","size":"view"}},"passes":[)"
		R"({"__type":"pass_desc","__version":1,"name":"source","primitive":"clear",)"
		R"("targets":{"color":[{"name":"ping","load":"clear","clear_value":[0.0,0.0,1.0,1.0]}]}},)"
		R"({"__type":"pass_desc","__version":1,"name":"placed","primitive":"fullscreen",)"
		R"("shader":{"vertex":"res://shaders/composition.vert","fragment":"res://shaders/__rect__.frag"},)"
		R"("inputs":[{"name":"ping","slot":0}],"targets":{"color":[{"name":"view.color","load":"clear"}]}}]})" })));
	const auto handle = rs.require_sync<rnd::pipeline_desc>(tag);
	BOOST_REQUIRE(handle.get_sync());
	const rnd::compiled_pipeline pipeline = rnd::compile_pipeline(rs, storage.require<desc::desc_system>(), handle);
	BOOST_REQUIRE(pipeline.ok());
	BOOST_TEST(storage.require<rnd::render_system>().set_pipeline(pipeline).empty());
	const res::tag halves = res::tag::make("gl_picture/rects.desc");
	BOOST_REQUIRE(rs.store(halves, test_util::to_bytes(std::string{
		R"({"__type":"texture_2d_desc","name":"rects","header":{"usage":["color_target","sampled"],)"
		R"("data":{"extent":{"width":128,"height":128},"format":"RGBA8"}}})" })));
	auto& reg = world->state();
	auto& left = reg.get<scn::camera_component>(reg.view<scn::camera_component>().front());
	left.m_viewport = scn::viewport{ glm::ivec4{ 0, 0, k_side / 2, k_side } };
	left.color_targets[0] = halves;
	add_shown_world("right", halves, { k_side / 2, 0, k_side / 2, k_side });

	draw(halves);
	for (const int start : { 0, k_side / 2 }) {
		BOOST_TEST_CONTEXT("the half from " << start) {
			check_pixel(start, k_side - 1, { 2, 1, 255, 255 });
			check_pixel(start + k_side / 2 - 1, 0, { 253, 254, 255, 255 });
			check_pixel(start + k_side / 4, k_side / 2, { 129, 127, 255, 255 });
		}
	}
}

// #1371: one texture at two bindings of one draw, as it is and as sRGB colours: linear at the second, its mips too, with the
// alpha as it was.
BOOST_AUTO_TEST_CASE(ATextureReadAsSrgb_IsLinearThere_AndAsItIsElsewhere, * tt::disabled())
{
	using namespace rnd::driver;
	driver_interface& drv = *storage.require<rnd::render_system>().get_driver();
	const auto unit = [&](std::uint32_t slot) { return drv.bindings().resolve(pass_set, slot, binding_type::texture).value(); };
	const auto program = drv.create_shader({
		{ "srgb.vert", "#version 450 core\nlayout (location = 0) in vec3 place;\nvoid main() { gl_Position = vec4(place, 1.0); }\n",
			shader_header::shader_type::VERTEX },
		{ "srgb.frag", std::format("#version 450 core\nlayout (binding = {}) uniform sampler2D stored;\n"
			"layout (binding = {}) uniform sampler2D colours;\nout vec4 frag;\nvoid main()\n{{\n"
			"    frag = gl_FragCoord.x < 1.0 ? textureLod(stored, vec2(0.5), 1.0) : textureLod(colours, vec2(0.5), 1.0);\n}}\n",
			unit(0), unit(1)), shader_header::shader_type::FRAGMENT } });
	BOOST_REQUIRE(program);

	const auto triangle = drv.create_vertex_array();
	const std::shared_ptr<buffer_interface> corners = drv.create_buffer();
	corners->set_layout({ { SHADER_DATA_TYPE::VEC3_F, "place" } });
	corners->set_data(std::vector<float>{ -1.f, -1.f, 0.f, 3.f, -1.f, 0.f, -1.f, 3.f, 0.f });
	triangle->add_vertex_buffer(corners);
	const std::shared_ptr<buffer_interface> order = drv.create_buffer();
	order->set_data(std::vector<unsigned int>{ 0, 1, 2 });
	triangle->set_index_buffer(order);

	texture_header picture;
	picture.usage = texture_usage::color_target | texture_usage::sampled;
	picture.data.extent.width = 2;
	const texture_owner drawn = make_texture(drv, picture);

	bind_group_layout_desc slots;
	for (std::uint32_t slot = 0; slot < 2; ++slot) slots.entries.push_back({ binding_type::texture, slot, shader_stage::fragment, false });
	const bind_group_layout_handle layout = drv.create_bind_group_layout(slots);

	const auto drawn_with = [&](texture_header::TYPE format, std::span<const unsigned char> texel) {
		std::vector<unsigned char> pixels;
		for (int i = 0; i < 4; ++i) pixels.insert(pixels.end(), texel.begin(), texel.end());
		texture_header header;
		header.data.extent.width = 2;
		header.data.extent.height = 2;
		header.data.mip_levels = 2;
		header.data.format = format;
		header.data.initial_data = pixels.data();
		header.min = texture_header::FILTERING::LINEAR_MIPMAP;
		const texture_owner source = make_texture(drv, header);

		bind_group_desc group;
		group.layout = layout;
		for (std::uint32_t slot = 0; slot < 2; ++slot) {
			binding_res read;
			read.type = binding_type::texture;
			read.slot = slot;
			read.texture = source.handle();
			read.decode_srgb = slot == 1;
			group.entries.push_back(read);
		}
		const bind_group_handle bound = drv.create_bind_group(group);

		render_pass_desc pass;
		pass.colors.push_back({ .texture = drawn.handle(), .load = load_op::clear });
		pass.render_area = { 0, 0, 2, 1 };
		pass.debug_name = "sRGB read";
		pipeline_desc state;
		state.shader = program.get();
		set_target_formats(drv, state, pass);
		state.set_layouts.push_back({});
		state.set_layouts.push_back(layout);
		drv.invalidate_state_cache();
		drv.begin_render_pass(pass);
		drv.bind_pipeline(drv.create_pipeline(state));
		drv.set_bind_group(pass_set, bound);
		drv.draw_indices(triangle, 3);
		drv.end_render_pass();
		drv.destroy_bind_group(bound);

		std::array<int, 8> found{};
		const std::vector<std::byte> bytes = drv.read_texture(drawn.handle(), { 0, 0, 2, 1 });
		BOOST_REQUIRE_EQUAL(bytes.size(), found.size());
		std::ranges::transform(bytes, found.begin(), [](std::byte value) { return std::to_integer<int>(value); });
		return found;
	};
	const auto check = [](const std::array<int, 8>& found, const std::array<int, 8>& expected) {
		for (std::size_t i = 0; i < found.size(); ++i) {
			BOOST_TEST(std::abs(found[i] - expected[i]) <= 1, "channel " << i << ": " << found[i] << ", expected " << expected[i]);
		}
	};
	constexpr std::array<unsigned char, 4> texel{ 128, 64, 200, 100 };
	BOOST_TEST_CONTEXT("RGBA8") {
		check(drawn_with(texture_header::TYPE::RGBA8, texel), { 128, 64, 200, 100, 55, 13, 147, 100 });
	}
	BOOST_TEST_CONTEXT("RGB8") {
		check(drawn_with(texture_header::TYPE::RGB8, std::span{ texel }.first(3)), { 128, 64, 200, 255, 55, 13, 147, 255 });
	}
	BOOST_TEST_CONTEXT("R8 holds no colours") {
		check(drawn_with(texture_header::TYPE::R8, std::span{ texel }.first(1)), { 128, 0, 0, 255, 128, 0, 0, 255 });
	}
	drv.destroy_pipelines_of(program.get());
}

// #566: a line a pixel, so the patch is filled wherever the rasterizer puts a line.
BOOST_AUTO_TEST_CASE(DebugLines_AreOverThePicture_OrBehindWhatIsInFrontOfThem, * tt::disabled())
{
	constexpr float pixel = 2.f / static_cast<float>(k_side);
	constexpr color red{ 255, 0, 0 };
	const auto patch = [&](const glm::vec3& corner, bool depth_test) {
		scn::debug_draw::grid(world->state(), corner, { pixel, 0.f, 0.f }, { 0.f, 0.25f, 0.f }, { 16, 1 },
			{ .color = { 1.f, 0.f, 0.f, 1.f }, .seconds = 1e6f, .depth_test = depth_test });
	};
	add_quad(k_bottom_left, material({}));
	add_quad(k_bottom_right, material({}));
	patch({ -0.625f, -0.625f, -5.f }, true);
	patch({ 0.375f, -0.625f, -5.f }, false);
	patch({ -0.625f, 0.375f, -5.f }, true);
	patch({ -0.625f, -0.25f, -1.f }, true);

	draw();
	check_point({ -0.5f, -0.5f }, pixel_at({ -0.8f, -0.8f }));
	BOOST_TEST((pixel_at({ -0.5f, -0.5f }) != red));
	check_point({ 0.5f, -0.5f }, red);
	check_point({ -0.5f, 0.5f }, red);
	check_point({ -0.5f, -0.1f }, red);
}

// #566: the letter has ink in the upper half of its box alone, so a label upside down or an empty page shows. At 14 px that is
// 7.75 to 12.7 px above the point and 3.4 px to the left of it to 2.1 px to the right. Two other letters keep it off both edges of the
// atlas page.
BOOST_AUTO_TEST_CASE(DebugLabels_StandUprightAboveTheirPoint_WithADarkEdge_AndHideBehindAThing, * tt::disabled())
{
	struct upper_half_rasterizer final : rnd::glyph_rasterizer_interface
	{
		batch_result rasterize(std::span<const std::byte>, std::uint32_t, std::span<const rnd::glyph_request> requests,
			std::stop_token) const override
		{
			constexpr int spread = rnd::sdf_spread_px;
			constexpr std::uint32_t low_letter = 1;
			batch_result result;
			for (const rnd::glyph_request& request : requests) {
				const glm::ivec2 box{ 19, request.key.glyph == low_letter ? 10 : 34 };
				rnd::glyph_raster raster;
				raster.request = request;
				raster.size = box + 2 * spread;
				raster.offset = { 2 - spread, 34 + spread };
				for (int y = 0; y < raster.size.y; ++y) {
					for (int x = 0; x < raster.size.x; ++x) {
						const glm::vec2 half{ static_cast<float>(box.x) * 0.5f, static_cast<float>(box.y) * 0.25f };
						const glm::vec2 out = glm::abs(glm::vec2{ x, y } + 0.5f - static_cast<float>(spread) - half) - half;
						const float distance = glm::length(glm::max(out, 0.f)) + std::min(std::max(out.x, out.y), 0.f);
						const float field = std::clamp(0.5f - distance * 0.5f / static_cast<float>(spread), 0.f, 1.f);
						raster.pixels.push_back(static_cast<std::uint8_t>(field * 255.f + 0.5f));
					}
				}
				result.rasters.push_back(std::move(raster));
			}
			return result;
		}
	};
	auto& resources = storage.require<res::resource_system>();
	auto& services = storage.require<rnd::text_services>();
	resources.registrate_adapter<test_fonts::tfont_desc_adapter>(test_fonts::tfont_desc_adapter::INFO);
	resources.store(services.default_font(), test_util::to_bytes("glyph 66 600\nglyph 67 600\nglyph 65 600\n"));
	services.set_glyph_rasterizer(std::make_shared<upper_half_rasterizer>(),
		[](rnd::glyph_atlas_feeder::batch_work work, rnd::glyph_atlas_feeder::batch_done done) {
			done(work(std::stop_token{}));
		});

	scn::material_desc green = material({});
	green.set_uniform("albedo", json::array{ 0.f, 1.f, 0.f, 1.f });
	add_quad(k_bottom_left, green);
	add_quad(k_bottom_right, green);
	add_quad(k_top_left, green);
	const auto label = [this](glm::vec3 at, bool depth_test, std::string_view letters = "A") {
		scn::debug_draw::text(world->state(), at, letters, { .color = { 1.f, 0.f, 0.f, 1.f }, .seconds = 1e6f, .depth_test = depth_test });
	};
	label({ 0.5f, 0.5f, -5.f }, false, "BC");
	label({ -0.5f, -0.5f, -5.f }, false);
	label({ 0.5f, -0.5f, -5.f }, true);
	label({ -0.5f, 0.5f, -1.f }, true);
	constexpr int frames_to_load = 12;
	BOOST_REQUIRE_EQUAL(run_frames(frames_to_load), frames_to_load);
	draw();
	resources.unregistrate_adapter(test_fonts::tfont_desc_adapter::INFO);

	constexpr color red{ 255, 0, 0 };
	constexpr color quad{ 0, 255, 0 };
	// The middle of a pixel, counted from the point: x right, y up.
	const auto beside = [](glm::vec2 point, int x, int y) {
		return point + (glm::vec2{ x, y } + 0.5f) * 2.f / static_cast<float>(k_side);
	};
	const glm::vec2 over{ -0.5f, -0.5f };
	const glm::vec2 hidden{ 0.5f, -0.5f };
	const glm::vec2 in_front{ -0.5f, 0.5f };
	BOOST_TEST_CONTEXT("over a thing in front of its point, and before the thing with the depth test") {
		for (const glm::vec2 point : { over, in_front }) {
			check_point(beside(point, -1, 10), red);
			check_point(beside(point, -1, 4), quad);
			check_point(beside(point, -1, -5), quad);
		}
	}
	BOOST_TEST_CONTEXT("behind a thing") { check_point(beside(hidden, -1, 10), quad); }

	// Red that only faded into the green would keep their sum.
	int darkest = 510;
	for (int y = 10; y < 18; ++y) {
		const color found = pixel_at(beside(over, -1, y));
		darkest = std::min(darkest, found[0] + found[1]);
	}
	BOOST_TEST(darkest < 150);
}

BOOST_AUTO_TEST_SUITE_END()
