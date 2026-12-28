#include <boost/test/unit_test.hpp>
#include "rnd_pipeline_call_fixture.hpp"
#include "edt_camera_redirect.h"
#include "heap_allocation_counter.hpp"
#include "scn_own_targets.h"
#include "edt_game_view_logic.h"
#include "module_pass_type.hpp"
#include <snk/config/cfg_variables.h>
#include <snk/render/rnd_pipeline_pass_registry.h>
#include <snk/render/rnd_extractor_interface.h>
#include <snk/render/rnd_frame_assembler.h>
#include <snk/render/rnd_render_pass_interface.h>
#include <snk/render/shader/rnd_material_compiler.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/scene/level/scn_camera_marks.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_display_fit.h>
#include <snk/scene/level/scn_display_resize.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/level/scn_level_desc.h>
#include <snk/scene/level/scn_main_view.h>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/level/scn_view_problems.h>
#include <snk/scene/level/scn_world_display.h>
#include <snk/window/wnd_null_window_system.h>

#include <algorithm>
#include <format>
#include <limits>
#include <memory>
#include <optional>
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
			std::vector<rnd::view_overlay> overlays;
			bool main_view = false;
		};
		std::vector<seen> packets;

		void extract(rnd::frame_context& context) override
		{
			packets.clear();
			for (const rnd::render_packet_t& packet : context.data.require<std::pmr::vector<rnd::render_packet_t>>()) {
				seen& out = packets.emplace_back();
				out.layer = packet.camera.render_priority;
				out.overlays.assign(packet.overlays.begin(), packet.overlays.end());
				out.main_view = packet.main_view;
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
			// A file, not a pin: a level refers to it, and a pin is written to its tag only once the main queue runs.
			const res::tag tag(res::tag::memory, "display_material.desc");
			BOOST_REQUIRE(resources.store(tag, to_bytes(std::string{ R"({"__type":"material_desc","__version":3,"queue":"opaque",)"
				R"("shader":"res://shaders/scene.shader.desc","defines":["USE_TXM_AS_DIFFUSE"]})" })));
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

		// Over the window, on a node without a mesh.
		static entt::entity add_screen(scn::world_context& world, std::string shown, std::optional<scn::display_anchors> anchors = {}, int z = 0)
		{
			auto& reg = world.state();
			const entt::entity entity = reg.create();
			scn::world_display display;
			display.world = std::move(shown);
			display.output = scn::display_output::screen;
			display.anchors = anchors;
			display.z = z;
			reg.emplace<scn::world_display>(entity, std::move(display));
			return entity;
		}

		// Puts `Mark` on the camera of `layer`.
		template<class Mark>
		static void mark(scn::world_context& world, int layer)
		{
			auto& reg = world.state();
			for (auto [entity, camera] : reg.view<scn::camera_component>().each()) {
				if (camera.layer == layer) reg.emplace<Mark>(entity);
			}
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

		// Everything below comes from files: the cameras and their viewports, the meshes and the displays.
		void load_level(const std::string& worlds)
		{
			const res::tag tag = res::tag::make("levels/displays.desc");
			BOOST_REQUIRE(storage.require<res::resource_system>().store(tag, to_bytes(std::format(
				R"({{"__type":"level_desc","__version":2,"name":"displays","worlds":[{}]}})", worlds))));
			BOOST_REQUIRE(storage.require<scn::context_manager>().load_level(tag));
			test_util::pump(tasks);
		}

		scn::world_context& world_of(std::string_view name) const
		{
			scn::world_context* found = storage.require<scn::context_manager>().find("level", name);
			BOOST_REQUIRE(found);
			return *found;
		}

		std::vector<std::string> rows_of_all_worlds() const
		{
			std::vector<std::string> out;
			storage.require<scn::context_manager>().for_each([&](scn::world_context& world) {
				for (std::string& row : rows(world)) out.push_back(std::move(row));
			});
			return out;
		}

		// A prefab whose node is a monitor of its own embedded world.
		res::tag store_monitor_prefab();

		std::shared_ptr<packet_probe> probe = std::make_shared<packet_probe>();
		res::res_handle<scn::material_desc> monitor_material;
	};
}

namespace
{
	std::string file_world(std::string_view name, std::string_view children)
	{
		return std::format(R"({{"__type":"world_desc","__version":5,"name":"{}",)"
			R"("systems":["scn::depth_system","scn::transform_system","scn::update_camera_matrix_system"],"children":[{}]}})", name, children);
	}

	std::string file_camera(int layer, std::string_view target, std::string_view viewport)
	{
		return std::format(R"({{"__id":"00000000000000c1","name":"cam","components":{{"camera":{{"__type":"camera_desc","__version":2,)"
			R"("layer":{},"color_targets":["{}"],"viewport":{}}}}}}})", layer, target, viewport);
	}

	std::string file_monitor(std::string_view id, std::string_view display)
	{
		return std::format(R"({{"__id":"{}","name":"m{}","transform":{{"position":[0,0,-5]}},"components":{{)"
			R"("mesh":{{"__type":"mesh_node_desc","geometry":"res://shapes/box.geom.desc","vx_end":24,"ind_end":36,)"
			R"("material":"memory://display_material.desc"}},{}}}}})", id, id, display);
	}

	std::string file_room(std::string_view nodes)
	{
		return file_world("room", std::format(R"({{"__id":"00000000000000c0","name":"cam","components":{{"camera":{{"__type":"camera_desc","__version":2}}}}}},{})", nodes));
	}
	std::string file_instance(std::string_view id, std::string_view name, const res::tag& prefab)
	{
		return std::format(R"({{"__id":"{}","name":"{}","components":{{"ref":"{}"}}}})", id, name, prefab.view());
	}

	res::tag display_fixture::store_monitor_prefab()
	{
		auto& resources = storage.require<res::resource_system>();
		const res::tag content = res::tag::make("levels/screen.prefab.desc");
		BOOST_REQUIRE(resources.store(content, to_bytes(std::format(R"({{"__type":"prefab_desc","__version":5,"children":[{}]}})",
			file_camera(5, "memory://__monitor_rt", "[0,0,256,256]")))));
		const res::tag monitor = res::tag::make("levels/monitor.prefab.desc");
		BOOST_REQUIRE(resources.store(monitor, to_bytes(std::format(R"({{"__type":"prefab_desc","__version":5,"children":[{}]}})",
			file_monitor("00000000000000a1", std::format(R"("embed":{{"__type":"embedded_world_desc","content":"{}",)"
				R"("systems":["scn::depth_system","scn::transform_system","scn::update_camera_matrix_system"]}},)"
				R"("display":{{"__type":"world_display_desc"}})", content.view()))))));
		return monitor;
	}
}

BOOST_FIXTURE_TEST_SUITE(ScnWorldDisplayTests, display_fixture)

BOOST_AUTO_TEST_CASE(AnAtlasFromFiles_ShowsTheRegionOfEachWorldOnItsMonitor)
{
	load_level(file_world("left", file_camera(5, "res://targets/screens.desc", "[0,0,256,256]")) + ","
		+ file_world("right", file_camera(6, "res://targets/screens.desc", "[256,0,256,256]")) + ","
		+ file_room(file_monitor("00000000000000a1", R"("display":{"__type":"world_display_desc","world":"left"},"input":{"__type":"display_input_desc"})") + ","
			+ file_monitor("00000000000000a2", R"("display":{"__type":"world_display_desc","world":"right"})")));

	capture_frame(6);
	const packet_probe::seen& packet = packet_of(0);
	BOOST_REQUIRE_EQUAL(packet.per_draw.size(), 2u);
	BOOST_CHECK(packet.materials[0] == packet.materials[1]);
	std::vector<glm::vec4> regions{ packet.per_draw[0].uv_rect, packet.per_draw[1].uv_rect };
	std::ranges::sort(regions, {}, [](const glm::vec4& region) { return region.x; });
	BOOST_CHECK((regions[0] == glm::vec4{ 0.f, 0.f, 0.5f, 1.f }));
	BOOST_CHECK((regions[1] == glm::vec4{ 0.5f, 0.f, 0.5f, 1.f }));
	for (const std::string_view name : { "left", "right", "room" }) BOOST_TEST(rows(world_of(name)).empty());
}

BOOST_AUTO_TEST_CASE(AMonitorOfAPrefab_ShowsTheCameraOfItsEmbeddedWorld)
{
	const res::tag monitor = store_monitor_prefab();
	load_level(file_room(file_instance("00000000000000b1", "one", monitor)));

	capture_frame(8);
	BOOST_REQUIRE_EQUAL(packet_of(0).per_draw.size(), 1u);
	const rnd::texture_id shown = packet_of(0).per_draw[0].texture;
	BOOST_CHECK(shown == textures().id_of(res::tag(res::tag::memory, "__world/0/__monitor_rt")));
	BOOST_CHECK(textures().is_ready(shown));
	// The component keeps what the file says.
	BOOST_CHECK(!textures().is_ready(textures().id_of(res::tag(res::tag::memory, "__monitor_rt"))));
	BOOST_TEST(rows_of_all_worlds().empty());
}

// #2042: in a linear scene the picture of an embedded world is linear light, so the tone curve is that of the scene's view alone.
// A view of the monitor that is not linear, or a material that does not take it for colours, gets a finished picture.
BOOST_AUTO_TEST_CASE(TheEmbeddedWorldOfALinearScene_GivesLinearLight_UnlessSomethingElseReadsIt)
{
	auto& resources = storage.require<res::resource_system>();
	auto& render = storage.require<rnd::render_system>();
	load_level(file_room(file_instance("00000000000000b1", "one", store_monitor_prefab())));
	const auto format = [&] {
		for (int i = 0; i < 12; ++i) capture_frame();
		return textures().info(packet_of(0).per_draw.at(0).texture).data.format;
	};
	BOOST_TEST((format() == drv::texture_format::RGBA8));
	render.set_default_pipeline(resources.engine_file("pipelines/linear.pipeline.desc"));
	BOOST_TEST((format() == drv::texture_format::RGBA16F));

	auto& room = world_of("room").state();
	const entt::entity camera = room.view<scn::camera_component>().front();
	room.emplace_or_replace<scn::camera_pipeline>(camera).pipeline = resources.engine_file("pipelines/default.pipeline.desc");
	BOOST_TEST((format() == drv::texture_format::RGBA8));
	room.remove<scn::camera_pipeline>(camera);
	BOOST_TEST((format() == drv::texture_format::RGBA16F));

	const entt::entity monitor = room.view<scn::world_display>().front();
	// The same picture over the window, where nothing would encode it.
	std::string inner;
	storage.require<scn::context_manager>().for_each([&](scn::world_context& world) {
		if (world.get_name() != "room") inner = world.get_name();
	});
	const entt::entity screen = add_screen(world_of("room"), inner);
	BOOST_TEST((format() == drv::texture_format::RGBA8));
	BOOST_REQUIRE_EQUAL(packet_of(0).overlays.size(), 1u);
	BOOST_CHECK(packet_of(0).overlays[0].texture == packet_of(0).per_draw.at(0).texture);
	room.destroy(screen);
	BOOST_TEST((format() == drv::texture_format::RGBA16F));

	const auto material = room.get<scn::material_desc_component>(monitor).mlt_desc.get();
	BOOST_REQUIRE(material);
	auto mask = std::make_shared<scn::material_desc>(*material);
	mask->defines.emplace_back(rnd::k_premultiplied_texture_define);
	const res::tag masked{ res::tag::memory, "world_display/mask.desc" };
	resources.pin_resource(masked, std::move(*mask));
	room.patch<scn::material_desc_component>(monitor, [&](scn::material_desc_component& own) {
		own.mlt_desc = resources.require<scn::material_desc>(masked);
		own.dirty = true;
	});
	BOOST_TEST((format() == drv::texture_format::RGBA8));
}

// The camera's target is a tag in the prefab; each embedded world has a texture of its own for it (#1785).
BOOST_AUTO_TEST_CASE(TwoInstancesOfAMonitorPrefab_ShowThePicturesOfTheirWorlds)
{
	const res::tag monitor = store_monitor_prefab();
	load_level(file_room(file_instance("00000000000000b1", "one", monitor) + "," + file_instance("00000000000000b2", "two", monitor)));

	const recorded_frame frame = capture_frame(8);
	const auto& shown = packet_of(0).per_draw;
	BOOST_REQUIRE_EQUAL(shown.size(), 2u);
	BOOST_CHECK(shown[0].texture != shown[1].texture);
	for (const rnd::per_draw_params& own : shown) BOOST_CHECK(textures().is_ready(own.texture));
	BOOST_TEST(passes_named(frame, "prepass").size() == 3u);
	BOOST_TEST(rows_of_all_worlds().empty());
}

BOOST_AUTO_TEST_CASE(AnInstanceThatGoes_TakesItsTextureWithIt_AndItsNumberIsUsedAgain)
{
	const res::tag monitor = store_monitor_prefab();
	load_level(file_room(file_instance("00000000000000b1", "one", monitor)));
	capture_frame(8);
	auto& reg = world_of("room").state();
	const entt::entity node = reg.view<scn::world_display>().front();
	const scn::embedded_world embedded = reg.get<scn::embedded_world>(node);
	const auto own = [&](int number) {
		const rnd::texture_id id = textures().id_of(res::tag(res::tag::memory, std::format("__world/{}/__monitor_rt", number)));
		return std::pair{ id.is_valid(), textures().is_ready(id) };
	};
	BOOST_TEST(own(0).second);

	for (int round = 0; round < 5; ++round) {
		reg.remove<scn::embedded_world>(node);
		capture_frame();
		BOOST_TEST(!own(0).second);
		BOOST_TEST(!own(1).second);
		reg.emplace<scn::embedded_world>(node, embedded);
		capture_frame(8);
		BOOST_TEST((own(0).second != own(1).second));
	}
	// Never more numbers than worlds that met in one frame.
	BOOST_TEST(!own(2).first);
	BOOST_TEST(rows_of_all_worlds().empty());
}

BOOST_AUTO_TEST_CASE(AnEmbeddedWorldInsideAnEmbeddedWorld_HasATargetOfItsOwn)
{
	auto& resources = storage.require<res::resource_system>();
	const res::tag inner = store_monitor_prefab();
	const res::tag outer = res::tag::make("levels/outer.prefab.desc");
	BOOST_REQUIRE(resources.store(outer, to_bytes(std::format(R"({{"__type":"prefab_desc","__version":5,"children":[{},{}]}})",
		file_camera(4, "memory://__monitor_rt", "[0,0,256,256]"), file_instance("00000000000000b1", "inside", inner)))));
	load_level(file_room(file_monitor("00000000000000a2", std::format(
		R"("embed":{{"__type":"embedded_world_desc","content":"{}",)"
		R"("systems":["scn::depth_system","scn::transform_system","scn::update_camera_matrix_system"]}},"display":{{"__type":"world_display_desc"}})", outer.view()))));

	capture_frame(12);
	BOOST_REQUIRE_EQUAL(packet_of(0).per_draw.size(), 1u);
	BOOST_REQUIRE_EQUAL(packet_of(4).per_draw.size(), 1u);
	BOOST_CHECK(textures().is_ready(packet_of(0).per_draw[0].texture));
	BOOST_CHECK(textures().is_ready(packet_of(4).per_draw[0].texture));
	BOOST_CHECK(packet_of(0).per_draw[0].texture != packet_of(4).per_draw[0].texture);
	BOOST_TEST(rows_of_all_worlds().empty());
}

#if SNK_TEST_COUNTS_HEAP
BOOST_AUTO_TEST_CASE(TheTargetsOfAWarmFrame_TakeNothingFromTheHeap)
{
	const res::tag monitor = store_monitor_prefab();
	load_level(file_room(file_instance("00000000000000b1", "one", monitor) + "," + file_instance("00000000000000b2", "two", monitor)));
	capture_frame(8);
	auto& contexts = storage.require<scn::context_manager>();
	scn::detail::own_targets targets;
	targets.update(contexts, textures());

	heap_allocation_counter heap;
	targets.update(contexts, textures());
	heap.stop();
	BOOST_TEST(heap.count() == 0u);
}
#endif

// Hidden is not gone: the picture stays.
BOOST_AUTO_TEST_CASE(AnEmbeddedWorldThatIsNotDrawn_KeepsItsTexture)
{
	load_level(file_room(file_instance("00000000000000b1", "one", store_monitor_prefab())));
	capture_frame(8);
	const rnd::texture_id shown = packet_of(0).per_draw[0].texture;
	const auto held = textures().generation_of(shown);
	scn::world_context* inner = nullptr;
	storage.require<scn::context_manager>().for_each([&](scn::world_context& world) {
		if (world.get_name() != "room") inner = &world;
	});
	BOOST_REQUIRE(inner);
	inner->set_extract(false);
	capture_frame();
	BOOST_CHECK(textures().is_ready(shown));
	inner->set_extract(true);
	capture_frame();
	BOOST_CHECK(packet_of(0).per_draw[0].texture == shown);
	BOOST_TEST(textures().generation_of(shown) == held);
}

// One tag inside one world is one picture; another target of the world's camera is let go.
BOOST_AUTO_TEST_CASE(CamerasOfOneEmbeddedWorld_ShareItsTexture_AndTheHostsTargetStays)
{
	load_level(file_room(file_instance("00000000000000b1", "one", store_monitor_prefab())));
	capture_frame(8);
	scn::world_context* inner = nullptr;
	storage.require<scn::context_manager>().for_each([&](scn::world_context& world) {
		if (world.get_name() != "room") inner = &world;
	});
	BOOST_REQUIRE(inner);
	const res::tag in_file(res::tag::memory, "__monitor_rt");
	const res::tag own(res::tag::memory, "__world/0/__monitor_rt");
	add_camera(*inner, 6, k_view, in_file, scn::camera_clear::depth);
	// As the editor gives them.
	const res::tag scene_view(res::tag::memory, "__tool_rt");
	add_camera(*inner, 7, k_view, scene_view);
	mark<scn::tool_camera>(*inner, 7);
	const res::tag game_view(res::tag::memory, "__game_rt");
	add_camera(*inner, 8, k_view, game_view);
	mark<scn::window_camera>(*inner, 8);

	const recorded_frame frame = capture_frame();
	const auto drawn_into = [&](const res::tag& target) {
		return std::ranges::count_if(passes_named(frame, "opaque_texture"), [&](const recorded_pass* pass) {
			return !pass->colors.empty() && pass->colors[0].target == target;
		});
	};
	BOOST_TEST(drawn_into(own) == 2);
	BOOST_TEST(drawn_into(scene_view) == 1);
	BOOST_TEST(drawn_into(game_view) == 1);

	auto& reg = inner->state();
	for (auto [entity, camera] : reg.view<scn::camera_component>().each()) {
		if (camera.layer == 5 || camera.layer == 6) camera.color_targets[0] = res::tag(res::tag::memory, "__other_rt");
	}
	capture_frame();
	BOOST_CHECK(!textures().is_ready(textures().id_of(own)));
	BOOST_CHECK(textures().is_ready(textures().id_of(res::tag(res::tag::memory, "__world/0/__other_rt"))));
}

// The atlas of an author is one texture for all.
BOOST_AUTO_TEST_CASE(EmbeddedWorldsWithADescribedTarget_DrawIntoOneAtlas)
{
	auto& resources = storage.require<res::resource_system>();
	std::string nodes;
	for (const int half : { 0, 1 }) {
		const res::tag content = res::tag::make(std::format("levels/half{}.prefab.desc", half));
		BOOST_REQUIRE(resources.store(content, to_bytes(std::format(R"({{"__type":"prefab_desc","__version":5,"children":[{}]}})",
			file_camera(5 + half, "res://targets/screens.desc", half == 0 ? "[0,0,256,256]" : "[256,0,256,256]")))));
		nodes += std::format("{}{}", half == 0 ? "" : ",", file_monitor(half == 0 ? "00000000000000a1" : "00000000000000a2", std::format(
			R"("embed":{{"__type":"embedded_world_desc","content":"{}"}},"display":{{"__type":"world_display_desc"}})", content.view())));
	}
	load_level(file_room(nodes));
	capture_frame(8);
	const auto& shown = packet_of(0).per_draw;
	BOOST_REQUIRE_EQUAL(shown.size(), 2u);
	BOOST_CHECK(shown[0].texture == textures().id_of(k_atlas));
	BOOST_CHECK(shown[1].texture == shown[0].texture);
	BOOST_CHECK((shown[0].uv_rect != shown[1].uv_rect));
	BOOST_TEST(rows_of_all_worlds().empty());
}

// The names of own_targets are the engine's: a file that has one reaches no other world's texture.
BOOST_AUTO_TEST_CASE(AFileThatNamesAnOwnTarget_GetsNoTextureOfAnotherWorld)
{
	const res::tag taken(res::tag::memory, "__world/0/__monitor_rt");
	const res::tag monitor = store_monitor_prefab();
	const res::tag content = res::tag::make("levels/thief.prefab.desc");
	BOOST_REQUIRE(storage.require<res::resource_system>().store(content, to_bytes(std::format(
		R"({{"__type":"prefab_desc","__version":5,"children":[{}]}})", file_camera(6, taken.view(), "[0,0,256,256]")))));
	load_level(file_world("declared", file_camera(7, taken.view(), "[0,0,256,256]")) + ","
		+ file_room(file_instance("00000000000000b1", "one", monitor) + "," + file_monitor("00000000000000a2", std::format(
			R"("embed":{{"__type":"embedded_world_desc","content":"{}"}},"display":{{"__type":"world_display_desc"}})", content.view()))));

	const recorded_frame frame = capture_frame(8);
	BOOST_TEST(std::ranges::count_if(passes_named(frame, "opaque_texture"), [&](const recorded_pass* pass) {
		return !pass->colors.empty() && pass->colors[0].target == taken;
	}) <= 1);
	const auto& shown = packet_of(0).per_draw;
	BOOST_REQUIRE_EQUAL(shown.size(), 2u);
	BOOST_CHECK(shown[0].texture != shown[1].texture);
	expect_row(world_of("declared"), "a name the engine gives");
	BOOST_TEST(rows_of_all_worlds().size() == 1u);
}

// A set of its own (Play beside the level) has its own worlds, so its own textures.
BOOST_AUTO_TEST_CASE(TheSameLevelInTwoSets_DrawsIntoItsOwnTextures)
{
	const res::tag monitor = store_monitor_prefab();
	const res::tag content = res::tag::make("levels/screen.prefab.desc");
	load_level(file_room(file_instance("00000000000000b1", "one", monitor)));
	auto& contexts = storage.require<scn::context_manager>();
	contexts.create_set("play");
	auto& other = contexts.create_context("play", "room", scn::context_kind::runtime);
	scn::embedded_world embedded;
	embedded.content = content;
	other.state().emplace<scn::embedded_world>(other.state().create(), embedded);

	const recorded_frame frame = capture_frame(8);
	std::vector<res::tag> targets;
	for (const recorded_pass* pass : passes_named(frame, "opaque_texture")) targets.push_back(pass->colors.at(0).target);
	BOOST_REQUIRE_EQUAL(targets.size(), 2u);
	BOOST_CHECK(targets[0] != targets[1]);
	BOOST_TEST(rows_of_all_worlds().empty());
}

// The editor's views size only the cameras they redirected into their own targets.
BOOST_AUTO_TEST_CASE(TheGameViewOfTheEditor_KeepsTheViewportAFileGaveAMonitorsCamera)
{
	load_level(file_world("hud", file_camera(5, "res://targets/screens.desc", "[256,0,256,256]")) + ","
		+ file_room(file_monitor("00000000000000a1", R"("display":{"__type":"world_display_desc","world":"hud"})")));
	auto& reg = world_of("hud").state();
	edt::camera_redirector redirector;
	redirector.begin_frame();
	redirector.redirect(reg, "level");
	edt::game_view::apply_target_viewports(reg, res::tag(res::tag::memory, "__game_camera_rt_level"), { 800, 600 });
	edt::game_view::apply_target_viewports(reg, {}, { 0, 0 });

	for (auto [entity, camera] : reg.view<scn::camera_component>().each()) {
		BOOST_TEST((static_cast<glm::ivec4>(camera.m_viewport) == glm::ivec4{ 256, 0, 256, 256 }));
	}
}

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

BOOST_AUTO_TEST_CASE(TheMipsOfAShownTarget_AreBuiltBeforeTheViewThatShowsIt)
{
	const res::tag mipped = res::tag::make("targets/mipped.desc");
	BOOST_REQUIRE(storage.require<res::resource_system>().store(mipped, to_bytes(std::string{
		R"({"__type":"texture_2d_desc","name":"mipped","header":{"usage":["color_target","sampled"],)"
		R"("data":{"extent":{"width":512,"height":256},"format":"RGBA8","mip_levels":4}}})" })));
	add_view("left", 5, mipped, { 0, 0, 256, 256 });
	add_view("right", 6, mipped, { 256, 0, 256, 256 });
	add_monitor(add_view("room", 0, {}), "left");

	const recorded_frame frame = capture_frame(6);
	BOOST_REQUIRE_EQUAL(frame.mipmaps.size(), 1u);
	const auto shown = std::ranges::find(frame.passes, std::string{ "opaque_screen" }, &recorded_pass::name);
	BOOST_REQUIRE(shown != frame.passes.end());
	const auto writers = std::ranges::count(frame.passes.begin(), shown, std::string{ "opaque_texture" }, &recorded_pass::name);
	BOOST_TEST(writers == 2);
	const auto built = frame.passes.begin() + static_cast<std::ptrdiff_t>(frame.mipmaps[0].passes_before);
	BOOST_TEST((built <= shown));
	BOOST_TEST(std::ranges::none_of(built, frame.passes.end(), [](const recorded_pass& pass) { return pass.name == "opaque_texture"; }));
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

	// An edit in place, as the inspector makes it: the answer for the material is kept only until then.
	auto& material = room.state().get<scn::material_desc_component>(monitor);
	material.mlt_desc.get_sync()->defines = { "USE_TXM_AS_DIFFUSE" };
	material.dirty = true;
	capture_frame();
	BOOST_TEST(rows(room).empty());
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

// The rows name the views in the order they are drawn, by layer, not in the order of the worlds.
BOOST_AUTO_TEST_CASE(TwoWorldsThatShowEachOther_AreDrawnAndReported)
{
	const res::tag other(res::tag::memory, "__other_rt");
	auto& a = add_view("a", 1, k_screen);
	auto& b = add_view("b", 0, other);
	add_monitor(a, "b");
	add_monitor(b, "a");
	BOOST_TEST(passes_named(capture_frame(), "prepass").size() == 2u);
	BOOST_TEST(rows(b).empty());
	BOOST_TEST(rows(a).size() == 1u);
	expect_row(a, "of world 'a' and camera");
	expect_row(a, "the first shows the second a frame late");
}

BOOST_AUTO_TEST_CASE(WhatAMonitorInAnUpperLayerShows_IsDrawnBeforeTheLowestLayer)
{
	add_view("below", 0, {});
	auto& above = add_view("above", 1, {}, k_view, scn::camera_clear::none);
	add_view("hud", 2, k_screen);
	add_monitor(above, "hud");

	const recorded_frame frame = capture_frame();
	std::vector<std::string> views;
	for (const recorded_pass& pass : frame.passes) {
		if (pass.name.starts_with("opaque_")) views.push_back(pass.name);
	}
	const std::vector<std::string> expected{ "opaque_texture", "opaque_screen", "opaque_screen" };
	BOOST_TEST(views == expected, boost::test_tools::per_element());
}

BOOST_AUTO_TEST_CASE(APassOfAModule_SeesTheWindowsViewsOnly)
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
	BOOST_TEST((pass->groups == std::vector<std::pair<int, std::size_t>>{ { 0, 1 } }));
}

// The Scene View and the agent look into the world too, and are none of its cameras.
BOOST_AUTO_TEST_CASE(AToolCamera_IsNoCameraOfTheWorldForADisplay)
{
	const res::tag scene_view(res::tag::memory, "__tool_rt");
	auto& hud = add_view("hud", 5, k_screen);
	add_camera(hud, -1, k_view, scene_view);
	mark<scn::tool_camera>(hud, -1);
	auto& empty = add_world("empty");
	add_camera(empty, 6, k_view, scene_view);
	mark<scn::tool_camera>(empty, 6);
	auto& room = add_view("room", 0, {});
	const entt::entity monitor = add_monitor(room, "hud");

	capture_frame();
	BOOST_TEST(rows(room).empty());
	BOOST_REQUIRE_EQUAL(packet_of(0).per_draw.size(), 1u);
	BOOST_CHECK(packet_of(0).per_draw[0].texture == textures().id_of(k_screen));

	room.state().get<scn::world_display>(monitor).world = "empty";
	capture_frame();
	expect_row(room, "has no camera");
	BOOST_CHECK(!textures().is_ready(packet_of(0).per_draw[0].texture));
}

// The editor gives the window's cameras a texture; a display shows and says what it does in the game.
BOOST_AUTO_TEST_CASE(ACameraTheEditorRedirected_StaysAWindowCameraForADisplay)
{
	auto& both = add_view("both", 5, {});
	add_camera(both, 6, k_view, k_screen);
	auto& hud = add_view("hud", 7, {});
	auto& room = add_view("room", 0, {});
	add_monitor(room, "both", "a");
	add_monitor(room, "hud", "b");

	const auto check = [&] {
		capture_frame();
		const packet_probe::seen& packet = packet_of(0);
		BOOST_REQUIRE_EQUAL(packet.per_draw.size(), 2u);
		BOOST_TEST(std::ranges::count(packet.per_draw, textures().id_of(k_screen), &rnd::per_draw_params::texture) == 1);
		BOOST_TEST(std::ranges::count_if(packet.per_draw, [&](const auto& own) { return !textures().is_ready(own.texture); }) == 1);
		std::vector<std::string> found = rows(room);
		std::ranges::sort(found);
		return found;
	};
	const std::vector<std::string> game = check();
	BOOST_REQUIRE_EQUAL(game.size(), 2u);
	expect_row(room, "has 2 cameras");
	expect_row(room, "draws into the window");

	// The room's own camera too: its monitor would show the texture that camera draws into.
	edt::camera_redirector redirector;
	redirector.begin_frame();
	for (scn::world_context* world : { &both, &hud, &room }) redirector.redirect(world->state(), "level");
	BOOST_TEST(check() == game, boost::test_tools::per_element());
}

// Its rectangle of the atlas may hold the picture of another camera, or none.
BOOST_AUTO_TEST_CASE(ACameraLeftOutOfTheFrame_IsNotShown)
{
	auto& left = add_view("left", 5, k_atlas, { 400, 0, 256, 256 });
	add_view("right", 6, k_atlas, { 256, 0, 256, 256 });
	auto& room = add_view("room", 0, {});
	add_monitor(room, "left");
	capture_frame(6);
	expect_row(left, "is not drawn");
	BOOST_REQUIRE_EQUAL(packet_of(0).per_draw.size(), 1u);
	BOOST_CHECK(!textures().is_ready(packet_of(0).per_draw[0].texture));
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
	const packet_probe::seen& packet = packet_of(0);
	BOOST_REQUIRE_EQUAL(packet.per_draw.size(), 2u);
	BOOST_CHECK(packet.per_draw[0].texture != packet.per_draw[1].texture);
	for (const rnd::per_draw_params& own : packet.per_draw) BOOST_TEST(textures().is_ready(own.texture));
}

BOOST_AUTO_TEST_CASE(DisplayRect_RoundsEdgesByPixelCentres)
{
	using scn::display_anchors;
	const glm::ivec2 view{ 101, 50 };
	BOOST_CHECK((scn::display_rect({}, view, 1.f) == glm::ivec4{ 0, 0, 101, 50 }));
	// Two halves share their edge, 50.5.
	const glm::ivec4 left = scn::display_rect({ .min = { 0.f, 0.f }, .max = { 0.5f, 1.f } }, view, 1.f);
	const glm::ivec4 right = scn::display_rect({ .min = { 0.5f, 0.f }, .max = { 1.f, 1.f } }, view, 1.f);
	BOOST_CHECK((left == glm::ivec4{ 0, 0, 50, 50 }));
	BOOST_CHECK((right == glm::ivec4{ 50, 0, 51, 50 }));
	// The offsets are in UI units: a box of 40x10 of them, 4 from the bottom right corner, y down.
	BOOST_CHECK((scn::display_rect({ .min = { 1.f, 1.f }, .max = { 1.f, 1.f }, .offset_min = { -44.f, -14.f }, .offset_max = { -4.f, -4.f } },
		{ 200, 100 }, 2.f) == glm::ivec4{ 112, 72, 80, 20 }));
	// Turned inside out, and beyond what an int holds.
	BOOST_CHECK((scn::display_rect({ .min = { 1.f, 1.f }, .max = { 0.f, 0.f } }, view, 1.f) == glm::ivec4{ 101, 50, 0, 0 }));
	const glm::ivec4 huge = scn::display_rect({ .min = { -1e30f, 0.f }, .max = { 1e30f, 1.f } }, view, 1.f);
	BOOST_TEST(huge.x < 0);
	BOOST_TEST(huge.z > 0);
}

BOOST_AUTO_TEST_CASE(TheMainView_IsTheWindowsCameraOfTheLowestLayerInTheSet)
{
	auto& hud = add_view("hud", -5, k_screen);
	auto& room = add_view("room", 1, {}, glm::ivec4{ 0 });
	add_camera(room, 0, k_view, res::tag(res::tag::memory, "__tool_rt"));
	mark<scn::tool_camera>(room, 0);
	auto& above = add_view("above", 2, {});
	auto& set = storage.require<scn::context_manager>().get_set("level");

	scn::main_view found = scn::find_main_view(set, { 640, 480 });
	BOOST_TEST(found.world == &room);
	BOOST_TEST(found.view.layer == 1);
	BOOST_CHECK((found.view.viewport == glm::ivec4{ 0, 0, 640, 480 }));

	// Without a window the camera that has no viewport of its own draws nothing.
	BOOST_TEST(scn::find_main_view(set, { 0, 0 }).world == &above);
	room.set_extract(false);
	above.set_extract(false);
	BOOST_TEST(!scn::find_main_view(set, { 640, 480 }).world);
	BOOST_TEST(!scn::has_window_camera(set));
	BOOST_TEST(scn::is_window_camera(room.state(), found.view.camera));
	BOOST_TEST(!scn::is_window_camera(hud.state(), hud.state().view<scn::camera_component>().front()));
}

BOOST_AUTO_TEST_CASE(TheMainViewOfEqualLayers_IsTheCameraOfTheLowestIndex)
{
	auto& room = add_world("room");
	auto& reg = room.state();
	const auto camera = [&](int width) {
		add_camera(room, 0, { 0, 0, width, 100 });
		for (const auto [entity, component] : reg.view<scn::camera_component>().each()) {
			if (component.m_viewport.size.x == width) return entity;
		}
		return entt::entity{ entt::null };
	};
	const entt::entity gone = camera(100);
	const entt::entity first = camera(200);
	camera(300);
	camera(400);
	auto& set = storage.require<scn::context_manager>().get_set("level");
	BOOST_TEST((scn::find_main_view(set, {}).view.camera == gone));
	// The last of the storage takes the place of the one that goes.
	reg.destroy(gone);
	BOOST_TEST((scn::find_main_view(set, {}).view.camera == first));
}

BOOST_AUTO_TEST_CASE(AScreenDisplay_LiesOverTheWindow_WhereItsAnchorsSay)
{
	add_view("hud", 5, k_atlas, { 256, 0, 256, 256 });
	auto& room = add_view("room", 0, {}, { 0, 0, 1080, 540 });
	add_screen(room, "hud", scn::display_anchors{ .min = { 0.5f, 0.f }, .max = { 1.f, 0.f }, .offset_min = { 0.f, 10.f }, .offset_max = { 0.f, 110.f } }, 3);
	add_screen(room, "hud", {}, -1);

	const recorded_frame frame = capture_frame(6);	// with no validation error
	BOOST_TEST(packet_of(0).main_view);
	BOOST_TEST(!packet_of(5).main_view);
	std::vector<rnd::view_overlay> overlays = packet_of(0).overlays;
	std::ranges::sort(overlays, {}, &rnd::view_overlay::z);
	BOOST_REQUIRE_EQUAL(overlays.size(), 2u);
	BOOST_CHECK((overlays[0].rect_px == glm::ivec4{ 0, 0, 1080, 540 }));
	// A view 540 high: half a pixel to a UI unit.
	BOOST_CHECK((overlays[1].rect_px == glm::ivec4{ 540, 5, 540, 50 }));
	for (const rnd::view_overlay& overlay : overlays) {
		BOOST_CHECK(overlay.texture == textures().id_of(k_atlas));
		BOOST_CHECK((overlay.uv_rect == glm::vec4{ 0.5f, 0.f, 0.5f, 1.f }));
	}
	BOOST_REQUIRE(!frame.passes.empty());
	BOOST_TEST(frame.passes.back().name == "overlays");
	BOOST_TEST(frame.passes.back().draws.size() == 2u);
	BOOST_TEST(rows(room).empty());
}

// A second layer of the same picture (a weapon's camera) does not cover the HUD; a smaller one (a map) stays on top.
namespace
{
	// A screen display over the top left quarter of the main view, sizing what it shows.
	entt::entity add_resizing_display(scn::world_context& world, std::string shown, float player_scale = 1.f)
	{
		auto& reg = world.state();
		const entt::entity entity = reg.create();
		scn::world_display display;
		display.world = std::move(shown);
		display.output = scn::display_output::screen;
		display.anchors = scn::display_anchors{ { 0.f, 0.f }, { 0.5f, 0.5f } };
		reg.emplace<scn::world_display>(entity, std::move(display));
		reg.emplace<scn::display_fit>(entity, scn::display_fit{ scn::display_fit_mode::resize, 1080.f, player_scale });
		return entity;
	}

	const scn::camera_component& camera_of(scn::world_context& world)
	{
		auto& reg = world.state();
		return reg.get<scn::camera_component>(reg.view<scn::camera_component>().front());
	}

	struct change_counter
	{
		int changes = 0;
		void count(entt::registry&, entt::entity) { ++changes; }
	};
}

BOOST_AUTO_TEST_CASE(AResizingDisplay_SizesItsCameraAndLayoutOnceAndFollowsTheView)
{
	const res::tag hud_target(res::tag::memory, "__hud_rt");
	auto& room = add_view("room", 0, {}, { 0, 0, 640, 360 });
	auto& hud = add_view("hud", 5, hud_target, { 0, 0, 0, 0 });
	const entt::entity root = hud.state().create();
	hud.state().emplace<scn::ui_root>(root);
	const entt::entity camera = hud.state().view<scn::camera_component>().front();
	hud.state().emplace<scn::camera_pipeline>(camera).rect = scn::ortho_rect{ 0.f, 100.f, 0.f, 100.f };
	add_resizing_display(room, "hud", 1.5f);

	capture_frame(2);
	const float scale = scn::ui_scale(360.f, 1080.f, 1.5f);
	BOOST_TEST((camera_of(hud).m_viewport.size == glm::ivec2{ 320, 180 }));
	BOOST_TEST((hud.state().get<scn::ui_root>(root).size == scn::ui_root_size_for({ 320, 180 }, scale)));
	const glm::vec2 units = hud.state().get<scn::ui_root>(root).size;
	BOOST_TEST((*hud.state().get<scn::camera_pipeline>(camera).rect == scn::ortho_rect{ 0.f, units.x, 0.f, units.y }));
	BOOST_TEST(rows(room).empty());
	BOOST_REQUIRE_EQUAL(packet_of(0).overlays.size(), 1u);
	BOOST_CHECK((packet_of(0).overlays[0].rect_px == glm::ivec4{ 0, 0, 320, 180 }));

	change_counter counter;
	hud.state().on_update<scn::camera_component>().connect<&change_counter::count>(counter);
	hud.state().on_update<scn::ui_root>().connect<&change_counter::count>(counter);
	hud.state().on_update<scn::camera_pipeline>().connect<&change_counter::count>(counter);
	BOOST_REQUIRE_EQUAL(run_frames(3), 3);
	BOOST_TEST(counter.changes == 0);

	auto& reg = room.state();
	reg.get<scn::camera_component>(reg.view<scn::camera_component>().front()).m_viewport = scn::viewport{ glm::ivec4{ 0, 0, 800, 600 } };
	BOOST_REQUIRE_EQUAL(run_frames(1), 1);
	BOOST_TEST((camera_of(hud).m_viewport.size == glm::ivec2{ 400, 300 }));
	hud.state().on_update<scn::camera_component>().disconnect<&change_counter::count>(counter);
	hud.state().on_update<scn::ui_root>().disconnect<&change_counter::count>(counter);
	hud.state().on_update<scn::camera_pipeline>().disconnect<&change_counter::count>(counter);
}

namespace
{
	// A HUD over the top left quarter of a view of 640 x 360, on a window whose monitor the test scales.
	struct monitor_scale_fixture : display_fixture
	{
		monitor_scale_fixture()
			: room(add_view("room", 0, {}, { 0, 0, 640, 360 }))
			, hud(add_view("hud", 5, res::tag(res::tag::memory, "__hud_rt"), { 0, 0, 0, 0 }))
			, layout(hud.state().create())
			, display(add_resizing_display(room, "hud"))
		{
			hud.state().emplace<scn::ui_root>(layout);
			capture_frame(2);
		}

		~monitor_scale_fixture() { configure("0"); }

		static void configure(const char* scale) { cfg::set_variable("ui/system_scale", scale); }

		void set_monitor(float scale)
		{
			auto* window = dynamic_cast<wnd::null_window*>(storage.require<wnd::window_system>().get_active_window().get());
			BOOST_REQUIRE(window);
			window->set_content_scale(scale);
			BOOST_REQUIRE_EQUAL(run_frames(1), 1);
		}

		glm::vec2 units() { return hud.state().get<scn::ui_root>(layout).size; }
		static glm::vec2 units_at(float scale) { return scn::ui_root_size_for({ 320, 180 }, scn::ui_scale(360.f, 1080.f, scale)); }

		scn::world_context& room;
		scn::world_context& hud;
		entt::entity layout;
		entt::entity display;
	};
}

BOOST_FIXTURE_TEST_CASE(TheScaleOfTheMonitor_MakesAUiUnitLarger_FromTheNextFrame, monitor_scale_fixture)
{
	BOOST_TEST((units() == units_at(1.f)));
	set_monitor(1.5f);
	BOOST_TEST((units() == units_at(1.5f)));
	BOOST_TEST((camera_of(hud).m_viewport.size == glm::ivec2{ 320, 180 }));

	change_counter counter;
	hud.state().on_update<scn::ui_root>().connect<&change_counter::count>(counter);
	BOOST_REQUIRE_EQUAL(run_frames(3), 3);
	BOOST_TEST(counter.changes == 0);
	hud.state().on_update<scn::ui_root>().disconnect<&change_counter::count>(counter);

	room.state().get<scn::display_fit>(display).player_scale = 2.f;
	BOOST_REQUIRE_EQUAL(run_frames(1), 1);
	BOOST_TEST((units() == units_at(3.f)));
	set_monitor(1.f);
	BOOST_TEST((units() == units_at(2.f)));
	// A set made later takes the scale of the others.
	set_monitor(1.25f);
	BOOST_TEST(storage.require<scn::context_manager>().create_set("later").system_ui_scale() == 1.25f);
}

BOOST_FIXTURE_TEST_CASE(ADenseMonitor_LeavesTheLayoutTwoThirdsOfItsHeight, monitor_scale_fixture)
{
	for (const float scale : { 2.f, 3.f }) {
		set_monitor(scale);
		BOOST_TEST((units() == units_at(scn::k_max_monitor_ui_scale)));
	}
	for (const float scale : { 0.f, -1.f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity() }) {
		set_monitor(scale);
		BOOST_TEST((units() == units_at(1.f)));
	}
}

BOOST_FIXTURE_TEST_CASE(ADisplayThatDoesNotWantTheMonitorsScale_OrDoesNotResize_StaysAsItIs, monitor_scale_fixture)
{
	const scn::display_anchors corner{ .min = { 0.f, 0.f }, .max = { 0.f, 0.f }, .offset_min = { 0.f, 0.f }, .offset_max = { 300.f, 300.f } };
	add_view("map", 6, k_screen);
	add_screen(room, "map", corner, 1);
	const entt::entity fixed = add_screen(room, "map", corner, 2);
	room.state().emplace<scn::display_fit>(fixed);
	room.state().get<scn::display_fit>(display).system_scale = false;
	capture_frame(3);
	const auto rects = [this] {
		std::vector<rnd::view_overlay> overlays = packet_of(0).overlays;
		std::ranges::sort(overlays, {}, &rnd::view_overlay::z);
		std::vector<glm::ivec4> out;
		for (const rnd::view_overlay& overlay : overlays) out.push_back(overlay.rect_px);
		return out;
	};
	const std::vector<glm::ivec4> before = rects();
	BOOST_REQUIRE_EQUAL(before.size(), 3u);
	BOOST_CHECK((before[1] == glm::ivec4{ 0, 0, 100, 100 }));
	set_monitor(1.5f);
	BOOST_CHECK((rects() == before));
	BOOST_TEST((units() == units_at(1.f)));
}

BOOST_FIXTURE_TEST_CASE(InTheEditorAndWithAScaleOfTheConfig_TheMonitorDoesNotMatter, monitor_scale_fixture)
{
	storage.require<scn::context_manager>().set_follows_monitor_scale(false);
	set_monitor(1.5f);
	BOOST_TEST((units() == units_at(1.f)));
	// Asked for by a person: not limited, in the editor too.
	configure("2");
	BOOST_REQUIRE_EQUAL(run_frames(1), 1);
	BOOST_TEST((units() == units_at(2.f)));
	storage.require<scn::context_manager>().set_follows_monitor_scale(true);
	BOOST_REQUIRE_EQUAL(run_frames(1), 1);
	BOOST_TEST((units() == units_at(2.f)));
	configure("-1");
	BOOST_REQUIRE_EQUAL(run_frames(1), 1);
	BOOST_TEST((units() == units_at(1.5f)));
	BOOST_TEST(scn::system_ui_scale(std::numeric_limits<float>::quiet_NaN(), 1.25f) == 1.25f);
}

// A 3D world has no layout: only its camera is sized. A display with no area leaves the size.
BOOST_AUTO_TEST_CASE(AResizingDisplayWithoutAreaOrLayout_ChangesTheViewportOnlyWhenItCan)
{
	const res::tag target(res::tag::memory, "__world_rt");
	auto& room = add_view("room", 0, {}, { 0, 0, 640, 360 });
	auto& shown = add_view("shown", 5, target, { 0, 0, 64, 64 });
	const entt::entity display = add_resizing_display(room, "shown");
	room.state().get<scn::world_display>(display).anchors = scn::display_anchors{ { 0.5f, 0.f }, { 0.5f, 1.f } };

	capture_frame(2);
	BOOST_TEST((camera_of(shown).m_viewport.size == glm::ivec2{ 64, 64 }));
	room.state().get<scn::world_display>(display).anchors.reset();
	BOOST_REQUIRE_EQUAL(run_frames(1), 1);
	BOOST_TEST((camera_of(shown).m_viewport.size == glm::ivec2{ 640, 360 }));
	BOOST_TEST(shown.state().view<scn::ui_root>().empty());
	BOOST_TEST(rows(room).empty());
}

BOOST_AUTO_TEST_CASE(ADisplayThatCannotResize_SaysWhy)
{
	const res::tag target(res::tag::memory, "__shared_rt");
	auto& room = add_view("room", 0, {}, { 0, 0, 640, 360 });
	auto& shared = add_view("shared", 5, target, { 0, 0, 64, 64 });
	add_view("other", 6, target, { 0, 0, 64, 64 }, scn::camera_clear::none);
	auto& sized = add_view("sized", 7, k_atlas, { 0, 0, 64, 64 });
	auto& own = add_view("own", 8, res::tag(res::tag::memory, "__own_rt"), { 0, 0, 64, 64 });
	add_resizing_display(room, "shared");
	add_resizing_display(room, "sized");
	add_resizing_display(room, "own");
	add_resizing_display(room, "own", -1.f);

	capture_frame(2);
	expect_row(room, "other cameras draw into the target");
	expect_row(room, "has a size of its own");
	expect_row(room, "the first one wins");
	expect_row(room, "must be above zero");
	BOOST_TEST((camera_of(shared).m_viewport.size == glm::ivec2{ 64, 64 }));
	BOOST_TEST((camera_of(sized).m_viewport.size == glm::ivec2{ 64, 64 }));
	BOOST_TEST((camera_of(own).m_viewport.size == glm::ivec2{ 320, 180 }));
}

// Each embedded world draws into a target of its own (#1785), so both may be resized.
BOOST_AUTO_TEST_CASE(TwoInstancesOfAPrefabWithAResizingDisplay_EachHaveASizeOfTheirOwn)
{
	auto& resources = storage.require<res::resource_system>();
	const res::tag content = res::tag::make("levels/panel.prefab.desc");
	BOOST_REQUIRE(resources.store(content, to_bytes(std::format(R"({{"__type":"prefab_desc","__version":5,"children":[{}]}})",
		file_camera(5, "memory://__panel_rt", "[0,0,64,64]")))));
	const res::tag panel = res::tag::make("levels/resizing.prefab.desc");
	BOOST_REQUIRE(resources.store(panel, to_bytes(std::format(
		R"({{"__type":"prefab_desc","__version":5,"children":[{{"__id":"00000000000000a1","name":"hud","components":{{)"
		R"("embed":{{"__type":"embedded_world_desc","content":"{}","systems":["scn::depth_system","scn::transform_system","scn::update_camera_matrix_system"]}},)"
		R"("display":{{"__type":"world_display_desc","output":"screen","anchors":{{"max":[0.5,0.5]}}}},)"
		R"("fit":{{"__type":"display_fit_desc","mode":"resize"}}}}}}]}})", content.view()))));
	load_level(file_world("room", std::format(R"({{"__id":"00000000000000c0","name":"cam","components":{{"camera":{{"__type":"camera_desc","__version":2,"viewport":[0,0,640,360]}}}}}},{},{})",
		file_instance("00000000000000b1", "one", panel), file_instance("00000000000000b2", "two", panel))));

	capture_frame(8);
	BOOST_TEST(rows_of_all_worlds().empty());
	int sized = 0;
	storage.require<scn::context_manager>().for_each([&](scn::world_context& world) {
		if (world.get_name() == "room") return;
		BOOST_TEST((camera_of(world).m_viewport.size == glm::ivec2{ 320, 180 }));
		++sized;
	});
	BOOST_TEST(sized == 2);
}

// Only the displays change: the shown world stays with everything in it.
BOOST_AUTO_TEST_CASE(AHudMovedFromTheScreenToAMonitor_KeepsItsWorld)
{
	auto& room = add_view("room", 0, {}, { 0, 0, 640, 360 });
	auto& hud = add_view("hud", 5, k_screen, { 0, 0, 0, 0 });
	const entt::entity state = hud.state().create();
	hud.state().emplace<scn::name_component>(state, scn::name_component{ "score" });
	const entt::entity overlay = add_resizing_display(room, "hud");
	capture_frame(2);
	BOOST_REQUIRE_EQUAL(packet_of(0).overlays.size(), 1u);

	room.state().destroy(overlay);
	add_monitor(room, "hud");
	capture_frame(2);
	BOOST_TEST(packet_of(0).overlays.empty());
	BOOST_REQUIRE_EQUAL(packet_of(0).per_draw.size(), 1u);
	BOOST_CHECK(packet_of(0).per_draw[0].texture == textures().id_of(k_screen));
	BOOST_TEST((camera_of(hud).m_viewport.size == glm::ivec2{ 320, 180 }));
	BOOST_TEST(hud.state().valid(state));
	BOOST_TEST(hud.state().get<scn::name_component>(state).name == "score");
}

BOOST_AUTO_TEST_CASE(AScreenDisplay_LiesOverEveryLayerOfItsPicture)
{
	add_view("hud", 9, k_screen);
	auto& room = add_view("room", 0, {});
	add_view("weapon", 1, {}, k_view, scn::camera_clear::depth);
	add_view("map", 2, {}, { 0, 0, 64, 64 }, scn::camera_clear::depth);
	add_screen(room, "hud");

	const recorded_frame frame = capture_frame();
	BOOST_TEST(packet_of(0).main_view);
	BOOST_TEST(packet_of(0).overlays.empty());
	BOOST_TEST(packet_of(1).overlays.size() == 1u);
	BOOST_TEST(!packet_of(1).main_view);
	BOOST_TEST(packet_of(2).overlays.empty());
	std::vector<std::string> order;
	for (const recorded_pass& pass : frame.passes) {
		if (pass.name == "overlays" || pass.name == "opaque_screen") order.push_back(pass.name);
	}
	BOOST_TEST(order == (std::vector<std::string>{ "opaque_screen", "opaque_screen", "overlays", "opaque_screen" }), boost::test_tools::per_element());
}

// The UI of the game may be a second camera of the window with the engine's UI pipeline: the displays lie over it.
BOOST_AUTO_TEST_CASE(AScreenDisplay_LiesOverALayerOfTheUiPipeline)
{
	add_view("hud", 9, k_screen);
	auto& room = add_view("room", 0, {});
	auto& ui = add_view("ui", 1, {}, k_view, scn::camera_clear::none);
	scn::camera_pipeline view;
	view.pipeline = res::tag{ "res://pipelines/ui.pipeline.desc" };
	ui.state().emplace<scn::camera_pipeline>(ui.state().view<scn::camera_component>().front(), view);
	add_screen(room, "hud");

	const recorded_frame frame = capture_frame(6);
	BOOST_TEST(packet_of(1).overlays.size() == 1u);
	BOOST_REQUIRE(!frame.passes.empty());
	BOOST_TEST(frame.passes.back().name == "overlays");
	BOOST_TEST(frame.passes.back().draws.size() == 1u);
	BOOST_TEST(rows(ui).empty());
	BOOST_TEST(rows(room).empty());
}

// Of equal z the one made later is on top, whatever other displays come and go.
BOOST_AUTO_TEST_CASE(ScreenDisplaysOfEqualZ_LieInTheOrderOfTheirEntities)
{
	add_view("hud", 5, k_screen);
	auto& room = add_view("room", 0, {});
	const auto wide = [](float width) { return scn::display_anchors{ .min = { 0.f, 0.f }, .max = { width, 1.f } }; };
	const entt::entity gone = add_screen(room, "hud", wide(1.f));
	add_screen(room, "hud", wide(0.25f));
	add_screen(room, "hud", wide(0.5f));
	add_screen(room, "hud", wide(0.75f));
	const auto widths = [&] {
		capture_frame();
		std::vector<int> out;
		for (const rnd::view_overlay& overlay : packet_of(0).overlays) out.push_back(overlay.rect_px.z);
		return out;
	};
	BOOST_TEST(widths() == (std::vector<int>{ 256, 64, 128, 192 }), boost::test_tools::per_element());
	room.state().destroy(gone);
	BOOST_TEST(widths() == (std::vector<int>{ 64, 128, 192 }), boost::test_tools::per_element());
}

BOOST_AUTO_TEST_CASE(AHiddenScreenDisplay_IsNotDrawn)
{
	add_view("hud", 5, k_screen);
	auto& room = add_view("room", 0, {});
	const entt::entity screen = add_screen(room, "hud");
	room.state().emplace<scn::hidden_component>(screen);
	BOOST_TEST(passes_named(capture_frame(), "overlays").empty());
	BOOST_TEST(packet_of(0).overlays.empty());

	room.state().remove<scn::hidden_component>(screen);
	BOOST_TEST(passes_named(capture_frame(), "overlays").size() == 1u);
}

// A placeholder would hide the game, also while the world of the UI loads (#1625).
BOOST_AUTO_TEST_CASE(AScreenDisplayWhoseWorldStillLoads_LeavesTheFrameAsWithoutIt)
{
	auto& room = add_view("room", 0, {});
	const recorded_frame without = capture_frame(6);
	add_screen(room, "hud");
	BOOST_CHECK(capture_frame() == without);
	expect_row(room, "there is no world 'hud'");

	auto& hud = add_world("hud");
	BOOST_CHECK(capture_frame() == without);
	expect_row(room, "world 'hud' has no camera");

	add_camera(hud, 5, k_view, k_screen);
	BOOST_TEST(passes_named(capture_frame(), "overlays").size() == 1u);
	BOOST_TEST(rows(room).empty());
}

BOOST_AUTO_TEST_CASE(AMeshWithAScreenDisplay_KeepsItsOwnTexture)
{
	add_view("hud", 5, k_screen);
	auto& room = add_view("room", 0, {});
	const entt::entity monitor = add_monitor(room, "hud");
	room.state().get<scn::world_display>(monitor).output = scn::display_output::screen;
	capture_frame();
	BOOST_TEST(packet_of(0).per_draw.empty());
	BOOST_TEST(packet_of(0).overlays.size() == 1u);
}

BOOST_AUTO_TEST_CASE(APipelineThatLaysNoOverlays_IsReportedForItsCamera)
{
	const res::tag bare = res::tag::make("pipelines/__no_overlays__.pipeline.desc");
	BOOST_REQUIRE(storage.require<res::resource_system>().store(bare, to_bytes(std::string{ R"({"__type":"pipeline_desc","__version":1,"passes":[
		{"__type":"pass_desc","__version":1,"name":"wipe","primitive":"clear","targets":{"color":[{"name":"view.color","load":"clear"}]}}]})" })));
	add_view("hud", 5, k_screen);
	auto& room = add_view("room", 0, {});
	add_screen(room, "hud");
	capture_frame();
	BOOST_TEST(rows(room).empty());

	auto& reg = room.state();
	scn::camera_pipeline view;
	view.pipeline = bare;
	reg.emplace<scn::camera_pipeline>(reg.view<scn::camera_component>().front(), view);
	capture_frame(6);
	expect_row(room, "__no_overlays__.pipeline.desc");

	// Switched off in the file is as good as not there.
	const res::tag off = res::tag::make("pipelines/__overlays_off__.pipeline.desc");
	BOOST_REQUIRE(storage.require<res::resource_system>().store(off, to_bytes(std::string{ R"({"__type":"pipeline_desc","__version":1,"passes":[
		{"__type":"pass_desc","__version":1,"name":"wipe","primitive":"clear","targets":{"color":[{"name":"view.color","load":"clear"}]}},
		{"__type":"pass_desc","__version":1,"name":"overlays","enabled":false,"__parent":"res://passes/overlays.pass.desc"}]})" })));
	reg.get<scn::camera_pipeline>(reg.view<scn::camera_component>().front()).pipeline = off;
	capture_frame(6);
	expect_row(room, "__overlays_off__.pipeline.desc");
}

// #1725: the pass that lays them reads what a module's pass writes, and the module is not loaded.
BOOST_AUTO_TEST_CASE(AnOverlaysPassThatIsLeftOut_IsReported_AndTheAddedPassesStillRunOnce)
{
	struct counting_pass final : rnd::render_pass_interface
	{
		int runs = 0;
		void execute(rnd::render_context&, drv::driver_interface&) override { ++runs; }
		bool once_per_frame() const override { return false; }
	};
	const res::tag glowing = res::tag::make("pipelines/__glowing_overlays__.pipeline.desc");
	BOOST_REQUIRE(storage.require<res::resource_system>().store(glowing, to_bytes(std::string{ R"({"__type":"pipeline_desc","__version":1,
		"targets":{"glow":{"format":"RGBA8","size":"view"}},"passes":[
		{"__type":"pass_desc","__version":1,"name":"wipe","primitive":"clear","targets":{"color":[{"name":"view.color","load":"clear"}]}},
		{"__type":"pass_desc","__version":1,"name":"fill","primitive":"game.fill","targets":{"color":[{"name":"glow","load":"clear"}]}},
		{"__type":"pass_desc","__version":1,"name":"overlays","inputs":["glow"],"__parent":"res://passes/overlays.pass.desc"}]})" })));
	add_view("hud", 5, k_screen);
	auto& room = add_view("room", 0, {});
	add_screen(room, "hud");
	auto& reg = room.state();
	scn::camera_pipeline view;
	view.pipeline = glowing;
	reg.emplace<scn::camera_pipeline>(reg.view<scn::camera_component>().front(), view);
	capture_frame(6);
	expect_row(room, "'overlays', which lays the screen displays, is left out");

	auto& render = storage.require<rnd::render_system>();
	const auto drawn_and_added = [&] {
		const auto added = std::make_shared<counting_pass>();
		render.add_render_pass(added);
		const recorded_frame frame = capture_frame(0);
		render.remove_render_pass(added);
		return std::pair{ std::ranges::count(frame.passes, "overlays", &recorded_pass::name), added->runs };
	};
	BOOST_CHECK(drawn_and_added() == (std::pair<std::ptrdiff_t, int>{ 0, 1 }));

	const rnd::pass_type_registration registration = render.pass_registry().add(std::make_shared<fill_pass_type>());
	capture_frame(2);
	BOOST_TEST(rows(room).empty());
	BOOST_CHECK(drawn_and_added() == (std::pair<std::ptrdiff_t, int>{ 1, 1 }));
}

BOOST_AUTO_TEST_CASE(AScreenDisplayInASetWithoutTheWindow_SaysSo)
{
	add_view("hud", 5, k_screen);
	auto& room = add_view("room", 0, res::tag(res::tag::memory, "__room_rt"));
	add_screen(room, "hud");
	capture_frame();
	expect_row(room, "draws into the window");
}

// The editor draws the window's cameras into textures and looks at the same world with its own.
BOOST_AUTO_TEST_CASE(InTheEditor_TheScreenDisplaysLieOverTheGameView_NotTheSceneView)
{
	add_view("hud", 5, k_screen);
	auto& room = add_view("room", 0, {});
	add_camera(room, -1, k_view, res::tag(res::tag::memory, "__tool_rt"));
	mark<scn::tool_camera>(room, -1);
	add_screen(room, "hud");
	edt::camera_redirector redirector;
	redirector.update(storage.require<scn::context_manager>(), {});

	const recorded_frame frame = capture_frame();
	BOOST_TEST(packet_of(0).main_view);
	BOOST_TEST(packet_of(0).overlays.size() == 1u);
	BOOST_TEST(packet_of(-1).overlays.empty());
	BOOST_TEST(passes_named(frame, "overlays").size() == 1u);
}

BOOST_AUTO_TEST_SUITE_END()
