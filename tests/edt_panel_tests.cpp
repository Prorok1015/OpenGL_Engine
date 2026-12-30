#define BOOST_TEST_DYN_LINK
#include <boost/test/unit_test.hpp>
#include <snk/editor/edt_panel_registry.h>
#include <snk/editor/edt_panel_base.h>
#include "edt_scene_hierarchy_panel.h"
#include "edt_ui_probe.h"
#include <snk/scene/level/scn_world_desc.h>
#include "edt_editor_layer.h"
#include "edt_profiler_panel.h"
#include "edt_ui_metrics.h"
#include "edt_window_footer.h"
#include "edt_window_fit.h"
#include <snk/gui/gui_theme.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <cstdint>
#include <map>
#include <sstream>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

// Layers are owned via shared_ptr<gui::layer_interface>; a non-virtual dtor would be UB (#173).
static_assert(std::has_virtual_destructor_v<gui::layer_interface>);
static_assert(std::has_virtual_destructor_v<edt::editor_layer>);

// Mock-панель: наследует panel_base, НЕ вызывает ImGui. Закрытая панель рисуется через on_hidden(),
// поэтому render_all() считает вызовы без ImGui-контекста.
struct mock_panel : public edt::panel_base
{
	mock_panel(std::string_view id, std::string_view title, std::vector<std::string>* log = nullptr)
		: panel_base(id, title), m_log(log) {}

	int hidden_count = 0;

protected:
	void on_render() override {}
	void on_hidden() override
	{
		++hidden_count;
		if (m_log) m_log->push_back(m_id);
	}

private:
	std::vector<std::string>* m_log;
};

namespace {
	edt::panel_desc desc_of(const std::shared_ptr<mock_panel>& panel, edt::dock_slot slot = edt::dock_slot::floating, bool open = true)
	{
		return { .id = panel->get_id(), .title = panel->get_title(), .slot = slot, .open_by_default = open, .panel = panel };
	}

	std::vector<std::string> ids_of(const edt::panel_registry& registry)
	{
		std::vector<std::string> ids;
		for (const auto& info : registry.panels()) ids.push_back(info.id);
		return ids;
	}
}

// ─────────────────────────────────────────────
BOOST_AUTO_TEST_SUITE(EditorPanelRegistryTests)

BOOST_AUTO_TEST_CASE(AddAndFindPanel)
{
	edt::panel_registry registry;
	auto panel = std::make_shared<mock_panel>("test_panel", "Test");
	auto reg = registry.add(desc_of(panel));
	BOOST_CHECK(reg.active());
	BOOST_REQUIRE(registry.find("test_panel") == panel.get());
	BOOST_CHECK(registry.contains("test_panel"));
	BOOST_CHECK_EQUAL(registry.size(), 1u);
}

BOOST_AUTO_TEST_CASE(FindMissingPanel_ReturnsNull)
{
	edt::panel_registry registry;
	BOOST_CHECK(registry.find("nonexistent") == nullptr);
	BOOST_CHECK(!registry.contains("nonexistent"));
}

BOOST_AUTO_TEST_CASE(ResettingRegistration_RemovesPanel)
{
	edt::panel_registry registry;
	auto reg = registry.add(desc_of(std::make_shared<mock_panel>("to_remove", "Remove")));
	reg.reset();
	BOOST_CHECK(!reg.active());
	BOOST_CHECK(registry.find("to_remove") == nullptr);
	BOOST_CHECK_EQUAL(registry.size(), 0u);
	BOOST_CHECK_NO_THROW(reg.reset());
}

BOOST_AUTO_TEST_CASE(DestroyedRegistration_RemovesPanel)
{
	edt::panel_registry registry;
	{
		auto reg = registry.add(desc_of(std::make_shared<mock_panel>("scoped", "Scoped")));
		BOOST_CHECK(registry.contains("scoped"));
	}
	BOOST_CHECK(!registry.contains("scoped"));
}

BOOST_AUTO_TEST_CASE(MovedRegistration_KeepsPanelUntilTheTargetDies)
{
	edt::panel_registry registry;
	auto reg = registry.add(desc_of(std::make_shared<mock_panel>("moved", "Moved")));
	{
		edt::registration target = std::move(reg);
		BOOST_CHECK(!reg.active());
		BOOST_CHECK(target.active());
		BOOST_CHECK(registry.contains("moved"));
	}
	BOOST_CHECK(!registry.contains("moved"));
}

BOOST_AUTO_TEST_CASE(RegistrationOutlivingRegistry_IsHarmless)
{
	edt::registration reg;
	{
		edt::panel_registry registry;
		reg = registry.add(desc_of(std::make_shared<mock_panel>("late", "Late")));
	}
	BOOST_CHECK_NO_THROW(reg.reset());
}

BOOST_AUTO_TEST_CASE(OpenByDefault_SetsInitialState)
{
	edt::panel_registry registry;
	auto shown = std::make_shared<mock_panel>("shown", "Shown");
	auto hidden = std::make_shared<mock_panel>("hidden", "Hidden");
	hidden->set_open(true);
	auto r1 = registry.add(desc_of(shown, edt::dock_slot::left, true));
	auto r2 = registry.add(desc_of(hidden, edt::dock_slot::left, false));
	BOOST_CHECK(registry.is_open("shown"));
	BOOST_CHECK(!registry.is_open("hidden"));
	BOOST_CHECK(!hidden->is_open());
}

BOOST_AUTO_TEST_CASE(SetOpen_TogglesThePanel)
{
	edt::panel_registry registry;
	auto panel = std::make_shared<mock_panel>("toggle_panel", "Toggle");
	auto reg = registry.add(desc_of(panel));

	BOOST_CHECK(registry.is_open("toggle_panel"));
	BOOST_CHECK(registry.set_open("toggle_panel", false));
	BOOST_CHECK(!panel->is_open());
	BOOST_CHECK(registry.set_open("toggle_panel", true));
	BOOST_CHECK(panel->is_open());
	BOOST_CHECK(!registry.set_open("ghost", true));
}

BOOST_AUTO_TEST_CASE(RegistrationOrder_IsKeptInSnapshotAndSlots)
{
	edt::panel_registry registry;
	auto a = registry.add(desc_of(std::make_shared<mock_panel>("a", "A"), edt::dock_slot::left));
	auto b = registry.add(desc_of(std::make_shared<mock_panel>("b", "B"), edt::dock_slot::center));
	auto c = registry.add(desc_of(std::make_shared<mock_panel>("c", "C"), edt::dock_slot::bottom_right, false));

	BOOST_TEST((ids_of(registry) == std::vector<std::string>{ "a", "b", "c" }));
	const auto infos = registry.panels();
	BOOST_CHECK(infos[0].slot == edt::dock_slot::left);
	BOOST_CHECK(infos[1].slot == edt::dock_slot::center);
	BOOST_CHECK(infos[2].slot == edt::dock_slot::bottom_right);
	BOOST_CHECK_EQUAL(infos[2].title, "C");
	BOOST_CHECK(infos[0].open && !infos[2].open);
}

BOOST_AUTO_TEST_CASE(RemovingAPanel_KeepsTheOrderOfTheOthers)
{
	edt::panel_registry registry;
	auto a = registry.add(desc_of(std::make_shared<mock_panel>("a", "A")));
	auto b = registry.add(desc_of(std::make_shared<mock_panel>("b", "B")));
	auto c = registry.add(desc_of(std::make_shared<mock_panel>("c", "C")));
	b.reset();
	BOOST_TEST((ids_of(registry) == std::vector<std::string>{ "a", "c" }));
	auto b2 = registry.add(desc_of(std::make_shared<mock_panel>("b", "B")));
	BOOST_TEST((ids_of(registry) == std::vector<std::string>{ "a", "c", "b" }));
}

BOOST_AUTO_TEST_CASE(DuplicateId_IsRefusedAndTheFirstPanelStays)
{
	edt::panel_registry registry;
	auto first = std::make_shared<mock_panel>("same", "First");
	auto second = std::make_shared<mock_panel>("same", "First");
	auto r1 = registry.add(desc_of(first));
	auto r2 = registry.add(desc_of(second));

	BOOST_CHECK(r1.active());
	BOOST_CHECK(!r2.active());
	BOOST_CHECK_EQUAL(registry.size(), 1u);
	BOOST_CHECK(registry.find("same") == first.get());
	r2.reset(); // a refused registration removes nothing
	BOOST_CHECK(registry.find("same") == first.get());
}

BOOST_AUTO_TEST_CASE(InvalidDescriptions_AreRefused)
{
	edt::panel_registry registry;
	auto panel = std::make_shared<mock_panel>("p", "P");

	auto wrong_id = desc_of(panel);
	wrong_id.id = "other";
	auto wrong_title = desc_of(panel);
	wrong_title.title = "Other";
	auto no_panel = desc_of(panel);
	no_panel.panel = nullptr;

	BOOST_CHECK(!registry.add(std::move(wrong_id)).active());
	BOOST_CHECK(!registry.add(std::move(wrong_title)).active());
	BOOST_CHECK(!registry.add(std::move(no_panel)).active());
	BOOST_CHECK(!registry.add(desc_of(std::make_shared<mock_panel>("", ""))).active());
	BOOST_CHECK_EQUAL(registry.size(), 0u);
}

BOOST_AUTO_TEST_CASE(RenderAll_VisitsPanelsInRegistrationOrder)
{
	edt::panel_registry registry;
	std::vector<std::string> log;
	auto a = registry.add(desc_of(std::make_shared<mock_panel>("a", "A", &log), edt::dock_slot::left, false));
	auto b = registry.add(desc_of(std::make_shared<mock_panel>("b", "B", &log), edt::dock_slot::left, false));
	auto c = registry.add(desc_of(std::make_shared<mock_panel>("c", "C", &log), edt::dock_slot::left, false));
	b.reset();
	registry.render_all();
	BOOST_TEST((log == std::vector<std::string>{ "a", "c" }));
}

BOOST_AUTO_TEST_SUITE_END()

// ─────────────────────────────────────────────
BOOST_AUTO_TEST_SUITE(SceneHierarchyPanelTests)

BOOST_AUTO_TEST_CASE(DefaultSelectedNode_IsNull)
{
	edt::scene_hierarchy_panel panel;
	BOOST_CHECK(panel.get_selected_node() == nullptr);
}

BOOST_AUTO_TEST_CASE(SetWorldDesc_Null_DoesNotCrash)
{
	edt::scene_hierarchy_panel panel;
	BOOST_CHECK_NO_THROW(panel.set_world_desc(nullptr));
}

BOOST_AUTO_TEST_CASE(SetWorldDesc_ResetsSelection)
{
	edt::scene_hierarchy_panel panel;
	scn::world_desc desc;

	// Set a desc, manually set a selected node pointer
	panel.set_world_desc(&desc);
	BOOST_CHECK(panel.get_selected_node() == nullptr);

	// Simulate a selected node, then set a new desc — selection must reset
	scn::prefab_desc::prefab_node node;
	node.name = "test";
	panel.set_selected_node(&node);
	BOOST_REQUIRE(panel.get_selected_node() == &node);

	panel.set_world_desc(&desc);
	BOOST_CHECK(panel.get_selected_node() == nullptr);
}

BOOST_AUTO_TEST_CASE(SetSelectedNode_TrackedCorrectly)
{
	edt::scene_hierarchy_panel panel;
	scn::prefab_desc::prefab_node node;
	node.name = "myNode";

	panel.set_selected_node(&node);
	BOOST_CHECK(panel.get_selected_node() == &node);
}

BOOST_AUTO_TEST_CASE(SetSelectedNode_ToNull)
{
	edt::scene_hierarchy_panel panel;
	scn::prefab_desc::prefab_node node;
	panel.set_selected_node(&node);
	panel.set_selected_node(nullptr);
	BOOST_CHECK(panel.get_selected_node() == nullptr);
}

BOOST_AUTO_TEST_CASE(OnNodeSelectedCallback_Stored)
{
	edt::scene_hierarchy_panel panel;
	bool called = false;
	panel.set_on_node_selected([&](scn::prefab_desc::prefab_node*) { called = true; });
	// Callback сохранён — проверяем только что установка не падает
	BOOST_CHECK(!called);
}

BOOST_AUTO_TEST_CASE(SetWorldNames_DoesNotCrash)
{
	edt::scene_hierarchy_panel panel;
	BOOST_CHECK_NO_THROW(panel.set_world_names({ "World1", "World2" }, 0));
}

BOOST_AUTO_TEST_CASE(UiMetrics_EmFollowsTheFontSize_DpiPxFollowsTheViewportDpi)
{
	BOOST_TEST(edt::em_of(100.f, 13.f) == 100.f);
	BOOST_TEST(edt::em_of(100.f, 26.f) == 200.f);

	ImGuiContext* context = ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.DisplaySize = ImVec2(800.f, 600.f);
	unsigned char* pixels = nullptr;
	int width = 0, height = 0;
	io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
	ImGui::GetMainViewport()->DpiScale = 1.5f;

	ImGui::NewFrame();
	BOOST_TEST(ImGui::GetFontSize() == 13.f);
	BOOST_TEST(edt::em(100.f) == 100.f);
	BOOST_TEST(edt::em(ImVec2(10.f, 20.f)).y == 20.f);
	BOOST_TEST(edt::dpi_px(100.f) == 150.f);
	ImGui::EndFrame();

	// ImGui keeps the main viewport's scale across frames while no platform monitors are filled.
	io.FontGlobalScale = 2.f;
	ImGui::NewFrame();
	BOOST_TEST(edt::em(100.f) == 200.f);
	BOOST_TEST(edt::dpi_px(100.f) == 150.f);
	ImGui::EndFrame();
	ImGui::DestroyContext(context);
}

BOOST_AUTO_TEST_CASE(UiMetrics_EmIgnoresTheCurrentWindow_DpiPxTreatsAnUnsetScaleAsOne)
{
	ImGuiContext* context = ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.DisplaySize = ImVec2(800.f, 600.f);
	unsigned char* pixels = nullptr;
	int width = 0, height = 0;
	io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
	ImGui::GetMainViewport()->DpiScale = 0.f;

	ImGui::NewFrame();
	BOOST_TEST(edt::dpi_px(100.f) == 100.f);
	BOOST_TEST(edt::em(100.f) == 100.f);
	ImGui::SetNextWindowSize(ImVec2(200.f, 200.f));
	if (ImGui::Begin("window")) {
		ImGui::SetWindowFontScale(2.f);
		BOOST_TEST(ImGui::GetFontSize() == 26.f);
		BOOST_TEST(edt::em(100.f) == 100.f);
	}
	ImGui::End();
	ImGui::EndFrame();
	ImGui::DestroyContext(context);
}

// #2040: the items of "+ New Entity > Effects" hand the engine's prefab on by its own protocol.
BOOST_AUTO_TEST_CASE(TheEffectsMenu_AddsTheEnginesPrefab_ClickedThrough)
{
	ImGuiContext* context = ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.DisplaySize = ImVec2(800.f, 600.f);
	unsigned char* pixels = nullptr;
	int width = 0, height = 0;
	io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

	std::map<std::string, ImVec2> places;
	std::vector<res::tag> added;
	std::vector<std::string> names;
	{
		scn::world_desc desc;
		edt::scene_hierarchy_panel panel;
		panel.set_world_desc(&desc);
		panel.set_on_add_effect([&added, &names](const res::tag& tag, const std::string& name) {
			added.push_back(tag);
			names.push_back(name);
		});
		panel.set_ui_probe(std::make_shared<edt::ui_probe>([&places](const std::string& line) {
			const std::size_t name = line.find('\''), end = line.rfind('\''), center = line.find(" center ");
			if (center == std::string::npos) return;
			ImVec2 at{};
			std::istringstream(line.substr(center + 8)) >> at.x >> at.y;
			places[line.substr(name + 1, end - name - 1)] = at;
		}));
		const auto frames = [&] {
			for (int i = 0; i < 3; ++i) {
				ImGui::NewFrame();
				ImGui::SetNextWindowPos(ImVec2(0.f, 0.f));
				ImGui::SetNextWindowSize(ImVec2(300.f, 500.f));
				panel.render();
				ImGui::EndFrame();
			}
		};
		const auto click = [&](const std::string& item) {
			BOOST_REQUIRE_MESSAGE(places.contains(item), "no item " << item << " was drawn");
			io.AddMousePosEvent(places[item].x, places[item].y);
			frames();
			io.AddMouseButtonEvent(0, true);
			frames();
			io.AddMouseButtonEvent(0, false);
			frames();
		};
		frames();
		click("+ New Entity");
		click("Effects");
		click("Sparks");
	}
	ImGui::DestroyContext(context);

	BOOST_REQUIRE_EQUAL(added.size(), 1u);
	BOOST_TEST(added.front().view() == "engine://particles/sparks.prefab.desc");
	BOOST_REQUIRE_EQUAL(names.size(), 1u);
	BOOST_TEST(names.front() == "Sparks");
}

BOOST_AUTO_TEST_CASE(Rename_FollowsItsNodeAndEndsWhenTheNodeGoes)
{
	ImGuiContext* context = ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.DisplaySize = ImVec2(800.f, 600.f);
	unsigned char* pixels = nullptr;
	int width = 0, height = 0;
	io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
	const auto frame = [](edt::scene_hierarchy_panel& panel) {
		ImGui::NewFrame();
		panel.render();
		ImGui::EndFrame();
	};

	scn::world_desc desc;
	for (const std::uint64_t id : { 1u, 2u, 3u }) {
		scn::prefab_desc::prefab_node node;
		node.node_id = id;
		node.name = "n" + std::to_string(id);
		desc.get_root().children.push_back(node);
	}
	edt::scene_hierarchy_panel panel;
	panel.set_world_desc(&desc);
	panel.begin_rename(desc.get_root().children[1]);
	frame(panel);
	BOOST_TEST(panel.renaming() == 2u);

	// A node before it goes (an agent's delete, an undo): the rename stays on node 2, now at index 0.
	desc.get_root().children.erase(desc.get_root().children.begin());
	frame(panel);
	BOOST_TEST(panel.renaming() == 2u);

	// The node itself goes: the rename ends instead of landing on node 3.
	desc.get_root().children.erase(desc.get_root().children.begin());
	frame(panel);
	BOOST_TEST(panel.renaming() == 0u);
	BOOST_TEST(desc.get_root().children[0].name == "n3");

	ImGui::DestroyContext(context);
}

BOOST_AUTO_TEST_SUITE_END()

// #1136: a panel draws states with the editor's semantic colours; the registry hands them to every panel it holds.
namespace {
	struct colored_panel : public edt::panel_base
	{
		colored_panel() : panel_base("colored", "Colored") {}
		using panel_base::colors;

	protected:
		void on_render() override {}
	};

	bool same(const ImVec4& a, const ImVec4& b)
	{
		return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w;
	}
}

BOOST_AUTO_TEST_SUITE(EditorPanelColorsTests)

BOOST_AUTO_TEST_CASE(APanelWithoutColors_DrawsWithTheDefaults)
{
	const colored_panel panel;
	const gui::theme_semantic_colors defaults;

	BOOST_TEST(same(panel.colors().error, defaults.error));
	BOOST_TEST(same(panel.colors().backdrop, defaults.backdrop));
}

BOOST_AUTO_TEST_CASE(SetColors_IsFollowed_AndChangesToTheObjectAreSeen)
{
	colored_panel panel;
	gui::theme_semantic_colors colors;
	colors.error = ImVec4(0.5f, 0.f, 0.f, 1.f);
	panel.set_colors(&colors);
	BOOST_TEST(same(panel.colors().error, colors.error));

	colors.error = ImVec4(0.25f, 0.f, 0.f, 1.f);
	BOOST_TEST(&panel.colors() == &colors);
	BOOST_TEST(same(panel.colors().error, ImVec4(0.25f, 0.f, 0.f, 1.f)));

	panel.set_colors(nullptr);
	BOOST_TEST(same(panel.colors().error, gui::theme_semantic_colors{}.error));
}

BOOST_AUTO_TEST_CASE(TheRegistry_HandsItsColorsToEveryPanel_AndTakesThemBackOnRemove)
{
	gui::theme_semantic_colors colors;
	edt::panel_registry registry;
	auto before = std::make_shared<colored_panel>();
	edt::registration first = registry.add({ .id = "colored", .title = "Colored", .panel = before });

	registry.set_colors(&colors);
	BOOST_TEST(&before->colors() == &colors);

	first = {};
	BOOST_TEST(&before->colors() != &colors);

	auto after = std::make_shared<colored_panel>();
	const edt::registration second = registry.add({ .id = "colored", .title = "Colored", .panel = after });
	BOOST_TEST(&after->colors() == &colors);
}

BOOST_AUTO_TEST_SUITE_END()

// #1957: at 1366x768 and 150 % a settings window was taller than the screen, its Apply below the edge.
BOOST_AUTO_TEST_SUITE(EditorPanelFitTests)

namespace {
	struct tall_settings_panel : public edt::panel_base
	{
		tall_settings_panel() : panel_base("tall", "Tall") {}

		ImVec2 pos{};
		ImVec2 size{};
		float button_bottom = 0.f;

	protected:
		void on_before_begin() override
		{
			ImGui::SetNextWindowPos(ImVec2(60.f, 80.f), ImGuiCond_FirstUseEver);
			ImGui::SetNextWindowSize(ImVec2(900.f, 1200.f), ImGuiCond_FirstUseEver);
		}
		void on_render() override
		{
			pos = ImGui::GetWindowPos();
			size = ImGui::GetWindowSize();
			edt::window_footer footer;
			for (int i = 0; i < 80; ++i) ImGui::TextUnformatted("row");
			footer.begin();
			ImGui::Button("Apply");
			button_bottom = ImGui::GetItemRectMax().y;
		}
	};
}

namespace {
	struct minimum_size_panel : public edt::panel_base
	{
		explicit minimum_size_panel(ImVec2 min) : panel_base("minimum", "Minimum"), m_min(min) {}

		ImVec2 size{};

	protected:
		void on_before_begin() override
		{
			ImGui::SetNextWindowSize(ImVec2(100.f, 100.f), ImGuiCond_FirstUseEver);
			edt::fit_next_window_to_screen(m_min);
		}
		void on_render() override { size = ImGui::GetWindowSize(); }

	private:
		ImVec2 m_min;
	};

	ImVec2 size_on_a_small_screen(ImVec2 min)
	{
		ImGuiContext* ctx = ImGui::CreateContext();
		ImGuiIO& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.DisplaySize = ImVec2(1366.f, 768.f);
		unsigned char* pixels = nullptr;
		int width = 0, height = 0;
		io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

		minimum_size_panel panel(min);
		for (int i = 0; i < 4; ++i) {
			ImGui::NewFrame();
			panel.render();
			ImGui::EndFrame();
		}
		ImGui::DestroyContext(ctx);
		return panel.size;
	}
}

BOOST_AUTO_TEST_CASE(APanelKeepsItsMinimumSize_UpToTheScreen)
{
	const ImVec2 kept = size_on_a_small_screen(ImVec2(630.f, 450.f));
	BOOST_TEST(kept.x == 630.f);
	BOOST_TEST(kept.y == 450.f);
	BOOST_TEST(size_on_a_small_screen(ImVec2(630.f, 900.f)).y == 768.f);
}

BOOST_AUTO_TEST_CASE(ATallWindowStaysOnTheScreenWithItsButtons)
{
	ImGuiContext* ctx = ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.DisplaySize = ImVec2(1366.f, 768.f);
	io.FontGlobalScale = 1.5f;
	ImGui::GetStyle().ScaleAllSizes(1.5f);
	unsigned char* pixels = nullptr;
	int width = 0, height = 0;
	io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

	tall_settings_panel panel;
	for (int i = 0; i < 4; ++i) {
		ImGui::NewFrame();
		panel.render();
		ImGui::EndFrame();
	}
	BOOST_TEST(panel.size.y <= 768.f);
	BOOST_TEST(panel.pos.y + panel.size.y <= 768.f);
	BOOST_TEST(panel.button_bottom <= panel.pos.y + panel.size.y);
	ImGui::DestroyContext(ctx);
}

BOOST_AUTO_TEST_SUITE_END()

// #2307: the profiler is a window of the editor, not of a second menu bar of the engine.
BOOST_AUTO_TEST_SUITE(EditorProfilerPanelTests)

BOOST_AUTO_TEST_CASE(TheProfiler_DrawsInItsOwnPanel_AndNoMenuBarOfTheEngine)
{
	ImGuiContext* context = ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.DisplaySize = ImVec2(1280.f, 720.f);
	unsigned char* pixels = nullptr;
	int width = 0, height = 0;
	io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
	{
		edt::profiler_panel panel;
		for (int i = 0; i < 3; ++i) {
			ImGui::NewFrame();
			panel.render();
			ImGui::EndFrame();
		}
		const ImGuiWindow* window = ImGui::FindWindowByName("Profiler");
		BOOST_REQUIRE(window);
		BOOST_TEST(window->Active);
		BOOST_TEST(window->DC.CursorMaxPos.y > window->DC.CursorStartPos.y);
		BOOST_TEST((ImGui::FindWindowByName("##MainMenuBar") == nullptr));
	}
	ImGui::DestroyContext(context);
}

BOOST_AUTO_TEST_SUITE_END()
