#include <boost/test/unit_test.hpp>
#include "test_import_record.hpp"
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "edt_data_document.h"
#include "edt_timeline_edit.h"
#include "edt_timeline_window_panel.h"
#include "autosave/edt_autosave_restore.h"
#include <snk/editor/edt_editor_services.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include "edt_data_protocol.h"
#include "edt_settings.h"
#include "edt_timeline_settings.h"
#include <boost/json.hpp>
#include <chrono>
#include <imgui.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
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
		write("clip.anim.desc", k_clip);
	}

	void write(std::string_view name, std::string_view content) const
	{
		std::ofstream(res_root / std::string(name), std::ios::binary) << content;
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
	window_fixture() { start(k_clip); }
	// A second clip content needs a fixture of its own, never one inside another: they would share the ImGui context.
	explicit window_fixture(std::string_view content, std::string_view base = {})
	{
		if (!base.empty()) write("base.anim.desc", base);
		start(content);
	}

	void start(std::string_view content)
	{
		write("clip.anim.desc", content);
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

// A drag writes its list past edit_component (#1994): the file saved must be the one edit_component would have made.
BOOST_FIXTURE_TEST_CASE(SetOwnList_SavesTheSameBytesAsAnEditOfTheShownClip, clip_fixture)
{
	write("other.anim.desc", k_clip);
	edt::data_document composed = make();
	edt::data_document direct = make();
	open(composed);
	BOOST_REQUIRE(direct.open(res::tag{ "res://other.anim.desc" }).opened);
	std::mt19937 random{ 1994 };
	for (int step = 0; step < 200; ++step) {
		const std::vector<edt::timeline_edit::key_ref> keys{ { 0, random() % 3 }, { 1, 0 } };
		// Zero and far past the ends come up often: a drag that ends where it began, and one that is stopped.
		const float shift = random() % 4 == 0 ? 0.0f : static_cast<float>(static_cast<int>(random() % 121) - 60) / 30.0f;
		const auto moved_from = [&](const edt::data_document& document) {
			json::object timeline = document.shown().as_object();
			BOOST_REQUIRE(edt::timeline_edit::move_keys(timeline, keys, shift));
			return timeline;
		};
		const json::object old_way = moved_from(composed);
		const bool old_changed = composed.edit([&](json::value& shown) {
			shown.as_object()["tracks"] = old_way.at("tracks");
			return true;
		});
		const bool new_changed = direct.set_own_list("tracks", moved_from(direct).at("tracks").as_array());
		BOOST_TEST_REQUIRE(new_changed == old_changed, "step " << step);
		BOOST_TEST_REQUIRE(json::serialize(direct.own()) == json::serialize(composed.own()), "step " << step);
		BOOST_TEST_REQUIRE(direct.is_dirty() == composed.is_dirty(), "step " << step);
		if (step % 20 == 19) {
			BOOST_REQUIRE(composed.save().saved);
			BOOST_REQUIRE(direct.save().saved);
			std::ifstream a(res_root / "clip.anim.desc", std::ios::binary);
			std::ifstream b(res_root / "other.anim.desc", std::ios::binary);
			const std::string first{ std::istreambuf_iterator<char>(a), std::istreambuf_iterator<char>() };
			const std::string second{ std::istreambuf_iterator<char>(b), std::istreambuf_iterator<char>() };
			BOOST_TEST_REQUIRE(first == second, "step " << step);
		}
	}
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

BOOST_AUTO_TEST_CASE(AnImportedClip_IsNotEditedByTheMouseOrTheKeys)
{
	window_fixture imported(k_clip);
	test_util::write_import_record(imported.res_root, "robot.prefab.desc", { { "clip.anim.desc", std::string(64, 'b') } });
	BOOST_REQUIRE(imported.document.reload().opened);
	imported.frames(3);
	const std::string opened = json::serialize(imported.document.own());
	const auto from = imported.key(0, 1);
	imported.move_to(from);
	imported.button(true);
	imported.move_to({ from.x + 80.f, from.y });
	imported.button(false);
	imported.press(ImGuiKey_Delete);

	BOOST_TEST(imported.times(0).size() == 3u);
	BOOST_TEST(json::serialize(imported.document.own()) == opened);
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

BOOST_AUTO_TEST_CASE(AKeyOfATrackThatIsShortOfValues_IsSelectedWithoutReadingPastThem)
{
	window_fixture broken(R"({"__type":"timeline_desc","duration":1.0,"tracks":[
		{"target":["arm"],"component":"light_desc","path":"/power","type":"float","times":[0,1],"values":[1]},
		{"target":["arm"],"component":"light_desc","path":"/name","type":"enum","times":[0,1],"enums":["a"]}]})");
	BOOST_TEST(!broken.panel.model().usable(0));
	BOOST_TEST(!broken.panel.model().usable(1));
	broken.panel.model().select({ 0, 1 });
	broken.frames(3);
	broken.panel.model().select({ 1, 1 });
	broken.frames(3);
	const auto at = broken.panel.lane_position(0, 0.5f);
	BOOST_REQUIRE(at.has_value());
	broken.click(*at);
	broken.click(*at);
	BOOST_TEST(broken.times(0).size() == 2u);
	BOOST_TEST(!broken.panel.refusal().empty());
}

BOOST_FIXTURE_TEST_CASE(AnUndoDuringADrag_EndsTheGesture_AndKeepsTheRedo, window_fixture)
{
	const auto from = key(0, 1);
	move_to(from);
	button(true);
	move_to({ from.x + 60.f, from.y });
	BOOST_REQUIRE(document.undo());
	frames(2);
	move_to({ from.x + 90.f, from.y });
	button(false);

	BOOST_TEST(times(0)[1] == 0.5f);
	BOOST_TEST(document.next_redo_entry().has_value());
}

BOOST_FIXTURE_TEST_CASE(ABox_TakesOnlyTheKeysInView, window_fixture)
{
	panel.model().pan(panel.model().pixels_per_second() * 0.6f);
	frames(2);
	BOOST_TEST(!panel.key_position({ 0, 0 }).has_value());
	BOOST_TEST(!panel.key_position({ 0, 1 }).has_value());
	const auto from = panel.lane_position(0, 0.8f);
	BOOST_REQUIRE(from.has_value());
	move_to(*from);
	button(true);
	move_to({ 1.f, from->y + 4.f });
	move_to({ 990.f, from->y + 4.f });
	button(false);

	BOOST_TEST(panel.model().selection().size() == 1u);
	BOOST_TEST(panel.model().is_selected({ 0, 2 }));
}

BOOST_FIXTURE_TEST_CASE(AnUndo_DropsTheSelection_SoDeleteTakesNoOtherKey, window_fixture)
{
	const auto at = panel.lane_position(0, 0.2f);
	BOOST_REQUIRE(at.has_value());
	click(*at);
	click(*at);
	BOOST_REQUIRE(panel.model().is_selected({ 0, 1 }));
	BOOST_REQUIRE(document.undo());
	frames(2);
	BOOST_TEST(panel.model().selection().empty());
	press(ImGuiKey_Delete);
	BOOST_TEST(times(0).size() == 3u);
}

BOOST_AUTO_TEST_CASE(ANegativeDuration_KeepsTheCursorAndTheViewAtTheStart)
{
	edt::timeline_window_model model;
	model.refresh(json::parse(R"({"duration":-1.0,"tracks":[]})").as_object());
	model.set_cursor(1.0f);
	model.pan(100.0f);
	BOOST_TEST(model.cursor() == 0.0f);
	BOOST_TEST(model.scroll() == 0.0f);
}

BOOST_AUTO_TEST_CASE(AClipWithAParent_IsNotEditedByTheMouseOrTheKeys)
{
	window_fixture child(R"({"__type":"timeline_desc","__parent":"res://base.anim.desc"})", k_clip);
	const std::string opened = json::serialize(child.document.own());
	const auto from = child.key(0, 1);
	child.move_to(from);
	child.button(true);
	child.move_to({ from.x + 80.f, from.y });
	child.button(false);
	child.press(ImGuiKey_Delete);
	child.wait();
	const auto at = child.panel.lane_position(0, 0.7f);
	BOOST_REQUIRE(at.has_value());
	child.click(*at);
	child.click(*at);

	BOOST_TEST(child.times(0).size() == 3u);
	BOOST_TEST(json::serialize(child.document.own()) == opened);
}

BOOST_AUTO_TEST_CASE(ANewKeyOfASteppedTrack_TakesTheValueThatHoldsThere)
{
	window_fixture stepped(R"({"__type":"timeline_desc","duration":1.0,"tracks":[
		{"target":["arm"],"component":"light_desc","path":"/on","type":"bool","times":[0,0.8],"values":[1,0]}]})");
	const auto at = stepped.panel.lane_position(0, 0.4f);
	BOOST_REQUIRE(at.has_value());
	stepped.click(*at);
	stepped.click(*at);
	BOOST_REQUIRE(stepped.times(0).size() == 3u);
	BOOST_TEST(stepped.panel.model().clip().tracks[0].values[1] == 1.0f);
}

BOOST_AUTO_TEST_CASE(Delete_AcrossTracks_IsOneRecord)
{
	window_fixture two(R"({"__type":"timeline_desc","duration":1.0,"tracks":[
		{"target":["arm"],"component":"light_desc","path":"/a","type":"float","times":[0,0.5,1],"values":[1,2,3]},
		{"target":["arm"],"component":"light_desc","path":"/b","type":"float","times":[0,0.5],"values":[4,5]}]})");
	two.click(two.key(0, 1));
	two.panel.model().toggle({ 0, 2 });
	two.panel.model().toggle({ 1, 0 });
	two.press(ImGuiKey_Delete);
	BOOST_TEST(two.times(0).size() == 1u);
	BOOST_TEST(two.times(1).size() == 1u);
	BOOST_TEST(two.document.history().size() == 1u);
}

BOOST_FIXTURE_TEST_CASE(AClickOnOneOfSeveralSelectedKeys_LeavesOnlyIt, window_fixture)
{
	click(key(0, 0));
	panel.model().toggle({ 0, 2 });
	wait();
	click(key(0, 2));
	BOOST_TEST(panel.model().selection().size() == 1u);
	BOOST_TEST(panel.model().is_selected({ 0, 2 }));
}

BOOST_FIXTURE_TEST_CASE(ADraggedKey_IsInTheSavedFile, window_fixture)
{
	const auto from = key(0, 1);
	const auto to = panel.lane_position(0, 0.7f);
	BOOST_REQUIRE(to.has_value());
	move_to(from);
	button(true);
	move_to(*to);
	button(false);
	BOOST_REQUIRE(document.save().saved);

	edt::data_document again = make();
	open(again);
	BOOST_TEST(again.own().at("tracks").as_array()[0].as_object().at("times").as_array()[1].to_number<double>() == 0.7,
		boost::test_tools::tolerance(1e-3));
}

BOOST_FIXTURE_TEST_CASE(AWindowTooSmallForItsCanvas_StillDraws, window_fixture)
{
	ImGui::SetWindowSize(panel.get_title().c_str(), ImVec2(1.f, 1.f));
	frames(5);
	BOOST_TEST(document.history().size() == 0u);
}

// A report, not a limit: what a frame of a large clip costs.
BOOST_AUTO_TEST_CASE(ALargeClip_DrawsAFrame)
{
	std::string tracks;
	for (int track = 0; track < 195; ++track) {
		std::string times, values;
		for (int i = 0; i < 300; ++i) {
			times += (i ? "," : "") + std::to_string(i / 300.0);
			values += i ? ",1" : "1";
		}
		tracks += std::string(track ? "," : "") + R"({"target":["bone)" + std::to_string(track / 3) + R"("],"component":"light_desc","path":"/p)"
			+ std::to_string(track % 3) + R"(","type":"float","times":[)" + times + R"(],"values":[)" + values + "]}";
	}
	window_fixture large(R"({"__type":"timeline_desc","duration":1.0,"tracks":[)" + tracks + "]}");
	for (const auto& group : large.panel.model().groups()) large.panel.model().toggle_expanded(group.label);
	large.frames(2);
	const auto before = std::chrono::steady_clock::now();
	large.frames(10);
	const std::chrono::duration<double, std::milli> spent = std::chrono::steady_clock::now() - before;
	BOOST_TEST_MESSAGE("timeline window, 195 tracks of 300 keys: " << spent.count() / 10.0 << " ms a frame");
	BOOST_TEST(large.panel.model().clip().tracks.size() == 195u);
}

BOOST_AUTO_TEST_CASE(ADoubleClickOnAClipOfNegativeDuration_AddsNothing)
{
	window_fixture broken(R"({"__type":"timeline_desc","duration":-1.0,"tracks":[
		{"target":["arm"],"component":"light_desc","path":"/power","type":"float","times":[0],"values":[1]}]})");
	const auto at = broken.panel.lane_position(0, 0.5f);
	BOOST_REQUIRE(at.has_value());
	broken.click(*at);
	broken.click(*at);
	BOOST_TEST(broken.times(0).size() == 1u);
	BOOST_TEST(broken.document.history().size() == 0u);
}

BOOST_FIXTURE_TEST_CASE(AnUndoBeforeTheDragMoves_EndsTheGesture, window_fixture)
{
	BOOST_REQUIRE(document.edit([](json::value& shown) {
		shown.as_object()["duration"] = 2.0;
		return true;
	}));
	document.commit_pending();
	frames(2);
	const auto from = key(0, 1);
	move_to(from);
	button(true);
	BOOST_REQUIRE(document.undo());
	frames(2);
	move_to({ from.x + 60.f, from.y });
	button(false);

	BOOST_TEST(times(0)[1] == 0.5f);
	BOOST_TEST(document.next_redo_entry().has_value());
}

BOOST_FIXTURE_TEST_CASE(AReloadDuringADrag_KeepsTheFileAsRead, window_fixture)
{
	const auto from = key(0, 1);
	move_to(from);
	button(true);
	move_to({ from.x + 60.f, from.y });
	BOOST_REQUIRE(document.reload().opened);
	frames(2);
	move_to({ from.x + 90.f, from.y });
	button(false);

	BOOST_TEST(times(0)[1] == 0.5f);
	BOOST_TEST(!document.is_dirty());
}

BOOST_FIXTURE_TEST_CASE(AnOutsideEditDuringADrag_IsNotOverwritten, window_fixture)
{
	const auto from = key(0, 1);
	move_to(from);
	button(true);
	move_to({ from.x + 60.f, from.y });
	json::object outside = document.own();
	outside["duration"] = 3.0;
	outside["tracks"].as_array()[0].as_object()["times"] = json::array{ 0.0, 0.25, 1.0 };
	BOOST_REQUIRE(document.restore_own(outside));
	frames(2);
	move_to({ from.x + 90.f, from.y });
	button(false);

	BOOST_TEST(times(0)[1] == 0.25f);
	BOOST_TEST(panel.model().selection().empty());
	BOOST_TEST(!panel.model().selected_track().has_value());
}

BOOST_AUTO_TEST_CASE(ABox_KeepsTheRowsThatScrolledUnderIt)
{
	std::string tracks;
	for (int i = 0; i < 60; ++i) {
		tracks += std::string(i ? "," : "") + R"({"target":["arm"],"component":"light_desc","path":"/p)" + std::to_string(i)
			+ R"(","type":"float","times":[0.5],"values":[1]})";
	}
	window_fixture tall(R"({"__type":"timeline_desc","duration":1.0,"tracks":[)" + tracks + "]}");
	const auto from = tall.panel.lane_position(0, 0.3f);
	BOOST_REQUIRE(from.has_value());
	tall.move_to(*from);
	tall.button(true);
	for (int i = 0; i < 6; ++i) {
		ImGui::GetIO().AddMouseWheelEvent(0.f, -5.f);
		tall.frames(2);
	}
	const auto to = tall.panel.ruler_position(0.7f);
	BOOST_REQUIRE(to.has_value());
	tall.move_to({ to->x, 560.f });
	tall.button(false);

	BOOST_TEST(!tall.panel.key_position({ 0, 0 }).has_value());
	BOOST_TEST(tall.panel.model().is_selected({ 0, 0 }));
	BOOST_TEST(tall.panel.model().selection().size() > 20u);
}

BOOST_AUTO_TEST_CASE(ABox_DraggedBelowTheWindow_TakesOnlyRowsOnScreen)
{
	std::string tracks;
	for (int i = 0; i < 60; ++i) {
		tracks += std::string(i ? "," : "") + R"({"target":["arm"],"component":"light_desc","path":"/p)" + std::to_string(i)
			+ R"(","type":"float","times":[0.5],"values":[1]})";
	}
	window_fixture tall(R"({"__type":"timeline_desc","duration":1.0,"tracks":[)" + tracks + "]}");
	const auto from = tall.panel.lane_position(0, 0.3f);
	const auto to = tall.panel.ruler_position(0.7f);
	BOOST_REQUIRE(from.has_value());
	BOOST_REQUIRE(to.has_value());
	tall.move_to(*from);
	tall.button(true);
	tall.move_to({ to->x, 5000.f });
	tall.button(false);

	BOOST_TEST(!tall.panel.model().selection().empty());
	BOOST_TEST(!tall.panel.model().is_selected({ 59, 0 }));
	for (const auto& key : tall.panel.model().selection()) {
		BOOST_TEST(tall.panel.key_position(key).has_value());
	}
}

BOOST_FIXTURE_TEST_CASE(TheSnapStep_IsSharedByTheWindows, window_fixture)
{
	float step = 1.0f / 24.0f;
	const edt::timeline_window_panel::snap_port port{ [&step] { return step; }, [&step](float value) {
		step = value;
		return std::string{};
	} };
	panel.set_snap_port(port);
	edt::timeline_window_panel other{ document, services, edt::document_id{ 2 } };
	other.set_snap_port(port);
	const auto draw_both = [&] {
		ImGui::NewFrame();
		panel.render();
		other.render();
		ImGui::EndFrame();
	};
	draw_both();
	draw_both();
	BOOST_TEST(panel.model().snap() == 1.0f / 24.0f);
	BOOST_TEST(other.model().snap() == 1.0f / 24.0f);
	step = 0.0f;
	draw_both();
	BOOST_TEST(panel.model().snap() == 0.0f);
	BOOST_TEST(other.model().snap() == 0.0f);
}

BOOST_AUTO_TEST_CASE(TheSnapStep_IsStoredForThePerson)
{
	struct settings_env : test_util::ram_res_env
	{
		test_util::temp_dir dir{ "edt_timeline_settings" };
		~settings_env() { rs.reset(); }
	} env;
	const fs::path data = env.dir.path() / "data";
	BOOST_REQUIRE(fs::create_directories(data));
	BOOST_REQUIRE(edt::register_data_protocol(*env.rs, data, env.dir.path() / "user"));
	BOOST_TEST((edt::load_timeline_settings(*env.rs) == edt::timeline_settings{}));
	BOOST_REQUIRE(edt::save_timeline_settings(*env.rs, { 1.0f / 60.0f }));
	BOOST_TEST(edt::load_timeline_settings(*env.rs).snap == 1.0f / 60.0f);
	BOOST_REQUIRE(edt::write_setting(*env.rs, "timeline.json", "{ not json"));
	BOOST_TEST((edt::load_timeline_settings(*env.rs) == edt::timeline_settings{}));
}

// The draft an autosave keeps of an edited clip comes back into the file opened again, and into its window.
BOOST_FIXTURE_TEST_CASE(AnAutosavedDraft_IsShownByTheWindowOfTheClip, window_fixture)
{
	std::vector<std::byte> draft;
	{
		edt::data_document edited = make();
		open(edited);
		BOOST_REQUIRE(edited.edit([](json::value& shown) {
			shown.as_object()["duration"] = 2.0;
			return true;
		}));
		draft = edited.autosave_capture().bytes;
	}
	BOOST_TEST(edt::restore_data_bytes(document, draft, document.disk_version()) == "");
	frames(2);
	BOOST_TEST(panel.model().clip().duration == 2.0f);
	BOOST_TEST(document.is_dirty());
}

BOOST_FIXTURE_TEST_CASE(AnEvent_IsAddedByADoubleClick_Dragged_AndDeleted_EachOneRecord, window_fixture)
{
	const auto at = panel.events_lane_position(0.4f);
	BOOST_REQUIRE(at.has_value());
	click(*at);
	click(*at);
	BOOST_REQUIRE(panel.model().clip().events.size() == 1u);
	BOOST_TEST(panel.model().selected_event().has_value());
	BOOST_TEST(document.history().size() == 1u);

	wait();
	const auto mark = panel.event_position(0);
	const auto to = panel.events_lane_position(0.8f);
	BOOST_REQUIRE(mark.has_value());
	BOOST_REQUIRE(to.has_value());
	move_to(*mark);
	button(true);
	move_to(*to);
	button(false);
	BOOST_TEST(panel.model().clip().events[0].time == 0.8f, boost::test_tools::tolerance(1e-3f));
	BOOST_TEST(document.history().size() == 2u);

	press(ImGuiKey_Delete);
	BOOST_TEST(panel.model().clip().events.empty());
	BOOST_TEST(document.history().size() == 3u);
}

BOOST_FIXTURE_TEST_CASE(CopiedKeys_ArePastedAtTheCursor_AndCutIsOneRecord, window_fixture)
{
	const auto chord = [this](ImGuiKey pressed) {
		ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, true);
		press(pressed);
		ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, false);
		frames(2);
	};
	click(key(0, 1));
	chord(ImGuiKey_C);
	BOOST_TEST(document.history().size() == 0u);
	panel.model().set_cursor(0.75f);
	chord(ImGuiKey_V);
	BOOST_REQUIRE(times(0).size() == 4u);
	BOOST_TEST(times(0)[2] == 0.75f);
	BOOST_TEST(panel.model().is_selected({ 0, 2 }));
	BOOST_TEST(panel.model().selection().size() == 1u);
	BOOST_TEST(document.history().size() == 1u);

	chord(ImGuiKey_X);
	BOOST_TEST(times(0).size() == 3u);
	BOOST_TEST(document.history().size() == 2u);

	// Past the end: refused, and the plan says how long the clip has to be.
	panel.model().set_cursor(1.0f);
	panel.model().select({ 0, 0 });
	panel.model().toggle({ 0, 2 });
	const edt::timeline_clipboard two = panel.model().copy_selected();
	const auto plan = panel.model().plan_paste(two, 1.0f);
	BOOST_TEST(!plan.refused.empty());
	BOOST_REQUIRE(plan.needs_duration.has_value());
	BOOST_TEST(*plan.needs_duration == 2.0f);
}

BOOST_FIXTURE_TEST_CASE(ADraggedBezierHandle_IsOneRecord, window_fixture)
{
	BOOST_REQUIRE(document.edit([](json::value& shown) {
		json::object& timeline = shown.as_object();
		return static_cast<bool>(edt::timeline_edit::set_interp(timeline, 0, 1,
			json::object{ { "bezier", json::array{ 0.25, 0.25, 0.75, 0.75 } } }));
	}));
	document.commit_pending();
	frames(2);
	panel.model().select({ 0, 1 });
	frames(3);
	const std::size_t records = document.history().size();
	const auto handle = panel.bezier_handle_position(0);
	BOOST_REQUIRE(handle.has_value());
	move_to(*handle);
	button(true);
	move_to({ handle->x + 20.f, handle->y - 10.f });
	move_to({ handle->x + 30.f, handle->y - 20.f });
	button(false);
	document.commit_pending();

	const scn::timeline_interp moved = scn::interp_of(panel.model().clip().tracks[0], 1);
	BOOST_TEST((moved.kind == scn::timeline_interp_kind::bezier));
	BOOST_TEST(moved.bezier[0] > 0.3f);
	BOOST_TEST(moved.bezier[1] > 0.3f);
	BOOST_TEST(document.history().size() == records + 1);
}

BOOST_FIXTURE_TEST_CASE(TextTypedForAnEvent_GoesToThatEvent_WhateverIsClickedNext, window_fixture)
{
	BOOST_REQUIRE(document.edit([](json::value& shown) {
		json::object& timeline = shown.as_object();
		return edt::timeline_edit::add_event(timeline, 0.2f, "first", json::value())
			&& edt::timeline_edit::add_event(timeline, 0.8f, "second", json::value());
	}));
	document.commit_pending();
	frames(2);
	const auto type_into_the_name = [this](std::size_t event, const char* text) {
		click(*panel.event_position(event));
		wait();
		const auto field = panel.event_field_position(0);
		BOOST_REQUIRE(field.has_value());
		click(*field);
		ImGui::GetIO().AddInputCharactersUTF8(text);
		frames(2);
	};

	type_into_the_name(0, "x");
	BOOST_TEST(panel.has_typed_text());
	click(*panel.event_position(1));
	wait();
	BOOST_TEST(!panel.has_typed_text());
	BOOST_TEST(panel.model().clip().events[0].name != "first");
	BOOST_TEST(panel.model().clip().events[1].name == "second");

	type_into_the_name(1, "y");
	click(key(0, 1));
	BOOST_TEST(panel.model().clip().events[1].name != "second");
}

BOOST_FIXTURE_TEST_CASE(DataThatDoesNotParse_StaysTyped_WhileTheEventIsSelected, window_fixture)
{
	const auto at = panel.events_lane_position(0.4f);
	BOOST_REQUIRE(at.has_value());
	click(*at);
	click(*at);
	wait();
	const auto field = panel.event_field_position(1);
	BOOST_REQUIRE(field.has_value());
	click(*field);
	ImGui::GetIO().AddInputCharactersUTF8("{ nope");
	frames(2);
	const auto mark = panel.event_position(0);
	const auto to = panel.events_lane_position(0.7f);
	move_to(*mark);
	button(true);
	move_to(*to);
	button(false);
	BOOST_TEST(panel.model().clip().events[0].time == 0.7f, boost::test_tools::tolerance(1e-3f));
	BOOST_TEST(panel.event_data_text() == "{ nope");

	// An outside edit of the clip: the text goes with its event, and blocks nobody.
	json::object outside = document.own();
	outside["duration"] = 3.0;
	BOOST_REQUIRE(document.restore_own(outside));
	frames(3);
	BOOST_TEST(panel.model().selected_event().has_value());
	BOOST_TEST(panel.event_data_text() == "{ nope");
	BOOST_TEST(!panel.has_typed_text());
}

BOOST_FIXTURE_TEST_CASE(EscapeDuringABezierDrag_PutsItBack_AndKeepsTheSelection, window_fixture)
{
	BOOST_REQUIRE(document.edit([](json::value& shown) {
		json::object& timeline = shown.as_object();
		return static_cast<bool>(edt::timeline_edit::set_interp(timeline, 0, 1,
			json::object{ { "bezier", json::array{ 0.25, 0.25, 0.75, 0.75 } } }));
	}));
	document.commit_pending();
	frames(2);
	panel.model().select({ 0, 1 });
	frames(3);
	const auto handle = panel.bezier_handle_position(0);
	BOOST_REQUIRE(handle.has_value());
	move_to(*handle);
	button(true);
	move_to({ handle->x + 30.f, handle->y - 20.f });
	press(ImGuiKey_Escape);
	button(false);

	BOOST_TEST(scn::interp_of(panel.model().clip().tracks[0], 1).bezier[0] == 0.25f);
	BOOST_TEST(panel.model().is_selected({ 0, 1 }));
}

BOOST_FIXTURE_TEST_CASE(AnOutsideEditDuringABezierDrag_IsNotOverwrittenByALaterEscape, window_fixture)
{
	BOOST_REQUIRE(document.edit([](json::value& shown) {
		json::object& timeline = shown.as_object();
		return static_cast<bool>(edt::timeline_edit::set_interp(timeline, 0, 1,
			json::object{ { "bezier", json::array{ 0.25, 0.25, 0.75, 0.75 } } }));
	}));
	document.commit_pending();
	frames(2);
	panel.model().select({ 0, 1 });
	frames(3);
	const auto handle = panel.bezier_handle_position(0);
	BOOST_REQUIRE(handle.has_value());
	move_to(*handle);
	button(true);
	move_to({ handle->x + 30.f, handle->y - 20.f });
	json::object outside = document.own();
	outside["duration"] = 3.0;
	BOOST_REQUIRE(document.restore_own(outside));
	frames(2);
	button(false);
	press(ImGuiKey_Escape);

	BOOST_TEST((document.own() == outside));
}

// A search hides the other tracks, and what it hides is not selected, so Delete leaves it alone.
BOOST_FIXTURE_TEST_CASE(ASearch_ShowsOnlyItsTracks_AndDeleteLeavesTheHiddenOnes, window_fixture)
{
	click(key(0, 1));
	wait();
	panel.set_search("POWER");
	frames(3);
	BOOST_TEST(!panel.key_position({ 0, 1 }).has_value());
	BOOST_TEST(panel.key_position({ 1, 0 }).has_value());
	BOOST_TEST(panel.model().selection().empty());
	press(ImGuiKey_Delete);
	BOOST_TEST(times(0).size() == 3u);
	panel.set_search("");
	frames(3);
	BOOST_TEST(panel.key_position({ 0, 1 }).has_value());
}

BOOST_FIXTURE_TEST_CASE(DraggingAColumnEdge_ChangesItsWidth_AndStoresItOnce, window_fixture)
{
	edt::timeline_settings stored;
	int stores = 0;
	panel.set_size_port({ [&stored] { return stored; }, [&](const edt::timeline_settings& sizes) {
		stored = sizes;
		++stores;
		return std::string{};
	} });
	frames(3);
	const auto drag = [this](edt::timeline_window_panel::point from, float by) {
		move_to(from);
		button(true);
		move_to({ from.x + by, from.y });
		button(false);
		frames(3);
	};
	const float lane = panel.lane_position(0, 0.0f)->x;
	drag(*panel.names_edge_position(), 40.0f);
	BOOST_TEST(stored.names_width == 220.0f, boost::test_tools::tolerance(0.01f));
	BOOST_TEST(panel.lane_position(0, 0.0f)->x > lane + 30.0f);
	drag(*panel.panel_edge_position(), -30.0f);
	BOOST_TEST(stored.panel_width == 270.0f, boost::test_tools::tolerance(0.01f));
	BOOST_TEST(stores == 2);
}

// #2152: in a window too narrow for the panel beside the tracks it lies under them.
BOOST_FIXTURE_TEST_CASE(UnderTheTracks_ABezierKeyIsInViewAtTheFirstSize_AndTheEdgeIsDraggedAndStored, window_fixture)
{
	edt::timeline_settings stored;
	int stores = 0;
	panel.set_size_port({ [&stored] { return stored; }, [&](const edt::timeline_settings& sizes) {
		stored = sizes;
		++stores;
		return std::string{};
	} });
	ImGui::GetIO().DisplaySize = ImVec2(1000.f, 900.f);
	ImGui::SetWindowSize(panel.get_title().c_str(), ImVec2(560.f, 720.f));
	BOOST_REQUIRE(document.edit([](json::value& shown) {
		json::object& timeline = shown.as_object();
		return static_cast<bool>(edt::timeline_edit::set_interp(timeline, 0, 0,
			json::object{ { "bezier", json::array{ 0.25, 0.25, 0.75, 0.75 } } }));
	}));
	frames(3);
	click(key(0, 0));
	frames(3);
	BOOST_REQUIRE(panel.bezier_handle_position(1).has_value());
	BOOST_TEST(panel.key_panel_hidden() == 0.0f);

	const auto edge = *panel.panel_edge_position();
	move_to(edge);
	button(true);
	move_to({ edge.x, edge.y + 60.0f });
	button(false);
	frames(3);
	BOOST_TEST(stored.panel_height == 280.0f, boost::test_tools::tolerance(0.01f));
	BOOST_TEST(stores == 1);
	BOOST_TEST(panel.panel_edge_position()->y > edge.y + 50.0f);
	BOOST_TEST(panel.key_panel_hidden() > 0.0f);
}

// #1476: what the window edits is what the file holds, read back.
BOOST_FIXTURE_TEST_CASE(ADraggedBezierHandle_IsInTheSavedFile, window_fixture)
{
	BOOST_REQUIRE(document.edit([](json::value& shown) {
		json::object& timeline = shown.as_object();
		return static_cast<bool>(edt::timeline_edit::set_interp(timeline, 0, 1,
			json::object{ { "bezier", json::array{ 0.25, 0.25, 0.75, 0.75 } } }));
	}));
	document.commit_pending();
	frames(2);
	panel.model().select({ 0, 1 });
	frames(3);
	const auto handle = panel.bezier_handle_position(0);
	BOOST_REQUIRE(handle.has_value());
	move_to(*handle);
	button(true);
	move_to({ handle->x + 30.f, handle->y - 20.f });
	button(false);
	document.commit_pending();
	const scn::timeline_interp dragged = scn::interp_of(panel.model().clip().tracks[0], 1);
	BOOST_REQUIRE(document.save().saved);

	edt::data_document again = make();
	open(again);
	BOOST_TEST((again.own() == document.own()));
	edt::timeline_window_model reread;
	reread.refresh(again.own());
	const scn::timeline_interp saved = scn::interp_of(reread.clip().tracks[0], 1);
	BOOST_TEST((saved.kind == scn::timeline_interp_kind::bezier));
	BOOST_TEST(saved.bezier[0] == dragged.bezier[0], boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(saved.bezier[1] == dragged.bezier[1], boost::test_tools::tolerance(1e-5f));
}

BOOST_FIXTURE_TEST_CASE(AnEventAddedAndDraggedInTheWindow_IsInTheSavedFile, window_fixture)
{
	const auto at = panel.events_lane_position(0.4f);
	BOOST_REQUIRE(at.has_value());
	click(*at);
	click(*at);
	wait();
	const auto mark = panel.event_position(0);
	const auto to = panel.events_lane_position(0.8f);
	BOOST_REQUIRE(mark.has_value());
	BOOST_REQUIRE(to.has_value());
	move_to(*mark);
	button(true);
	move_to(*to);
	button(false);
	BOOST_REQUIRE(document.save().saved);

	edt::data_document again = make();
	open(again);
	const json::array& events = again.own().at("events").as_array();
	BOOST_REQUIRE_EQUAL(events.size(), 1u);
	BOOST_TEST(events[0].at("time").to_number<double>() == 0.8, boost::test_tools::tolerance(1e-3));
}

BOOST_AUTO_TEST_SUITE_END()
