#pragma once
#include <snk/editor/edt_search_index.h>

#include <array>
#include <functional>
#include <string>
#include <vector>

namespace gui { struct theme_semantic_colors; }

namespace edt
{
	// The search field (#1511): Ctrl+K opens a popup with a text field and the results of the editor's search index grouped by
	// kind; Enter or a click goes to the result (runs the command, or calls the result's reveal) and closes it, Esc closes it.
	class search_popup
	{
	public:
		struct ports
		{
			search_index& index;
			std::function<const gui::theme_semantic_colors&()> colors;
			// A command result runs through the action registry as a menu click does; false: it did not run.
			std::function<bool(const std::string&)> run_command;
		};

		explicit search_popup(ports from);

		// Ignored while the popup is open: a repeated key must not clear what was typed.
		void open();
		bool is_open() const { return m_open; }
		void draw();

		// The results as the popup lists them: by kind (commands first, notices last), the order inside a kind kept.
		static std::vector<search_hit> group_by_kind(std::vector<search_hit> hits);
		static const char* kind_heading(search_kind kind);

		// Goes to a result: runs its command, else calls its reveal. False: nothing to do or it failed (the message says so).
		bool choose(const search_hit& hit);

		const std::vector<search_hit>& hits() const { return m_hits; }
		std::size_t selected() const { return m_selected; }
		void set_text(std::string_view text);
		void move_selection(int step);
		// Puts the window with this title forward on the next frames (a window the go-to just opened exists by then).
		void focus_window(const std::string& title);
		const std::string& message() const { return m_message; }

	private:
		void refresh(bool keep_selection);

		ports m_ports;
		bool m_open = false;
		bool m_open_requested = false;
		bool m_focus_input = false;
		std::array<char, 129> m_text{};
		std::vector<search_hit> m_hits;
		std::size_t m_selected = 0;
		bool m_scroll_to_selected = false;
		std::string m_message;
		std::string m_focus_window;
		int m_focus_frames = 0;
		double m_next_refresh = 0.0;
	};
}
