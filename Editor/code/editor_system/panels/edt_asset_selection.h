#pragma once
#include <cstddef>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

// The rows picked in the asset browser's open folder (#1209), without ImGui: paths relative to res://, in the order they were
// picked, with the anchor a Shift click spans from. `rows` is what the folder shows now, top to bottom.
namespace edt
{
	// The folder the browser can show after `current` went away (deleted, renamed or moved): `current` or its nearest parent
	// that `exists`; empty is res:// itself.
	std::filesystem::path nearest_existing_folder(std::filesystem::path current, const std::function<bool(const std::filesystem::path&)>& exists);

	class asset_selection
	{
	public:
		// Plain: that row alone. Ctrl: toggles it. Shift: the rows from the anchor to it, instead of the rest. Ctrl+Shift: adds them.
		// A plain or Ctrl click moves the anchor to the row; a Shift click keeps it.
		void click(std::size_t index, bool ctrl, bool shift, const std::vector<std::string>& rows);
		// Drops what is no longer shown (a refresh after an operation, a filter).
		void retain(const std::vector<std::string>& rows);
		void clear();

		bool contains(std::string_view relative) const;
		const std::vector<std::string>& items() const { return m_items; }
		std::size_t size() const { return m_items.size(); }
		bool empty() const { return m_items.empty(); }
		// The row clicked last while it is selected, else the last one picked; empty: none.
		const std::string& primary() const { return m_primary; }
		const std::string& anchor() const { return m_anchor; }

	private:
		void add(const std::string& relative);
		void remove(const std::string& relative);

		std::vector<std::string> m_items;
		std::string m_anchor;
		std::string m_primary;
	};
}
