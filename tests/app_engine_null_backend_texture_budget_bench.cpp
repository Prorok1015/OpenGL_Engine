#include <boost/json.hpp>
#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include <snk/common/logger/engine_log.h>
#include <snk/driver/rnd_driver_interface.h>
#include <snk/driver/rnd_texture_owner.h>
#include <snk/render/rnd_render_system.h>
#include <snk/render/texture/rnd_texture_desc.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/resource/res_system.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <fstream>
#include <map>
#include <string>
#include <string_view>
#include <vector>

// The "1000 maps" benchmark of the texture budget (#1612, EPIC-65 section 4.7) on the null backend: N textures of
// side x side RGBA8, a window of V of them asked for (texture_manager::require) every frame, moved by S a frame round
// the N, through the real engine frame. The textures come from memory:// texture descs and a loader of this fixture
// that makes the driver texture from the size alone: the manager is measured, not the decoding of pictures.
// The window is asked for after the render frame begins (extract), as materials ask, so the per-frame upload limit
// (US-65-B, #1607) counts it; each run sets that limit itself.
//   - TextureBudget/ScrollingWindow (every CI run): small numbers; a visible texture is loaded within
//     k_ci_frames_to_load frames of entering the window, the manager's bytes are its filled slots times the bytes of
//     one texture, no frame uploads more than the limit, and the first window (wider than the limit) defers some.
//   - TextureBudget/ScrollingWindowWithBudget (every CI run): the same under a video memory budget (US-65-C, #1608) of
//     k_ci_budget_textures over the engine's own textures: after the grace frames the total right after the frame's
//     eviction is within the budget, the budget evicts, and the visible textures still load in time.
//   - TextureBudgetBench/ThousandMaps (disabled, by name in an optimized build): N = 1000 of 512 x 512, V = 50, the
//     default limits, without a budget and with 200 MiB; report SNK_BENCH_JSON (default bench_texture_budget.json):
//     frame time, peak bytes, peak uploads and upload bytes in a frame, deferred and evicted textures (all, mean and
//     peak in a frame), frames from entering the window to loaded (p50/p95/max). Report-only.

namespace {

namespace tt = boost::unit_test;
namespace json = boost::json;
using rnd::driver::texture_header;

struct budget_shape
{
	int textures = 0;
	std::uint32_t side = 0;
	int visible = 0;
	int step = 0;
	int frames = 0;
	// Waits for the desc read when a texture enters the window and asks again: the manager makes a texture only at an
	// ask that finds its desc read, and the two leaving the first window after one frame are not asked again (#1667).
	bool wait_for_reads = false;
	// texture_manager::set_upload_limits for the run.
	std::uint32_t uploads_per_frame = 0;
	std::uint64_t upload_bytes_per_frame = 0;
	// texture_manager::set_texture_budget for the run: these bytes over the engine's own textures, 0 for no budget.
	std::uint64_t budget_bytes = 0;
	std::uint32_t evict_grace_frames = 2;
};

// Half the first window: that frame defers, the later ones (2 entering) do not.
constexpr budget_shape k_ci{ .textures = 64, .side = 64, .visible = 8, .step = 2, .frames = 64,
	.wait_for_reads = true, .uploads_per_frame = 4 };
// render/texture_uploads_per_frame and render/texture_upload_mb_per_frame as shipped.
constexpr budget_shape k_full{ .textures = 1000, .side = 512, .visible = 50, .step = 5, .frames = 400,
	.uploads_per_frame = 8, .upload_bytes_per_frame = 64ull << 20 };
// Without the wait the desc is read in the frame it is asked for and the texture made at the next ask.
constexpr int k_ci_frames_to_load = 3;
// Twice the window: the window and the textures used in the grace frames (2 x 2) fit, the 64 do not.
constexpr int k_ci_budget_textures = 16;
constexpr std::uint64_t k_ci_texture_bytes = std::uint64_t{ 64 } * 64 * 4;
constexpr budget_shape k_ci_budget = [] {
	budget_shape shape = k_ci;
	shape.budget_bytes = std::uint64_t{ k_ci_budget_textures } * k_ci_texture_bytes;
	return shape;
}();
constexpr std::uint64_t k_full_budget_bytes = 200ull << 20;

struct frame_sample
{
	std::uint64_t bytes = 0;
	// The total right after the frame's eviction, before the window asks.
	std::uint64_t bytes_after_evict = 0;
	std::uint32_t filled = 0;
	std::uint32_t uploads = 0;
	std::uint64_t upload_bytes = 0;
	std::uint32_t deferred = 0;
	std::uint32_t evicted = 0;
	double ms = 0.0;
};

struct budget_run
{
	std::vector<frame_sample> frames;
	// Frames from a texture entering the window to its slot being filled, one entry per entering.
	std::vector<int> frames_to_load;
	// Enterings whose texture left the window again before it was loaded.
	int left_unloaded = 0;
	std::uint64_t bytes_per_texture = 0;
	// The budget set for the run (the engine's own bytes included), 0 for none.
	std::uint64_t budget_bytes = 0;
	// The engine's own textures (placeholders, targets) before the first frame of the run.
	rnd::texture_stats before;
};

// Each run its own descs: a second run in the same fixture finds none of them read or loaded.
res::tag texture_tag(std::string_view run, int index)
{
	return res::tag{ std::format("memory://bench/textures/{}/t{}.txm.desc", run, index) };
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

template<class T>
double percentile(std::vector<T> values, double share)
{
	if (values.empty()) return 0.0;
	std::ranges::sort(values);
	const auto rank = static_cast<std::size_t>(std::ceil(share * static_cast<double>(values.size())));
	return static_cast<double>(values[std::clamp<std::size_t>(rank, 1, values.size()) - 1]);
}

struct texture_budget_fixture : test_util::null_engine_fixture
{
	texture_budget_fixture()
		: null_engine_fixture(false)
		, textures(storage.require<rnd::render_system>().get_texture_manager())
	{
	}

	// The loader is this fixture's, also when a run stopped at a failed check: the manager outlives this body.
	~texture_budget_fixture() { textures.unregister_loader("texture_2d_desc"); }

	// Removes its textures at the end, so the next run starts from the engine's own.
	budget_run run(const budget_shape& shape, std::string_view name)
	{
		auto& resources = storage.require<res::resource_system>();
		const std::string desc_text = R"({"__type":"texture_2d_desc"})";
		const std::vector<std::byte> desc_bytes(reinterpret_cast<const std::byte*>(desc_text.data()),
			reinterpret_cast<const std::byte*>(desc_text.data()) + desc_text.size());
		std::vector<res::tag> tags;
		tags.reserve(static_cast<std::size_t>(shape.textures));
		for (int i = 0; i < shape.textures; ++i) {
			tags.push_back(texture_tag(name, i));
			BOOST_REQUIRE(resources.store_sync(tags.back(), desc_bytes));
		}

		std::uint32_t uploads = 0;
		std::uint64_t upload_bytes = 0;
		textures.register_loader("texture_2d_desc",
			[&uploads, &upload_bytes, side = shape.side](rnd::driver::driver_interface* drv, const rnd::texture_desc&) {
				texture_header header;
				header.type = rnd::driver::TEXTURE_TYPE::TEXTURE_2D;
				header.usage = rnd::driver::texture_usage::sampled;
				header.data.extent = texture_header::texture_extent{ .width = side, .height = side };
				header.data.format = texture_header::TYPE::RGBA8;
				header.data.mip_levels = 1;
				++uploads;
				upload_bytes += rnd::texture_bytes(header);
				return rnd::driver::make_texture(*drv, header);
			});

		textures.set_upload_limits(shape.uploads_per_frame, shape.upload_bytes_per_frame);
		budget_run out;
		texture_header one;
		one.type = rnd::driver::TEXTURE_TYPE::TEXTURE_2D;
		one.data.extent = texture_header::texture_extent{ .width = shape.side, .height = shape.side };
		one.data.format = texture_header::TYPE::RGBA8;
		out.bytes_per_texture = rnd::texture_bytes(one);
		out.before = textures.stats();
		out.budget_bytes = shape.budget_bytes == 0 ? 0 : out.before.bytes + shape.budget_bytes;
		textures.set_texture_budget(out.budget_bytes, shape.evict_grace_frames);
		out.frames.reserve(static_cast<std::size_t>(shape.frames));

		int frame = 0;
		std::vector<bool> was_visible(tags.size(), false);
		// Index of a texture in the window that is not loaded yet -> the frame it entered.
		std::map<int, int> waiting;
		auto started = std::chrono::steady_clock::now();
		std::uint64_t after_evict = 0;
		auto& stages = storage.require<app::frame_stage_registry>();
		const auto at = app::stage_side::after;
		stages.add_stage("bench_frame_start", app::builtin_stage::begin, at, [&](app::stage_context&) {
			uploads = 0;
			upload_bytes = 0;
			started = std::chrono::steady_clock::now();
		});
		stages.add_stage("bench_scroll", app::builtin_stage::extract, at, [&](app::stage_context&) {
			after_evict = textures.stats().bytes;
			const int first = (frame * shape.step) % shape.textures;
			std::vector<bool> visible(tags.size(), false);
			for (int k = 0; k < shape.visible; ++k) {
				const int index = (first + k) % shape.textures;
				visible[static_cast<std::size_t>(index)] = true;
				textures.require(tags[static_cast<std::size_t>(index)]);
				if (was_visible[static_cast<std::size_t>(index)]) continue;
				waiting.emplace(index, frame);
				if (shape.wait_for_reads) {
					resources.require<rnd::texture_desc>(tags[static_cast<std::size_t>(index)]).wait();
					textures.require(tags[static_cast<std::size_t>(index)]);
				}
			}
			for (auto it = waiting.begin(); it != waiting.end();) {
				if (!visible[static_cast<std::size_t>(it->first)]) {
					++out.left_unloaded;
					it = waiting.erase(it);
				} else {
					++it;
				}
			}
			was_visible = std::move(visible);
		});
		stages.add_stage("bench_frame_end", app::builtin_stage::present, at, [&](app::stage_context&) {
			for (auto it = waiting.begin(); it != waiting.end();) {
				if (textures.is_ready(textures.id_of(tags[static_cast<std::size_t>(it->first)]))) {
					out.frames_to_load.push_back(frame - it->second);
					it = waiting.erase(it);
				} else {
					++it;
				}
			}
			const rnd::texture_stats stats = textures.stats();
			const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started);
			out.frames.push_back(frame_sample{ stats.bytes, after_evict, stats.filled, uploads, upload_bytes,
				stats.deferred_this_frame, stats.evicted_this_frame, elapsed.count() });
			++frame;
		});
		const int done = run_frames(shape.frames);
		stages.remove_stage("bench_frame_start");
		stages.remove_stage("bench_scroll");
		stages.remove_stage("bench_frame_end");
		// The loader holds this run's counters.
		textures.unregister_loader("texture_2d_desc");
		for (const res::tag& tag : tags) textures.remove(tag);
		textures.set_texture_budget(0, shape.evict_grace_frames);
		BOOST_TEST(done == shape.frames);
		return out;
	}

	rnd::texture_manager& textures;
};

json::object json_of(const budget_run& run)
{
	std::vector<double> ms;
	std::uint64_t peak_bytes = 0;
	std::uint32_t peak_uploads = 0;
	std::uint64_t peak_upload_bytes = 0;
	std::uint64_t all_uploads = 0;
	std::uint64_t evicted = 0;
	std::uint64_t deferred = 0;
	std::uint32_t peak_deferred = 0;
	std::uint32_t peak_evicted = 0;
	std::uint64_t peak_after_evict = 0;
	for (const frame_sample& sample : run.frames) {
		ms.push_back(sample.ms);
		peak_bytes = std::max(peak_bytes, sample.bytes);
		peak_uploads = std::max(peak_uploads, sample.uploads);
		peak_upload_bytes = std::max(peak_upload_bytes, sample.upload_bytes);
		all_uploads += sample.uploads;
		evicted += sample.evicted;
		deferred += sample.deferred;
		peak_deferred = std::max(peak_deferred, sample.deferred);
		peak_evicted = std::max(peak_evicted, sample.evicted);
		peak_after_evict = std::max(peak_after_evict, sample.bytes_after_evict);
	}
	const double frames = run.frames.empty() ? 1.0 : static_cast<double>(run.frames.size());
	const int load_max = run.frames_to_load.empty() ? 0 : std::ranges::max(run.frames_to_load);
	return json::object{
		{ "frame_ms_p50", percentile(ms, 0.5) },
		{ "frame_ms_p95", percentile(ms, 0.95) },
		{ "peak_bytes", peak_bytes },
		{ "peak_uploads_per_frame", peak_uploads },
		{ "peak_upload_bytes_per_frame", peak_upload_bytes },
		{ "mean_uploads_per_frame", static_cast<double>(all_uploads) / frames },
		{ "evicted", evicted },
		{ "mean_evicted_per_frame", static_cast<double>(evicted) / frames },
		{ "peak_evicted_per_frame", peak_evicted },
		{ "peak_bytes_after_evict", peak_after_evict },
		{ "deferred", deferred },
		{ "peak_deferred_per_frame", peak_deferred },
		{ "frames_to_load_p50", percentile(run.frames_to_load, 0.5) },
		{ "frames_to_load_p95", percentile(run.frames_to_load, 0.95) },
		{ "frames_to_load_max", load_max },
		{ "left_unloaded", run.left_unloaded },
	};
}

}

BOOST_FIXTURE_TEST_SUITE(TextureBudget, texture_budget_fixture)

BOOST_AUTO_TEST_CASE(ScrollingWindow)
{
	const budget_run run = this->run(k_ci, "ci");

	BOOST_REQUIRE(run.frames.size() == static_cast<std::size_t>(k_ci.frames));
	BOOST_TEST(!run.frames_to_load.empty());
	BOOST_TEST(run.left_unloaded == 0);
	for (const int frames : run.frames_to_load) BOOST_TEST(frames <= k_ci_frames_to_load);
	for (const frame_sample& sample : run.frames) {
		BOOST_REQUIRE(sample.filled >= run.before.filled);
		const std::uint64_t ours = std::uint64_t{ sample.filled - run.before.filled } * run.bytes_per_texture;
		BOOST_TEST(sample.bytes == run.before.bytes + ours);
	}
	BOOST_TEST(run.frames.back().filled - run.before.filled == static_cast<std::uint32_t>(k_ci.textures));
	for (const frame_sample& sample : run.frames) BOOST_TEST(sample.uploads <= k_ci.uploads_per_frame);
	BOOST_TEST(run.frames.front().deferred > 0u);
}

BOOST_AUTO_TEST_CASE(ScrollingWindowWithBudget)
{
	const budget_run run = this->run(k_ci_budget, "ci_budget");

	BOOST_REQUIRE(run.frames.size() == static_cast<std::size_t>(k_ci_budget.frames));
	BOOST_REQUIRE(run.bytes_per_texture == k_ci_texture_bytes);
	BOOST_REQUIRE(run.budget_bytes > run.before.bytes);
	BOOST_TEST(!run.frames_to_load.empty());
	BOOST_TEST(run.left_unloaded == 0);
	for (const int frames : run.frames_to_load) BOOST_TEST(frames <= k_ci_frames_to_load);
	std::uint64_t evicted = 0;
	for (std::size_t i = 0; i < run.frames.size(); ++i) {
		const frame_sample& sample = run.frames[i];
		evicted += sample.evicted;
		BOOST_TEST(sample.uploads <= k_ci_budget.uploads_per_frame);
		BOOST_REQUIRE(sample.filled >= run.before.filled);
		const std::uint64_t ours = std::uint64_t{ sample.filled - run.before.filled } * run.bytes_per_texture;
		BOOST_TEST(sample.bytes == run.before.bytes + ours);
		if (i >= k_ci_budget.evict_grace_frames) {
			BOOST_TEST(sample.bytes_after_evict <= run.budget_bytes, "frame " << i);
		}
	}
	// 64 textures through a budget of 16: most of them are unloaded on the way.
	BOOST_TEST(evicted >= static_cast<std::uint64_t>(k_ci_budget.textures - k_ci_budget_textures));
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_FIXTURE_TEST_SUITE(TextureBudgetBench, texture_budget_fixture)

// Disabled like the other benchmarks: run by name in an optimized build.
BOOST_AUTO_TEST_CASE(ThousandMaps, * tt::disabled())
{
	const budget_run run = this->run(k_full, "full");
	const json::object report = json_of(run);
	egLOG_INFO("bench", "texture budget, none: {}", json::serialize(report));
	budget_shape budgeted = k_full;
	budgeted.budget_bytes = k_full_budget_bytes;
	const budget_run with_budget = this->run(budgeted, "full_budget");
	const json::object budget_report = json_of(with_budget);
	egLOG_INFO("bench", "texture budget, {} bytes: {}", with_budget.budget_bytes, json::serialize(budget_report));

	const std::string path_env = env_value("SNK_BENCH_JSON");
	const std::string path = path_env.empty() ? std::string{ "bench_texture_budget.json" } : path_env;
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	out << json::serialize(json::object{
		{ "benchmark", "texture_budget" },
#ifdef NDEBUG
		{ "build", "optimized" },
#else
		{ "build", "unoptimized" },
#endif
		{ "textures", k_full.textures },
		{ "side", k_full.side },
		{ "visible", k_full.visible },
		{ "step", k_full.step },
		{ "frames", k_full.frames },
		{ "bytes_per_texture", run.bytes_per_texture },
		{ "uploads_per_frame_limit", k_full.uploads_per_frame },
		{ "upload_bytes_per_frame_limit", k_full.upload_bytes_per_frame },
		{ "budget_bytes", with_budget.budget_bytes },
		{ "evict_grace_frames", budgeted.evict_grace_frames },
		{ "no_budget", report },
		{ "budget", budget_report },
	}) << '\n';
	BOOST_TEST(out.good());
	egLOG_INFO("bench", "report written to {}", path);
}

BOOST_AUTO_TEST_SUITE_END()
