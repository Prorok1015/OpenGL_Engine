#include <boost/json.hpp>
#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include <snk/common/eng_frame_metrics.h>
#include <snk/common/logger/engine_log.h>
#include <snk/render/rnd_render_system.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/resource/adapters/res_pct_adapter.h>
#include <snk/resource/res_memory.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/scn_spatial.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

// How long the memory report takes (#1816, EPIC-73 section 3): it runs in a frame of the main thread, once a second while somebody
// looks. N pictures in the resource cache, as many runtime images and entities, every owner of the engine asked.
//   - MemoryReport/EveryOwnerAnswers (every CI run): small numbers, the rows are there.
//   - MemoryReportBench/ThousandPictures (disabled, by name in an optimized build): N = 1000; report SNK_BENCH_JSON (default
//     bench_memory_report.json). Report-only; over 1 ms is worth a look.

namespace {

namespace tt = boost::unit_test;
namespace json = boost::json;

constexpr double k_limit_ms = 1.0;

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

double percentile(std::vector<double> values, double share)
{
	if (values.empty()) return 0.0;
	std::ranges::sort(values);
	const auto rank = static_cast<std::size_t>(std::ceil(share * static_cast<double>(values.size())));
	return values[std::clamp<std::size_t>(rank, 1, values.size()) - 1];
}

struct memory_report_fixture : test_util::null_engine_fixture
{
	memory_report_fixture()
		: null_engine_fixture(false, [this](res::resource_system&) {
			// The real clock, moved on by a second before each walk: walk_ms is what the walk took.
			storage.construct<ds::frame_metrics>([this] { return std::chrono::steady_clock::now() + ahead; });
			storage.construct<res::resource_sizes>();
		})
	{
		// Not in the hook above, which runs before the members of this fixture are made.
		cache = storage.require<ds::frame_metrics>().memory().add("resource", [this](ds::memory_rows& rows) {
			res::report_memory(storage.require<res::resource_system>(), storage.require<res::resource_sizes>(), rows);
		});
	}

	void fill(int count)
	{
		auto& resources = storage.require<res::resource_system>();
		auto& textures = storage.require<rnd::render_system>().get_texture_manager();
		auto& reg = storage.require<scn::context_manager>().create_context("level", "main", scn::context_kind::level).state();
		const res::raw_image_adapter::raw_image_header header{ { 16, 16 }, 4 };
		std::vector<std::byte> file(sizeof(header) + 16 * 16 * 4, std::byte{ 9 });
		std::memcpy(file.data(), &header, sizeof(header));
		const std::vector<std::uint8_t> pixels(8 * 8 * 4, std::uint8_t{ 1 });
		for (int i = 0; i < count; ++i) {
			const std::string name = std::to_string(i);
			const res::tag picture{ "memory://memory_report/" + name + ".raw" };
			BOOST_REQUIRE(resources.store(picture, file));
			pictures.push_back(resources.require<res::picture_resource>(picture));
			BOOST_REQUIRE(textures.register_pixels(res::tag{ "memory://runtime/memory_report/" + name }, pixels, { 8, 8 }).is_valid());
			reg.emplace<scn::local_transform>(reg.create());
		}
		test_util::pump(tasks);
	}

	double walk()
	{
		auto& metrics = storage.require<ds::frame_metrics>();
		ahead += std::chrono::seconds(1);
		metrics.watch();
		metrics.begin_frame();
		BOOST_REQUIRE(metrics.memory().snapshot());
		return static_cast<double>(metrics.memory().snapshot()->walk_ms);
	}

	std::uint64_t count_of(std::string_view what)
	{
		std::uint64_t count = 0;
		const ds::memory_snapshot& memory = *storage.require<ds::frame_metrics>().memory().snapshot();
		for (const auto* rows : { &memory.cpu, &memory.video }) {
			for (const ds::memory_row& row : *rows) {
				if (row.what == what) count += row.count;
			}
		}
		return count;
	}

	std::chrono::steady_clock::duration ahead{};
	ds::memory_registration cache;
	std::vector<res::res_handle<res::picture_resource>> pictures;
};

}

BOOST_FIXTURE_TEST_SUITE(MemoryReport, memory_report_fixture)

BOOST_AUTO_TEST_CASE(EveryOwnerAnswers)
{
	fill(20);
	walk();
	BOOST_TEST(count_of("pictures") >= 20u);
	BOOST_TEST(count_of("runtime images") == 20u);
	BOOST_TEST(count_of("components of level/main") >= 20u);
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_FIXTURE_TEST_SUITE(MemoryReportBench, memory_report_fixture)

// Disabled like the other benchmarks: run by name in an optimized build.
BOOST_AUTO_TEST_CASE(ThousandPictures, * tt::disabled())
{
	constexpr int k_count = 1000;
	constexpr int k_walks = 200;
	fill(k_count);
	walk();
	std::vector<double> times;
	times.reserve(k_walks);
	for (int i = 0; i < k_walks; ++i) times.push_back(walk());
	BOOST_TEST(count_of("pictures") >= static_cast<std::uint64_t>(k_count));

	const std::string path_env = env_value("SNK_BENCH_JSON");
	const std::string path = path_env.empty() ? std::string{ "bench_memory_report.json" } : path_env;
	const json::object report{
		{ "benchmark", "memory_report" },
#ifdef NDEBUG
		{ "build", "optimized" },
#else
		{ "build", "unoptimized" },
#endif
		{ "count", k_count },
		{ "walks", k_walks },
		{ "walk_ms_p50", percentile(times, 0.5) },
		{ "walk_ms_p95", percentile(times, 0.95) },
		{ "walk_ms_max", percentile(times, 1.0) },
		{ "limit_ms", k_limit_ms },
	};
	egLOG_INFO("bench", "memory report: {}", json::serialize(report));
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	out << json::serialize(report) << '\n';
	BOOST_TEST(out.good());
}

BOOST_AUTO_TEST_SUITE_END()
