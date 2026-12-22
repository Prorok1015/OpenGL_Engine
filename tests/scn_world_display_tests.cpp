#include <boost/test/unit_test.hpp>
#include "rnd_pipeline_call_fixture.hpp"
#include "edt_camera_redirect.h"
#include "edt_world_problems.h"
#include <snk/render/rnd_extractor_interface.h>
#include <snk/render/rnd_frame_assembler.h>
#include <snk/render/rnd_render_pass_interface.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/scene/level/scn_view_problems.h>
#include <snk/scene/level/scn_world_display.h>

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// scn::world_display{object}: the mesh of a node shows what the camera of another world draws (EPIC-85 section 3.1, #1624).

namespace
{
	namespace drv = rnd::driver;
	using namespace test_util;

	const res::tag k_atlas = res::tag::make("targets/screens.desc");
	const res::tag k_screen(res::tag::memory, "__screen_rt");
	constexpr glm::ivec4 k_view{ 0, 0, 256, 256 };

	// What the extractor gave the draws of each camera's packet.
	struct packet_probe final : rnd::extractor_interface
	{
		struct seen
		{
			int layer = 0;
			std::vector<rnd::per_draw_params> per_draw;
			std::vector<rnd::material_instance_id> materials;
		};
		std::vector<seen> packets;

		void extract(rnd::frame_context& context) override
		{
			packets.clear();
			for (const rnd::render_packet_t& packet : context.data.require<std::pmr::vector<rnd::render_packet_t>>()) {
				seen& out = packets.emplace_back();
				out.layer = packet.camera.render_priority;
				for (const rnd::draw_call_t& draw : packet.opaque_draws) {
					if (const rnd::per_draw_params* own = packet.per_draw_of(draw)) {
						out.per_draw.push_back(*own);
						out.materials.push_back(draw.material);
					}
				}
			}
		}
	};

	struct display_fixture : pipeline_call_fixture
	{
		display_fixture()
		{
			storage.require<rnd::frame_assembler>().add_extractor(probe);
			auto& resources = storage.require<res::resource_system>();
			BOOST_REQUIRE(resources.store(k_atlas, to_bytes(std::string{
				R"({"__type":"texture_2d_desc","name":"screens","header":{"usage":["color_target","sampled"],)"
				R"("data":{"extent":{"width":512,"height":256},"format":"RGBA8"}}})" })));
			scn::material_desc shown;
			shown.queue = scn::pass_queue::OPAQUE;
			shown.defines = { "USE_TXM_AS_DIFFUSE" };
			shown.shader = resources.require<rnd::shader_desc>(res::tag::make("shaders/scene.shader.desc"));
			const res::tag tag(res::tag::memory, "display_material.desc");
			resources.pin_resource(tag, std::move(shown));
			monitor_material = resources.require<scn::material_desc>(tag);
		}

		scn::world_context& add_view(std::string_view name, int layer, const res::tag& target, const glm::ivec4& viewport = k_view,
			scn::camera_clear clear = scn::camera_clear::all)
		{
			auto& world = add_world(name);
			add_camera(world, layer, viewport, target, clear);
			add_mesh(world, "box", res::tag::make("shapes/box.geom.desc"), 24, 36,
				make_material("box", scn::pass_queue::OPAQUE, "shaders/scene.shader.desc"));
			return world;
		}

		entt::entity add_monitor(scn::world_context& world, std::string shown, std::string_view name = "monitor")
		{
			const entt::entity entity = add_mesh(world, name, res::tag::make("shapes/box.geom.desc"), 24, 36, monitor_material);
			scn::world_display display;
			display.world = std::move(shown);
			world.state().emplace<scn::world_display>(entity, std::move(display));
			return entity;
		}

		const packet_probe::seen& packet_of(int layer) const
		{
			const auto found = std::ranges::find(probe->packets, layer, &packet_probe::seen::layer);
			BOOST_REQUIRE(found != probe->packets.end());
			return *found;
		}

		rnd::texture_manager& textures() { return storage.require<rnd::render_system>().get_texture_manager(); }

		static std::vector<std::string> rows(const scn::world_context& world)
		{
			const auto* problems = world.state().ctx().find<scn::view_problems>();
			return problems ? problems->rows : std::vector<std::string>{};
		}

		static void expect_row(const scn::world_context& world, std::string_view part)
		{
			const std::vector<std::string> found = rows(world);
			BOOST_TEST(std::ranges::any_of(found, [&](const std::string& row) { return row.find(part) != std::string::npos; }),
				"no row with '" << part << "' among " << found.size());
		}

		static std::vector<const recorded_pass*> passes_named(const recorded_frame& frame, std::string_view name)
		{
			std::vector<const recorded_pass*> out;
			for (const recorded_pass& pass : frame.passes) {
				if (pass.name == name) out.push_back(&pass);
			}
			return out;
		}

		std::shared_ptr<packet_probe> probe = std::make_shared<packet_probe>();
		res::res_handle<scn::material_desc> monitor_material;
	};
}

BOOST_FIXTURE_TEST_SUITE(ScnWorldDisplayTests, display_fixture)

BOOST_AUTO_TEST_CASE(TwoMonitorsOfOneMaterial_ShowTheRegionsOfTheirWorlds)
{
	add_view("left", 5, k_atlas, { 0, 0, 256, 256 });
	add_view("right", 6, k_atlas, { 256, 0, 256, 256 });
	auto& room = add_view("room", 0, {});
	add_monitor(room, "left", "a");
	add_monitor(room, "right", "b");

	capture_frame(6);	// with no validation error
	const packet_probe::seen& packet = packet_of(0);
	BOOST_REQUIRE_EQUAL(packet.per_draw.size(), 2u);
	BOOST_CHECK(packet.materials[0] == packet.materials[1]);
	BOOST_CHECK(packet.per_draw[0].texture == textures().id_of(k_atlas));
	BOOST_CHECK(packet.per_draw[1].texture == packet.per_draw[0].texture);
	std::vector<glm::vec4> regions{ packet.per_draw[0].uv_rect, packet.per_draw[1].uv_rect };
	std::ranges::sort(regions, {}, [](const glm::vec4& region) { return region.x; });
	BOOST_CHECK((regions[0] == glm::vec4{ 0.f, 0.f, 0.5f, 1.f }));
	BOOST_CHECK((regions[1] == glm::vec4{ 0.5f, 0.f, 0.5f, 1.f }));
	BOOST_TEST(rows(room).empty());
}

BOOST_AUTO_TEST_CASE(AWorldOnTwoMonitors_IsDrawnOnce_BeforeTheViewThatShowsIt)
{
	add_view("hud", 5, k_screen);
	auto& room = add_view("room", 0, {});
	add_monitor(room, "hud", "a");
	add_monitor(room, "hud", "b");

	const recorded_frame frame = capture_frame();
	BOOST_REQUIRE_EQUAL(passes_named(frame, "prepass").size(), 2u);
	const auto written = std::ranges::find(frame.passes, std::string{ "opaque_texture" }, &recorded_pass::name);
	const auto shown = std::ranges::find(frame.passes, std::string{ "opaque_screen" }, &recorded_pass::name);
	BOOST_REQUIRE(written != frame.passes.end());
	BOOST_REQUIRE(shown != frame.passes.end());
	BOOST_TEST((written < shown));
	BOOST_TEST(std::ranges::count(shown->bound_textures, std::string{ k_screen.view() }) == 1);
	for (const rnd::per_draw_params& own : packet_of(0).per_draw) {
		BOOST_CHECK((own.uv_rect == rnd::whole_uv_rect));
	}
}

BOOST_AUTO_TEST_CASE(TheAuthorsRegion_ReplacesTheCameras)
{
	add_view("left", 5, k_atlas);
	auto& room = add_view("room", 0, {});
	const entt::entity monitor = add_monitor(room, "left");
	room.state().get<scn::world_display>(monitor).uv_rect = glm::vec4{ 0.25f, 0.f, 0.25f, 1.f };
	capture_frame(6);
	BOOST_REQUIRE_EQUAL(packet_of(0).per_draw.size(), 1u);
	BOOST_CHECK((packet_of(0).per_draw[0].uv_rect == glm::vec4{ 0.25f, 0.f, 0.25f, 1.f }));
}

BOOST_AUTO_TEST_CASE(ADisplayWithNothingToShow_TakesThePlaceholderAndSaysWhy)
{
	add_view("window", 4, {});
	auto& two = add_view("two", 5, k_screen);
	add_camera(two, 6, k_view, res::tag(res::tag::memory, "__second_rt"));
	auto& room = add_view("room", 0, {});
	auto& reg = room.state();
	const entt::entity monitor = add_monitor(room, "nowhere");
	const auto show = [&](std::string world) { reg.get<scn::world_display>(monitor).world = std::move(world); };

	capture_frame();
	expect_row(room, "there is no world 'nowhere'");
	BOOST_REQUIRE_EQUAL(packet_of(0).per_draw.size(), 1u);
	BOOST_CHECK(!textures().is_ready(packet_of(0).per_draw[0].texture));

	show("");
	capture_frame();
	expect_row(room, "no embedded world");

	show("window");
	capture_frame();
	expect_row(room, "draws into the window");
	BOOST_CHECK(!textures().is_ready(packet_of(0).per_draw[0].texture));

	// Shown, but nobody said which.
	show("two");
	capture_frame();
	expect_row(room, "has 2 cameras");
	BOOST_CHECK(packet_of(0).per_draw[0].texture == textures().id_of(k_screen));

	reg.erase<scn::world_display>(monitor);
	capture_frame();
	BOOST_TEST(rows(room).empty());
}

BOOST_AUTO_TEST_CASE(AShaderThatReadsNoTextureOfADraw_IsReported)
{
	add_view("hud", 5, k_screen);
	auto& room = add_view("room", 0, {});
	const entt::entity monitor = add_monitor(room, "hud");
	// Without the define the shader reads no map.
	room.state().get<scn::material_desc_component>(monitor).mlt_desc = make_material("plain", scn::pass_queue::OPAQUE, "shaders/scene.shader.desc");
	capture_frame(6);
	expect_row(room, "USE_TXM_AS_DIFFUSE");
}

BOOST_AUTO_TEST_CASE(AMonitorInItsOwnPicture_ShowsNothingThere)
{
	// The camera of the room draws into the texture its monitor shows, and so does its neighbour in the atlas.
	auto& room = add_view("room", 0, k_atlas, { 0, 0, 256, 256 });
	add_view("beside", 1, k_atlas, { 256, 0, 256, 256 });
	add_monitor(room, "room", "itself");
	add_monitor(room, "beside", "neighbour");

	const recorded_frame frame = capture_frame(6);
	BOOST_REQUIRE_EQUAL(packet_of(0).per_draw.size(), 2u);
	for (const rnd::per_draw_params& own : packet_of(0).per_draw) {
		BOOST_CHECK(own.texture != textures().id_of(k_atlas));
	}
	for (const recorded_pass& pass : frame.passes) {
		BOOST_TEST(std::ranges::count(pass.bound_textures, std::string{ k_atlas.view() }) == 0);
	}
	expect_row(room, "display 'itself' of world 'room' shows nothing");
	expect_row(room, "display 'neighbour' of world 'room' shows nothing");
}

BOOST_AUTO_TEST_CASE(TwoWorldsThatShowEachOther_AreDrawnAndReported)
{
	const res::tag other(res::tag::memory, "__other_rt");
	auto& a = add_view("a", 0, k_screen);
	auto& b = add_view("b", 1, other);
	add_monitor(a, "b");
	add_monitor(b, "a");
	BOOST_TEST(passes_named(capture_frame(), "prepass").size() == 2u);
	BOOST_TEST(rows(a).size() + rows(b).size() == 1u);
	expect_row(rows(a).empty() ? b : a, "show each other's pictures");
}

// The monitor stands in the upper layer; its world has the size of the window and would take the depth of the lower one.
BOOST_AUTO_TEST_CASE(AMonitorInAnUpperLayer_DoesNotCostTheLowerOneItsDepth)
{
	add_view("below", 0, {});
	auto& above = add_view("above", 1, {}, k_view, scn::camera_clear::none);
	add_view("hud", 2, k_screen);
	add_monitor(above, "hud");

	const recorded_frame frame = capture_frame();
	const auto prepasses = passes_named(frame, "prepass");
	BOOST_REQUIRE_EQUAL(prepasses.size(), 3u);
	const auto texture_view = std::ranges::find(frame.passes, std::string{ "opaque_texture" }, &recorded_pass::name);
	const auto window_view = std::ranges::find(frame.passes, std::string{ "opaque_screen" }, &recorded_pass::name);
	BOOST_TEST((texture_view < window_view));
	BOOST_REQUIRE(prepasses[2]->depth.has_value());
	BOOST_CHECK((prepasses[2]->depth->load == drv::load_op::load));
}

BOOST_AUTO_TEST_CASE(APassOfAModule_SeesEachLayerOnce)
{
	struct counting_pass final : rnd::render_pass_interface
	{
		std::vector<std::pair<int, std::size_t>> groups;
		void execute(rnd::render_context& context, drv::driver_interface&) override
		{
			const auto packets = context.packets();
			groups.push_back({ packets.empty() ? -1 : packets[0].camera.render_priority, packets.size() });
		}
		bool once_per_frame() const override { return false; }
	};
	add_view("hud", 5, k_screen);
	auto& room = add_view("room", 0, {});
	add_monitor(room, "hud");
	const auto pass = std::make_shared<counting_pass>();
	auto& render = storage.require<rnd::render_system>();
	render.add_render_pass(pass);
	BOOST_TEST(run_frames(1) == 1);
	render.remove_render_pass(pass);
	BOOST_TEST((pass->groups == std::vector<std::pair<int, std::size_t>>{ { 0, 1 }, { 5, 1 } }));
}

// The editor draws the window's cameras into textures: the picture is there, and the row the game would give is the editor's.
BOOST_AUTO_TEST_CASE(ADisplayOfAWindowCamera_IsNamedByTheEditorToo)
{
	auto& hud = add_view("hud", 5, {});
	auto& room = add_view("room", 0, {});
	const entt::entity monitor = add_monitor(room, "hud");
	const scn::context_set& level = storage.require<scn::context_manager>().get_set("level");
	BOOST_TEST(edt::displays_of_window_cameras(level, room).empty());

	edt::camera_redirector redirector;
	redirector.begin_frame();
	redirector.redirect(hud.state(), "level");
	const std::vector<entt::entity> named = edt::displays_of_window_cameras(level, room);
	BOOST_REQUIRE_EQUAL(named.size(), 1u);
	BOOST_CHECK(named[0] == monitor);
}

// Neither kind of target may leave the video memory while a display shows it: nobody would ask for it again.
BOOST_AUTO_TEST_CASE(ShownTargets_StayOverTheTextureBudget)
{
	add_view("left", 5, k_atlas);
	add_view("hud", 6, k_screen);
	auto& room = add_view("room", 0, {});
	add_monitor(room, "left", "a");
	add_monitor(room, "hud", "b");
	capture_frame(6);
	textures().set_texture_budget(1, 1);
	capture_frame(6);
	BOOST_CHECK(textures().is_ready(textures().id_of(k_atlas)));
	BOOST_CHECK(textures().is_ready(textures().id_of(k_screen)));
}

BOOST_AUTO_TEST_SUITE_END()
