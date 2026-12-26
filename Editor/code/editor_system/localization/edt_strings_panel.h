#pragma once
#include <snk/editor/edt_panel_base.h>

#include <cstddef>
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
			std::function<void()> overwrite;
			std::function<void()> reload;
			std::function<void()> close;
			std::function<void()> show_manifest;
		};

		explicit strings_panel(ports from);

	protected:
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
		};

		void draw_toolbar(strings_document& document);
		void draw_add_key(strings_document& document);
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
		std::uint64_t m_built_generation = 0;
		bool m_stale = true;
		std::string m_problem;

		std::string m_new_key;
		std::string m_new_text;
		std::size_t m_new_table = 0;
		bool m_new_plural = false;
		std::string m_new_problem;
	};
}
