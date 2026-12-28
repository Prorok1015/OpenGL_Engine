#pragma once
#include "edt_strings_setup.h"

#include <snk/editor/edt_panel_base.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <vector>

namespace edt
{
	class strings_document;

	// The window of a strings_document: keys against languages. Draws only; the document does the work.
	class strings_panel : public panel_base
	{
	public:
		struct ports
		{
			// The open document; null: none.
			std::function<strings_document*()> document;
			// The window is on screen without one: open it. Empty, or why it could not be.
			std::function<std::string()> open;
			std::function<void()> save;
			std::function<void()> keep_edits;
			std::function<void()> reload;
			std::function<void()> close;
			std::function<void()> show_manifest;
			// The project has no manifest at all: the window offers to make one.
			std::function<bool()> missing = {};
			std::function<strings_setup_result(const std::string& code, const std::string& name, bool connect)> create = {};
			std::function<strings_setup_result(const std::string& code, const std::string& name, bool connect)> add_language = {};
			std::function<void()> export_csv = {};
			std::function<void()> import_csv = {};
			// Where a cell was drawn, by "key/language/form", for a test that clicks it; null: nobody asks.
			std::function<void(const std::string& cell, float x, float y)> on_cell = {};
		};

		explicit strings_panel(ports from);
		// Opens the form of a new language once the window has settled, for a screenshot of it.
		void show_add_language() { m_open_add_in = 5; }

	protected:
		void on_before_begin() override;
		void on_render() override;
		void on_hidden() override;

	private:
		struct row
		{
			std::string key;
			std::size_t form = 0;
			// The key of a plural string: opens its forms.
			bool header = false;
		};

		struct cell
		{
			std::string key;
			std::string language;
			std::size_t form = 0;
			std::string text;
			bool focus = true;
			// Of the document when the field opened: another one means the cell was taken in or changed under it.
			std::uint64_t generation = 0;
			bool drawn = false;
		};

		void end_edit();

		void draw_toolbar(strings_document& document);
		void draw_add_key(strings_document& document);
		void draw_add_language(strings_document& document);
		void draw_setup();
		using setup_step = std::function<strings_setup_result(const std::string& code, const std::string& name, bool connect)>;
		// The button of a step and, when a table of the language is there already, the question to connect it. True: done.
		bool draw_setup_button(const char* label, const setup_step& step);
		// The field of the code: what was said about another code goes with it.
		void draw_code_field(const char* label, const char* hint);
		void report_item(const char* name) const;
		void draw_table(strings_document& document);
		void draw_cell(strings_document& document, const row& shown, const std::string& language);
		void rebuild(const strings_document& document);

		ports m_ports;
		std::vector<row> m_rows;
		std::set<std::string> m_open_keys;
		// The languages whose columns were on screen last frame: what "missing" is about.
		std::vector<std::string> m_visible;
		std::string m_search;
		bool m_missing_only = false;
		cell m_edit;
		bool m_editing = false;
		// An id a field: what ImGui keeps of one goes to no other.
		int m_session = 0;
		std::uint64_t m_built_generation = 0;
		bool m_stale = true;
		std::string m_problem;

		std::string m_new_key;
		std::string m_new_text;
		std::size_t m_new_table = 0;
		bool m_new_plural = false;
		std::string m_new_problem;

		std::string m_language_code;
		std::string m_language_name;
		std::string m_language_problem;
		// The table the last step found there already; empty: nothing is asked.
		std::string m_connect;
		std::string m_notice;
		// Frames until the form opens by itself: a window that takes the focus would close a popup opened at once.
		int m_open_add_in = 0;
	};
}
