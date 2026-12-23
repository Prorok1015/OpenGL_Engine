#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include "text_golden.hpp"
#include "ui_image_scene.hpp"
#include <snk/font_rasterizer/fnt_font_support.h>
#include <snk/font_rasterizer/fnt_glyph_rasterizer.h>
#include <snk/desc/desc_system.h>
#include <snk/driver/rnd_driver_interface.h>
#include <snk/render/rnd_material_desc.h>
#include <snk/render/rnd_render_system.h>
#include <snk/render/text/rnd_glyph_atlas_feeder.h>
#include <snk/render/text/rnd_text_services.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/scene/level/scn_camera_marks.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_display_fit.h>
#include <snk/scene/level/scn_world_display.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/scn_text_effects.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/window/wnd_window_system.h>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// US-68-H (#1657): the engine's text with the shipped Noto Sans on a real GL driver, against reference pictures, at 100 %
// and 150 %: on the screen, on planes turned from the eye by 0, 45 and 70 degrees, and on a monitor. Needs a display with GL 4.5, so it
// is off by default and runs with the other GL pictures. The first suite checks the comparison itself and needs no GL.

namespace
{
	namespace tt = boost::unit_test;
	namespace golden = test_util::text_golden;

	constexpr float k_fov = 45.f;
	constexpr int k_frames = 40;
	// The three planes of a room, 0 in the middle, where a unit is a pixel at 100 %.
	struct plane_place
	{
		float x = 0.f;
		// Between the plane's normal and the direction to the eye, about the vertical axis.
		float angle = 0.f;
	};
	constexpr plane_place k_planes[] = { { -230.f, -45.f }, { 0.f, 0.f }, { 230.f, 70.f } };
	constexpr glm::ivec2 k_room{ 720, 320 };
	// Where one plane's part of the picture ends, from its middle.
	constexpr int k_middle_half = 120;
	// The panel under the text of a monitor, of 255.
	constexpr int k_panel = 26;
	constexpr float k_sizes[] = { 12.f, 16.f, 24.f };

	enum class sample { plain, effects, strokes };

	// The distance at which a unit of a plane facing the camera takes one pixel of a viewport `height` high.
	float pixel_distance(int height)
	{
		return static_cast<float>(height) * 0.5f / std::tan(glm::radians(k_fov) * 0.5f);
	}

	glm::mat4 plane_at(const plane_place& place)
	{
		const glm::vec3 position{ place.x, 0.f, 0.f };
		const glm::vec3 to_eye = glm::normalize(glm::vec3{ 0.f, 0.f, pixel_distance(k_room.y) } - position);
		const float facing = std::atan2(to_eye.x, to_eye.z);
		const glm::mat4 at = glm::rotate(glm::translate(glm::mat4{ 1.f }, position), facing + glm::radians(place.angle), glm::vec3{ 0.f, 1.f, 0.f });
		// A plane past 90 degrees shows its back: mirrored text.
		const float towards_eye = glm::dot(glm::vec3{ at[2] }, to_eye);
		BOOST_REQUIRE_GT(towards_eye, 0.f);
		BOOST_TEST(towards_eye == std::cos(glm::radians(place.angle)), boost::test_tools::tolerance(1e-3f));
		return at;
	}

	// How much light the text of each plane gives, in whole pixels, and how many pixels it covers in part.
	struct ink
	{
		double light = 0.0;
		std::size_t edges = 0;
	};

	std::array<ink, 3> ink_of(const golden::picture& picture, int background)
	{
		constexpr int noise = 6;
		std::array<ink, 3> out;
		const int half = k_middle_half * picture.size.x / k_room.x;
		for (int y = 0; y < picture.size.y; ++y) {
			for (int x = 0; x < picture.size.x; ++x) {
				const int value = std::to_integer<int>(picture.rgba[(static_cast<std::size_t>(y) * picture.size.x + x) * 4]);
				if (value <= background + noise) continue;
				const int from_middle = x - picture.size.x / 2;
				ink& plane = out[from_middle < -half ? 0 : from_middle < half ? 1 : 2];
				plane.light += static_cast<double>(value - background) / (255 - background);
				plane.edges += value < 230 ? 1 : 0;
			}
		}
		return out;
	}

	struct text_golden_fixture : test_util::null_engine_fixture
	{
		text_golden_fixture() : null_engine_fixture(true, {}, {}, test_util::fixture_window::real)
		{
			const auto window = storage.require<wnd::window_system>().get_active_window();
			BOOST_REQUIRE_MESSAGE(window && window->gl_surface_ptr(), "no window with a GL surface: run under a display");
			auto& resources = storage.require<res::resource_system>();
			fnt::register_font_support(resources, storage.require<desc::desc_system>());
			storage.require<rnd::text_services>().set_glyph_rasterizer(std::make_shared<fnt::freetype_glyph_rasterizer>(),
				[](rnd::glyph_atlas_feeder::batch_work work, rnd::glyph_atlas_feeder::batch_done done) {
					done(work(std::stop_token{}));
				});
		}

		~text_golden_fixture()
		{
			storage.require<rnd::text_services>().set_glyph_rasterizer(nullptr, {});
			fnt::unregister_font_support(storage.require<res::resource_system>());
		}

		rnd::texture_manager& textures() { return storage.require<rnd::render_system>().get_texture_manager(); }

		scn::world_context& add_world(std::string_view name)
		{
			return storage.require<scn::context_manager>().create_context("level", name, scn::context_kind::level);
		}

		static scn::camera_component& add_camera(scn::world_context& world, glm::ivec2 size, const res::tag& target, const glm::mat4& at)
		{
			auto& reg = world.state();
			const entt::entity e = reg.create();
			reg.emplace<scn::local_transform>(e, scn::local_transform{ at });
			reg.emplace<scn::world_transform>(e, scn::world_transform{ at });
			auto& camera = reg.emplace<scn::camera_component>(e);
			camera.fov = k_fov;
			camera.near_distance = 1.f;
			camera.far_distance = 4000.f;
			camera.m_viewport = scn::viewport{ glm::ivec4{ 0, 0, size } };
			camera.color_targets.push_back(target);
			return camera;
		}

		static entt::entity add_text(scn::world_context& world, const glm::mat4& at, scn::text_component text)
		{
			auto& reg = world.state();
			const entt::entity e = reg.create();
			reg.emplace<scn::text_component>(e, std::move(text));
			reg.emplace<scn::world_transform>(e, scn::world_transform{ at });
			return e;
		}

		// The three sizes, a wrapped line and a cut one, from `top_left` down; `place` puts a point of the block in the world.
		template<class Place>
		void add_sample(scn::world_context& world, glm::vec2 top_left, float width, const Place& place)
		{
			float y = top_left.y;
			const auto line = [&](std::string value, float size, scn::text_wrap wrap, scn::text_overflow overflow, float height) {
				scn::text_component text;
				text.text = std::move(value);
				text.size = size;
				text.wrap = wrap;
				text.overflow = overflow;
				if (wrap != scn::text_wrap::none || overflow != scn::text_overflow::visible) {
					text.box = { width, overflow == scn::text_overflow::ellipsis ? height : 0.f };
				}
				add_text(world, place(glm::vec2{ top_left.x, y }), std::move(text));
				y -= height;
			};
			for (const float size : k_sizes) {
				line("Hamburg Щит 0O", size, scn::text_wrap::none, scn::text_overflow::visible, size * 1.5f);
			}
			line("Съешь ещё этих мягких булок, quick brown fox jumps", 12.f, scn::text_wrap::word, scn::text_overflow::visible, 52.f);
			line("Многоточие: the line does not fit in its box", 16.f, scn::text_wrap::none, scn::text_overflow::ellipsis, 24.f);
		}

		// The outline, the glow and the shadow alone and together, and an outline on a small text (#1660).
		template<class Place>
		void add_effects_sample(scn::world_context& world, glm::vec2 top_left, const Place& place)
		{
			const scn::text_effects outline{ .outline_width = 0.06f, .outline_color = { 0.9f, 0.2f, 0.1f, 1.f } };
			const scn::text_effects glow{ .glow_radius = 0.12f, .glow_color = { 0.1f, 0.6f, 1.f, 1.f } };
			const scn::text_effects shadow{ .shadow_offset = { 0.08f, 0.08f }, .shadow_softness = 0.03f, .shadow_color = { 0.2f, 0.7f, 0.2f, 1.f } };
			scn::text_effects all = outline;
			all.glow_radius = 0.06f;
			all.glow_color = glow.glow_color;
			all.shadow_offset = shadow.shadow_offset;
			all.shadow_color = shadow.shadow_color;
			float y = top_left.y;
			const auto line = [&](std::string value, float size, const scn::text_effects& effects) {
				scn::text_component text;
				text.text = std::move(value);
				text.size = size;
				text.wrap = scn::text_wrap::none;
				const entt::entity e = add_text(world, place(glm::vec2{ top_left.x, y }), std::move(text));
				world.state().emplace<scn::text_effects>(e, effects);
				y -= size * 1.5f;
			};
			line("Обводка", 32.f, outline);
			line("Glow Щит", 32.f, glow);
			line("Тень AV", 32.f, shadow);
			line("Hamburg", 32.f, all);
			line("Hamburg Щит 0O", 16.f, outline);
		}

		// Rows of one letter a whole number of pixels apart: its bars lie alike on the pixels in every row, so a change of their
		// light does not average out as it does over a line of different letters.
		template<class Place>
		void add_strokes_sample(scn::world_context& world, glm::vec2 top_left, const Place& place)
		{
			for (int row = 0; row < 4; ++row) {
				scn::text_component text;
				text.text = "EEEEEEEE";
				text.size = 12.f;
				text.wrap = scn::text_wrap::none;
				text.pixel_snap = false;
				add_text(world, place(glm::vec2{ top_left.x, top_left.y - 20.f * row }), std::move(text));
			}
		}

		golden::picture picture_of(const res::tag& target, glm::ivec2 size)
		{
			BOOST_REQUIRE_EQUAL(run_frames(k_frames), k_frames);
			BOOST_TEST(validating_driver()->state().total() == 0u);
			const rnd::driver::texture_handle handle = textures().binding(textures().id_of(target)).handle;
			BOOST_REQUIRE(static_cast<bool>(handle));
			const std::vector<std::byte> rows = storage.require<rnd::render_system>().get_driver()->read_texture(handle, { 0, 0, size });
			const std::size_t row = static_cast<std::size_t>(size.x) * 4;
			BOOST_REQUIRE_EQUAL(rows.size(), row * size.y);
			golden::picture out;
			out.size = size;
			out.rgba.resize(rows.size());
			for (int y = 0; y < size.y; ++y) {
				std::memcpy(out.rgba.data() + row * y, rows.data() + row * (size.y - 1 - y), row);
			}
			// A blank picture makes a reference that proves nothing.
			std::size_t lit = 0;
			for (std::size_t i = 0; i < out.rgba.size(); i += 4) {
				lit += std::to_integer<int>(out.rgba[i]) > 160 ? 1 : 0;
			}
			BOOST_TEST(lit > 200u);
			return out;
		}

		// A HUD over the window's picture, sized by display_fit; 100 % is a unit a pixel.
		golden::picture screen_picture(float player_scale, sample shown_sample = sample::plain)
		{
			constexpr glm::ivec2 size{ 320, 256 };
			const res::tag target{ res::tag::memory, "text_golden/screen" };
			auto& room = add_world("room");
			add_camera(room, size, target, glm::mat4{ 1.f });
			auto& reg = room.state();
			reg.emplace<scn::window_camera>(reg.view<scn::camera_component>().front());

			auto& hud = add_world("hud");
			auto& camera = add_camera(hud, size, res::tag{ res::tag::memory, "text_golden/hud" }, glm::mat4{ 1.f });
			camera.projection = scn::camera_projection::ortho;
			auto& shown = hud.state();
			scn::camera_pipeline view;
			view.pipeline = res::tag::make("pipelines/ui.pipeline.desc");
			view.rect = scn::ortho_rect{ 0.f, 320.f, 0.f, 256.f };
			shown.emplace<scn::camera_pipeline>(shown.view<scn::camera_component>().front(), view);
			shown.emplace<scn::ui_root>(shown.create());
			// Between the pixels, so snapping has something to do.
			const auto place = [](glm::vec2 at) { return glm::translate(glm::mat4{ 1.f }, glm::vec3{ at, -10.f }); };
			if (shown_sample == sample::effects) {
				add_effects_sample(hud, { 6.3f, -6.3f }, place);
			} else if (shown_sample == sample::strokes) {
				add_strokes_sample(hud, { 6.3f, -6.3f }, place);
			} else {
				add_sample(hud, { 6.3f, -6.3f }, 200.f, place);
			}

			scn::world_display display;
			display.world = "hud";
			display.output = scn::display_output::screen;
			const entt::entity entity = reg.create();
			reg.emplace<scn::world_display>(entity, std::move(display));
			reg.emplace<scn::display_fit>(entity, scn::display_fit{ scn::display_fit_mode::resize, static_cast<float>(size.y), player_scale });
			return picture_of(target, size);
		}

		// A copy of the sample on each of k_planes.
		golden::picture planes_picture(int percent, sample shown_sample = sample::plain)
		{
			const glm::ivec2 size = k_room * percent / 100;
			const res::tag target{ res::tag::memory, "text_golden/planes" };
			auto& room = add_world("planes");
			add_camera(room, size, target, glm::translate(glm::mat4{ 1.f }, glm::vec3{ 0.f, 0.f, pixel_distance(k_room.y) }));
			for (const plane_place& plane : k_planes) {
				const glm::mat4 turned = plane_at(plane);
				const auto place = [&](glm::vec2 at) { return glm::translate(turned, glm::vec3{ at, 0.f }); };
				if (shown_sample == sample::effects) {
					add_effects_sample(room, { -90.f, 112.f }, place);
				} else {
					add_sample(room, { -95.f, 100.f }, 190.f, place);
				}
			}
			return picture_of(target, size);
		}

		// A UI world drawn into a texture, shown by three monitors turned as the planes are.
		golden::picture monitor_picture(int percent)
		{
			constexpr glm::ivec2 monitor{ 200, 224 };
			const glm::ivec2 size = k_room * percent / 100;
			auto& resources = storage.require<res::resource_system>();
			const res::tag screen = res::tag::make("text_golden/monitor.desc");
			BOOST_REQUIRE(resources.store(screen, test_util::to_bytes(std::string{
				R"({"__type":"texture_2d_desc","name":"monitor","header":{"usage":["color_target","sampled"],)"
				R"("min":"linear_mipmap_nearest","mag":"linear","data":{"extent":{"width":200,"height":224},"format":"RGBA8","mip_levels":8}}})" })));

			auto& ui = add_world("screen_ui");
			auto& camera = add_camera(ui, monitor, screen, glm::translate(glm::mat4{ 1.f }, glm::vec3{ 0.f, 0.f, 10.f }));
			camera.projection = scn::camera_projection::ortho;
			camera.ortho_size = static_cast<float>(monitor.y);
			scn::camera_pipeline view;
			view.pipeline = res::tag::make("pipelines/ui.pipeline.desc");
			ui.state().emplace<scn::camera_pipeline>(ui.state().view<scn::camera_component>().front(), view);
			// scene.shader drops what is not whole (alpha_cutoff 1): over an empty background the letters would lose their edges.
			const glm::vec2 half = glm::vec2{ monitor } * 0.5f;
			test_util::ui_elements(ui.state()).add({ -half.x, -half.y, half.x, half.y }, { .color = glm::vec4{ glm::vec3{ k_panel / 255.f }, 1.f } });
			add_sample(ui, { -95.f, 100.f }, 190.f, [](glm::vec2 at) {
				return glm::translate(glm::mat4{ 1.f }, glm::vec3{ at, 0.f });
			});

			const res::tag target{ res::tag::memory, "text_golden/monitors" };
			auto& room = add_world("room");
			add_camera(room, size, target, glm::translate(glm::mat4{ 1.f }, glm::vec3{ 0.f, 0.f, pixel_distance(k_room.y) }));
			const std::vector<unsigned char> dark(2 * 2 * 4, 20);
			const res::tag off{ res::tag::memory, "text_golden/off" };
			BOOST_REQUIRE(textures().generate(off, { 2, 2 }, rnd::driver::texture_header::TYPE::RGBA8, dark).is_valid());
			scn::material_desc material;
			material.queue = scn::pass_queue::OPAQUE;
			material.defines = { "USE_TXM_AS_DIFFUSE" };
			material.shader = resources.require<rnd::shader_desc>(res::tag::make("shaders/scene.shader.desc"));
			material.samplers_textures.push_back(off);
			const res::tag surface{ res::tag::memory, "text_golden/monitor_surface.desc" };
			resources.pin_resource(surface, std::move(material));

			auto& reg = room.state();
			for (const plane_place& plane : k_planes) {
				// plane.geom.desc lies in xz with v along z.
				const glm::mat4 upright{ glm::vec4{ 1.f, 0.f, 0.f, 0.f }, glm::vec4{ 0.f, 0.f, -1.f, 0.f }, glm::vec4{ 0.f, 1.f, 0.f, 0.f },
					glm::vec4{ 0.f, 0.f, 0.f, 1.f } };
				const glm::mat4 at = plane_at(plane) * glm::scale(glm::mat4{ 1.f }, glm::vec3{ monitor, 1.f }) * upright;
				const entt::entity e = reg.create();
				reg.emplace<scn::name_component>(e, scn::name_component{ "monitor" });
				reg.emplace<scn::local_transform>(e, scn::local_transform{ at });
				reg.emplace<scn::world_transform>(e, scn::world_transform{ at });
				reg.emplace<scn::renderable>(e);
				reg.emplace<scn::geometry_component>(e, scn::geometry_component{ res::tag::make("shapes/plane.geom.desc") });
				reg.emplace<scn::mesh_component>(e, scn::mesh_component{ scn::mesh_view{ 0, 4, 0, 6 } });
				reg.emplace<scn::material_desc_component>(e,
					scn::material_desc_component{ resources.require<scn::material_desc>(surface), true });
				scn::world_display display;
				display.world = "screen_ui";
				reg.emplace<scn::world_display>(e, std::move(display));
			}
			return picture_of(target, size);
		}
	};

	// A monitor gives the light of the same text drawn on the plane itself, with soft edges: a picture whose half covered pixels
	// were dropped has neither, and would make a reference of a mistake.
	void check_monitors(const golden::picture& monitors, const golden::picture& planes)
	{
		const std::array<ink, 3> shown = ink_of(monitors, k_panel);
		const std::array<ink, 3> drawn = ink_of(planes, 0);
		for (std::size_t i = 0; i < shown.size(); ++i) {
			BOOST_TEST_CONTEXT("the plane at " << k_planes[i].angle << " degrees: light " << shown[i].light << " of " << drawn[i].light
				<< ", edges " << shown[i].edges << " of " << drawn[i].edges) {
				BOOST_TEST(shown[i].light > drawn[i].light * 0.7);
				BOOST_TEST(shown[i].light < drawn[i].light * 1.3);
				BOOST_TEST(shown[i].edges * 2 > drawn[i].edges);
			}
		}
	}

	golden::picture blank(glm::ivec2 size)
	{
		golden::picture out;
		out.size = size;
		out.rgba.assign(static_cast<std::size_t>(size.x) * size.y * 4, std::byte{ 0 });
		return out;
	}

	// The strokes of an "E" 9 pixels high, one pixel thick: the thinnest glyph of the smallest size.
	golden::picture letter(glm::ivec2 at)
	{
		golden::picture out = blank({ 32, 24 });
		const auto light = [&](int x, int y) {
			for (int c = 0; c < 3; ++c) out.rgba[(static_cast<std::size_t>(at.y + y) * out.size.x + at.x + x) * 4 + c] = std::byte{ 230 };
		};
		for (int y = 0; y < 9; ++y) light(0, y);
		for (int x = 1; x < 7; ++x) {
			light(x, 0);
			light(x, 4);
			light(x, 8);
		}
		return out;
	}
}

BOOST_AUTO_TEST_SUITE(TextGoldenComparisonTests)

BOOST_AUTO_TEST_CASE(AShiftByOnePixel_IsADifference_ASlightlyOtherShadeIsNot)
{
	const golden::picture here = letter({ 10, 8 });
	BOOST_TEST(golden::same(here, here));
	BOOST_TEST(!golden::same(here, letter({ 11, 8 })));
	BOOST_TEST(!golden::same(here, letter({ 10, 9 })));
	golden::picture shaded = here;
	for (std::byte& value : shaded.rgba) value = std::byte{ static_cast<unsigned char>(std::to_integer<int>(value) + 8) };
	BOOST_TEST(golden::same(here, shaded));
}

BOOST_AUTO_TEST_CASE(APictureWrittenAsPng_IsReadBackUpright)
{
	const golden::picture here = letter({ 3, 2 });
	golden::write_png("text_golden_roundtrip/letter.png", here);
	const auto read = golden::read_png("text_golden_roundtrip/letter.png");
	BOOST_REQUIRE(read);
	BOOST_TEST(golden::same(here, *read));
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_FIXTURE_TEST_SUITE(AppEngineGlPictureTests, text_golden_fixture)

// One case a scene, so each starts with its own worlds.
BOOST_AUTO_TEST_CASE(TextGolden_Screen100, * tt::disabled())
{
	golden::check("screen_100", screen_picture(1.f));
}

BOOST_AUTO_TEST_CASE(TextGolden_Screen150, * tt::disabled())
{
	golden::check("screen_150", screen_picture(1.5f));
}

BOOST_AUTO_TEST_CASE(TextGolden_ScreenWithoutPixelSnap_IsAnotherPicture, * tt::disabled())
{
	const golden::picture snapped = screen_picture(1.f);
	auto& hud = *storage.require<scn::context_manager>().find("level", "hud");
	auto& reg = hud.state();
	for (const entt::entity entity : reg.view<scn::text_component>()) {
		reg.patch<scn::text_component>(entity, [](scn::text_component& text) { text.pixel_snap = false; });
	}
	BOOST_TEST(!golden::same(snapped, picture_of(res::tag{ res::tag::memory, "text_golden/screen" }, snapped.size)));
}

// The horizontal bars of a small letter lost up to a third of their light where two pixels lay on both sides of a bar.
BOOST_AUTO_TEST_CASE(ASmallTextMovedByPartsOfAPixel_KeepsItsLight, * tt::disabled())
{
	constexpr int steps = 8;
	golden::picture shown = screen_picture(1.f, sample::strokes);
	auto& reg = storage.require<scn::context_manager>().find("level", "hud")->state();
	double least = std::numeric_limits<double>::max();
	double most = 0.0;
	for (int step = 0; step < steps; ++step) {
		if (step > 0) {
			for (const entt::entity entity : reg.view<scn::text_component>()) {
				reg.patch<scn::world_transform>(entity, [](scn::world_transform& at) {
					at.world = glm::translate(glm::mat4{ 1.f }, glm::vec3{ 0.f, 1.f / steps, 0.f }) * at.world;
				});
			}
			shown = picture_of(res::tag{ res::tag::memory, "text_golden/screen" }, shown.size);
		}
		double light = 0.0;
		for (const ink& part : ink_of(shown, 0)) light += part.light;
		BOOST_TEST_MESSAGE("moved by " << step << "/" << steps << " of a pixel: light " << light);
		least = std::min(least, light);
		most = std::max(most, light);
	}
	BOOST_TEST(most > least);
	BOOST_TEST(most <= least * 1.15);
}

BOOST_AUTO_TEST_CASE(TextGolden_Planes100, * tt::disabled())
{
	golden::check("planes_100", planes_picture(100));
}

BOOST_AUTO_TEST_CASE(TextGolden_Planes150, * tt::disabled())
{
	golden::check("planes_150", planes_picture(150));
}

BOOST_AUTO_TEST_CASE(TextGolden_EffectsOnTheScreen, * tt::disabled())
{
	golden::check("effects_screen_100", screen_picture(1.f, sample::effects));
}

BOOST_AUTO_TEST_CASE(TextGolden_EffectsOnPlanes, * tt::disabled())
{
	golden::check("effects_planes_100", planes_picture(100, sample::effects));
}

BOOST_AUTO_TEST_CASE(TextGolden_Monitor100, * tt::disabled())
{
	const golden::picture monitors = monitor_picture(100);
	check_monitors(monitors, planes_picture(100));
	golden::check("monitor_100", monitors);
}

BOOST_AUTO_TEST_CASE(TextGolden_Monitor150, * tt::disabled())
{
	const golden::picture monitors = monitor_picture(150);
	check_monitors(monitors, planes_picture(150));
	golden::check("monitor_150", monitors);
}

BOOST_AUTO_TEST_SUITE_END()
