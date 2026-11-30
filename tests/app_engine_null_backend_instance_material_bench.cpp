#include <boost/json.hpp>
#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include <snk/common/logger/engine_log.h>
#include <snk/render/rnd_frame_context.h>
#include <snk/render/rnd_material_instance_cache.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/rnd_render_system.h>
#include <snk/scene/level/scn_world.h>
#include <snk/scene/scn_model.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <numeric>
#include <set>
#include <string>
#include <string_view>
#include <vector>

// The material an instance gives a node, at scale (#1403, EPIC-82 sections 12 and 15 c): a level of N = 1000 instances of one
// prefab whose mesh node draws res://base_material.desc, each with one `set /material` record holding an embedded material, K = 50
// different values among them (five of them with a define of their own). Through the real level load and extractor:
//   - InstanceMaterialsThroughTheExtractor (every CI run): equal records share one memory:// desc, the material cache holds at most
//     K + the source materials, the drawn shader variants are as many as the different define sets, the sorted draws switch material
//     at most once per material.
//   - InstanceMaterialBench/ExtractOfInstanceMaterials (disabled, by name in an optimized build): the extract stage of the same
//     level without records (one material) and with them; report SNK_BENCH_JSON (default bench_instance_material.json), and the
//     ratio of the two medians held under k_extract_ratio_limit.

namespace {

namespace tt = boost::unit_test;
namespace json = boost::json;

constexpr std::size_t k_instances = 1000;
constexpr std::size_t k_values = 50;
// Every tenth value has a define set of its own: 5 sets, plus the empty one.
constexpr std::size_t k_define_step = 10;
constexpr std::size_t k_define_sets = k_values / k_define_step + 1;
constexpr std::uint64_t k_mesh_node = 0xe1;
constexpr int warmup_frames = 30;
constexpr int measured_frames = 300;
// The median extract with K instance materials over the one with a single material; what an optimized build must stay under.
constexpr double k_extract_ratio_limit = 2.0;

constexpr std::string_view k_prefab = R"({ "__type": "prefab_desc", "__version": 5, "name": "bench_quad", "children": [
	{ "__id": "00000000000000e1", "name": "mesh", "components": {
		"mesh": { "__type": "mesh_node_desc", "__version": 1,
			"geometry": "res://bench/bench_quad.desc", "vx_begin": 0, "vx_end": 4, "ind_begin": 0, "ind_end": 6,
			"material": "res://base_material.desc" } } } ] })";

// In memory://: a desc may refer to res://, engine://, memory:// or its own protocol, and the level is read through a memory:// copy.
res::tag prefab_tag()
{
	return res::tag{ "memory://instance_material_bench/quad.prefab.desc" };
}

res::tag level_tag(bool records)
{
	return res::tag{ records ? "memory://instance_material_bench/with_records.desc" : "memory://instance_material_bench/without_records.desc" };
}

// The embedded material of value `k`: an albedo of its own, and every k_define_step-th one a define.
json::object material_value(std::size_t k)
{
	const double t = static_cast<double>(k) / static_cast<double>(k_values);
	json::object value{
		{ "__type", "material_desc" },
		{ "__version", 3 },
		{ "__parent", "res://base_material.desc" },
		{ "uniforms", json::object{ { "albedo", json::array{ t, 0.5, 1.0 - t, 1.0 } } } },
	};
	if (k % k_define_step == 0) {
		value["defines"] = json::array{ json::string(std::format("SNK_INSTANCE_BENCH_SET_{}", k / k_define_step)) };
	}
	return value;
}

// A grid of instances in front of the camera at (0, 0, 14) that looks down -Z; instance i holds value i % K.
std::string level_text(bool records)
{
	json::array children;
	children.push_back(json::object{
		{ "__id", "9b1e5d7a3c2f4e61" },
		{ "name", "Camera" },
		{ "transform", json::object{ { "position", json::array{ 0.0, 0.0, 14.0 } } } },
		{ "components", json::object{ { "camera", json::object{ { "__type", "camera_desc" }, { "__version", 2 } } } } },
	});
	constexpr std::size_t columns = 40;
	for (std::size_t i = 0; i < k_instances; ++i) {
		const double x = static_cast<double>(i % columns) - static_cast<double>(columns) / 2.0;
		const double y = static_cast<double>(i / columns) - static_cast<double>(k_instances / columns) / 2.0;
		json::object node{
			{ "__id", std::format("{:016x}", 0x1000 + i) },
			{ "name", std::format("inst_{}", i) },
			{ "transform", json::object{ { "position", json::array{ x, y, -20.0 } } } },
			{ "components", json::object{ { "inst", json::object{
				{ "__type", "prefab_desc" }, { "__parent", std::string(prefab_tag().view()) } } } } },
		};
		if (records) {
			node["overrides"] = json::array{ json::object{
				{ "target", json::array{ json::string(std::format("{:016x}", k_mesh_node)) } },
				{ "component", "mesh" },
				{ "path", "/material" },
				{ "value", material_value(i % k_values) },
			} };
		}
		children.push_back(std::move(node));
	}
	const json::object level{
		{ "__type", "level_desc" },
		{ "__version", 2 },
		{ "name", records ? "instance_materials" : "one_material" },
		{ "worlds", json::array{ json::object{
			{ "__type", "world_desc" },
			{ "__version", 5 },
			{ "name", "3d_scene" },
			{ "systems", json::array{ "scn::depth_system", "scn::transform_system", "scn::update_camera_matrix_system" } },
			{ "__id", "cbf29ce484222325" },
			{ "components", json::object{ { "anchor", json::object{ { "__type", "anchor_desc" }, { "__version", 1 } } } } },
			{ "children", std::move(children) },
		} } },
	};
	return json::serialize(level);
}

std::vector<std::byte> bytes_of(std::string_view text)
{
	std::vector<std::byte> bytes(text.size());
	std::memcpy(bytes.data(), text.data(), text.size());
	return bytes;
}

void serve_levels(res::resource_system& rs)
{
	BOOST_REQUIRE(rs.store_sync(prefab_tag(), bytes_of(k_prefab)));
	for (const bool records : { false, true }) {
		BOOST_REQUIRE(rs.store_sync(level_tag(records), bytes_of(level_text(records))));
	}
}

std::string env_value(const char* name)
{
#ifdef _MSC_VER
	char* buffer = nullptr;
	std::size_t length = 0;
	if (_dupenv_s(&buffer, &length, name) != 0 || buffer == nullptr) return {};
	std::string value(buffer);
	std::free(buffer);
	return value;
#else
	const char* value = std::getenv(name);
	return value ? std::string(value) : std::string();
#endif
}

double median(std::vector<double> values)
{
	if (values.empty()) return 0.0;
	std::ranges::sort(values);
	return values[values.size() / 2];
}

double percentile_95(std::vector<double> values)
{
	if (values.empty()) return 0.0;
	std::ranges::sort(values);
	const auto rank = static_cast<std::size_t>(std::ceil(0.95 * static_cast<double>(values.size())));
	return values[std::clamp<std::size_t>(rank, 1, values.size()) - 1];
}

// What one frame's draws and the cache say about the instances' materials.
struct drawn_materials
{
	std::size_t draws = 0;
	std::size_t instances = 0;
	std::size_t variants = 0;
	std::size_t material_runs = 0;
	std::size_t cache_size = 0;
};

struct instance_bench_fixture : test_util::null_engine_fixture
{
	instance_bench_fixture() : null_engine_fixture(false, serve_levels) {}

	rnd::material_instance_cache& instances() { return storage.require<rnd::render_system>().material_instances(); }

	void load(bool records)
	{
		auto& levels = storage.require<scn::context_manager>();
		BOOST_REQUIRE(levels.load_level(level_tag(records)));
		// The prefab, the embedded materials and what they ask for load in the background: let them finish.
		test_util::pump(tasks);
		BOOST_REQUIRE(run_frames(3) == 3);
		test_util::pump(tasks);
		BOOST_REQUIRE(levels.level_set().size() > 0u);
	}

	// The material descs the level's entities hold, told apart by address: one per distinct record value.
	std::size_t distinct_material_descs()
	{
		std::set<const void*> descs;
		storage.require<scn::context_manager>().level_set().for_each([&descs](scn::world_context& w) {
			for (auto [ent, mat] : w.state().view<scn::material_desc_component>().each()) {
				if (const auto desc = mat.mlt_desc.get()) descs.insert(desc.get());
			}
		});
		return descs.size();
	}

	std::size_t meshes()
	{
		std::size_t count = 0;
		storage.require<scn::context_manager>().level_set().for_each([&count](scn::world_context& w) {
			count += w.state().view<scn::material_desc_component>().size();
		});
		return count;
	}

	drawn_materials look_at_draws()
	{
		drawn_materials out;
		std::set<std::uint32_t> materials;
		std::set<rnd::variant_id> variants;
		auto& packets = storage.require<rnd::frame_context>().data.require<std::pmr::vector<rnd::render_packet_t>>();
		for (const auto& packet : packets) {
			bool first = true;
			std::uint32_t last = 0;
			for (const auto& dc : packet.opaque_draws) {
				++out.draws;
				materials.insert(dc.material.index);
				if (instances().contains(dc.material)) variants.insert(instances().get(dc.material).opaque);
				if (first || dc.material.index != last) ++out.material_runs;
				first = false;
				last = dc.material.index;
			}
		}
		out.instances = materials.size();
		out.variants = variants.size();
		out.cache_size = instances().size();
		return out;
	}

	// Runs `frames` frames, calling `after` right behind each extract stage with how long the stage took (ms).
	template<class After>
	void run_measured(int frames, After&& after)
	{
		auto& stages = storage.require<app::frame_stage_registry>();
		std::chrono::steady_clock::time_point start;
		stages.add_stage("instance_bench_start", app::builtin_stage::extract, app::stage_side::before,
			[&](app::stage_context&) { start = std::chrono::steady_clock::now(); });
		stages.add_stage("instance_bench_end", app::builtin_stage::extract, app::stage_side::after, [&](app::stage_context&) {
			after(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
		});
		BOOST_REQUIRE_NO_THROW(BOOST_TEST(run_frames(frames) == frames));
		stages.remove_stage("instance_bench_start");
		stages.remove_stage("instance_bench_end");
	}
};

struct extract_run
{
	std::vector<double> ms;
	drawn_materials drawn;
	std::size_t descs = 0;
	std::size_t meshes = 0;
	std::uint64_t compilations_while_measured = 0;
};

extract_run measure(bool records, int warmup, int measured)
{
	instance_bench_fixture bench;
	bench.load(records);
	extract_run out;
	out.ms.reserve(static_cast<std::size_t>(measured));
	int frame = 0;
	std::uint64_t compilations_before = 0;
	bench.run_measured(warmup + measured, [&](double took) {
		if (frame == warmup) compilations_before = bench.instances().compilations();
		if (frame >= warmup) out.ms.push_back(took);
		if (frame == warmup + measured - 1) {
			out.drawn = bench.look_at_draws();
			out.compilations_while_measured = bench.instances().compilations() - compilations_before;
		}
		++frame;
	});
	out.descs = bench.distinct_material_descs();
	out.meshes = bench.meshes();
	return out;
}

json::object json_of(const extract_run& run)
{
	return json::object{
		{ "extract_ms_p50", median(run.ms) },
		{ "extract_ms_p95", percentile_95(run.ms) },
		{ "draws", run.drawn.draws },
		{ "drawn_materials", run.drawn.instances },
		{ "material_runs", run.drawn.material_runs },
		{ "variants", run.drawn.variants },
		{ "material_cache_size", run.drawn.cache_size },
		{ "material_descs", run.descs },
		{ "meshes", run.meshes },
		{ "compilations_while_measured", run.compilations_while_measured },
	};
}

}

BOOST_AUTO_TEST_SUITE(AppEngineNullBackendInstanceMaterials)

// EPIC-82 section 12 through the real extractor: N records of K values are K materials, not N.
BOOST_AUTO_TEST_CASE(InstanceMaterialsThroughTheExtractor)
{
	const extract_run run = measure(true, 2, 1);

	BOOST_TEST(run.meshes == k_instances);
	// Equal records give one memory:// desc (the tag is the hash of the value): K descs for N records.
	BOOST_TEST(run.descs == k_values);
	BOOST_TEST_MESSAGE(std::format("draws {}, drawn materials {}, cache {}, variants {}, material runs {}", run.drawn.draws,
		run.drawn.instances, run.drawn.cache_size, run.drawn.variants, run.drawn.material_runs));
	// The grid is in view: every value is drawn, so the cache had to build each of them.
	BOOST_REQUIRE(run.drawn.draws > 0u);
	BOOST_TEST(run.drawn.instances == k_values);
	// K instance materials and the prefab's own material, which no drawn node uses any more.
	BOOST_TEST(run.drawn.cache_size <= k_values + 1);
	// Values differ in uniforms only, except the define sets: a variant per define set.
	BOOST_TEST(run.drawn.variants == k_define_sets);
	// Sorted by material: one run per material and camera packet.
	BOOST_TEST(run.drawn.material_runs <= k_values);
}

BOOST_AUTO_TEST_CASE(OneMaterialWithoutRecords_IsOneMaterial)
{
	const extract_run run = measure(false, 2, 1);

	BOOST_TEST(run.meshes == k_instances);
	BOOST_TEST(run.descs == 1u);
	BOOST_REQUIRE(run.drawn.draws > 0u);
	BOOST_TEST(run.drawn.instances == 1u);
	BOOST_TEST(run.drawn.variants == 1u);
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_AUTO_TEST_SUITE(InstanceMaterialBench)

// Disabled like the other benchmarks: run by name in an optimized build.
BOOST_AUTO_TEST_CASE(ExtractOfInstanceMaterials, * tt::disabled())
{
	const extract_run before = measure(false, warmup_frames, measured_frames);
	const extract_run after = measure(true, warmup_frames, measured_frames);

	const double ratio = median(before.ms) > 0.0 ? median(after.ms) / median(before.ms) : 0.0;
	egLOG_INFO("bench", "extract ms p50/p95: one material {:.4f}/{:.4f}, {} instance materials {:.4f}/{:.4f}, ratio {:.3f}",
		median(before.ms), percentile_95(before.ms), k_values, median(after.ms), percentile_95(after.ms), ratio);

	const std::string path_env = env_value("SNK_BENCH_JSON");
	const std::string path = path_env.empty() ? std::string{ "bench_instance_material.json" } : path_env;
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	out << json::serialize(json::object{
		{ "benchmark", "instance_material" },
#ifdef NDEBUG
		{ "build", "optimized" },
#else
		{ "build", "unoptimized" },
#endif
		{ "instances", k_instances },
		{ "values", k_values },
		{ "define_sets", k_define_sets },
		{ "frames", measured_frames },
		{ "one_material", json_of(before) },
		{ "instance_materials", json_of(after) },
		{ "extract_ratio", ratio },
		{ "extract_ratio_limit", k_extract_ratio_limit },
	}) << '\n';
	BOOST_TEST(out.good());
	egLOG_INFO("bench", "report written to {}", path);

	BOOST_TEST(after.compilations_while_measured == 0u);
	BOOST_TEST(after.drawn.cache_size <= k_values + 1);
	BOOST_TEST(after.drawn.variants == k_define_sets);
#ifdef NDEBUG
	BOOST_TEST(ratio <= k_extract_ratio_limit);
#endif
}

BOOST_AUTO_TEST_SUITE_END()
