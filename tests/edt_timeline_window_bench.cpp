#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "edt_data_document.h"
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

// The timeline window on a clip of a whole skeleton (#1994): 65 bones of three tracks, 300 keys each. CPU time of an ImGui
// frame of the window and of an edit of it. Disabled by default, like AnimSkeletonBench:
//
//   unit_tests --run_test=TimelineWindowBench
//
// The report goes to the log (category "bench") and to the JSON file named by SNK_BENCH_JSON (default:
// bench_timeline_window.json in the working directory). No thresholds.
namespace {

namespace tt = boost::unit_test;
namespace fs = std::filesystem;
namespace json = boost::json;

constexpr int bones = 65;
constexpr int keys_per_track = 300;
constexpr float key_step = 1.0f / 30.0f;
constexpr int measured_frames = 120;

std::string bone_clip()
{
	json::array tracks;
	const struct { const char* path; const char* type; std::vector<double> value; } channels[]{
		{ "/position", "vec3", { 0.0, 1.0, 0.0 } },
		{ "/rotation", "quat", { 1.0, 0.0, 0.0, 0.0 } },
		{ "/scale", "vec3", { 1.0, 1.0, 1.0 } },
	};
	for (int bone = 0; bone < bones; ++bone) {
		for (const auto& channel : channels) {
			json::array times;
			json::array values;
			for (int key = 0; key < keys_per_track; ++key) {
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
		{ "duration", static_cast<double>(keys_per_track) * key_step }, { "tracks", std::move(tracks) } });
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
		const std::string content = bone_clip();
		bytes = content.size();
		std::ofstream(res_root / "clip.anim.desc", std::ios::binary) << content;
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

BOOST_AUTO_TEST_SUITE(TimelineWindowBench, *tt::disabled())

BOOST_FIXTURE_TEST_CASE(AClipOfAWholeSkeleton, bench_fixture)
{
	json::object report{ { "tracks", bones * 3 }, { "keys", bones * 3 * keys_per_track }, { "file_bytes", bytes } };
	const auto timed = [](const auto& work) {
		const auto start = std::chrono::steady_clock::now();
		work();
		return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
	};
	report["open_ms"] = timed([this] {
		const edt::open_result opened = document.open(res::tag{ "res://clip.anim.desc" });
		BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);
		frame();
	});
	ImGui::SetWindowPos(panel.get_title().c_str(), ImVec2(0.f, 0.f));
	ImGui::SetWindowSize(panel.get_title().c_str(), ImVec2(1600.f, 900.f));
	frames(5);
	report["collapsed_whole_clip"] = measure();

	for (int bone = 0; bone < bones; ++bone) panel.model().expand_group_of(static_cast<std::size_t>(bone) * 3);
	frames(5);
	report["expanded_top"] = measure();

	ImGuiIO& io = ImGui::GetIO();
	const auto over = panel.lane_position(2, 0.5f);
	BOOST_REQUIRE(over.has_value());
	io.AddMousePosEvent(over->x, over->y);
	frames(2);
	for (int i = 0; i < 40; ++i) {
		io.AddMouseWheelEvent(0.f, -5.f);
		frame();
	}
	report["expanded_scrolled"] = measure();
	for (int i = 0; i < 80; ++i) {
		io.AddMouseWheelEvent(0.f, 5.f);
		frame();
	}

	// Zoomed until a key is some pixels from the next, so a drag without snapping can move.
	panel.model().zoom(8.0f, 0.0f);
	frames(3);
	constexpr std::size_t dragged = 10;
	for (std::size_t track = 0; track < static_cast<std::size_t>(bones) * 3; ++track) panel.model().toggle({ track, dragged });
	frames(3);
	const auto at = panel.key_position({ 0, dragged });
	BOOST_REQUIRE(at.has_value());
	io.AddKeyEvent(ImGuiMod_Shift, true);
	io.AddMousePosEvent(at->x, at->y);
	frames(2);
	io.AddMouseButtonEvent(0, true);
	frames(2);
	const float quarter_gap = panel.model().x_of(key_step) - panel.model().x_of(0.0f);
	io.AddMousePosEvent(at->x + quarter_gap * 0.5f, at->y);
	frames(2);
	report["dragging_a_key_of_every_track"] = measure();

	const std::uint64_t before = document.generation();
	io.AddMouseButtonEvent(0, false);
	double release = 0.0;
	for (int i = 0; i < 3; ++i) release = std::max(release, frame());
	io.AddKeyEvent(ImGuiMod_Shift, false);
	frames(2);
	report["release_worst_frame_ms"] = release;
	report["release_wrote"] = document.generation() != before;
	report["expanded_after_edit"] = measure();
	report["is_dirty_ms"] = timed([this] { BOOST_TEST(document.is_dirty()); });
	report["undo_and_frame_ms"] = timed([this] {
		BOOST_REQUIRE(document.undo());
		frame();
	});

	const std::string text = json::serialize(report);
	egLOG_INFO("bench", "timeline window: {}", text);
	BOOST_TEST_MESSAGE("timeline window: " << text);
	const char* path = std::getenv("SNK_BENCH_JSON");
	std::ofstream(path ? path : "bench_timeline_window.json", std::ios::binary) << text;
}

BOOST_AUTO_TEST_SUITE_END()
