#define BOOST_TEST_DYN_LINK
#include <boost/test/unit_test.hpp>
#include "search/edt_reveal_highlight.h"
#include "search/edt_search_popup.h"
#include <snk/gui/gui_theme.h>
#include <imgui.h>
#include <string>
#include <vector>

// The search field and the frame round the field it went to (#1511).

BOOST_TEST_DONT_PRINT_LOG_VALUE(edt::search_kind)

namespace {

struct imgui_frames
{
	ImGuiContext* context = ImGui::CreateContext();

	imgui_frames()
	{
		ImGuiIO& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.DisplaySize = ImVec2(800.f, 600.f);
		unsigned char* pixels = nullptr;
		int width = 0, height = 0;
		io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
	}
	~imgui_frames() { ImGui::DestroyContext(context); }

	template <class Body>
	void frame(Body&& body, float delta = 1.f / 60.f)
	{
		ImGui::GetIO().DeltaTime = delta;
		ImGui::NewFrame();
		body();
		ImGui::EndFrame();
	}
};

edt::search_result result_of(std::string id, std::string title, edt::search_kind kind, std::vector<std::string> path = {})
{
	edt::search_result result;
	result.id = std::move(id);
	result.title = std::move(title);
	result.kind = kind;
	result.path = std::move(path);
	return result;
}

edt::search_hit hit_of(edt::search_result result)
{
	edt::search_hit hit;
	hit.source = "test";
	hit.result = std::move(result);
	return hit;
}

struct popup_fixture
{
	edt::search_index index;
	gui::theme_semantic_colors colors;
	std::vector<std::string> ran;
	bool run_succeeds = true;
	edt::search_popup popup{ edt::search_popup::ports{ .index = index,
		.colors = [this]() -> const gui::theme_semantic_colors& { return colors; },
		.run_command = [this](const std::string& id) { ran.push_back(id); return run_succeeds; } } };
};

}

BOOST_AUTO_TEST_SUITE(EdtSearchPopupTests)

BOOST_AUTO_TEST_CASE(GroupByKind_PutsCommandsFirstAndNoticesLast_KeepingTheOrderInsideAKind)
{
	using edt::search_kind;
	const auto grouped = edt::search_popup::group_by_kind({
		hit_of(result_of("n", "off", search_kind::notice)), hit_of(result_of("a1", "A1", search_kind::asset)),
		hit_of(result_of("c1", "C1", search_kind::command)), hit_of(result_of("a2", "A2", search_kind::asset)),
		hit_of(result_of("p1", "P1", search_kind::panel)), hit_of(result_of("c2", "C2", search_kind::command)) });
	std::vector<std::string> ids;
	for (const edt::search_hit& hit : grouped) ids.push_back(hit.result.id);
	BOOST_TEST((ids == std::vector<std::string>{ "c1", "c2", "p1", "a1", "a2", "n" }));
}

BOOST_AUTO_TEST_CASE(ChoosingACommand_RunsItThroughTheRegistry_AndAFailureSaysWhichResult)
{
	popup_fixture fixture;
	edt::search_result command = result_of("c", "Save", edt::search_kind::command);
	command.command = "file.save_level";
	BOOST_TEST(fixture.popup.choose(hit_of(command)));
	BOOST_TEST((fixture.ran == std::vector<std::string>{ "file.save_level" }));

	fixture.run_succeeds = false;
	BOOST_TEST(!fixture.popup.choose(hit_of(command)));
	BOOST_TEST(fixture.popup.message() == "Could not go to \"Save\"");
}

BOOST_AUTO_TEST_CASE(ChoosingAResult_CallsItsReveal_AndOneWithNothingToShowIsRefused)
{
	popup_fixture fixture;
	int revealed = 0;
	edt::search_result asset = result_of("a", "rock.png", edt::search_kind::asset);
	asset.reveal = [&revealed] { ++revealed; return true; };
	BOOST_TEST(fixture.popup.choose(hit_of(asset)));
	BOOST_TEST(revealed == 1);

	asset.reveal = [] { return false; };
	BOOST_TEST(!fixture.popup.choose(hit_of(asset)));
	asset.reveal = {};
	BOOST_TEST(!fixture.popup.choose(hit_of(asset)));
	BOOST_TEST(fixture.ran.empty());
}

BOOST_AUTO_TEST_CASE(TheSelection_SkipsNoticesAndResultsWithNothingToShow_AndWraps)
{
	popup_fixture fixture;
	auto source = fixture.index.add_source({ .name = "Things", .revision = [] { return std::uint64_t{ 1 }; },
		.collect = [](const edt::search_emit& emit) {
			edt::search_result asset = result_of("1", "alpha one", edt::search_kind::asset);
			asset.reveal = [] { return true; };
			edt::search_result command = result_of("2", "alpha two", edt::search_kind::command);
			command.command = "alpha.two";
			edt::search_result field = result_of("3", "alpha field", edt::search_kind::field);
			emit(std::move(asset));
			emit(std::move(command));
			emit(std::move(field));
		}, .unavailable = {} });
	auto off = fixture.index.add_source({ .name = "Off", .revision = [] { return std::uint64_t{ 1 }; },
		.collect = [](const edt::search_emit&) {}, .unavailable = [] { return std::string("not ready"); } });
	fixture.popup.set_text("alpha");
	BOOST_TEST_REQUIRE(fixture.popup.hits().size() == 4u);
	BOOST_TEST(fixture.popup.hits()[0].result.kind == edt::search_kind::command);
	BOOST_TEST(fixture.popup.hits()[1].result.kind == edt::search_kind::field);
	BOOST_TEST(fixture.popup.hits()[2].result.kind == edt::search_kind::asset);
	BOOST_TEST(fixture.popup.hits()[3].result.kind == edt::search_kind::notice);
	BOOST_TEST(fixture.popup.selected() == 0u);
	fixture.popup.move_selection(1);
	BOOST_TEST(fixture.popup.selected() == 2u);
	fixture.popup.move_selection(1);
	BOOST_TEST(fixture.popup.selected() == 0u);
	fixture.popup.move_selection(-1);
	BOOST_TEST(fixture.popup.selected() == 2u);
}

BOOST_AUTO_TEST_CASE(OpeningThePopup_ShowsItAndPutsTheKeyboardInTheField)
{
	imgui_frames imgui;
	popup_fixture fixture;
	BOOST_TEST(!fixture.popup.is_open());
	fixture.popup.open();
	for (int i = 0; i < 3; ++i) imgui.frame([&] { fixture.popup.draw(); });
	BOOST_TEST(fixture.popup.is_open());
	BOOST_TEST(ImGui::GetIO().WantTextInput);
}

BOOST_AUTO_TEST_CASE(GoingToAWindow_FocusesItOnTheNextFrames_AndAMissingWindowIsLeftAlone)
{
	imgui_frames imgui;
	popup_fixture fixture;
	const auto windows = [&](bool draw_popup, const char* focus_first = nullptr) {
		imgui.frame([&] {
			for (const char* name : { "First", "Second" }) {
				ImGui::Begin(name);
				ImGui::End();
			}
			if (focus_first) ImGui::SetWindowFocus(focus_first);
			if (draw_popup) fixture.popup.draw();
		});
	};
	const auto focused_window = [&] {
		std::string name;
		imgui.frame([&] {
			for (const char* window : { "First", "Second" }) {
				ImGui::Begin(window);
				if (ImGui::IsWindowFocused()) name = window;
				ImGui::End();
			}
		});
		return name;
	};
	windows(false);
	windows(false, "First");
	BOOST_TEST_REQUIRE(focused_window() == "First");

	edt::search_result panel = result_of("second", "Second", edt::search_kind::panel, { "View" });
	panel.reveal = [] { return true; };
	BOOST_TEST(fixture.popup.choose(hit_of(panel)));
	windows(true);
	windows(true);
	BOOST_TEST(focused_window() == "Second");

	windows(false, "First");
	BOOST_TEST_REQUIRE(focused_window() == "First");
	edt::search_result missing = result_of("gone", "Not a window", edt::search_kind::panel, { "View" });
	missing.reveal = [] { return true; };
	BOOST_TEST(fixture.popup.choose(hit_of(missing)));
	windows(true);
	windows(true);
	BOOST_TEST(focused_window() == "First");
}

BOOST_AUTO_TEST_CASE(TheKeys_MoveChooseAndCloseThroughDraw)
{
	imgui_frames imgui;
	popup_fixture fixture;
	int revealed_first = 0, revealed_second = 0;
	auto source = fixture.index.add_source({ .name = "Things", .revision = [] { return std::uint64_t{ 1 }; },
		.collect = [&](const edt::search_emit& emit) {
			edt::search_result first = result_of("1", "alpha one", edt::search_kind::asset);
			first.reveal = [&] { ++revealed_first; return true; };
			edt::search_result second = result_of("2", "alpha two", edt::search_kind::asset);
			second.reveal = [&] { ++revealed_second; return true; };
			emit(std::move(first));
			emit(std::move(second));
		}, .unavailable = {} });
	const auto frame = [&] { imgui.frame([&] { fixture.popup.draw(); }); };
	const auto press = [&](ImGuiKey key) {
		ImGui::GetIO().AddKeyEvent(key, true);
		frame();
		ImGui::GetIO().AddKeyEvent(key, false);
		frame();
	};
	const auto open_with_results = [&] {
		fixture.popup.open();
		for (int i = 0; i < 3; ++i) frame();
		ImGui::GetIO().AddInputCharactersUTF8("alpha");
		for (int i = 0; i < 6; ++i) frame();
	};

	open_with_results();
	BOOST_TEST_REQUIRE(fixture.popup.hits().size() == 2u);
	BOOST_TEST(fixture.popup.selected() == 0u);
	press(ImGuiKey_DownArrow);
	BOOST_TEST(fixture.popup.selected() == 1u);
	press(ImGuiKey_Enter);
	BOOST_TEST(revealed_first == 0);
	BOOST_TEST(revealed_second == 1);
	frame();
	BOOST_TEST(!fixture.popup.is_open());

	open_with_results();
	BOOST_TEST(fixture.popup.is_open());
	press(ImGuiKey_Escape);
	BOOST_TEST(!fixture.popup.is_open());
}

BOOST_AUTO_TEST_CASE(OpeningAnOpenPopup_KeepsWhatWasTyped)
{
	imgui_frames imgui;
	popup_fixture fixture;
	const auto frame = [&] { imgui.frame([&] { fixture.popup.draw(); }); };
	fixture.popup.open();
	for (int i = 0; i < 3; ++i) frame();
	ImGui::GetIO().AddInputCharactersUTF8("keep");
	for (int i = 0; i < 6; ++i) frame();
	fixture.popup.open();
	for (int i = 0; i < 3; ++i) frame();
	BOOST_TEST(fixture.popup.is_open());
	imgui.frame([&] { fixture.popup.draw(); });
	// The text is still in the field: the query ran for it, not for an empty one.
	std::uint64_t revision = 0;
	auto source = fixture.index.add_source({ .name = "S", .revision = [&revision] { return revision; },
		.collect = [](const edt::search_emit& emit) { emit(result_of("k", "keep me", edt::search_kind::asset)); }, .unavailable = {} });
	imgui.frame([&] { fixture.popup.draw(); }, 0.5f);
	BOOST_TEST(fixture.popup.hits().size() == 1u);
}

BOOST_AUTO_TEST_CASE(TheResults_FollowASourceThatChangedWhileThePopupIsOpen_KeepingTheSelectedResult)
{
	imgui_frames imgui;
	popup_fixture fixture;
	std::uint64_t revision = 1;
	bool with_extra = false;
	auto source = fixture.index.add_source({ .name = "Things", .revision = [&revision] { return revision; },
		.collect = [&with_extra](const edt::search_emit& emit) {
			if (with_extra) {
				edt::search_result extra = result_of("0", "alpha zero", edt::search_kind::asset);
				extra.reveal = [] { return true; };
				emit(std::move(extra));
			}
			edt::search_result one = result_of("1", "alpha one", edt::search_kind::asset);
			one.reveal = [] { return true; };
			emit(std::move(one));
			edt::search_result two = result_of("2", "alpha two", edt::search_kind::asset);
			two.reveal = [] { return true; };
			emit(std::move(two));
		}, .unavailable = {} });
	const auto frame = [&](float delta = 1.f / 60.f) { imgui.frame([&] { fixture.popup.draw(); }, delta); };
	fixture.popup.open();
	for (int i = 0; i < 3; ++i) frame();
	ImGui::GetIO().AddInputCharactersUTF8("alpha");
	for (int i = 0; i < 6; ++i) frame();
	BOOST_TEST_REQUIRE(fixture.popup.hits().size() == 2u);
	fixture.popup.move_selection(1);
	BOOST_TEST(fixture.popup.hits()[fixture.popup.selected()].result.id == "2");

	with_extra = true;
	++revision;
	frame(0.5f);
	BOOST_TEST_REQUIRE(fixture.popup.hits().size() == 3u);
	BOOST_TEST(fixture.popup.hits()[fixture.popup.selected()].result.id == "2");
}

BOOST_AUTO_TEST_CASE(TheHighlight_FadesOverItsDuration_AndOnlyFramesItsTarget)
{
	edt::reveal_highlight highlight;
	BOOST_TEST(highlight.strength(5.0) == 0.f);
	highlight.flash("Rounding", 10.0);
	BOOST_TEST(highlight.is_target("Rounding"));
	BOOST_TEST(!highlight.is_target("Border size"));
	BOOST_TEST(highlight.strength(10.0) == 1.f);
	BOOST_TEST(highlight.strength(10.0 + edt::reveal_highlight::k_duration / 2) == 0.5f);
	BOOST_TEST(highlight.strength(10.0 + edt::reveal_highlight::k_duration * 2) == 0.f);
}

BOOST_AUTO_TEST_CASE(TheHighlight_DrawsWhileItFlashes_AndForgetsTheTargetWhenOver)
{
	imgui_frames imgui;
	edt::reveal_highlight highlight;
	gui::theme_semantic_colors colors;
	bool framed = false, other_framed = true, framed_after = true;
	imgui.frame([&] {
		highlight.flash("Rounding", ImGui::GetTime());
		ImGui::Begin("w");
		ImGui::Button("Rounding");
		framed = highlight.draw_if_target("Rounding", colors);
		ImGui::Button("Other");
		other_framed = highlight.draw_if_target("Other", colors);
		ImGui::End();
	});
	BOOST_TEST(framed);
	BOOST_TEST(!other_framed);
	imgui.frame([&] {
		ImGui::Begin("w");
		ImGui::Button("Rounding");
		framed_after = highlight.draw_if_target("Rounding", colors);
		ImGui::End();
	}, static_cast<float>(edt::reveal_highlight::k_duration * 2));
	BOOST_TEST(!framed_after);
	BOOST_TEST(!highlight.is_target("Rounding"));
}

BOOST_AUTO_TEST_SUITE_END()
