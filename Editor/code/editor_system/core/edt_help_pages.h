#pragma once
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace edt
{
	// The user guide as HTML files beside the editor (edt://help/, made by tools/docs/build_help.py when the editor is
	// installed), opened in the browser without a network (#2300). An editor run from its build tree has none.
	class help_pages
	{
	public:
		struct ports
		{
			// Where the page ("editor/windows.html") is on the disk; nullopt: there is no such page.
			std::function<std::optional<std::filesystem::path>(std::string_view page)> file_of;
			// Opens the file with the system's program for it; why not, or empty.
			std::function<std::string(const std::filesystem::path& file)> open;
			// Tells the person that it did not open.
			std::function<void(const std::string& why)> report;
		};

		explicit help_pages(ports from);

		// Asked once, when the editor starts.
		bool available() const { return m_available; }
		void open_contents() const;
		// The section of the window; the list of windows for one without its own (a document's).
		void open_window(std::string_view panel_id) const;

	private:
		void open(std::string_view page) const;

		ports m_ports;
		bool m_available = false;
	};
}
