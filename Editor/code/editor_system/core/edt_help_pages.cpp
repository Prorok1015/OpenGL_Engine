#include "edt_help_pages.h"
#include <algorithm>
#include <format>
#include <utility>

namespace {
	constexpr std::string_view k_contents = "index.html";
	constexpr std::string_view k_windows = "editor/windows.html";

	// The id of a document's window is made of its file: never a part of a path.
	bool is_plain(std::string_view panel_id)
	{
		return !panel_id.empty() && std::ranges::all_of(panel_id, [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; });
	}
}

edt::help_pages::help_pages(ports from)
	: m_ports(std::move(from))
	, m_available(m_ports.file_of(k_contents).has_value())
{
}

void edt::help_pages::open_contents() const
{
	open(k_contents);
}

void edt::help_pages::open_window(std::string_view panel_id) const
{
	const std::string page = is_plain(panel_id) ? std::format("window/{}.html", panel_id) : std::string{};
	open(!page.empty() && m_ports.file_of(page) ? std::string_view{ page } : k_windows);
}

void edt::help_pages::open(std::string_view page) const
{
	const std::optional<std::filesystem::path> file = m_ports.file_of(page);
	const std::string why = file ? m_ports.open(*file) : std::format("the page '{}' is not installed", page);
	if (!why.empty()) m_ports.report(std::format("Help did not open: {}", why));
}
