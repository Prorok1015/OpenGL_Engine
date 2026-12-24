#include <snk/editor/edt_editor_extension.h>
#include <snk/editor/edt_panel_base.h>
#include <snk/editor/edt_panel_registry.h>
#include <snk/editor/edt_selection_service.h>
#include <imgui.h>
#include <memory>
#include <string_view>

// The project's editor code: a panel and an inspector renderer registered into the editor. It is built as its own
// library (game_editor) and never reaches the shipping executable. What is registered here is removed when the module
// unloads. See docs/roadmap/design/EDITOR_EXTENSION_API.md in the engine repository for the registries.

namespace {

class hello_panel final : public edt::panel_base
{
public:
	explicit hello_panel(const edt::selection_service& selection) : panel_base("game.hello", "Game"), m_selection(selection) {}

protected:
	void on_render() override
	{
		ImGui::TextUnformatted("This panel comes from the project's game_editor module.");
		ImGui::TextDisabled("%s", m_selection.has_selection() ? "A node is selected." : "Nothing is selected.");
	}

private:
	const edt::selection_service& m_selection;
};

// The inspector of game.spin_desc. `comp.overrides` holds what the file says; a field it lacks has its default.
bool draw_spin(scn::prefab_desc::prefab_comp_node& comp)
{
	float speed = 90.0f;
	if (const auto it = comp.overrides.find("speed"); it != comp.overrides.end() && it->value().is_number()) {
		speed = static_cast<float>(it->value().to_number<double>());
	}
	ImGui::InputFloat("Degrees per second", &speed);
	// The change is taken when the field is left or Enter is pressed: one edit, not one per keystroke.
	if (!ImGui::IsItemDeactivatedAfterEdit()) {
		return false;
	}
	comp.overrides["speed"] = static_cast<double>(speed);
	return true;
}

class project_editor_module final : public edt::editor_extension
{
public:
	std::string_view name() const override { return SNK_GAME_EDITOR_MODULE_NAME; }

	void register_editor(edt::editor_module_context& context) override
	{
		edt::panel_desc panel;
		panel.id = "game.hello";
		panel.title = "Game";
		panel.open_by_default = false;
		panel.panel = std::make_shared<hello_panel>(context.selection());
		context.add_panel(std::move(panel));

		// A desc type of this project, not a built-in one: the editor refuses a second renderer for a built-in type. The
		// type itself is the game module's to register (game_module.cpp).
		context.add_inspector("game.spin_desc", draw_spin);
	}
};

}

SNK_DECLARE_EDITOR_MODULE(project_editor_module)
