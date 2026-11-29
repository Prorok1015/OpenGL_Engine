#include "edt_asset_selection.h"
#include <algorithm>
#include <set>

std::filesystem::path edt::nearest_existing_folder(std::filesystem::path current, const std::function<bool(const std::filesystem::path&)>& exists)
{
	while (!current.empty() && !exists(current)) current = current.parent_path();
	return current;
}

void edt::asset_selection::add(const std::string& relative)
{
	if (!contains(relative)) m_items.push_back(relative);
}

void edt::asset_selection::remove(const std::string& relative)
{
	std::erase(m_items, relative);
}

bool edt::asset_selection::contains(std::string_view relative) const
{
	return std::ranges::find(m_items, relative) != m_items.end();
}

void edt::asset_selection::clear()
{
	m_items.clear();
	m_anchor.clear();
	m_primary.clear();
}

void edt::asset_selection::click(std::size_t index, bool ctrl, bool shift, const std::vector<std::string>& rows)
{
	if (index >= rows.size()) return;
	const std::string& row = rows[index];
	if (!shift) {
		if (!ctrl) m_items.clear();
		if (ctrl && contains(row)) {
			remove(row);
		} else {
			add(row);
		}
		m_anchor = row;
		m_primary = contains(row) ? row : (m_items.empty() ? std::string{} : m_items.back());
		return;
	}
	const auto anchor = std::ranges::find(rows, m_anchor);
	const std::size_t from = anchor == rows.end() ? index : static_cast<std::size_t>(anchor - rows.begin());
	if (anchor == rows.end()) m_anchor = row;
	if (!ctrl) m_items.clear();
	const std::size_t low = std::min(from, index);
	const std::size_t high = std::max(from, index);
	for (std::size_t i = low; i <= high; ++i) add(rows[i]);
	m_primary = row;
}

void edt::asset_selection::retain(const std::vector<std::string>& rows)
{
	const std::set<std::string_view> listed(rows.begin(), rows.end());
	const auto shown = [&](const std::string& relative) { return listed.contains(relative); };
	std::erase_if(m_items, [&](const std::string& relative) { return !shown(relative); });
	if (!shown(m_anchor)) m_anchor.clear();
	if (!contains(m_primary)) m_primary = m_items.empty() ? std::string{} : m_items.back();
}
