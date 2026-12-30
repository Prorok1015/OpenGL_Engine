#include <boost/test/unit_test.hpp>

#include "field_debug.h"
#include "ui_sandbox_generator.hpp"
#include "ui_sandbox_scene.hpp"
#include <snk/scene/ui/scn_ui_line.h>
#include "text_golden.hpp"
#include <snk/config/cfg_variables.h>
#include <snk/desc/desc_system.h>
#include <snk/driver/rnd_driver_interface.h>
#include <snk/font_rasterizer/fnt_font_support.h>
#include <snk/font_rasterizer/fnt_glyph_rasterizer.h>
#include <snk/render/rnd_frame_context.h>
#include <snk/render/rnd_pipeline_desc.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/rnd_render_system.h>
#include <snk/render/text/rnd_glyph_atlas_feeder.h>
#include <snk/render/text/rnd_text_services.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/scene/level/scn_camera_marks.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_display_resize.h>
#include <snk/scene/level/scn_view_problems.h>
#include <snk/window/wnd_window_system.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <format>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

// #1638: the sandbox's UI scene on a real GL driver against reference pictures, at both acceptance resolutions and UI
// scales. Off by default, with the other GL pictures; CI runs them under Xvfb.

namespace
{
	namespace tt = boost::unit_test;
	namespace golden = test_util::text_golden;
	using test_util::k_settle_frames;

	// The textures, the fonts and the glyphs of the first screen are all in after these.
	constexpr int k_frames = 60;

	struct ui_scene_picture_fixture : test_util::ui_scene_input_fixture
	{
		ui_scene_picture_fixture() : ui_scene_input_fixture(test_util::fixture_window::real)
		{
			const auto window = storage.require<wnd::window_system>().get_active_window();
			BOOST_REQUIRE_MESSAGE(window && window->gl_surface_ptr(), "no window with a GL surface: run under a display");
			fnt::register_font_support(storage.require<res::resource_system>(), storage.require<desc::desc_system>());
			storage.require<rnd::text_services>().set_glyph_rasterizer(std::make_shared<fnt::freetype_glyph_rasterizer>(),
				[](rnd::glyph_atlas_feeder::batch_work work, rnd::glyph_atlas_feeder::batch_done done) {
					done(work(std::stop_token{}));
				});
			storage.require<app::frame_stage_registry>().add_stage("ui_scene_draw_count", app::builtin_stage::extract,
				app::stage_side::after, [this](app::stage_context&) {
					for (const auto& packet : storage.require<rnd::frame_context>().data.require<std::pmr::vector<rnd::render_packet_t>>()) {
						if (!packet.camera.color_targets.empty() && packet.camera.color_targets[0] == hud_target) {
							hud_draws = packet.opaque_draws.size() + packet.transparent_draws.size();
						}
					}
				});
		}

		~ui_scene_picture_fixture()
		{
			storage.require<rnd::text_services>().set_glyph_rasterizer(nullptr, {});
			fnt::unregister_font_support(storage.require<res::resource_system>());
		}

		const res::tag target{ res::tag::memory, "ui_scene_picture" };
		res::tag hud_target{ res::tag::memory, "__ui_scene_hud" };
		std::size_t hud_draws = 0;

		void show(glm::ivec2 size, float player_scale)
		{
			open(size, player_scale, target);
			frames(k_frames);
		}

		golden::picture read(const res::tag& tag, glm::ivec2 size)
		{
			auto& textures = storage.require<rnd::render_system>().get_texture_manager();
			const rnd::driver::texture_handle handle = textures.binding(textures.id_of(tag)).handle;
			BOOST_REQUIRE_MESSAGE(static_cast<bool>(handle), "no texture " << tag.view());
			const std::vector<std::byte> rows = storage.require<rnd::render_system>().get_driver()->read_texture(handle, { 0, 0, size });
			const std::size_t row = static_cast<std::size_t>(size.x) * 4;
			BOOST_REQUIRE_EQUAL(rows.size(), row * size.y);
			golden::picture out;
			out.size = size;
			out.rgba.resize(rows.size());
			for (int y = 0; y < size.y; ++y) {
				std::memcpy(out.rgba.data() + row * y, rows.data() + row * (size.y - 1 - y), row);
			}
			return out;
		}

		static bool one_colour(const golden::picture& shown)
		{
			return std::ranges::equal(std::span(shown.rgba).subspan(4), std::span(shown.rgba).first(shown.rgba.size() - 4));
		}

		// What a person needs to tell where the picture was lost: the world's own target, its draws and what was refused.
		std::string where_lost(const golden::picture& shown)
		{
			auto& hud = state_of("hud");
			const entt::entity camera = hud.view<const scn::camera_component>().front();
			const glm::ivec2 size = hud.get<scn::camera_component>(camera).m_viewport.size;
			const golden::picture own = read(hud_target, size);
			golden::write_png(std::filesystem::path("ui_scene_review") / "hud_target_blank.png", own);
			std::string out = "window pixel";
			for (int i = 0; i < 4; ++i) out += " " + std::to_string(static_cast<int>(static_cast<std::uint8_t>(shown.rgba[i])));
			out += std::format("; hud target {}x{} {}, {} draws of its view", size.x, size.y,
				one_colour(own) ? "of one colour" : "has a picture", hud_draws);
			for (const char* world : { "room", "hud" }) {
				const auto& reg = state_of(world);
				if (const auto* view = reg.ctx().find<scn::view_problems>()) {
					for (const std::string& row : view->rows) out += std::format("\n  {} view: {}", world, row);
				}
				if (const auto* fit = reg.ctx().find<scn::display_fit_problems>()) {
					for (const std::string& row : fit->rows) out += std::format("\n  {} display fit: {}", world, row);
				}
			}
			for (const auto& problem : storage.require<rnd::render_system>().pipeline_problems()) out += "\n  pipeline: " + problem.message;
			return out;
		}

		golden::picture picture(const std::string& name)
		{
			BOOST_TEST(validating_driver()->state().total() == 0u);
			golden::picture out = read(target, window);
			// Nothing was drawn: not a picture to compare with, nor one to take as a reference.
			if (one_colour(out)) {
				golden::write_png(std::filesystem::path("ui_scene_review") / (name + "_blank.png"), out);
				BOOST_FAIL("the frame is of one colour: " << where_lost(out));
			}
			return out;
		}

		void check(glm::ivec2 size, float player_scale, const std::string& name)
		{
			show(size, player_scale);
			golden::check(name, picture(name));
		}

		// A picture for a person to look at, compared with nothing: CI uploads ui_scene_review/.
		void keep_for_review(const std::string& name)
		{
			frames(k_settle_frames);
			golden::write_png(std::filesystem::path("ui_scene_review") / (name + ".png"), picture(name));
		}
	};

	struct generator_picture_fixture : ui_scene_picture_fixture
	{
		test_util::generator_game game{ storage, tasks };
	};
}

BOOST_FIXTURE_TEST_SUITE(AppEngineGlPictureTests, ui_scene_picture_fixture)

BOOST_AUTO_TEST_CASE(UiScene_1920x1080_100, * tt::disabled())
{
	check({ 1920, 1080 }, 1.f, "ui_scene_1920x1080_100");
}

BOOST_AUTO_TEST_CASE(UiScene_1920x1080_150, * tt::disabled())
{
	check({ 1920, 1080 }, 1.5f, "ui_scene_1920x1080_150");
}

BOOST_AUTO_TEST_CASE(UiScene_1280x800_100, * tt::disabled())
{
	check({ 1280, 800 }, 1.f, "ui_scene_1280x800_100");
}

BOOST_AUTO_TEST_CASE(UiScene_1280x800_150, * tt::disabled())
{
	check({ 1280, 800 }, 1.5f, "ui_scene_1280x800_150");
}

BOOST_AUTO_TEST_CASE(UiScene_ReviewFrames, * tt::disabled())
{
	show({ 1920, 1080 }, 1.f);

	move_to(middle(hud_node("cards")));
	frames(2);
	for (int i = 0; i < 12; ++i) {
		send(core::inp::scroll_move_event{ glm::vec2{ 0.f, -1.f } });
		frames(1);
	}
	// A card that is whole under the cursor after the scroll.
	left(core::inp::KEY_ACTION::DOWN);
	frames(1);
	left(core::inp::KEY_ACTION::UP);
	keep_for_review("01_scrolled_with_a_chosen_card");

	click(hud_node("open_dialog"));
	keep_for_review("02_dialog");
}

BOOST_AUTO_TEST_CASE(UiRoom_1920x1080_100, * tt::disabled())
{
	level_path = "levels/ui_room.desc";
	hud_target = res::tag{ res::tag::memory, "__ui_room_hud" };
	check({ 1920, 1080 }, 1.f, "ui_room_1920x1080_100");
}

BOOST_AUTO_TEST_CASE(UiRoom_ReviewFrames, * tt::disabled())
{
	level_path = "levels/ui_room.desc";
	hud_target = res::tag{ res::tag::memory, "__ui_room_hud" };
	show({ 1920, 1080 }, 1.f);
	keep_for_review("03_room");

	drag(on_monitor_node("hand_1"), on_monitor({ 640.f, 400.f }), false);
	keep_for_review("04_room_dragging_on_the_monitor");
	left(core::inp::KEY_ACTION::UP);
	frames(k_settle_frames);

	click(card(3));
	click_at(on_monitor_node("slot"));
	keep_for_review("05_room_hud_card_in_the_slot");
}

BOOST_FIXTURE_TEST_CASE(UiGenerator_ReviewFrames, generator_picture_fixture, * tt::disabled())
{
	level_path = "levels/generator.desc";
	hud_target = res::tag{ res::tag::memory, "__generator_hud" };
	show({ 1920, 1080 }, 1.f);
	keep_for_review("06_generator_picture");

	click(hud_node("refuse"));
	click(hud_node("create"));
	keep_for_review("07_generator_refused");
}

// #2261: the skill tree with its lines and scroll, for a person to look at; and a translucent corner, blended once.
BOOST_AUTO_TEST_CASE(UiSkills_ReviewFrames, * tt::disabled())
{
	level_path = "levels/ui_skills.desc";
	hud_target = res::tag{ res::tag::memory, "__ui_skills_hud" };
	show({ 1920, 1080 }, 1.f);
	keep_for_review("10_ui_skills");

	auto& reg = state_of("hud");
	const entt::entity tree = hud_node("tree");
	const entt::entity corner = reg.create();
	reg.emplace<scn::parent_component>(corner, tree);
	reg.get<scn::children_component>(tree).children.push_back(corner);
	reg.emplace<scn::ui_anchor>(corner, scn::ui_anchor{ .max = { 1.f, 1.f } });
	reg.emplace<scn::ui_line>(corner, scn::ui_line{ .points = { { 1180.f, 760.f }, { 1340.f, 760.f }, { 1340.f, 860.f } },
		.width = 40.f, .color = { 1.f, 1.f, 1.f, 0.5f } });
	frames(k_settle_frames);
	const golden::picture shown = picture("11_ui_skills_translucent_corner");
	golden::write_png(std::filesystem::path("ui_scene_review") / "11_ui_skills_translucent_corner.png", shown);
	const glm::vec2 origin = rect_of(corner).min;
	const auto red = [&shown, origin](float x, float y) {
		const std::size_t at = (static_cast<std::size_t>(origin.y + y) * shown.size.x + static_cast<std::size_t>(origin.x + x)) * 4;
		return static_cast<int>(static_cast<std::uint8_t>(shown.rgba[at]));
	};
	const int straight = red(1260.f, 760.f);
	for (const auto& [x, y] : { std::pair{ 1340.f, 760.f }, std::pair{ 1330.f, 770.f }, std::pair{ 1350.f, 750.f } }) {
		BOOST_TEST(std::abs(red(x, y) - straight) <= 2);
	}

	move_to({ 960.f, 540.f });
	frames(2);
	send(core::inp::scroll_move_event{ glm::vec2{ -3.f, -3.f } });
	keep_for_review("12_ui_skills_scrolled");
}

// #566: the level without a HUD, in motion and in Pause with the debug draw off, which leaves nothing on the screen.
BOOST_AUTO_TEST_CASE(DebugDraw_ReviewFrames, * tt::disabled())
{
	sandbox::register_field_debug_system(storage.require<ecs::system_factory>());
	window = { 1920, 1080 };
	auto& levels = storage.require<scn::context_manager>();
	BOOST_REQUIRE(levels.load_level(res::tag::make("levels/debug_draw.desc")));
	levels.level_set().set_mode(ecs::run_mode::play);
	auto& field = state_of("field");
	const entt::entity lens = field.view<scn::camera_component>().front();
	auto& camera = field.get<scn::camera_component>(lens);
	camera.m_viewport = scn::viewport{ glm::ivec4{ 0, 0, window } };
	camera.color_targets.push_back(target);
	field.emplace<scn::window_camera>(lens);
	const auto shown = [this](const std::string& name) {
		for (int i = 0; i < k_frames; ++i) {
			test_util::pump(tasks);
			BOOST_REQUIRE_EQUAL(run_frames(1), 1);
		}
		BOOST_TEST(validating_driver()->state().total() == 0u);
		golden::picture out = read(target, window);
		golden::write_png(std::filesystem::path("ui_scene_review") / (name + ".png"), out);
		return out;
	};
	BOOST_TEST(!one_colour(shown("08_debug_draw_moving")));

	levels.level_set().set_mode(ecs::run_mode::pause);
	cfg::set_variable("debug/draw", "false");
	const golden::picture off = shown("09_debug_draw_paused_and_off");
	cfg::set_variable("debug/draw", "true");
	BOOST_TEST(one_colour(off));
}

BOOST_AUTO_TEST_SUITE_END()
