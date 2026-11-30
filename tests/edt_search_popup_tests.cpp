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

BOOST_AUTO_TEST_CASE(TheSelection_SkipsNoticesAndWraps)
{
	popup_fixture fixture;
	auto source = fixture.index.add_source({ .name = "Things", .revision = [] { return std::uint64_t{ 1 }; },
		.collect = [](const edt::search_emit& emit) {
			emit(result_of("1", "alpha one", edt::search_kind::asset));
			emit(result_of("2", "alpha two", edt::search_kind::command));
		} });
	auto off = fixture.index.add_source({ .name = "Off", .revision = [] { return std::uint64_t{ 1 }; },
		.collect = [](const edt::search_emit&) {}, .unavailable = [] { return std::string("not ready"); } });
	fixture.popup.set_text("alpha");
	BOOST_TEST_REQUIRE(fixture.popup.hits().size() == 3u);
	BOOST_TEST(fixture.popup.hits()[0].result.kind == edt::search_kind::command);
	BOOST_TEST(fixture.popup.hits()[2].result.kind == edt::search_kind::notice);
	BOOST_TEST(fixture.popup.selected() == 0u);
	fixture.popup.move_selection(1);
	BOOST_TEST(fixture.popup.selected() == 1u);
	fixture.popup.move_selection(1);
	BOOST_TEST(fixture.popup.selected() == 0u);
	fixture.popup.move_selection(-1);
	BOOST_TEST(fixture.popup.selected() == 1u);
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

BOOST_AUTO_TEST_CASE(GoingToAWindow_FocusesItOnTheNextFrames)
{
	imgui_frames imgui;
	popup_fixture fixture;
	const auto windows = [&](bool draw_popup) {
		imgui.frame([&] {
			for (const char* name : { "First", "Second" }) {
				ImGui::Begin(name);
				ImGui::End();
			}
			if (draw_popup) fixture.popup.draw();
		});
	};
	windows(false);
	edt::search_result panel = result_of("second", "Second", edt::search_kind::panel, { "View" });
	panel.reveal = [] { return true; };
	BOOST_TEST(fixture.popup.choose(hit_of(panel)));
	windows(true);
	windows(true);
	bool focused = false;
	imgui.frame([&] {
		ImGui::Begin("Second");
		focused = ImGui::IsWindowFocused();
		ImGui::End();
	});
	BOOST_TEST(focused);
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
	}, edt::reveal_highlight::k_duration * 2);
	BOOST_TEST(!framed_after);
	BOOST_TEST(!highlight.is_target("Rounding"));
}

BOOST_AUTO_TEST_SUITE_END()
