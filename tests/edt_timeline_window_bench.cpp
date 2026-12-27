#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "edt_data_document.h"
#include "edt_data_document_view.h"
#include "edt_timeline_edit.h"
#include "edt_timeline_window_panel.h"
#include <snk/common/logger/engine_log.h>
#include <snk/desc/desc_node_id.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include <boost/json.hpp>
#include <imgui.h>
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
#ifdef __GLIBC__
#include <malloc.h>
#endif

// The timeline window on skeletal clips (#1994): the shape of the clip of projects/sandbox's robot, one of about 1 MiB
// and 65 bones of 300 keys. CPU time of an ImGui frame of the window and of an edit of it, one case a size; `Open` comes
// first and opens all of them, so a clip the window refuses fails the run at once. Disabled by default, like AnimSkeletonBench:
//
//   unit_tests --run_test=TimelineWindowBench
//
// The report goes to the log (category "bench") and, one line a size, to the file named by SNK_BENCH_JSON (default:
// bench_timeline_window.json in the working directory). No thresholds.
namespace {

namespace tt = boost::unit_test;
namespace fs = std::filesystem;
namespace json = boost::json;

struct clip_size
{
	const char* name;
	int bones;
	int keys;
};
constexpr clip_size imported_robot{ "imported_robot", 10, 8 };
constexpr clip_size one_mebibyte{ "one_mebibyte", 65, 155 };
constexpr clip_size whole_skeleton{ "whole_skeleton", 65, 300 };
constexpr float key_step = 1.0f / 30.0f;
constexpr int measured_frames = 120;

// Bytes the heap holds now; 0 where it cannot be asked.
std::size_t heap_bytes()
{
#ifdef __GLIBC__
	const struct mallinfo2 info = mallinfo2();
	return info.uordblks + info.hblkhd;
#else
	return 0;
#endif
}

std::string bone_clip(const clip_size& size)
{
	json::array tracks;
	const struct { const char* path; const char* type; std::vector<double> value; } channels[]{
		{ "/position", "vec3", { 0.0, 1.0, 0.0 } },
		{ "/rotation", "quat", { 1.0, 0.0, 0.0, 0.0 } },
		{ "/scale", "vec3", { 1.0, 1.0, 1.0 } },
	};
	for (int bone = 0; bone < size.bones; ++bone) {
		for (const auto& channel : channels) {
			json::array times;
			json::array values;
			for (int key = 0; key < size.keys; ++key) {
				times.emplace_back(static_cast<double>(static_cast<float>(key) * key_step));
				for (const double component : channel.value) values.emplace_back(component);
			}
			tracks.emplace_back(json::object{
				{ "target", json::array{ json::string(desc::format_node_id(static_cast<std::uint64_t>(bone) + 1)) } },
				{ "component", "transform" }, { "path", channel.path }, { "type", channel.type },
				{ "times", std::move(times) }, { "values", std::move(values) } });
		}
	}
	return json::serialize(json::object{ { "__type", "timeline_desc" },
		{ "duration", static_cast<double>(size.keys) * key_step }, { "tracks", std::move(tracks) } });
}

struct bench_fixture : test_util::scene_env
{
	bench_fixture()
	{
		fs::create_directories(res_root);
		rs->unregistrate_resolver(res::tag::default_protocol());
		rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ res_root },
			res::mount_access::read_write, res::write_policy::allow_all());
		services.base_descs = descs.get();
		services.base_resources = rs.get();
		context = ImGui::CreateContext();
		ImGuiIO& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.DisplaySize = ImVec2(1600.f, 900.f);
		unsigned char* pixels = nullptr;
		int width = 0, height = 0;
		io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
	}

	~bench_fixture()
	{
		ImGui::DestroyContext(context);
		rs->unregistrate_resolver(res::tag::default_protocol());
	}

	edt::desc_file_layout layout()
	{
		edt::desc_file_layout out;
		out.top_layer = [this] { return res_root; };
		out.layers = [this] { return std::vector<fs::path>{ res_root }; };
		out.open_level_files = [] { return std::vector<std::string>{}; };
		return out;
	}

	void write_clip(const clip_size& size)
	{
		const std::string content = bone_clip(size);
		bytes = content.size();
		std::ofstream(res_root / "clip.anim.desc", std::ios::binary) << content;
	}

	void open_clip()
	{
		const edt::open_result opened = document.open(res::tag{ "res://clip.anim.desc" });
		BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);
	}

	double frame()
	{
		const auto start = std::chrono::steady_clock::now();
		ImGui::NewFrame();
		panel.render();
		ImGui::EndFrame();
		return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
	}

	void frames(int count)
	{
		for (int i = 0; i < count; ++i) frame();
	}

	json::object measure()
	{
		std::vector<double> times;
		times.reserve(measured_frames);
		for (int i = 0; i < measured_frames; ++i) times.push_back(frame());
		std::ranges::sort(times);
		return { { "p50_ms", times[times.size() / 2] }, { "p95_ms", times[times.size() * 95 / 100] } };
	}

	test_util::temp_dir dir{ "edt_timeline_window_bench" };
	const fs::path res_root = dir.path() / "res";
	edt::editor_services services;
	std::size_t bytes = 0;
	edt::data_document document{ services, layout() };
	edt::timeline_window_panel panel{ document, services, edt::document_id{ 1 } };
	ImGuiContext* context = nullptr;
};

}

constexpr int part_runs = 21;

// Value of an environment variable, empty when it is not set. std::getenv is deprecated on MSVC (C4996).
static std::string env_string(const char* name)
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
	return value != nullptr ? std::string(value) : std::string();
#endif
}

// The median time of `work`; `before` runs ahead of each run and is not timed.
template<class Before, class Work>
double median_ms(const Before& before, const Work& work)
{
	std::vector<double> times;
	for (int run = 0; run < part_runs; ++run) {
		before(run);
		const auto start = std::chrono::steady_clock::now();
		work(run);
		times.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
	}
	std::ranges::sort(times);
	return times[times.size() / 2];
}

template<class Work>
double median_ms(const Work& work)
{
	return median_ms([](int) {}, work);
}

// What one mouse move of a drag of a key of every track does, a part at a time.
static json::object drag_parts(bench_fixture& bench, const clip_size& size)
{
	edt::data_document& document = bench.document;
	const std::size_t key = static_cast<std::size_t>(std::min(10, size.keys / 2));
	std::vector<edt::timeline_edit::key_ref> keys;
	for (std::size_t track = 0; track < static_cast<std::size_t>(size.bones) * 3; ++track) keys.push_back({ track, key });

	json::object parts;
	const json::object before = document.shown().as_object();
	json::object moved;
	parts["copy_of_the_clip_ms"] = median_ms([&](int) { moved = json::object{}; }, [&](int) { moved = before; });
	parts["move_keys_ms"] = median_ms([&](int) { moved = before; },
		[&](int) { BOOST_REQUIRE(edt::timeline_edit::move_keys(moved, keys, key_step * 0.25f)); });
	json::object other = before;
	BOOST_REQUIRE(edt::timeline_edit::move_keys(other, keys, key_step * 0.125f));
	parts["document_edit_ms"] = median_ms([&](int run) {
		BOOST_REQUIRE(document.edit([&](json::value& shown) {
			shown.as_object()["tracks"] = (run % 2 == 0 ? moved : other).at("tracks");
			return true;
		}));
	});
	parts["set_own_list_ms"] = median_ms([&](int run) {
		BOOST_REQUIRE(document.set_own_list("tracks", (run % 2 == 0 ? before : other).at("tracks").as_array()));
	});
	// One move of a drag as it was (through edit_component) and as it is, side by side: runners differ by a quarter.
	// `phase` 1 starts from the other shift: the second path's first move must differ from what the first path left.
	const auto step = [&](int phase, const auto& write_and_read) {
		return median_ms([&](int run) {
			json::object timeline = before;
			BOOST_REQUIRE(edt::timeline_edit::move_keys(timeline, keys, (run + phase) % 2 == 0 ? key_step * 0.25f : key_step * 0.125f));
			write_and_read(timeline);
		});
	};
	edt::timeline_window_model stepped;
	parts["step_through_edit_ms"] = step(0, [&](json::object& timeline) {
		BOOST_REQUIRE(document.edit([&](json::value& value) {
			value.as_object()["tracks"] = timeline.at("tracks");
			return true;
		}));
		stepped.refresh(document.shown().as_object());
	});
	parts["step_direct_ms"] = step(1, [&](json::object& timeline) {
		BOOST_REQUIRE(document.set_own_list("tracks", std::move(timeline.at("tracks").as_array())));
		stepped.refresh(document.own());
	});
	json::value shown;
	parts["document_shown_ms"] = median_ms([&](int) { shown = nullptr; }, [&](int) { shown = document.shown(); });
	edt::timeline_window_model model;
	parts["model_refresh_ms"] = median_ms([&](int) { model.refresh(shown.as_object()); });
	std::string text;
	parts["preview_serialize_ms"] = median_ms([&](int) { text = json::serialize(document.own()); });
	const std::byte* first = reinterpret_cast<const std::byte*>(text.data());
	const std::vector<std::byte> bytes(first, first + text.size());
	std::vector<res::tag> mirrors;
	for (int run = 0; run < part_runs; ++run) mirrors.emplace_back(std::format("memory://bench/{}.anim.desc", run));
	std::vector<res::res_handle<scn::timeline_desc>> held(part_runs);
	parts["preview_store_and_parse_ms"] = median_ms([&](int run) {
		BOOST_REQUIRE(bench.rs->store_sync(mirrors[run], bytes));
		held[run] = bench.rs->require_sync<scn::timeline_desc>(mirrors[run]);
	});
	BOOST_REQUIRE(held.back().is_ready());

	// Asked on every frame, of a document whose own data differs from what is saved only at its last track.
	BOOST_REQUIRE(document.reload().opened);
	document.commit_pending();
	bool sink = false;
	parts["is_dirty_of_a_clean_clip_ms"] = median_ms([&](int) { sink ^= document.is_dirty(); });
	parts["has_pending_edit_of_a_clean_clip_ms"] = median_ms([&](int) { sink ^= document.has_pending_edit(); });
	parts["window_status_ms"] = median_ms([&](int) { sink ^= edt::status_of(document).dirty; });
	BOOST_TEST(!sink);
	return parts;
}

static void measure_clip(bench_fixture& bench, const clip_size& size)
{
	bench.write_clip(size);
	edt::data_document& document = bench.document;
	edt::timeline_window_panel& panel = bench.panel;
	const int bones = size.bones;
	const int keys_per_track = size.keys;
	json::object report{ { "clip", size.name }, { "tracks", bones * 3 }, { "keys", bones * 3 * keys_per_track },
		{ "file_bytes", bench.bytes } };
	const auto timed = [](const auto& work) {
		const auto start = std::chrono::steady_clock::now();
		work();
		return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
	};
	const std::size_t heap_before = heap_bytes();
	report["open_ms"] = timed([&] {
		bench.open_clip();
		bench.frame();
	});
	ImGui::SetWindowPos(panel.get_title().c_str(), ImVec2(0.f, 0.f));
	ImGui::SetWindowSize(panel.get_title().c_str(), ImVec2(1600.f, 900.f));
	bench.frames(5);
	// For a profiler: nothing but frames at rest.
	if (const std::string rest = env_string("SNK_BENCH_REST_FRAMES"); !rest.empty()) {
		bench.frames(std::atoi(rest.c_str()));
		return;
	}
	report["collapsed_whole_clip"] = bench.measure();

	for (int bone = 0; bone < bones; ++bone) panel.model().expand_group_of(static_cast<std::size_t>(bone) * 3);
	bench.frames(5);
	report["expanded_top"] = bench.measure();

	ImGuiIO& io = ImGui::GetIO();
	const auto over = panel.lane_position(2, 0.1f);
	BOOST_REQUIRE(over.has_value());
	io.AddMousePosEvent(over->x, over->y);
	bench.frames(2);
	for (int i = 0; i < 40; ++i) {
		io.AddMouseWheelEvent(0.f, -5.f);
		bench.frame();
	}
	report["expanded_scrolled"] = bench.measure();
	for (int i = 0; i < 80; ++i) {
		io.AddMouseWheelEvent(0.f, 5.f);
		bench.frame();
	}

	// Zoomed until a key is some pixels from the next, so a drag without snapping can move.
	panel.model().zoom(8.0f, 0.0f);
	bench.frames(3);
	const std::size_t dragged = static_cast<std::size_t>(std::min(10, keys_per_track / 2));
	for (std::size_t track = 0; track < static_cast<std::size_t>(bones) * 3; ++track) panel.model().toggle({ track, dragged });
	bench.frames(3);
	const auto at = panel.key_position({ 0, dragged });
	BOOST_REQUIRE(at.has_value());
	io.AddKeyEvent(ImGuiMod_Shift, true);
	io.AddMousePosEvent(at->x, at->y);
	bench.frames(2);
	io.AddMouseButtonEvent(0, true);
	bench.frames(2);
	const float quarter_gap = panel.model().x_of(key_step) - panel.model().x_of(0.0f);
	io.AddMousePosEvent(at->x + quarter_gap * 0.5f, at->y);
	bench.frames(2);
	// The mouse moves every frame, so every frame writes the clip.
	const std::uint64_t still = document.generation();
	std::vector<double> moving;
	moving.reserve(measured_frames);
	for (int i = 0; i < measured_frames; ++i) {
		io.AddMousePosEvent(at->x + quarter_gap * (i % 2 == 0 ? 0.75f : 0.5f), at->y);
		moving.push_back(bench.frame());
	}
	std::ranges::sort(moving);
	report["dragging_a_key_of_every_track"] = json::object{ { "p50_ms", moving[moving.size() / 2] },
		{ "p95_ms", moving[moving.size() * 95 / 100] } };
	report["writes_while_dragging"] = document.generation() - still;

	io.AddMouseButtonEvent(0, false);
	double release = 0.0;
	for (int i = 0; i < 3; ++i) release = std::max(release, bench.frame());
	io.AddKeyEvent(ImGuiMod_Shift, false);
	bench.frames(2);
	report["release_worst_frame_ms"] = release;
	report["expanded_after_edit"] = bench.measure();
	report["is_dirty_ms"] = timed([&] { BOOST_TEST(document.is_dirty()); });
	report["undo_and_frame_ms"] = timed([&] {
		BOOST_REQUIRE(document.undo());
		bench.frame();
	});

	// The document as open, then with a full history: every record moves one key of every track, as a drag of them does.
	report["heap_open_bytes"] = heap_bytes() - heap_before;
	constexpr int records = 100;
	report["hundred_edits_ms"] = timed([&] {
		for (int record = 1; record <= records; ++record) {
			BOOST_REQUIRE(document.edit([record](json::value& shown) {
				for (json::value& track : shown.as_object().at("tracks").as_array()) {
					track.as_object().at("times").as_array()[1] = static_cast<double>(key_step) * (1.0 + 0.004 * record);
				}
				return true;
			}));
			document.commit_pending();
		}
	});
	report["history_records"] = document.history().size();
	report["heap_with_history_bytes"] = heap_bytes() - heap_before;
	report["drag_parts"] = drag_parts(bench, size);

	const std::string text = json::serialize(report);
	egLOG_INFO("bench", "timeline window: {}", text);
	BOOST_TEST_MESSAGE("timeline window: " << text);
	const std::string path = env_string("SNK_BENCH_JSON");
	std::ofstream(path.empty() ? "bench_timeline_window.json" : path, std::ios::binary | std::ios::app) << text << '\n';
}

BOOST_AUTO_TEST_SUITE(TimelineWindowBench, *tt::disabled())

BOOST_AUTO_TEST_CASE(Open)
{
	for (const clip_size& size : { imported_robot, one_mebibyte, whole_skeleton }) {
		BOOST_TEST_CONTEXT(size.name) {
			bench_fixture clips;
			clips.write_clip(size);
			clips.open_clip();
		}
	}
}

BOOST_FIXTURE_TEST_CASE(AnImportedClip, bench_fixture)
{
	measure_clip(*this, imported_robot);
}

BOOST_FIXTURE_TEST_CASE(AClipOfAboutOneMebibyte, bench_fixture)
{
	measure_clip(*this, one_mebibyte);
}

BOOST_FIXTURE_TEST_CASE(AClipOfAWholeSkeleton, bench_fixture)
{
	measure_clip(*this, whole_skeleton);
}

BOOST_AUTO_TEST_SUITE_END()
