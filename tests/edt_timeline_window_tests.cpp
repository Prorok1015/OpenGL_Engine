#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "edt_data_document.h"
#include "edt_timeline_window_panel.h"
#include "autosave/edt_autosave_restore.h"
#include <snk/editor/edt_editor_services.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include <boost/json.hpp>
#include <imgui.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// The window of a .anim.desc (#1989): what a person does with the mouse and the keys, as frames of ImGui.
namespace {

namespace fs = std::filesystem;
namespace json = boost::json;

constexpr const char* k_clip = R"({
	"__type": "timeline_desc",
	"duration": 1.0,
	"tracks": [
		{ "target": ["arm"], "component": "transform_desc", "path": "/position", "type": "vec3", "times": [0.0, 0.5, 1.0],
			"values": [0,0,0, 1,0,0, 2,0,0] },
		{ "target": [], "component": "light_desc", "path": "/power", "type": "float", "times": [0.25], "values": [4] }
	]
})";

struct clip_fixture : test_util::scene_env
{
	clip_fixture()
	{
		fs::create_directories(res_root);
		rs->unregistrate_resolver(res::tag::default_protocol());
		rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ res_root },
			res::mount_access::read_write, res::write_policy::allow_all());
		services.base_descs = descs.get();
		services.base_resources = rs.get();
		std::ofstream(res_root / "clip.anim.desc", std::ios::binary) << k_clip;
	}

	~clip_fixture() { rs->unregistrate_resolver(res::tag::default_protocol()); }

	edt::desc_file_layout layout()
	{
		edt::desc_file_layout out;
		out.top_layer = [this] { return res_root; };
		out.layers = [this] { return std::vector<fs::path>{ res_root }; };
		out.open_level_files = [] { return std::vector<std::string>{}; };
		return out;
	}

	edt::data_document make() { return edt::data_document(services, layout()); }

	void open(edt::data_document& document)
	{
		const edt::open_result opened = document.open(res::tag{ "res://clip.anim.desc" });
		BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);
	}

	test_util::temp_dir dir{ "edt_timeline_window" };
	const fs::path res_root = dir.path() / "res";
	edt::editor_services services;
};

struct window_fixture : clip_fixture
{
	window_fixture()
	{
		open(document);
		context = ImGui::CreateContext();
		ImGuiIO& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.DisplaySize = ImVec2(1000.f, 600.f);
		unsigned char* pixels = nullptr;
		int width = 0, height = 0;
		io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
		frame();
		ImGui::SetWindowPos(panel.get_title().c_str(), ImVec2(0.f, 0.f));
		ImGui::SetWindowSize(panel.get_title().c_str(), ImVec2(1000.f, 600.f));
		panel.model().toggle_expanded("arm");
		panel.model().toggle_expanded("(owner)");
		frames(3);
	}

	~window_fixture() { ImGui::DestroyContext(context); }

	void frame()
	{
		ImGui::NewFrame();
		panel.render();
		ImGui::EndFrame();
	}

	void frames(int count)
	{
		for (int i = 0; i < count; ++i) frame();
	}

	void move_to(edt::timeline_window_panel::point at)
	{
		ImGui::GetIO().AddMousePosEvent(at.x, at.y);
		frames(2);
	}

	void button(bool down)
	{
		ImGui::GetIO().AddMouseButtonEvent(0, down);
		frames(2);
	}

	void click(edt::timeline_window_panel::point at)
	{
		move_to(at);
		button(true);
		button(false);
	}

	void press(ImGuiKey key)
	{
		ImGui::GetIO().AddKeyEvent(key, true);
		frames(2);
		ImGui::GetIO().AddKeyEvent(key, false);
		frames(2);
	}

	// Past the double-click time, so the next click is a single one.
	void wait() { frames(40); }

	edt::timeline_window_panel::point key(std::size_t track, std::size_t index)
	{
		const auto at = panel.key_position({ track, index });
		BOOST_REQUIRE(at.has_value());
		return *at;
	}

	const std::vector<float>& times(std::size_t track) { return panel.model().clip().tracks[track].times; }

	edt::data_document document = make();
	edt::timeline_window_panel panel{ document, services, edt::document_id{ 1 } };
	ImGuiContext* context = nullptr;
};

}

BOOST_AUTO_TEST_SUITE(EdtTimelineWindowTests)

BOOST_FIXTURE_TEST_CASE(DraggingAKey_MovesItOnTheSnapStep_AsOneRecord, window_fixture)
{
	const std::string opened = json::serialize(document.own());
	const auto from = key(0, 1);
	const auto to = panel.lane_position(0, 0.7f);
	BOOST_REQUIRE(to.has_value());

	move_to(from);
	button(true);
	move_to({ (from.x + to->x) * 0.5f, from.y });
	move_to(*to);
	button(false);

	BOOST_TEST(times(0)[1] == 0.7f, boost::test_tools::tolerance(1e-3f));
	BOOST_TEST(document.history().size() == 1u);
	BOOST_REQUIRE(document.undo());
	BOOST_TEST(json::serialize(document.own()) == opened);
}

BOOST_FIXTURE_TEST_CASE(EscapeDuringADrag_PutsTheKeysBack_WithoutARecord, window_fixture)
{
	const auto from = key(0, 1);
	move_to(from);
	button(true);
	move_to({ from.x + 80.f, from.y });
	BOOST_TEST(times(0)[1] > 0.5f);
	press(ImGuiKey_Escape);
	move_to({ from.x + 120.f, from.y });
	button(false);

	BOOST_TEST(times(0)[1] == 0.5f);
	BOOST_TEST(document.history().size() == 0u);
	BOOST_TEST(!document.is_dirty());
}

BOOST_FIXTURE_TEST_CASE(DoubleClickOnATrack_AddsAKeyWithTheValueOfTheCurve, window_fixture)
{
	const auto at = panel.lane_position(0, 0.7f);
	BOOST_REQUIRE(at.has_value());
	click(*at);
	click(*at);

	BOOST_REQUIRE(times(0).size() == 4u);
	BOOST_TEST(times(0)[2] == 0.7f, boost::test_tools::tolerance(1e-3f));
	BOOST_TEST(panel.model().clip().tracks[0].values[6] == 1.4f, boost::test_tools::tolerance(1e-3f));
	BOOST_TEST(panel.model().is_selected({ 0, 2 }));
	BOOST_TEST(document.history().size() == 1u);
}

BOOST_FIXTURE_TEST_CASE(DoubleClickNextToAKey_SelectsItAndAddsNone, window_fixture)
{
	auto at = key(0, 1);
	at.x += 3.f;
	click(at);
	click(at);

	BOOST_TEST(times(0).size() == 3u);
	BOOST_TEST(panel.model().is_selected({ 0, 1 }));
	BOOST_TEST(document.history().size() == 0u);
}

BOOST_FIXTURE_TEST_CASE(Delete_OfEveryKeyOfATrack_IsRefusedWhole, window_fixture)
{
	click(key(0, 0));
	panel.model().toggle({ 1, 0 });
	press(ImGuiKey_Delete);

	BOOST_TEST(times(0).size() == 3u);
	BOOST_TEST(times(1).size() == 1u);
	BOOST_TEST(!panel.refusal().empty());
	BOOST_TEST(document.history().size() == 0u);
}

BOOST_FIXTURE_TEST_CASE(Delete_OfSeveralKeys_IsOneRecord, window_fixture)
{
	click(key(0, 0));
	panel.model().toggle({ 0, 2 });
	press(ImGuiKey_Delete);

	BOOST_REQUIRE(times(0).size() == 1u);
	BOOST_TEST(times(0)[0] == 0.5f);
	BOOST_TEST(document.history().size() == 1u);
	BOOST_TEST(panel.model().selection().empty());
}

BOOST_FIXTURE_TEST_CASE(TheRulerAndTheKeys_MoveTheCursor, window_fixture)
{
	const auto at = panel.ruler_position(0.5f);
	BOOST_REQUIRE(at.has_value());
	click(*at);
	BOOST_TEST(panel.model().cursor() == 0.5f, boost::test_tools::tolerance(1e-3f));
	press(ImGuiKey_RightArrow);
	BOOST_TEST(panel.model().cursor() == 0.5f + 1.0f / 30.0f, boost::test_tools::tolerance(1e-3f));
	press(ImGuiKey_End);
	BOOST_TEST(panel.model().cursor() == 1.0f);
	BOOST_TEST(document.history().size() == 0u);
}

// The draft an autosave keeps of an edited clip comes back into the file opened again.
BOOST_FIXTURE_TEST_CASE(AnAutosavedDraft_IsRestoredIntoTheClip, clip_fixture)
{
	std::vector<std::byte> draft;
	std::string edited;
	{
		edt::data_document document = make();
		open(document);
		BOOST_REQUIRE(document.edit([](json::value& shown) {
			shown.as_object()["duration"] = 2.0;
			return true;
		}));
		edited = json::serialize(document.own());
		draft = document.autosave_capture().bytes;
	}
	edt::data_document document = make();
	open(document);
	BOOST_TEST(edt::restore_data_bytes(document, draft, document.disk_version()) == "");
	BOOST_TEST(json::serialize(document.own()) == edited);
	BOOST_TEST(document.is_dirty());
}

BOOST_AUTO_TEST_SUITE_END()
