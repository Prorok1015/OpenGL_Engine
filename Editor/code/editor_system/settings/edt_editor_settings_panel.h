#pragma once
#include "../autosave/edt_autosave_settings.h"
#include "../controller/edt_timeline_settings.h"
#include "../modeller/edt_modeller_settings.h"
#include <snk/editor/edt_panel_base.h>
#include <snk/editor/edt_search_sources.h>

#include <array>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace edt
{
	class reveal_highlight;
	class theme_settings_model;

	// What the window's Autosave section reads and changes (#1186); without `get` and `set` the section is not shown.
	struct autosave_settings_port
	{
		std::function<autosave_settings()> get;
		// Applies the settings and stores them in the person's settings; the error, empty when they were written.
		std::function<std::string(const autosave_settings&)> set;
		// Why autosave writes nothing whatever the settings say (cfg editor/autosave, no project); empty: nothing.
		std::function<std::string()> blocked;
	};

	// What the window's Modeller section reads and changes (#1013): the snap steps of the mesh gizmo.
	struct modeller_settings_port
	{
		std::function<modeller_settings()> get;
		// Applies the settings and stores them in the person's settings; the error, empty when they were written.
		std::function<std::string(const modeller_settings&)> set;
	};

	// What the window's Timeline section reads and changes (#1989): the step keys snap to.
	struct timeline_settings_port
	{
		std::function<timeline_settings()> get;
		// Applies the step and stores it in the person's settings; the error, empty when it was written.
		std::function<std::string(float)> set_snap;
	};

	// The fields of the Editor Settings window as the search index knows them (#1510); `reveal` opens the window. Keep it in step
	// with what the window draws: a new field of the window is a new entry here.
	std::vector<settings_search_entry> editor_settings_search_entries(std::function<bool(const std::string& label)> reveal);

	// "Editor Settings" (#1109): the theme, chosen from the shipped presets and the person's own, and the editor of a
	// preset of edt://themes/ (colors, sizes, font), shown at once and written by Save. Only draws theme_settings_model.
	class editor_settings_panel final : public panel_base
	{
	public:
		static constexpr const char* k_id = "editor_settings";
		static constexpr const char* k_title = "Editor Settings";

		explicit editor_settings_panel(theme_settings_model& model);

		void focus() { m_focus = true; }
		void set_highlight(reveal_highlight* highlight) { m_highlight = highlight; }
		// Search (#1511): opens the sections and scrolls to the field of the search entry with this label and frames it for a moment.
		void reveal_field(const std::string& label);
		void set_autosave(autosave_settings_port port) { m_autosave = std::move(port); }
		void set_modeller(modeller_settings_port port) { m_modeller = std::move(port); }
		void set_timeline(timeline_settings_port port) { m_timeline = std::move(port); }

	protected:
		void on_before_begin() override;
		void on_render() override;

	private:
		void draw_theme_list();
		void draw_preset_editor();
		void draw_save_bar();
		void draw_duplicate();
		void draw_autosave();
		void draw_modeller();
		void draw_timeline();
		void mark(std::string_view label);
		void open_if_revealed();

		theme_settings_model& m_model;
		std::array<char, 65> m_new_name{};
		bool m_focus = false;
		reveal_highlight* m_highlight = nullptr;
		std::string m_target;
		bool m_scroll_to_target = false;
		bool m_open_sections = false;
		autosave_settings_port m_autosave;
		modeller_settings_port m_modeller;
		timeline_settings_port m_timeline;
		std::string m_timeline_message;
		std::string m_modeller_message;
		std::string m_autosave_message;
		// The interval being typed: taken when the field is left.
		int m_interval_edit = 0;
		bool m_interval_active = false;
	};
}
