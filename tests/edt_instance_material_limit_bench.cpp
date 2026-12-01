#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "edt_data_document.h"
#include "edt_instance_material.h"
#include "edt_scene_document.h"
#include <snk/common/logger/engine_log.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/level/scn_world_desc.h>
#include <boost/json.hpp>
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <vector>

// The editor's limit of different embedded materials in a level (#1403, cfg editor/instance_material_limit) on a level of instances
// holding K = 50 different values. The sink of instance_material_of counts the values of every record of the level at each save
// (materials_of, O(N)); measured here from the outside, through the real sink, the code itself is not changed.
//   - TheLimit_CountsTheLevelsFiftyValues (every CI run, 100 instances: seeding 1000 records took 10 s under ASan): a value the level
//     has is saved under a limit of K, the K+1-th is refused with the numbers.
//   - InstanceMaterialBench/SaveWithTheLimitCheck (disabled, by name in an optimized build, N = 1000): the time of a save without the
//     limit and with it, interleaved; report SNK_BENCH_LIMIT_JSON (default bench_instance_material_limit.json), the difference held
//     under k_check_limit_ms.

namespace {

using prefab_node = scn::prefab_desc::prefab_node;
namespace json = boost::json;
namespace tt = boost::unit_test;

constexpr const char* BASE_MATERIAL = "res://instance_material_limit_bench/a.mat.desc";
constexpr std::uint64_t MESH_ID = 0xe1;
constexpr std::uint64_t FIRST_INSTANCE = 0x1000;
constexpr std::size_t k_instances = 1000;
constexpr std::size_t k_ci_instances = 100;
constexpr std::size_t k_values = 50;
constexpr std::size_t k_editor_default_limit = 256;
constexpr int warmup_saves = 20;
constexpr int measured_saves = 200;
// What the count may add to one save in an optimized build.
constexpr double k_check_limit_ms = 2.0;

constexpr const char* WORLD = R"({ "__type": "world_desc", "__version": 5, "name": "w0", "systems": [] })";

constexpr const char* MODEL = R"({ "__type": "prefab_desc", "__version": 5, "name": "model", "children": [
	{ "__id": "00000000000000e1", "name": "mesh", "components": {
		"mesh": { "__type": "mesh_node_desc", "vx_end": 3, "ind_end": 3, "material": "res://instance_material_limit_bench/a.mat.desc" } } } ] })";

// A base class listed before scene_env, so the file is there before the resource system reads it.
struct limit_files
{
	limit_files()
	{
		std::filesystem::create_directories(base_folder());
		std::ofstream(base_folder() / "a.mat.desc", std::ios::binary) << R"({ "__type": "material_desc" })";
	}

	~limit_files() { std::filesystem::remove_all(base_folder()); }

	static std::filesystem::path base_folder() { return std::filesystem::absolute("./res/instance_material_limit_bench"); }
};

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

struct limit_fixture : limit_files, test_util::scene_env
{
	explicit limit_fixture(std::size_t count = k_ci_instances)
		: instances(count)
	{
		services.base_descs = descs.get();
		services.base_resources = rs.get();
		services.base_assembler = assembler.get();
		put("instance_material_limit_bench/model.prefab.desc", MODEL);
		auto loaded = load<scn::world_desc>(put("instance_material_limit_bench/w0.desc", WORLD));
		BOOST_REQUIRE(loaded);
		scene.world_descs.push_back(*loaded);
		scene.world_names.emplace_back("w0");
		scene.active_world_idx = 0;
		scene.set_pusher([] { return true; });
		scene.set_world_reloader([](std::size_t) { return true; });

		const auto model = require_loaded<desc::desc_base>(tag_of("instance_material_limit_bench/model.prefab.desc"));
		for (std::size_t i = 0; i < instances; ++i) {
			prefab_node instance;
			instance.name = std::format("inst_{}", i);
			instance.node_id = FIRST_INSTANCE + i;
			instance.components["inst"].type_name = "prefab_desc";
			instance.components["inst"].parent_desc = model;
			scene.world_descs[0].get_root().children.push_back(std::move(instance));
		}
		scene.commit("Add instances");
		pump();
	}

	edt::instance_material_site site(std::size_t i) const { return { "w0", { FIRST_INSTANCE + i }, { MESH_ID }, "mesh" }; }

	// Value `k`: a shininess of its own over the prefab's material.
	json::object value(std::size_t k) const
	{
		return json::parse(std::format(R"({{ "__type": "material_desc", "__version": {}, "__parent": "{}", "uniforms": {{ "shininess": {} }} }})",
			descs->current_version("material_desc"), BASE_MATERIAL, k + 1)).as_object();
	}

	// Instance i holds value i % K, written through the sink without a limit.
	void give_every_instance_a_record()
	{
		for (std::size_t i = 0; i < instances; ++i) {
			edt::instance_material_value opened = edt::instance_material_of(scene, services, site(i));
			BOOST_REQUIRE_MESSAGE(opened.error.empty(), opened.error);
			const edt::save_result saved = opened.value.sink(opened.value.value, value(i % k_values));
			BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
		}
	}

	struct timed_saves
	{
		std::vector<double> without;
		std::vector<double> with_limit;
	};

	// Saves of instance 0, switching between two values the level has, every other one under `limit` (interleaved, so a drift of the
	// machine weighs on both alike); ms per save.
	timed_saves time_saves(std::size_t limit)
	{
		std::size_t current = 0;
		edt::instance_material_value opened = edt::instance_material_of(scene, services, site(0), [&current] { return current; });
		BOOST_REQUIRE_MESSAGE(opened.error.empty(), opened.error);
		timed_saves out;
		out.without.reserve(static_cast<std::size_t>(measured_saves));
		out.with_limit.reserve(static_cast<std::size_t>(measured_saves));
		json::object previous = opened.value.value;
		for (int save = 0; save < 2 * (warmup_saves + measured_saves); ++save) {
			const bool limited = save % 2 == 1;
			current = limited ? limit : 0;
			json::object next = value(1 + static_cast<std::size_t>((save / 2) % 2));
			const auto start = std::chrono::steady_clock::now();
			const edt::save_result saved = opened.value.sink(previous, next);
			const double took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
			BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
			if (save >= 2 * warmup_saves) (limited ? out.with_limit : out.without).push_back(took);
			previous = std::move(next);
		}
		return out;
	}

	std::size_t instances;

	edt::editor_services services;
	edt::scene_document scene;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtInstanceMaterialLimit, limit_fixture)

BOOST_AUTO_TEST_CASE(TheLimit_CountsTheLevelsFiftyValues)
{
	give_every_instance_a_record();

	edt::instance_material_value opened = edt::instance_material_of(scene, services, site(0), [] { return k_values; });
	BOOST_REQUIRE_MESSAGE(opened.error.empty(), opened.error);
	// A value the level already has is no new material.
	const edt::save_result kept = opened.value.sink(opened.value.value, value(1));
	BOOST_TEST_REQUIRE(kept.saved, kept.error);

	const edt::save_result refused = opened.value.sink(value(1), value(k_values));
	BOOST_TEST(!refused.saved);
	BOOST_TEST(refused.error.find(std::format("{} different instance materials", k_values + 1)) != std::string::npos, refused.error);
	BOOST_TEST(refused.error.find(std::format("more than the {}", k_values)) != std::string::npos, refused.error);
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_AUTO_TEST_SUITE(InstanceMaterialBench)

// Disabled like the other benchmarks: run by name in an optimized build.
namespace {
	struct bench_limit_fixture : limit_fixture
	{
		bench_limit_fixture() : limit_fixture(k_instances) {}
	};
}

BOOST_FIXTURE_TEST_CASE(SaveWithTheLimitCheck, bench_limit_fixture, * tt::disabled())
{
	give_every_instance_a_record();

	const timed_saves timed = time_saves(k_editor_default_limit);
	const std::vector<double>& without = timed.without;
	const std::vector<double>& with_limit = timed.with_limit;
	const double added = median(with_limit) - median(without);
	egLOG_INFO("bench", "save of an instance material, ms p50: without the limit {:.4f}, with it {:.4f}, the count adds {:.4f}",
		median(without), median(with_limit), added);

	const std::string path_env = env_value("SNK_BENCH_LIMIT_JSON");
	const std::string path = path_env.empty() ? std::string{ "bench_instance_material_limit.json" } : path_env;
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	out << json::serialize(json::object{
		{ "benchmark", "instance_material_limit" },
#ifdef NDEBUG
		{ "build", "optimized" },
#else
		{ "build", "unoptimized" },
#endif
		{ "instances", k_instances },
		{ "values", k_values },
		{ "limit", k_editor_default_limit },
		{ "saves", measured_saves },
		{ "save_ms_p50_without_limit", median(without) },
		{ "save_ms_p50_with_limit", median(with_limit) },
		{ "count_ms", added },
		{ "count_ms_limit", k_check_limit_ms },
	}) << '\n';
	BOOST_TEST(out.good());
	egLOG_INFO("bench", "report written to {}", path);
#ifdef NDEBUG
	BOOST_TEST(added <= k_check_limit_ms);
#endif
}

BOOST_AUTO_TEST_SUITE_END()
