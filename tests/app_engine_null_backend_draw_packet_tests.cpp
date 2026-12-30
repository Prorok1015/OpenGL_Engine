#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include <snk/render/rnd_frame_context.h>
#include <snk/render/rnd_material_instance_cache.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/rnd_render_system.h>
#include <snk/render/shader/rnd_material_compiler.h>
#include <snk/scene/level/scn_world.h>
#include <snk/scene/scn_material_desc.h>
#include <snk/scene/scn_material_params_override.h>
#include <snk/scene/scn_model.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <set>
#include <string>
#include <vector>

// The extractor's POD draw packets (R6a, #124) on the null backend: sorting reorders the draws of a packet but
// neither adds nor drops one, and every draw still carries the object data of its mesh.

namespace {

using transform_bytes = std::array<float, 16>;

transform_bytes bytes_of(const glm::mat4& m)
{
	transform_bytes out;
	std::memcpy(out.data(), &m, sizeof(m));
	return out;
}

// What the packets of one world should hold, from the ECS.
struct expected_world
{
	std::vector<transform_bytes> opaque;
	std::vector<transform_bytes> transparent;
};

struct draw_packet_fixture : test_util::null_engine_fixture
{
	std::vector<expected_world> expected()
	{
		std::vector<expected_world> out;
		storage.require<scn::context_manager>().level_set().for_each([&out](scn::world_context& w) {
			if (!w.extract()) return;
			expected_world world;
			auto view = w.state().view<scn::name_component, scn::mesh_component, scn::geometry_component,
				scn::material_desc_component, scn::world_transform>();
			for (auto&& [ent, name, mesh, geom, mat, trans] : view.each()) {
				const auto desc = mat.mlt_desc.get();
				if (!desc) continue;
				const auto queue = desc->queue;
				if (queue == scn::pass_queue::OPAQUE || queue == scn::pass_queue::MIX) world.opaque.push_back(bytes_of(trans.world));
				if (queue == scn::pass_queue::TRANSPARENT || queue == scn::pass_queue::MIX) world.transparent.push_back(bytes_of(trans.world));
			}
			std::ranges::sort(world.opaque);
			std::ranges::sort(world.transparent);
			out.push_back(std::move(world));
		});
		return out;
	}

	// Calls `probe` once per frame right behind the extract stage, before the passes consume the packets.
	template <class Probe>
	void run_probed(int frames, Probe&& probe)
	{
		auto& stages = storage.require<app::frame_stage_registry>();
		stages.add_stage("draw_packet_probe", app::builtin_stage::extract, app::stage_side::after,
			[&](app::stage_context&) { probe(); });
		BOOST_REQUIRE_NO_THROW(BOOST_TEST(run_frames(frames) == frames));
		stages.remove_stage("draw_packet_probe");
	}

	std::pmr::vector<rnd::render_packet_t>& packets()
	{
		return storage.require<rnd::frame_context>().data.require<std::pmr::vector<rnd::render_packet_t>>();
	}

	void load_bench_level()
	{
		auto& levels = storage.require<scn::context_manager>();
		BOOST_REQUIRE(levels.load_level(res::tag::make("levels/bench_10_meshes.desc")));
		test_util::pump(tasks);
		BOOST_REQUIRE(run_frames(3) == 3);
		BOOST_REQUIRE(levels.level_set().size() > 0u);
	}
};

std::vector<transform_bytes> transforms_of(const std::pmr::vector<rnd::draw_call_t>& draws)
{
	std::vector<transform_bytes> out;
	out.reserve(draws.size());
	for (const auto& dc : draws) out.push_back(bytes_of(dc.transform));
	std::ranges::sort(out);
	return out;
}

}

BOOST_FIXTURE_TEST_SUITE(AppEngineNullBackendDrawPacket, draw_packet_fixture)

BOOST_AUTO_TEST_CASE(SortedPacketsDrawTheSameMeshesAsTheScene, * boost::unit_test::enable_if<(SNK_HAS_ASSIMP != 0)>())
{
	load_bench_level();
	const auto worlds = expected();
	BOOST_REQUIRE(!worlds.empty());

	std::size_t checked_packets = 0;
	std::size_t checked_draws = 0;
	run_probed(3, [&] {
		for (const auto& packet : packets()) {
			const auto opaque = transforms_of(packet.opaque_draws);
			const auto transparent = transforms_of(packet.transparent_draws);
			// The packet holds exactly the draws one of the worlds asks for, in whatever order.
			const bool matches_a_world = std::ranges::any_of(worlds, [&](const expected_world& w) {
				return w.opaque == opaque && w.transparent == transparent;
			});
			BOOST_CHECK_MESSAGE(matches_a_world, "a packet's draws are not the scene's meshes");
			++checked_packets;
			checked_draws += packet.opaque_draws.size() + packet.transparent_draws.size();

			BOOST_CHECK(std::ranges::is_sorted(packet.opaque_draws, {}, &rnd::draw_call_t::sort_key));
			BOOST_CHECK(std::ranges::is_sorted(packet.transparent_draws, {}, &rnd::draw_call_t::sort_key));
		}
	});
	BOOST_TEST(checked_packets > 0u);
	BOOST_TEST(checked_draws > 0u);
	BOOST_TEST_MESSAGE("packets checked " << checked_packets << ", draws " << checked_draws);
}

BOOST_AUTO_TEST_CASE(DrawIdsResolveInsideTheirPacketAndTheMaterialCache, * boost::unit_test::enable_if<(SNK_HAS_ASSIMP != 0)>())
{
	load_bench_level();

	std::size_t skinned = 0;
	std::size_t checked = 0;
	run_probed(2, [&] {
		for (const auto& packet : packets()) {
			const auto check = [&](const rnd::draw_call_t& dc) {
				++checked;
				BOOST_REQUIRE(dc.geometry.is_valid());
				BOOST_REQUIRE(dc.geometry.index < packet.geometries.size());
				BOOST_CHECK(packet.geometry_of(dc).is_valid());
				BOOST_REQUIRE(dc.material.is_valid());
				BOOST_REQUIRE(storage.require<rnd::render_system>().material_instances().contains(dc.material));
				BOOST_CHECK(dc.variant.is_valid());
				// The bone range of a skinned draw lies inside the packet's palette.
				BOOST_CHECK(!dc.skin.is_valid() || dc.bone_count > 0u);
				if (dc.skin.is_valid()) {
					++skinned;
					BOOST_REQUIRE(dc.skin.index < packet.skins.size());
					BOOST_CHECK(packet.skin_of(dc).is_valid());
					BOOST_CHECK(dc.bone_offset + dc.bone_count <= packet.bones.matrices.size());
				}
			};
			for (const auto& dc : packet.opaque_draws) check(dc);
			for (const auto& dc : packet.transparent_draws) check(dc);

			// Each distinct geometry appears once in its table.
			auto geometries = std::vector<std::string>();
			for (const auto& tag : packet.geometries) geometries.push_back(tag.string());
			std::ranges::sort(geometries);
			BOOST_CHECK(std::ranges::adjacent_find(geometries) == geometries.end());
		}
	});
	BOOST_TEST(checked > 0u);
	BOOST_TEST(skinned > 0u);
	BOOST_TEST_MESSAGE("draws checked " << checked << ", skinned " << skinned);
}

// #2237: a count of 0 is what the shader does not check, so the engine never draws a skin with it.
BOOST_AUTO_TEST_CASE(ASkeletonWithoutAMatrix_IsDrawnAsNoSkeleton, * boost::unit_test::enable_if<(SNK_HAS_ASSIMP != 0)>())
{
	load_bench_level();
	storage.require<scn::context_manager>().level_set().for_each([](scn::world_context& w) {
		auto& reg = w.state();
		reg.clear<scn::bone_component>();
		for (auto [ent, bones] : reg.view<scn::bone_matrices_component>().each()) bones.matrices.clear();
	});

	std::size_t checked = 0;
	run_probed(2, [&] {
		for (const auto& packet : packets()) {
			for (const auto& dc : packet.opaque_draws) {
				BOOST_CHECK(!dc.skin.is_valid());
				BOOST_CHECK(dc.bone_count == 0u);
				++checked;
			}
		}
	});
	BOOST_TEST(checked > 0u);
}

BOOST_AUTO_TEST_CASE(TransparentDrawsComeFarthestFirst, * boost::unit_test::enable_if<(SNK_HAS_ASSIMP != 0)>())
{
	load_bench_level();
	// The bench level has only opaque materials: draw every mesh in both lists, so the transparent one has depths to order.
	storage.require<scn::context_manager>().level_set().for_each([](scn::world_context& w) {
		for (auto [ent, mat] : w.state().view<scn::material_desc_component>().each()) {
			if (const auto desc = mat.mlt_desc.get()) desc->queue = scn::pass_queue::MIX;
		}
	});

	std::size_t checked = 0;
	run_probed(2, [&] {
		for (const auto& packet : packets()) {
			std::uint32_t previous = 0;
			bool first = true;
			for (const auto& dc : packet.transparent_draws) {
				const glm::vec4 view_pos = packet.camera.view_matrix * glm::vec4(glm::vec3(dc.transform[3]), 1.0f);
				const std::uint32_t depth = rnd::quantize_view_depth(-view_pos.z);
				if (!first) {
					BOOST_CHECK_MESSAGE(depth <= previous, "a transparent draw is nearer than the one before");
				}
				previous = depth;
				first = false;
				++checked;
			}
		}
	});
	BOOST_TEST(checked > 1u);
	BOOST_TEST_MESSAGE("transparent draws checked " << checked);
}

BOOST_AUTO_TEST_CASE(AnObjectsOwnMaterialParameters_TravelWithItsDraw_InTheSameMaterialGroup, * boost::unit_test::enable_if<(SNK_HAS_ASSIMP != 0)>())
{
	load_bench_level();
	const auto materials_drawn = [&] {
		std::set<std::uint32_t> ids;
		run_probed(2, [&] {
			for (const auto& packet : packets()) {
				for (const auto& dc : packet.opaque_draws) {
					ids.insert(dc.material.index);
				}
			}
		});
		return ids;
	};
	const std::set<std::uint32_t> before = materials_drawn();

	// One mesh of each world glows on its own (#1473): its material, shared with the others, does not change.
	std::set<transform_bytes> glowing;
	storage.require<scn::context_manager>().level_set().for_each([&glowing](scn::world_context& w) {
		auto& reg = w.state();
		for (auto [ent, mat, trans] : reg.view<scn::material_desc_component, scn::world_transform>().each()) {
			if (!mat.mlt_desc.get() || !reg.all_of<scn::mesh_component>(ent)) {
				continue;
			}
			scn::material_params_override own;
			own.block = rnd::shared_phong_block();
			own.mask = 1u << 1;
			own.values[1] = glm::vec4{ 0.0f, 1.0f, 0.0f, 1.0f };
			reg.emplace_or_replace<scn::material_params_override>(ent, own);
			glowing.insert(bytes_of(trans.world));
			break;
		}
	});
	BOOST_REQUIRE(!glowing.empty());

	std::size_t own_draws = 0;
	std::size_t plain_draws = 0;
	run_probed(2, [&] {
		for (const auto& packet : packets()) {
			for (const auto& dc : packet.opaque_draws) {
				const rnd::object_params* params = packet.params_of(dc);
				if (glowing.contains(bytes_of(dc.transform))) {
					BOOST_REQUIRE(params);
					BOOST_TEST(params->mask == (1u << 1));
					BOOST_TEST(params->values[1].y == 1.0f);
					++own_draws;
				} else {
					BOOST_TEST(!params);
					++plain_draws;
				}
			}
		}
	});
	BOOST_TEST(own_draws > 0u);
	BOOST_TEST(plain_draws > 0u);
	// No material was compiled for the object's own values: the draws name the instances they named before.
	BOOST_TEST((materials_drawn() == before));
}

BOOST_AUTO_TEST_CASE(AMixMaterialsDraw_CarriesTheObjectsOwnParameters_InBothQueues, * boost::unit_test::enable_if<(SNK_HAS_ASSIMP != 0)>())
{
	load_bench_level();
	std::set<transform_bytes> glowing;
	storage.require<scn::context_manager>().level_set().for_each([&glowing](scn::world_context& w) {
		auto& reg = w.state();
		for (auto [ent, mat, trans] : reg.view<scn::material_desc_component, scn::world_transform>().each()) {
			const auto desc = mat.mlt_desc.get();
			if (!desc || !reg.all_of<scn::mesh_component>(ent)) {
				continue;
			}
			desc->queue = scn::pass_queue::MIX;
			scn::material_params_override own;
			own.block = rnd::shared_phong_block();
			own.mask = 1u << 0;
			own.values[0] = glm::vec4{ 1.0f, 1.0f, 1.0f, 0.5f };
			reg.emplace_or_replace<scn::material_params_override>(ent, own);
			glowing.insert(bytes_of(trans.world));
			break;
		}
	});
	BOOST_REQUIRE(!glowing.empty());

	std::size_t opaque = 0;
	std::size_t transparent = 0;
	run_probed(2, [&] {
		for (const auto& packet : packets()) {
			const auto count = [&](const std::pmr::vector<rnd::draw_call_t>& draws, std::size_t& seen) {
				for (const auto& dc : draws) {
					if (!glowing.contains(bytes_of(dc.transform))) {
						continue;
					}
					const rnd::object_params* params = packet.params_of(dc);
					BOOST_REQUIRE(params);
					BOOST_TEST(params->values[0].w == 0.5f);
					++seen;
				}
			};
			count(packet.opaque_draws, opaque);
			count(packet.transparent_draws, transparent);
		}
	});
	BOOST_TEST(opaque > 0u);
	BOOST_TEST(transparent > 0u);
}

namespace {
	// A module's own compiler: the engine cannot tell whether its shaders read ObjectData. No frame runs while it is set,
	// so it compiles nothing.
	struct module_compiler : rnd::material_compiler_interface
	{
		rnd::shader_config compile(const rnd::material_desc&, const rnd::material_compile_context&) override
		{
			return {};
		}
	};
}

BOOST_AUTO_TEST_CASE(AWorld_SeesTheCompilerOfTheRenderSystem_ThroughItsMaterialParams, * boost::unit_test::enable_if<(SNK_HAS_ASSIMP != 0)>())
{
	load_bench_level();
	auto& render = storage.require<rnd::render_system>();
	const auto check = [&](bool phong) {
		// What the next begin_frame does: the compiler's params_kind is read when it is needed, not by the set.
		render.material_params();
		std::size_t worlds = 0;
		storage.require<scn::context_manager>().level_set().for_each([&](scn::world_context& w) {
			const auto* layout = w.state().ctx().find<scn::material_params_layout>();
			BOOST_REQUIRE(layout);
			BOOST_REQUIRE(layout->state);
			BOOST_TEST(layout->state->phong == phong);
			++worlds;
		});
		BOOST_TEST(worlds > 0u);
	};
	check(true);
	const std::uint64_t before = render.material_params().generation;
	const auto engine = render.set_material_compiler(std::make_shared<module_compiler>());
	check(false);
	BOOST_TEST(render.material_params().generation > before);
	BOOST_REQUIRE(engine);
	BOOST_TEST((engine->params_kind() == rnd::material_params_kind::phong));
	BOOST_TEST((rnd::make_default_material_compiler()->params_kind() == rnd::material_params_kind::phong));
	// The engine's compiler back (#1542): the one set_material_compiler handed back.
	render.set_material_compiler(engine);
	check(true);
	// No compiler at all counts as phong too.
	render.set_material_compiler(nullptr);
	check(true);
}

BOOST_AUTO_TEST_SUITE_END()
