#include <boost/test/unit_test.hpp>
#include "heap_allocation_counter.hpp"
#include "rnd_pipeline_call_fixture.hpp"
#include "module_pass_type.hpp"
#include <snk/common/logger/engine_log_sinks.h>
#include <snk/config/cfg_variables.h>
#include <snk/desc/desc_system.h>
#include <snk/ecs/ecs_system.h>
#include <snk/render/rnd_compiled_pipeline.h>
#include <snk/render/rnd_pipeline_pass_registry.h>
#include <snk/render/rnd_extractor_interface.h>
#include <snk/render/rnd_frame_assembler.h>
#include <snk/render/rnd_render_pass_interface.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/scene/level/scn_camera_marks.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_display_fit.h>
#include <snk/scene/level/scn_level_desc.h>
#include <snk/scene/level/scn_view_problems.h>
#include <snk/scene/level/scn_world_display.h>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_debug_draw.h>
#include <snk/scene/scn_local_lights.h>
#include <snk/scene/scn_material_params_override.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/scn_text_effects.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/ui/scn_ui_state.h>
#include <snk/scene/ui/scn_ui_style.h>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Views drawn on request (camera_refresh::on_request, EPIC-85 section 3.1, #1626). A view is told by the layer of its camera.

namespace
{
	namespace drv = rnd::driver;
	using namespace test_util;
	using layers = std::vector<int>;

	const res::tag k_atlas = res::tag::make("targets/on_request.desc");
	const res::tag k_screen(res::tag::memory, "__on_request_rt");
	const res::tag k_box = res::tag::make("shapes/box.geom.desc");
	constexpr glm::ivec4 k_left{ 0, 0, 256, 256 };
	constexpr glm::ivec4 k_right{ 256, 0, 256, 256 };
	constexpr glm::ivec4 k_outside{ 4096, 0, 256, 256 };
	constexpr int k_settle_frames = 12;

	struct layer_probe final : rnd::extractor_interface
	{
		layers drawn;
		// The textures laid over the views, of all of them.
		std::vector<rnd::texture_id> overlays;
		void extract(rnd::frame_context& context) override
		{
			drawn.clear();
			overlays.clear();
			for (const rnd::render_packet_t& packet : context.data.require<std::pmr::vector<rnd::render_packet_t>>()) {
				drawn.push_back(packet.camera.render_priority);
				for (const rnd::view_overlay& overlay : packet.overlays) overlays.push_back(overlay.texture);
			}
		}
	};

	struct on_request_fixture : pipeline_call_fixture
	{
		on_request_fixture() { storage.require<rnd::frame_assembler>().add_extractor(probe); }

		void store_atlas(glm::ivec2 size)
		{
			auto& resources = storage.require<res::resource_system>();
			BOOST_REQUIRE(resources.store(k_atlas, to_bytes(std::format(R"({{"__type":"texture_2d_desc","name":"on_request",)"
				R"("header":{{"usage":["color_target","sampled"],"data":{{"extent":{{"width":{},"height":{}}},"format":"RGBA8"}}}}}})", size.x, size.y))));
			resources.signal_changed(k_atlas);
		}

		scn::world_context& add_view(std::string_view name, int layer, const res::tag& target, const glm::ivec4& viewport = k_left,
			scn::camera_refresh refresh = scn::camera_refresh::on_request, scn::camera_clear clear = scn::camera_clear::all)
		{
			auto& world = add_world(name);
			add_camera(world, layer, viewport, target, clear);
			world.state().emplace<scn::camera_pipeline>(camera_of(world)).refresh = refresh;
			add_mesh(world, "box", k_box, 24, 36, make_material("box", scn::pass_queue::OPAQUE, "shaders/scene.shader.desc"));
			return world;
		}

		scn::context_set& worlds() { return storage.require<scn::context_manager>().get_set("level"); }

		static void set_viewport(scn::world_context& world, const glm::ivec4& viewport)
		{
			world.state().get<scn::camera_component>(camera_of(world)).m_viewport = scn::viewport{ viewport };
		}

		static entt::entity camera_of(scn::world_context& world) { return world.state().view<scn::camera_component>().front(); }
		static scn::camera_pipeline& pipeline_of(scn::world_context& world) { return world.state().get<scn::camera_pipeline>(camera_of(world)); }

		// A mesh of `world` that shows what the camera of the world `shown` draws.
		void add_monitor(scn::world_context& world, std::string shown)
		{
			auto& resources = storage.require<res::resource_system>();
			const res::tag tag(res::tag::memory, "on_request/monitor.desc");
			scn::material_desc material;
			material.queue = scn::pass_queue::OPAQUE;
			material.defines = { "USE_TXM_AS_DIFFUSE" };
			material.shader = resources.require<rnd::shader_desc>(res::tag::make("shaders/scene.shader.desc"));
			resources.pin_resource(tag, std::move(material));
			const entt::entity monitor = add_mesh(world, "monitor", k_box, 24, 36, resources.require<scn::material_desc>(tag));
			scn::world_display display;
			display.world = std::move(shown);
			world.state().emplace<scn::world_display>(monitor, std::move(display));
		}

		// Laid over the window by `world`: what the camera of the world `shown` draws.
		static void add_screen_display(scn::world_context& world, std::string shown)
		{
			scn::world_display display;
			display.world = std::move(shown);
			display.output = scn::display_output::screen;
			world.state().emplace<scn::world_display>(world.state().create(), std::move(display));
		}

		// The views the next frame draws.
		layers next()
		{
			test_util::pump(tasks);
			BOOST_REQUIRE_EQUAL(run_frames(1), 1);
			return probe->drawn;
		}

		// How often each view is drawn in the next `frames`.
		std::map<int, int> count(int frames = k_settle_frames)
		{
			std::map<int, int> times;
			for (int i = 0; i < frames; ++i) {
				for (const int layer : next()) ++times[layer];
			}
			return times;
		}

		// What is loaded is loaded, and every view was drawn with it.
		void settle()
		{
			count();
			BOOST_TEST_REQUIRE(validating_driver()->state().total() == 0u);
		}

		rnd::texture_manager& textures() { return storage.require<rnd::render_system>().get_texture_manager(); }

		// Draws of the box, in every pass of the next frame.
		std::ptrdiff_t box_draws()
		{
			std::ptrdiff_t draws = 0;
			for (const recorded_pass& pass : capture_frame(0).passes) {
				draws += std::ranges::count(pass.draws, 36u, &recorded_draw::index_count);
			}
			return draws;
		}

		res::res_handle<scn::material_desc> material_of_shader(std::string_view name, const res::tag& shader)
		{
			auto& resources = storage.require<res::resource_system>();
			const res::tag tag(res::tag::memory, std::format("on_request/{}.desc", name));
			scn::material_desc material;
			material.queue = scn::pass_queue::OPAQUE;
			material.shader = resources.require<rnd::shader_desc>(shader);
			resources.pin_resource(tag, std::move(material));
			return resources.require<scn::material_desc>(tag);
		}

		std::shared_ptr<layer_probe> probe = std::make_shared<layer_probe>();
		std::atomic<int> shader_errors{ 0 };
		engine::log_sink_handle error_sink = engine::add_log_sink([this](std::string_view category, engine::log_level level, std::string_view) {
			if (level == engine::log_level::error && (category == "shader/load" || category == "render/material")) ++shader_errors;
		});
	};

	constexpr std::string_view k_scene_shader = R"({"__type":"shader_desc","__version":1,
		"vertex":"res://shaders/scene.vert","fragment":"res://shaders/scene.frag"})";

	using times = std::map<int, int>;
}

BOOST_FIXTURE_TEST_SUITE(RndOnRequestViewTests, on_request_fixture)

// display_fit resize writes the viewport, the ui_root and the camera's rect (#1632): one redraw, and only then.
BOOST_AUTO_TEST_CASE(AViewThatADisplayResizes_IsDrawnOnceAfterTheResize)
{
	auto& room = add_view("room", 0, {}, { 0, 0, 640, 360 }, scn::camera_refresh::every_frame);
	auto& hud = add_view("hud", 5, k_screen, { 0, 0, 64, 64 });
	const entt::entity root = hud.state().create();
	hud.state().emplace<scn::ui_root>(root);
	pipeline_of(hud).rect = scn::ortho_rect{ 0.f, 64.f, 0.f, 64.f };
	add_screen_display(room, "hud");
	auto& reg = room.state();
	const entt::entity display = reg.view<scn::world_display>().front();
	reg.get<scn::world_display>(display).anchors = scn::display_anchors{ { 0.f, 0.f }, { 0.5f, 0.5f } };
	reg.emplace<scn::display_fit>(display, scn::display_fit{ scn::display_fit_mode::resize });
	settle();
	BOOST_TEST(count()[5] == 0);
	const auto size = [&hud] { return hud.state().get<scn::camera_component>(camera_of(hud)).m_viewport.size; };
	BOOST_TEST((size() == glm::ivec2{ 320, 180 }));

	set_viewport(room, { 0, 0, 800, 600 });
	BOOST_TEST(count()[5] == 1);
	BOOST_TEST((size() == glm::ivec2{ 400, 300 }));
	const glm::vec2 units = hud.state().get<scn::ui_root>(root).size;
	BOOST_TEST((*pipeline_of(hud).rect == scn::ortho_rect{ 0.f, units.x, 0.f, units.y }));
	BOOST_TEST(count()[5] == 0);
}

BOOST_AUTO_TEST_CASE(AView_IsDrawnOnceWhenAsked_AndItsTargetIsLeftAloneOtherwise)
{
	auto& world = add_view("ui", 1, k_screen);
	settle();
	const recorded_frame idle = capture_frame();
	BOOST_TEST(idle.passes.empty());

	scn::request_redraw(world.state());
	BOOST_TEST(pipeline_of(world).redraw);
	BOOST_TEST((next() == layers{ 1 }));
	BOOST_TEST(!pipeline_of(world).redraw);
	BOOST_TEST(count().empty());
}

BOOST_AUTO_TEST_CASE(ANewTarget_IsDrawnByEachOfItsViewsOnce)
{
	store_atlas({ 512, 256 });
	add_view("left", 1, k_atlas, k_left);
	add_view("right", 2, k_atlas, k_right);
	settle();
	BOOST_TEST(count().empty());

	store_atlas({ 1024, 256 });
	BOOST_TEST((count() == times{ { 1, 1 }, { 2, 1 } }));
	BOOST_TEST(textures().info(textures().id_of(k_atlas)).data.extent.width == 1024u);
}

BOOST_AUTO_TEST_CASE(ATargetWithoutADesc_IsDrawnOnceAfterAResize)
{
	auto& world = add_view("ui", 1, k_screen);
	settle();
	world.state().get<scn::camera_component>(camera_of(world)).m_viewport = scn::viewport{ glm::ivec4{ 0, 0, 128, 64 } };
	BOOST_TEST((next() == layers{ 1 }));
	BOOST_TEST(textures().info(textures().id_of(k_screen)).data.extent.width == 128u);
	BOOST_TEST(count().empty());

	textures().remove(k_screen);
	BOOST_TEST((count() == times{ { 1, 1 } }));
}

BOOST_AUTO_TEST_CASE(AViewBesideTheAskedOne_KeepsItsPicture)
{
	store_atlas({ 512, 256 });
	auto& left = add_view("left", 1, k_atlas, k_left);
	add_view("right", 2, k_atlas, k_right);
	settle();
	scn::request_redraw(left.state());
	BOOST_TEST((next() == layers{ 1 }));
}

BOOST_AUTO_TEST_CASE(LayersOfOnePicture_AreDrawnTogether)
{
	auto& below = add_view("below", 1, k_screen);
	auto& above = add_view("above", 2, k_screen, k_left, scn::camera_refresh::on_request, scn::camera_clear::none);
	settle();
	BOOST_TEST(count().empty());
	scn::request_redraw(below.state());
	BOOST_TEST((next() == layers{ 1, 2 }));
	scn::request_redraw(above.state());
	BOOST_TEST((next() == layers{ 1, 2 }));
	BOOST_TEST(count().empty());

	pipeline_of(above).refresh = scn::camera_refresh::every_frame;
	BOOST_TEST((count(3) == times{ { 1, 3 }, { 2, 3 } }));
}

BOOST_AUTO_TEST_CASE(AViewThatShowsAnother_IsDrawnWithIt)
{
	const res::tag room_target(res::tag::memory, "__on_request_room");
	auto& hud = add_view("hud", 5, k_screen);
	auto& room = add_view("room", 1, room_target);
	add_monitor(room, "hud");
	settle();
	BOOST_TEST(count().empty());
	scn::request_redraw(room.state());
	BOOST_TEST((next() == layers{ 1 }));
	scn::request_redraw(hud.state());
	BOOST_TEST((next() == layers{ 1, 5 }));
	BOOST_TEST(count().empty());
}

BOOST_AUTO_TEST_CASE(TwoViewsThatShowEachOther_DoNotWakeEachOtherForever)
{
	const res::tag other(res::tag::memory, "__on_request_other");
	auto& a = add_view("a", 1, k_screen);
	auto& b = add_view("b", 2, other);
	add_monitor(a, "b");
	add_monitor(b, "a");
	settle();
	BOOST_TEST(count().empty());
	scn::request_redraw(a.state());
	BOOST_TEST((count() == times{ { 1, 1 }, { 2, 1 } }));
}

BOOST_AUTO_TEST_CASE(ATextureOfTheView_WakesIt_AndNoOtherDoes)
{
	const res::tag picture(res::tag::memory, "on_request/picture");
	const res::tag unrelated(res::tag::memory, "on_request/unrelated");
	const auto generate = [&](const res::tag& tag, unsigned char value) {
		textures().generate(tag, { 2, 2 }, drv::texture_header::TYPE::RGBA8, std::vector<unsigned char>(16, value));
	};
	generate(picture, 10);
	generate(unrelated, 10);

	auto& resources = storage.require<res::resource_system>();
	const res::tag tag(res::tag::memory, "on_request/pictured.desc");
	scn::material_desc pictured;
	pictured.queue = scn::pass_queue::OPAQUE;
	pictured.defines = { "USE_TXM_AS_DIFFUSE" };
	pictured.shader = resources.require<rnd::shader_desc>(res::tag::make("shaders/scene.shader.desc"));
	pictured.samplers_textures.push_back(picture);
	resources.pin_resource(tag, std::move(pictured));
	auto& world = add_view("ui", 1, k_screen);
	add_mesh(world, "picture", k_box, 24, 36, resources.require<scn::material_desc>(tag));
	settle();
	BOOST_TEST(count().empty());

	textures().remove(unrelated);
	BOOST_TEST(count().empty());

	textures().remove(picture);
	generate(picture, 200);
	BOOST_TEST((next() == layers{ 1 }));
	BOOST_TEST(count().empty());
}

BOOST_AUTO_TEST_CASE(AGeometryThatIsReadAgain_WakesTheView)
{
	add_view("ui", 1, k_screen);
	settle();
	BOOST_TEST(count().empty());
	storage.require<res::resource_system>().signal_changed(k_box);
	BOOST_TEST(count()[1] == 1);
	BOOST_TEST(count().empty());
}

BOOST_AUTO_TEST_CASE(AMeshWhoseMaterialStillLoads_IsDrawnWhenItIsThere)
{
	struct mesh_probe final : rnd::extractor_interface
	{
		std::size_t meshes = 0;
		void extract(rnd::frame_context& context) override
		{
			for (const rnd::render_packet_t& packet : context.data.require<std::pmr::vector<rnd::render_packet_t>>()) {
				meshes = packet.opaque_draws.size();
			}
		}
	};
	const auto last_drawn = std::make_shared<mesh_probe>();
	storage.require<rnd::frame_assembler>().add_extractor(last_drawn);
	auto& resources = storage.require<res::resource_system>();
	const res::tag late = res::tag::make("materials/__late__.material.desc");
	BOOST_REQUIRE(resources.store(late, to_bytes(std::string{
		R"({"__type":"material_desc","__version":1,"shader":"res://shaders/scene.shader.desc"})" })));
	auto& world = add_view("ui", 1, k_screen);
	settle();
	BOOST_TEST(last_drawn->meshes == 1u);

	add_mesh(world, "late", k_box, 24, 36, resources.require<scn::material_desc>(late));
	scn::request_redraw(world.state());
	settle();
	BOOST_TEST(last_drawn->meshes == 2u);
	BOOST_TEST(count().empty());
}

BOOST_AUTO_TEST_CASE(AMaterialThatDoesNotLoad_KeepsNoViewAwake)
{
	auto& world = add_view("ui", 1, k_screen);
	add_mesh(world, "broken", k_box, 24, 36,
		storage.require<res::resource_system>().require<scn::material_desc>(res::tag::make("materials/__none__.material.desc")));
	settle();
	BOOST_TEST(count().empty());
	BOOST_TEST(!pipeline_of(world).redraw);
}

// Who changes the world asks through the component's signals (#1626 PR 3).
BOOST_AUTO_TEST_CASE(AComponentThatShows_AsksWhenItIsMade_Changed_AndRemoved)
{
	auto& world = add_view("ui", 1, k_screen);
	settle();
	auto& reg = world.state();
	const auto asked = [&] { return std::exchange(pipeline_of(world).redraw, false); };
	const auto check = [&]<class T>(std::string_view name, T) {
		BOOST_TEST_CONTEXT(name) {
			const entt::entity node = reg.create();
			BOOST_TEST(!asked());
			reg.emplace<T>(node);
			BOOST_TEST(asked());
			reg.patch<T>(node);
			BOOST_TEST(asked());
			reg.remove<T>(node);
			BOOST_TEST(asked());
			reg.emplace<T>(node);
			(void)asked();
			reg.destroy(node);
			BOOST_TEST(asked());
		}
	};
	check("ui_image", scn::ui_image{});
	check("text_component", scn::text_component{});
	check("text_effects", scn::text_effects{});
	check("hidden_component", scn::hidden_component{});
	check("spatial_layers", scn::spatial_layers{});
	check("world_display", scn::world_display{});
	check("ui_capture", scn::ui_capture{});
	check("ui_state", scn::ui_state{});
	check("ui_style", scn::ui_style{});
	check("renderable", scn::renderable{});
	check("mesh_component", scn::mesh_component{});
	check("material_desc_component", scn::material_desc_component{});
	check("material_params_override", scn::material_params_override{});
	check("directional_light", scn::directional_light{});
	check("point_light", scn::point_light{});
	check("spot_light", scn::spot_light{});
	BOOST_TEST(count().empty());

	const entt::entity shown = reg.view<scn::mesh_component>().front();
	reg.emplace<scn::hidden_component>(shown);
	BOOST_TEST((count() == times{ { 1, 1 } }));
}

// #2043.
BOOST_AUTO_TEST_CASE(ALampThatTheTransformSystemMoves_WakesTheView)
{
	auto& world = add_view("ui", 1, k_screen);
	auto& reg = world.state();
	const entt::entity lamp = reg.create();
	reg.emplace<scn::local_transform>(lamp);
	reg.emplace<scn::world_transform>(lamp);
	reg.emplace<scn::point_light>(lamp);
	worlds().add_systems(world, { "scn::depth_system", "scn::transform_system" }, storage.require<ecs::system_factory>());
	settle();
	BOOST_TEST(count().empty());

	auto* moved = reg.ctx().find<ecs::event<scn::transform_updated>>();
	BOOST_REQUIRE(moved);
	reg.get<scn::local_transform>(lamp).set(lamp, glm::translate(glm::mat4{ 1.f }, glm::vec3{ 0.f, 0.f, -3.f }), *moved);
	BOOST_TEST((count() == times{ { 1, 1 } }));
	BOOST_TEST(reg.get<scn::world_transform>(lamp).world[3].z == -3.f);
}

// #2043: the row of a view with too many lights is about the picture it keeps, so it stays while the view sleeps.
BOOST_AUTO_TEST_CASE(AViewWithTooManyLights_SaysSoWhileItSleeps)
{
	auto& world = add_view("ui", 1, k_screen);
	auto& reg = world.state();
	std::vector<entt::entity> lamps;
	for (int i = 0; i <= rnd::lights_params::MAX_LIGHT_COUNT; ++i) {
		lamps.push_back(reg.create());
		reg.emplace<scn::world_transform>(lamps.back(), scn::world_transform{ glm::translate(glm::mat4{ 1.f }, glm::vec3{ 0.f, 0.f, -5.f }) });
		reg.emplace<scn::point_light>(lamps.back());
	}
	settle();
	const auto* problems = reg.ctx().find<scn::view_problems>();
	BOOST_REQUIRE(problems);
	BOOST_TEST(problems->rows.size() == 1u);
	const std::uint64_t generation = problems->generation;
	BOOST_TEST(count().empty());
	BOOST_TEST(problems->rows.size() == 1u);
	scn::request_redraw(reg);
	BOOST_TEST((count() == times{ { 1, 1 } }));
	BOOST_TEST(problems->generation == generation);

	reg.destroy(lamps.back());
	BOOST_TEST((count() == times{ { 1, 1 } }));
	BOOST_TEST(problems->rows.empty());
}

BOOST_AUTO_TEST_CASE(AMovedCamera_AndItsOwnSettings_WakeIt)
{
	auto& world = add_view("ui", 1, k_screen);
	settle();
	auto& reg = world.state();
	const entt::entity camera = camera_of(world);
	reg.get<scn::world_transform>(camera).world[3].x += 1.f;
	reg.get<scn::local_transform>(camera).local[3].x += 1.f;
	BOOST_TEST((count() == times{ { 1, 1 } }));
	reg.get<scn::camera_component>(camera).fov += 5.f;
	BOOST_TEST((count() == times{ { 1, 1 } }));
	pipeline_of(world).cull_mask = scn::spatial_mask::from_raw(1u);
	BOOST_TEST((count() == times{ { 1, 1 } }));
}

BOOST_AUTO_TEST_CASE(ACameraOfTheWindow_IsDrawnEveryFrame)
{
	add_view("window", 1, {});
	auto& redirected = add_view("redirected", 2, k_screen);
	redirected.state().emplace<scn::window_camera>(camera_of(redirected));
	settle();
	BOOST_TEST((count(3) == times{ { 1, 3 }, { 2, 3 } }));
}

BOOST_AUTO_TEST_CASE(ARequest_WaitsWhileItsViewIsLeftOut)
{
	store_atlas({ 512, 256 });
	auto& world = add_view("ui", 1, k_atlas);
	settle();
	set_viewport(world, k_outside);
	BOOST_TEST(count(4).empty());
	set_viewport(world, k_left);
	// Nothing else draws it when it comes back.
	BOOST_TEST(count().empty());

	set_viewport(world, k_outside);
	scn::request_redraw(world.state());
	BOOST_TEST(count(4).empty());
	BOOST_TEST(pipeline_of(world).redraw);
	set_viewport(world, k_left);
	BOOST_TEST((count() == times{ { 1, 1 } }));
	BOOST_TEST(!pipeline_of(world).redraw);
}

BOOST_AUTO_TEST_CASE(AViewLeftOut_WhosePictureWasDrawnOver_IsDrawnWhenItComesBack)
{
	store_atlas({ 512, 256 });
	auto& below = add_view("below", 1, k_atlas);
	auto& above = add_view("above", 2, k_atlas, k_left, scn::camera_refresh::on_request, scn::camera_clear::none);
	settle();
	set_viewport(below, k_outside);
	scn::request_redraw(above.state());
	BOOST_TEST((count() == times{ { 2, 1 } }));
	set_viewport(below, k_left);
	BOOST_TEST((count() == times{ { 1, 1 }, { 2, 1 } }));
}

BOOST_AUTO_TEST_CASE(AWorldReloadedInPlace_IsANewView)
{
	auto& resources = storage.require<res::resource_system>();
	const res::tag file = res::tag::make("levels/__on_request__.desc");
	BOOST_REQUIRE(resources.store(file, to_bytes(std::string{ R"({"__type":"world_desc","__version":5,"name":"ui","children":[{"name":"cam",)"
		R"("components":{"camera":{"__type":"camera_desc","__version":2},"view":{"__type":"camera_pipeline_desc","refresh":"on_request"}}}]})" })));
	const auto desc = resources.require_sync<scn::world_desc>(file);
	BOOST_REQUIRE(desc.is_ready());
	add_world("ui");
	const auto reload = [&]() -> scn::world_context& {
		worlds().reload_context("ui", *desc, storage.require<ecs::system_factory>(), storage.require<scn::ecs_assembler>());
		scn::world_context& world = worlds().get("ui");
		auto& camera = world.state().get<scn::camera_component>(camera_of(world));
		camera.layer = 1;
		camera.m_viewport = scn::viewport{ k_left };
		camera.color_targets.push_back(k_screen);
		return world;
	};
	scn::world_context& first = reload();
	const std::uint32_t id = first.get_id();
	const entt::entity camera = camera_of(first);
	BOOST_TEST(pipeline_of(first).redraw);
	settle();
	BOOST_TEST(count().empty());

	scn::world_context& second = reload();
	BOOST_TEST(second.get_id() == id);
	BOOST_TEST((camera_of(second) == camera));
	BOOST_TEST(pipeline_of(second).redraw);
	// Without the request it is still no view that was drawn before.
	pipeline_of(second).redraw = false;
	BOOST_TEST((count() == times{ { 1, 1 } }));
}

BOOST_AUTO_TEST_CASE(ACameraPipelineThatIsReplaced_KeepsTheRequest)
{
	auto& world = add_view("ui", 1, k_screen);
	settle();
	scn::camera_pipeline same = pipeline_of(world);
	BOOST_TEST(!same.redraw);
	world.state().replace<scn::camera_pipeline>(camera_of(world), same);
	BOOST_TEST(pipeline_of(world).redraw);
	BOOST_TEST((count() == times{ { 1, 1 } }));
}

BOOST_AUTO_TEST_CASE(ADisplayWhoseSourceGoes_WakesTheViewThatHasIt)
{
	const res::tag room_target(res::tag::memory, "__on_request_room");
	add_view("hud", 5, k_screen);
	auto& room = add_view("room", 1, room_target);
	add_monitor(room, "hud");
	settle();
	BOOST_TEST(count().empty());
	worlds().destroy_context("hud");
	BOOST_TEST((count() == times{ { 1, 1 } }));
}

BOOST_AUTO_TEST_CASE(ADisplayOfOneRectOfAnAtlas_SleepsWhenItsNeighbourIsDrawn)
{
	const res::tag room_target(res::tag::memory, "__on_request_room");
	store_atlas({ 512, 256 });
	auto& left = add_view("left", 2, k_atlas, k_left);
	auto& right = add_view("right", 3, k_atlas, k_right);
	auto& room = add_view("room", 1, room_target);
	add_monitor(room, "left");
	settle();
	BOOST_TEST(count().empty());
	scn::request_redraw(right.state());
	BOOST_TEST((count() == times{ { 3, 1 } }));
	scn::request_redraw(left.state());
	BOOST_TEST((count() == times{ { 1, 1 }, { 2, 1 } }));
}

BOOST_AUTO_TEST_CASE(AViewOfEveryFrame_DoesNotWakeTheOneItShows)
{
	auto& hud = add_view("hud", 5, k_screen);
	auto& room = add_view("room", 1, res::tag(res::tag::memory, "__on_request_room"), k_left, scn::camera_refresh::every_frame);
	add_monitor(room, "hud");
	settle();
	BOOST_TEST((count(3) == times{ { 1, 3 } }));
	scn::request_redraw(hud.state());
	BOOST_TEST((next() == layers{ 1, 5 }));
	BOOST_TEST((count(3) == times{ { 1, 3 } }));
}

BOOST_AUTO_TEST_CASE(TheOtherTargetsOfACamera_WakeIt)
{
	auto& world = add_view("ui", 1, k_screen);
	settle();
	auto& camera = world.state().get<scn::camera_component>(camera_of(world));
	camera.depth_target = res::tag(res::tag::memory, "__on_request_depth");
	BOOST_TEST((count() == times{ { 1, 1 } }));
}

BOOST_AUTO_TEST_CASE(AMaterialFileThatIsReadAgain_AndADirtyMaterial_WakeTheView)
{
	auto& resources = storage.require<res::resource_system>();
	const res::tag file = res::tag::make("materials/__on_request__.material.desc");
	const auto store = [&](std::string_view defines) {
		BOOST_REQUIRE(resources.store(file, to_bytes(std::format(
			R"({{"__type":"material_desc","__version":1,"shader":"res://shaders/scene.shader.desc","defines":[{}]}})", defines))));
	};
	store("");
	auto& world = add_view("ui", 1, k_screen);
	const entt::entity mesh = add_mesh(world, "filed", k_box, 24, 36, resources.require<scn::material_desc>(file));
	settle();
	BOOST_TEST(count().empty());

	store(R"("USE_TXM_AS_DIFFUSE")");
	resources.signal_changed(file);
	BOOST_TEST(count()[1] >= 1);
	const auto& material = world.state().get<scn::material_desc_component>(mesh);
	BOOST_TEST(!material.dirty);
	BOOST_TEST(material.mlt_desc->defines.size() == 1u);
	BOOST_TEST(count().empty());

	world.state().patch<scn::material_desc_component>(mesh, [](scn::material_desc_component& edited) { edited.dirty = true; });
	BOOST_TEST((count() == times{ { 1, 1 } }));
	BOOST_TEST(!material.dirty);
	BOOST_TEST(shader_errors.load() == 0);
}

// #2189
BOOST_AUTO_TEST_CASE(AMeshWhoseShaderIsLoading_IsInNoPass_AndTheViewWakesWhenItHasLoaded)
{
	const res::tag shader(res::tag::memory, "on_request/late.shader.desc");
	auto& world = add_view("ui", 1, k_screen);
	world.state().emplace<scn::directional_light>(world.state().create(), scn::directional_light{ .direction = { 0.f, -1.f, -1.f, 0.f },
		.diffuse = glm::vec4{ 1.f }, .ambient = glm::vec4{ 0.f }, .specular = glm::vec4{ 0.f }, .cast_shadows = true });
	settle();
	scn::request_redraw(world.state());
	const std::ptrdiff_t of_one_box = box_draws();
	BOOST_TEST(of_one_box == 3, "the shadow map, the depth prepass and the opaque pass: " << of_one_box);

	memory_files->hold(shader);
	const auto material = material_of_shader("late", shader);
	add_mesh(world, "late", k_box, 24, 36, material, { 1.f, 0.f, -5.f });
	settle();
	BOOST_REQUIRE(!material->shader.is_ready());
	BOOST_REQUIRE(!material->shader.has_error());
	scn::request_redraw(world.state());
	BOOST_TEST(box_draws() == of_one_box);
	BOOST_TEST(shader_errors.load() == 0);
	BOOST_TEST(storage.require<rnd::render_system>().shader_problems().empty());
	BOOST_TEST(count().empty());

	BOOST_REQUIRE(memory_files->store(shader, to_bytes(std::string{ k_scene_shader })));
	memory_files->deliver(shader);
	BOOST_TEST(count()[1] >= 1);
	scn::request_redraw(world.state());
	BOOST_TEST(box_draws() == 2 * of_one_box);
	BOOST_TEST(shader_errors.load() == 0);
}

// #2189: the hot reload hands the entity a new material whose shader nobody has loaded yet.
BOOST_AUTO_TEST_CASE(AMaterialFileReadAgainWithAnotherShader_IsDrawnInEveryFrame)
{
	auto& resources = storage.require<res::resource_system>();
	const res::tag file = res::tag::make("materials/__on_request_moved__.material.desc");
	const res::tag shader = res::tag::make("shaders/__on_request_moved__.shader.desc");
	const auto store = [&](std::string_view shader_path) {
		BOOST_REQUIRE(resources.store(file, to_bytes(std::format(
			R"({{"__type":"material_desc","__version":1,"shader":"{}"}})", shader_path))));
	};
	store("res://shaders/scene.shader.desc");
	BOOST_REQUIRE(resources.store(shader, to_bytes(std::string{ k_scene_shader })));
	auto& world = add_view("ui", 1, k_screen, k_left, scn::camera_refresh::every_frame);
	const entt::entity mesh = add_mesh(world, "filed", k_box, 24, 36, resources.require<scn::material_desc>(file));
	settle();
	const std::ptrdiff_t of_both = box_draws();
	BOOST_REQUIRE(of_both > 0);

	store(shader.view());
	resources.signal_changed(file);
	for (int frame = 0; frame < k_settle_frames; ++frame) {
		BOOST_TEST_CONTEXT("frame " << frame) { BOOST_TEST(box_draws() == of_both); }
	}
	BOOST_TEST((world.state().get<scn::material_desc_component>(mesh).mlt_desc->shader.get_tag() == shader));
	BOOST_TEST(shader_errors.load() == 0);
}

BOOST_AUTO_TEST_CASE(AnotherPipelineOfTheProject_WakesTheView)
{
	add_view("ui", 1, k_screen);
	settle();
	BOOST_TEST(count().empty());
	storage.require<rnd::render_system>().set_default_pipeline(
		storage.require<res::resource_system>().engine_file("pipelines/default.pipeline.desc"));
	BOOST_TEST(count()[1] >= 1);
	BOOST_TEST(count().empty());
}

BOOST_AUTO_TEST_CASE(AViewDrawnBeforeItsPipelineIsBuilt_IsDrawnAgainWithIt)
{
	const res::tag late = res::tag::make("pipelines/__on_request__.pipeline.desc");
	auto& world = add_view("ui", 1, k_screen);
	pipeline_of(world).pipeline = late;
	settle();
	BOOST_TEST(count().empty());

	std::ifstream in(std::string(SNK_CORE_RES_DIR) + "/pipelines/default.pipeline.desc", std::ios::binary);
	auto& resources = storage.require<res::resource_system>();
	BOOST_REQUIRE(resources.store(late, to_bytes(std::string{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() })));
	resources.signal_changed(late);
	BOOST_TEST(count()[1] >= 1);
	BOOST_TEST(count().empty());
}

// #2042: what a linear view decodes is an edit of the shader's desc alone, or of the pipeline's.
BOOST_AUTO_TEST_CASE(AnEditOfWhatIsAColour_AndOfThePipelinesColor_WakeTheView)
{
	auto& resources = storage.require<res::resource_system>();
	const auto store = [&](const res::tag& tag, const std::string& text) {
		BOOST_REQUIRE(resources.store(tag, to_bytes(text)));
		resources.signal_changed(tag);
	};
	const res::tag pipeline = res::tag::make("pipelines/__on_request_color__.pipeline.desc");
	const auto store_pipeline = [&](std::string_view color) {
		store(pipeline, std::format(R"({{"__type":"pipeline_desc","__version":1,"color":"{}",
			"targets":{{"lit":{{"format":"RGBA16F","size":"view"}}}},"passes":[
			{{"__type":"pass_desc","__version":1,"name":"wipe","primitive":"clear","targets":{{"color":[{{"name":"view.color","load":"clear"}}]}}}},
			{{"__type":"pass_desc","__version":1,"name":"all","primitive":"draw","filter":{{"queue":"opaque"}},"shader":{{"source":"material"}},
			"targets":{{"color":[{{"name":"lit","load":"clear"}}]}}}}]}})", color));
	};
	const res::tag shader = res::tag::make("shaders/__on_request_color__.shader.desc");
	const auto store_shader = [&](bool color, std::string_view type) {
		store(shader, std::format(R"({{"__type":"shader_desc","__version":1,"vertex":"res://shaders/scene.vert","fragment":"res://shaders/scene.frag",
			"parameters":[{{"name":"albedo","type":"{}"}}],"samplers":[{{"slot":0,"name":"map","color":{}}}]}})", type, color));
	};
	store_pipeline("display");
	store_shader(true, "vec4");
	auto& world = add_view("ui", 1, k_screen);
	pipeline_of(world).pipeline = pipeline;
	add_mesh(world, "own", k_box, 24, 36, make_material("own_color", scn::pass_queue::OPAQUE, "shaders/__on_request_color__.shader.desc"));
	settle();
	BOOST_TEST(count().empty());

	store_pipeline("linear");
	BOOST_TEST(count()[1] >= 1);
	BOOST_TEST(count().empty());
	store_shader(false, "vec4");
	BOOST_TEST(count()[1] >= 1);
	BOOST_TEST(count().empty());
	store_shader(false, "color");
	BOOST_TEST(count()[1] >= 1);
	BOOST_TEST(count().empty());

	auto& driver = call_recorder().inner();
	driver.record_bindings(true);
	const auto decodes = [&] {
		scn::request_redraw(world.state());
		BOOST_TEST((next() == layers{ 1 }));
		bool any = false;
		for (const auto& bind : driver.bind_log()) {
			if (bind.set != drv::material_set || bind.frame != driver.bind_log().back().frame) continue;
			any = any || driver.group_info(bind.group)->entries[2].decode_srgb;
		}
		return any;
	};
	BOOST_TEST(decodes());
	store_pipeline("display");
	BOOST_TEST(count()[1] >= 1);
	BOOST_TEST(!decodes());
}

// #1725: the view was drawn without the module's pass; its picture is old once the type is there.
BOOST_AUTO_TEST_CASE(AModulesPassTypeThatIsRegistered_WakesTheViewItWasLeftOutOf)
{
	const res::tag filled = res::tag::make("pipelines/__on_request_fill__.pipeline.desc");
	BOOST_REQUIRE(storage.require<res::resource_system>().store(filled, to_bytes(std::string{ R"({"__type":"pipeline_desc","__version":1,"passes":[
		{"__type":"pass_desc","__version":1,"name":"wipe","primitive":"clear","targets":{"color":[{"name":"view.color","load":"clear"}]}},
		{"__type":"pass_desc","__version":1,"name":"fill","primitive":"game.fill","targets":{"color":[{"name":"view.color","load":"load"}]}}]})" })));
	pipeline_of(add_view("ui", 1, k_screen)).pipeline = filled;
	settle();
	BOOST_TEST(count().empty());

	const rnd::pass_type_registration registration = storage.require<rnd::render_system>().pass_registry().add(std::make_shared<fill_pass_type>());
	BOOST_TEST(count()[1] >= 1);
	BOOST_TEST(count().empty());
}

// #1627: no camera names the pipeline of set_pipeline, and the library does not hold it.
BOOST_AUTO_TEST_CASE(AModulesPassTypeThatGoesFromThePipelineOfSetPipeline_WakesTheView)
{
	auto& resources = storage.require<res::resource_system>();
	auto& render = storage.require<rnd::render_system>();
	const res::tag filled = res::tag::make("pipelines/__set_fill__.pipeline.desc");
	BOOST_REQUIRE(resources.store(filled, to_bytes(std::string{ R"({"__type":"pipeline_desc","__version":1,"passes":[
		{"__type":"pass_desc","__version":1,"name":"wipe","primitive":"clear","targets":{"color":[{"name":"view.color","load":"clear"}]}},
		{"__type":"pass_desc","__version":1,"name":"fill","primitive":"game.fill","targets":{"color":[{"name":"view.color","load":"load"}]}}]})" })));
	rnd::pass_type_registration registration = render.pass_registry().add(std::make_shared<fill_pass_type>());
	const auto handle = resources.require_sync<rnd::pipeline_desc>(filled);
	test_util::pump(tasks);
	BOOST_REQUIRE(render.set_pipeline(rnd::compile_pipeline(resources, storage.require<desc::desc_system>(), handle)).empty());
	add_view("ui", 1, k_screen);
	settle();
	BOOST_TEST(count().empty());

	registration.reset();
	BOOST_TEST(count()[1] >= 1);
	BOOST_TEST(count().empty());
}

BOOST_AUTO_TEST_CASE(AWorldThatWasNotExtracted_IsDrawnWhenItComesBack)
{
	auto& world = add_view("ui", 1, k_screen);
	settle();
	world.set_extract(false);
	BOOST_TEST(count(3).empty());
	world.set_extract(true);
	BOOST_TEST((count() == times{ { 1, 1 } }));
}

BOOST_AUTO_TEST_CASE(APassOfAModule_DoesNotRunForAViewDrawnOnRequest)
{
	struct layer_pass final : rnd::render_pass_interface
	{
		layers seen;
		void execute(rnd::render_context& context, drv::driver_interface&) override
		{
			for (const rnd::render_packet_t& packet : context.packets()) seen.push_back(packet.camera.render_priority);
		}
		bool once_per_frame() const override { return false; }
	};
	add_view("game", 0, {}, k_left, scn::camera_refresh::every_frame);
	auto& ui = add_view("ui", 5, k_screen);
	settle();
	const auto pass = std::make_shared<layer_pass>();
	auto& render = storage.require<rnd::render_system>();
	render.add_render_pass(pass);
	next();
	BOOST_TEST((pass->seen == layers{ 0 }));
	pass->seen.clear();
	scn::request_redraw(ui.state());
	next();
	BOOST_TEST((probe->drawn == layers{ 0, 5 }));
	BOOST_TEST((pass->seen == layers{ 0 }));
	render.remove_render_pass(pass);
}

BOOST_AUTO_TEST_CASE(AScreenDisplayOfAnIdleView_KeepsItsPictureOverTheWindow)
{
	auto& game = add_view("game", 0, {}, k_left, scn::camera_refresh::every_frame);
	auto& hud = add_view("hud", 5, k_screen);
	add_screen_display(game, "hud");
	settle();
	const auto laid = [&] { return std::vector<rnd::texture_id>{ textures().id_of(k_screen) }; };
	for (int i = 0; i < 3; ++i) {
		BOOST_TEST((next() == layers{ 0 }));
		BOOST_TEST((probe->overlays == laid()));
		BOOST_TEST(textures().is_ready(textures().id_of(k_screen)));
	}
	scn::request_redraw(hud.state());
	BOOST_TEST((next() == layers{ 0, 5 }));
	BOOST_TEST((probe->overlays == laid()));
}

BOOST_AUTO_TEST_CASE(AScreenDisplayInAnIdleWorld_StaysOverTheWindow_AndDoesNotWakeItsWorld)
{
	add_view("game", 0, {}, k_left, scn::camera_refresh::every_frame);
	auto& hud = add_view("hud", 5, k_screen);
	auto& host = add_view("host", 3, res::tag(res::tag::memory, "__on_request_host"));
	add_screen_display(host, "hud");
	settle();
	const auto laid = [&] { return std::vector<rnd::texture_id>{ textures().id_of(k_screen) }; };
	for (int i = 0; i < 3; ++i) {
		BOOST_TEST((next() == layers{ 0 }));
		BOOST_TEST((probe->overlays == laid()));
	}
	scn::request_redraw(hud.state());
	BOOST_TEST((next() == layers{ 0, 5 }));
	BOOST_TEST((probe->overlays == laid()));
}

#if SNK_TEST_COUNTS_HEAP
// Against the same world without its camera: extraction has allocations of its own, the same every frame.
BOOST_AUTO_TEST_CASE(AViewThatIsNotDrawn_TakesNothingFromTheHeap)
{
	auto& world = add_view("ui", 1, k_screen);
	settle();
	std::optional<heap_allocation_counter> heap;
	std::size_t allocations = 0;
	auto& stages = storage.require<app::frame_stage_registry>();
	BOOST_REQUIRE(stages.add_stage("test_count_begin", app::builtin_stage::extract, app::stage_side::before,
		[&](app::stage_context&) { heap.emplace(); }));
	BOOST_REQUIRE(stages.add_stage("test_count_end", app::builtin_stage::extract, app::stage_side::after, [&](app::stage_context&) {
		heap->stop();
		allocations = heap->count();
		heap.reset();
	}));
	BOOST_TEST(count(3).empty());
	const std::size_t with_the_view = allocations;
	world.state().destroy(camera_of(world));
	BOOST_TEST(count(3).empty());
	BOOST_TEST(with_the_view == allocations);
	stages.remove_stage("test_count_begin");
	stages.remove_stage("test_count_end");
}
#endif

// Two instances of one prefab, each with a world of another one inside, name one memory:// target and draw into
// textures of their own (#1785): none shares pixels with another, nor shows the picture of the other instance.
BOOST_AUTO_TEST_CASE(InstancesOfOnePrefab_WakeOnlyWhatShowsThem)
{
	const res::tag cell = res::tag::make("levels/on_request_cell.prefab.desc");
	// A file of its own: a world may not embed the content it is made from.
	const res::tag inner_cell = res::tag::make("levels/on_request_inner_cell.prefab.desc");
	for (const res::tag& file : { cell, inner_cell }) {
		BOOST_REQUIRE(storage.require<res::resource_system>().store(file, to_bytes(std::string{ R"({"__type":"prefab_desc","__version":5,"children":[
			{"__id":"00000000000000c1","name":"cam","components":{"camera":{"__type":"camera_desc","__version":2,
			 "color_targets":["memory://__cell_rt"],"viewport":[0,0,256,256]}}}]})" })));
	}
	auto& room = add_view("room", 0, {}, k_left, scn::camera_refresh::every_frame);
	const auto embed = [&](scn::world_context& holder, const res::tag& content, std::string name, int layer) -> scn::world_context& {
		scn::embedded_world embedded;
		embedded.content = content;
		embedded.name = name;
		holder.state().emplace<scn::embedded_world>(holder.state().create(), std::move(embedded));
		count();
		scn::world_context* made = worlds().find(name);
		BOOST_REQUIRE(made);
		auto& reg = made->state();
		reg.get<scn::camera_component>(camera_of(*made)).layer = layer;
		reg.emplace_or_replace<scn::camera_pipeline>(camera_of(*made)).refresh = scn::camera_refresh::on_request;
		return *made;
	};
	auto& left = embed(room, cell, "left", 5);
	auto& right = embed(room, cell, "right", 6);
	auto& left_inner = embed(left, inner_cell, "left_inner", 7);
	auto& right_inner = embed(right, inner_cell, "right_inner", 8);
	add_monitor(left, "left_inner");
	add_monitor(right, "right_inner");
	settle();
	BOOST_TEST(next() == layers{ 0 }, boost::test_tools::per_element());

	pipeline_of(left).redraw = true;
	BOOST_TEST(next() == (layers{ 0, 5 }), boost::test_tools::per_element());
	pipeline_of(left_inner).redraw = true;
	BOOST_TEST(next() == (layers{ 0, 5, 7 }), boost::test_tools::per_element());
	pipeline_of(right_inner).redraw = true;
	BOOST_TEST(next() == (layers{ 0, 6, 8 }), boost::test_tools::per_element());
	BOOST_TEST(next() == layers{ 0 }, boost::test_tools::per_element());
}

// #566: drawn while there are debug lines, and once more without them.
BOOST_AUTO_TEST_CASE(AViewWithDebugLines_IsDrawnEveryFrame_AndOnceAfterTheyAreGone)
{
	auto& world = add_view("ui", 1, k_screen);
	settle();
	BOOST_TEST(count().empty());

	scn::debug_draw::line(world.state(), glm::vec3{ 0.f }, glm::vec3{ 1.f }, { .seconds = 1e6f });
	BOOST_TEST((count(4) == times{ { 1, 4 } }));

	cfg::set_variable("debug/draw", "false");
	const times after = count();
	cfg::set_variable("debug/draw", "true");
	BOOST_TEST((after == times{ { 1, 1 } }));
	BOOST_TEST(count().empty());
}

BOOST_AUTO_TEST_SUITE_END()
