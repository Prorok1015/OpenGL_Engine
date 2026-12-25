#include <boost/test/unit_test.hpp>
#include "test_inspector_window.hpp"
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "edt_asset_browser_panel.h"
#include "edt_asset_operation_form.h"
#include "edt_document_creator.h"
#include "edt_ui_probe.h"
#include <snk/desc/desc_schema.h>
#include <snk/desc/desc_system.h>
#include <boost/json.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The context menus of the asset browser (AST01 of stage A): which items a file, a folder and the blank of the list have, and what a
// click on one asks for. The panel is drawn without a GPU and driven by a real mouse at the places its probe reports.

namespace {

namespace fs = std::filesystem;
using names = std::set<std::string>;

struct request
{
	edt::asset_operation what;
	std::string asset;
	bool operator==(const request&) const = default;
};

std::ostream& boost_test_print_type(std::ostream& out, const request& value)
{
	return out << static_cast<int>(value.what) << ' ' << value.asset;
}

class browser_window
{
public:
	explicit browser_window(std::vector<fs::path> layers)
	{
		ImGui::GetPlatformIO().Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text) { copied() = text; };
		copied().clear();
		panel.set_layers(std::move(layers));
		panel.set_ui_probe(std::make_shared<edt::ui_probe>([this](const std::string& line) {
			const std::size_t end = line.rfind('\'');
			const std::string item = line.substr(0, end + 1);
			ImVec2 at;
			std::istringstream state(line.substr(end + 1));
			std::string word;
			if (state >> word >> at.x >> at.y && word == "center") m_places[item] = at;
			else m_places.erase(item);
		}));
	}

	// ImGui's clipboard function takes no state of ours.
	static std::string& copied()
	{
		static std::string text;
		return text;
	}

	void take_operations()
	{
		edt::asset_operation_ports ports;
		ports.plan = [this](std::span<const edt::asset_request> asked) {
			requests.clear();
			for (const edt::asset_request& one : asked) requests.push_back({ one.operation, std::string(one.asset.view()) });
			edt::operation_plan plan;
			plan.refused.emplace().reason = "only the menu is tested";
			return plan;
		};
		panel.set_asset_operations(std::move(ports));
	}

	void frames(int count)
	{
		for (int i = 0; i < count; ++i) {
			m_imgui.frame([&] {
				ImGui::SetNextWindowPos(ImVec2(0.f, 0.f), ImGuiCond_Always);
				ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize, ImGuiCond_Always);
				panel.render();
			});
		}
	}

	void click_at(ImVec2 at, int button)
	{
		ImGuiIO& io = ImGui::GetIO();
		io.AddMousePosEvent(at.x, at.y);
		frames(2);
		io.AddMouseButtonEvent(button, true);
		frames(2);
		io.AddMouseButtonEvent(button, false);
		frames(3);
	}

	ImVec2 place(const std::string& area, const std::string& name) const
	{
		const auto found = m_places.find("item " + area + " '" + name + "'");
		BOOST_REQUIRE_MESSAGE(found != m_places.end(), "not drawn: " << area << " " << name);
		return found->second;
	}

	// Opens the menu of a row and gives its items.
	names menu_of(const std::string& row)
	{
		frames(3);
		click_at(place("asset_browser", row), 1);
		return items();
	}

	names menu_of_the_blank()
	{
		frames(3);
		click_at(ImVec2(ImGui::GetIO().DisplaySize.x * 0.6f, ImGui::GetIO().DisplaySize.y - 60.f), 1);
		return items();
	}

	names items() const
	{
		constexpr std::string_view head = "item asset_browser_menu '";
		names out;
		for (const auto& [item, at] : m_places) {
			if (item.starts_with(head)) out.insert(item.substr(head.size(), item.size() - head.size() - 1));
		}
		return out;
	}

	void choose(const std::string& item) { click_at(place("asset_browser_menu", item), 0); }

	void pick(const std::string& row, bool with_ctrl)
	{
		ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, with_ctrl);
		click_at(place("asset_browser", row), 0);
		ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, false);
		frames(2);
	}

	void double_click(ImVec2 at)
	{
		click_at(at, 0);
		click_at(at, 0);
	}

	void move_to(ImVec2 at)
	{
		ImGui::GetIO().AddMousePosEvent(at.x, at.y);
		frames(3);
	}

	// The lowest row of the list that is on the screen.
	std::pair<std::string, ImVec2> lowest_row() const
	{
		constexpr std::string_view head = "item asset_browser '";
		std::pair<std::string, ImVec2> lowest{ std::string{}, ImVec2(0.f, 0.f) };
		for (const auto& [item, at] : m_places) {
			if (!item.starts_with(head) || at.y <= lowest.second.y) continue;
			lowest = { item.substr(head.size(), item.size() - head.size() - 1), at };
		}
		BOOST_REQUIRE(!lowest.first.empty());
		return lowest;
	}

	// The height of a child window of the panel; 0 when it is not drawn.
	static float child_height(std::string_view id)
	{
		for (const ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
			if (window->Active && std::string_view(window->Name).find(id) != std::string_view::npos) return window->Size.y;
		}
		return 0.f;
	}

	static bool shows_window(const char* title)
	{
		const ImGuiWindow* window = ImGui::FindWindowByName(title);
		return window && window->Active;
	}

private:
	test_util::imgui_ctx m_imgui;
	std::map<std::string, ImVec2> m_places;

public:
	edt::asset_browser_panel panel;
	std::vector<request> requests;
};

struct browser_menu_fixture : test_util::scene_env
{
	browser_menu_fixture()
	{
		fs::create_directories(own / "cards");
		fs::create_directories(lower / "engine_only");
		for (const char* file : { "notes.txt", "hero.prefab.desc", "hero.prefab.desc.resource", "plain.prefab.desc", "stone.material.desc" }) {
			std::ofstream(own / file, std::ios::binary) << "{}";
		}
	}

	std::vector<fs::path> layers() const { return { lower, own }; }

	// A panel as low as the default layout gives it, with more files than it shows and a source for "Used by".
	void make_low_panel(browser_window& window)
	{
		for (int i = 10; i < 40; ++i) std::ofstream(own / ("file_" + std::to_string(i) + ".txt")) << "x";
		ImGui::GetIO().DisplaySize = ImVec2(800.f, 280.f);
		window.panel.set_usages([](const res::tag& asset) {
			edt::usage_report report;
			report.path = asset;
			report.complete = report.found = true;
			return std::optional{ std::move(report) };
		}, [] { return edt::usage_stamp{}; });
		window.panel.set_on_file_double_clicked([this](const fs::path& file) { opened.push_back(file.generic_string()); });
		window.frames(4);
	}
	std::vector<std::string> opened;

	test_util::temp_dir dir{ "edt_asset_browser_menu" };
	const fs::path own = dir.path() / "project";
	const fs::path lower = dir.path() / "engine";
};

}

BOOST_FIXTURE_TEST_SUITE(EdtAssetBrowserMenuTests, browser_menu_fixture)

BOOST_AUTO_TEST_CASE(AFilesMenu_CopiesItsPath_AndHasNothingThatWasNotGiven)
{
	browser_window window(layers());
	BOOST_TEST(window.menu_of("notes.txt") == (names{ "Copy path", "Copy relative path" }), boost::test_tools::per_element());
	window.choose("Copy relative path");
	BOOST_TEST(browser_window::copied() == "notes.txt");
	BOOST_TEST(window.items().empty());

	window.menu_of("notes.txt");
	window.choose("Copy path");
	BOOST_TEST((fs::path(browser_window::copied()) == own / "notes.txt"));
}

BOOST_AUTO_TEST_CASE(AFileThatCameToTheOpenFolder_IsListedOnceThePathsRevisionMoves)
{
	browser_window window(layers());
	std::uint64_t revision = 0;
	window.panel.set_paths_revision([&revision] { return revision; });
	BOOST_TEST(!window.menu_of("notes.txt").empty());
	window.choose("Copy path");

	std::ofstream(own / "came_later.txt") << "x";
	++revision;
	window.frames(3);
	BOOST_TEST(window.menu_of("came_later.txt").contains("Copy path"));
}

BOOST_AUTO_TEST_CASE(OpenAsData_IsThereForTheFilesItIsOfferedFor)
{
	browser_window window(layers());
	std::vector<std::string> opened;
	window.panel.set_open_as_data([](const res::tag& file) { return file.view().ends_with(".material.desc"); },
		[&opened](const res::tag& file) { opened.emplace_back(file.view()); });
	BOOST_TEST(!window.menu_of("notes.txt").contains("Open as data"));
	window.choose("Copy path");

	BOOST_REQUIRE(window.menu_of("stone.material.desc").contains("Open as data"));
	window.choose("Open as data");
	BOOST_TEST(opened == std::vector<std::string>{ "res://stone.material.desc" }, boost::test_tools::per_element());
}

BOOST_AUTO_TEST_CASE(ReimportOfAModel_IsThereOnlyWithItsImportSettingsBesideIt)
{
	browser_window window(layers());
	std::vector<std::string> asked;
	window.panel.set_model_reimport([&asked](const res::tag& file) { asked.emplace_back(file.view()); });
	BOOST_TEST(!window.menu_of("plain.prefab.desc").contains("Re-import..."));
	window.choose("Copy path");

	BOOST_REQUIRE(window.menu_of("hero.prefab.desc").contains("Re-import..."));
	window.choose("Re-import...");
	BOOST_TEST(asked == std::vector<std::string>{ "res://hero.prefab.desc" }, boost::test_tools::per_element());
}

BOOST_AUTO_TEST_CASE(NewPrefab_GoesIntoTheFolderWhoseMenuWasUsed)
{
	for (const bool blank : { false, true }) {
		browser_window window(layers());
		std::vector<std::pair<std::string, std::string>> made;
		window.panel.set_prefab_creator([](std::string_view, std::string_view) { return std::string{}; },
			[&made](const std::string& folder, const std::string& name) {
				made.emplace_back(folder, name);
				return std::string{};
			});
		const names shown = blank ? window.menu_of_the_blank() : window.menu_of("cards");
		BOOST_TEST(shown == names{ "New Prefab..." }, boost::test_tools::per_element());
		window.choose("New Prefab...");
		BOOST_REQUIRE(browser_window::shows_window("New Prefab"));

		ImGuiIO& io = ImGui::GetIO();
		io.AddInputCharactersUTF8("ace");
		window.frames(3);
		io.AddKeyEvent(ImGuiKey_Enter, true);
		window.frames(2);
		io.AddKeyEvent(ImGuiKey_Enter, false);
		window.frames(2);
		BOOST_REQUIRE_EQUAL(made.size(), 1u);
		BOOST_TEST(made.front().first == (blank ? "" : "cards"));
		BOOST_TEST(made.front().second == "ace");
		BOOST_TEST(!browser_window::shows_window("New Prefab"));
	}
}

BOOST_AUTO_TEST_CASE(AFoldersMenu_OpensTheWindowsOfADocumentAndOfAMaterial)
{
	BOOST_REQUIRE(descs->register_schema(desc::parse_type_schema(boost::json::parse(
		R"({"name":"menu.config","kind":"desc","fields":[{"name":"speed","kind":"f32","default":1}]})").as_object())));
	BOOST_REQUIRE(descs->mark_document("menu.config"));
	for (const auto& [item, title] : { std::pair{ "Create Document...", "Create Document" }, std::pair{ "New Material...", "###new_material" } }) {
		browser_window window(layers());
		window.panel.set_document_creator(std::make_shared<edt::document_creator>(edt::document_creator{ {
			[this] { return descs.get(); }, [this] { return rs.get(); }, [this] { return layers(); } } }), [](const res::tag&) {});
		BOOST_TEST(window.menu_of("cards") == (names{ "Create Document...", "New Material..." }), boost::test_tools::per_element());
		BOOST_TEST(!browser_window::shows_window(title));
		window.choose(item);
		BOOST_TEST(browser_window::shows_window(title), title);
	}
}

BOOST_AUTO_TEST_CASE(RenameMoveAndDelete_AskForTheRowOfTheMenu)
{
	using edt::asset_operation;
	for (const char* row : { "notes.txt", "cards" }) {
		for (const auto& [item, what] : { std::pair{ "Rename...", asset_operation::rename }, std::pair{ "Move...", asset_operation::move },
				std::pair{ "Delete...", asset_operation::remove } }) {
			browser_window window(layers());
			window.take_operations();
			window.menu_of(row);
			window.choose(item);
			BOOST_TEST(window.requests == (std::vector<request>{ { what, std::string("res://") + row } }), boost::test_tools::per_element());
			BOOST_TEST(browser_window::shows_window("Asset Operation"));
		}
	}
}

BOOST_AUTO_TEST_CASE(OfSeveralPickedRows_MoveAndDeleteTakeThemAll_AndTheMenuOfAnotherRowOnlyThatRow)
{
	using edt::asset_operation;
	const std::vector<std::pair<std::string, asset_operation>> actions{ { "Move 2 items...", asset_operation::move }, { "Delete 2 items...", asset_operation::remove } };
	for (const auto& [item, what] : actions) {
		browser_window window(layers());
		window.take_operations();
		window.frames(3);
		window.pick("cards", false);
		window.pick("notes.txt", true);
		window.menu_of("notes.txt");
		window.choose(item);
		BOOST_TEST(window.requests == (std::vector<request>{ { what, "res://cards" }, { what, "res://notes.txt" } }), boost::test_tools::per_element());
	}
	browser_window window(layers());
	window.take_operations();
	window.frames(3);
	window.pick("cards", false);
	window.pick("notes.txt", true);
	BOOST_TEST(window.menu_of("stone.material.desc").contains("Delete..."));
	window.choose("Delete...");
	BOOST_TEST(window.requests == (std::vector<request>{ { asset_operation::remove, "res://stone.material.desc" } }), boost::test_tools::per_element());
}

BOOST_AUTO_TEST_CASE(AFolderOfALowerLayer_IsNotRenamedMovedOrDeleted)
{
	for (const char* item : { "Rename...", "Move...", "Delete..." }) {
		browser_window window(layers());
		window.take_operations();
		window.menu_of("engine_only");
		window.choose(item);
		BOOST_TEST(window.requests.empty());
		BOOST_TEST(!browser_window::shows_window("Asset Operation"));
	}
}

// #1932: "Used by" of the file the first click picked covered the row, and the second click fell beside it.
BOOST_AUTO_TEST_CASE(ADoubleClickOnTheLowestRow_OpensItsFile)
{
	browser_window window(layers());
	make_low_panel(window);
	const auto [name, at] = window.lowest_row();
	window.double_click(at);
	BOOST_TEST(opened == std::vector<std::string>{ name }, boost::test_tools::per_element());
}

BOOST_AUTO_TEST_CASE(UsedBy_WaitsUntilTheCursorLeavesTheRowsItCovers_AndLeavesTheListMostOfThePanel)
{
	browser_window window(layers());
	make_low_panel(window);
	const auto [lowest, at] = window.lowest_row();
	const float whole_list = browser_window::child_height("##asset_files");
	window.pick(lowest, false);
	BOOST_TEST(browser_window::child_height("##asset_usages") == 0.f);
	BOOST_TEST(window.place("asset_browser", lowest).y == at.y);

	window.move_to(window.place("asset_browser", "file_10.txt"));
	const float usages = browser_window::child_height("##asset_usages");
	BOOST_TEST(usages > 0.f);
	BOOST_TEST(browser_window::child_height("##asset_files") >= whole_list * 0.6f);
	BOOST_TEST(usages < browser_window::child_height("##asset_files"));
}

BOOST_AUTO_TEST_CASE(UsedBy_OfAnUpperRow_IsThereAtOnce_AndGoesWhenTheCursorLeavesTheList)
{
	browser_window window(layers());
	make_low_panel(window);
	const ImVec2 at = window.place("asset_browser", "file_10.txt");
	window.pick("file_10.txt", false);
	BOOST_TEST(browser_window::child_height("##asset_usages") > 0.f);
	BOOST_TEST(window.place("asset_browser", "file_10.txt").y == at.y);

	window.pick("file_10.txt", true);
	BOOST_TEST(window.panel.selection().primary().empty());
	BOOST_TEST(browser_window::child_height("##asset_usages") > 0.f);
	window.move_to(ImVec2(2.f, 2.f));
	BOOST_TEST(browser_window::child_height("##asset_usages") == 0.f);
}

BOOST_AUTO_TEST_SUITE_END()
