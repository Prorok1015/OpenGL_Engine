#include "edt_play_breaks.h"
#include "edt_path_text.h"
#include <snk/common/logger/engine_log.h>
#include <snk/project/prj_json_text.h>
#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <algorithm>
#include <format>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

namespace json = boost::json;
namespace fs = std::filesystem;

namespace
{
	constexpr std::int64_t k_version = 1;
	constexpr std::uintmax_t k_max_file_bytes = 64 * 1024;

	std::optional<std::vector<edt::play_break>> read_breaks(const json::value& document)
	{
		const json::object* root = document.if_object();
		const json::value* version = root ? root->if_contains("version") : nullptr;
		if (!version || !version->is_int64() || version->get_int64() != k_version) return std::nullopt;
		const json::value* list = root->if_contains("breaks");
		if (!list || !list->is_array() || list->get_array().size() > edt::play_breaks::k_max_breaks) return std::nullopt;
		std::vector<edt::play_break> out;
		for (const json::value& item : list->get_array()) {
			const json::object* entry = item.if_object();
			const json::value* component = entry ? entry->if_contains("component") : nullptr;
			const json::value* count = entry ? entry->if_contains("count") : nullptr;
			const json::value* enabled = entry ? entry->if_contains("enabled") : nullptr;
			if (!component || !component->is_string() || !count || !count->is_int64() || count->get_int64() < 0
				|| !enabled || !enabled->is_bool()) {
				return std::nullopt;
			}
			out.push_back({ std::string(component->get_string()), static_cast<std::uint64_t>(count->get_int64()), enabled->get_bool() });
		}
		return out;
	}
}

edt::play_breaks::play_breaks(fs::path file)
	: m_file(std::move(file))
{
	load();
}

bool edt::play_breaks::watching() const
{
	return std::ranges::any_of(m_breaks, &play_break::enabled);
}

void edt::play_breaks::load()
{
	std::error_code ec;
	if (m_file.empty()) return;
	m_problem.clear();
	m_breaks.clear();
	m_more.clear();
	if (!fs::exists(m_file, ec)) return;
	std::optional<std::vector<play_break>> read;
	if (const std::uintmax_t size = fs::file_size(m_file, ec); !ec && size <= k_max_file_bytes) {
		std::ifstream in(m_file, std::ios::binary);
		const std::string text{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
		boost::system::error_code parse_ec;
		const json::value document = json::parse(text, parse_ec);
		if (!parse_ec) read = read_breaks(document);
	}
	if (!read) {
		m_problem = std::format("'{}' is broken or was written by a newer editor: its breaks are off", utf8_of(m_file));
		egLOG_WARN("play", "{}", m_problem);
		return;
	}
	m_breaks = std::move(*read);
	m_more.assign(m_breaks.size(), false);
}

void edt::play_breaks::restart()
{
	load();
	m_more.assign(m_breaks.size(), false);
}

std::optional<std::string> edt::play_breaks::set(std::vector<play_break> breaks)
{
	if (breaks.size() > k_max_breaks) return std::format("more than {} breaks", k_max_breaks);
	for (const play_break& entry : breaks) {
		if (entry.component.size() > k_max_name) return "a component name is too long";
	}
	std::vector<bool> more(breaks.size(), false);
	for (std::size_t i = 0; i < breaks.size(); ++i) {
		const auto before = std::ranges::find(m_breaks, breaks[i]);
		if (before != m_breaks.end()) more[i] = m_more[static_cast<std::size_t>(before - m_breaks.begin())];
	}
	if (!m_file.empty()) {
		json::array list;
		for (const play_break& entry : breaks) {
			list.push_back(json::object{ { "component", entry.component }, { "count", static_cast<std::int64_t>(entry.count) },
				{ "enabled", entry.enabled } });
		}
		std::error_code ec;
		fs::create_directories(m_file.parent_path(), ec);
		const std::string text = json::serialize(json::object{ { "version", k_version }, { "breaks", std::move(list) } }) + "\n";
		if (std::optional<std::string> error = prj::write_text_atomically(m_file, text)) return error;
	}
	m_breaks = std::move(breaks);
	m_more = std::move(more);
	m_problem.clear();
	return std::nullopt;
}

std::optional<std::string> edt::play_breaks::check(const count_fn& count)
{
	std::optional<std::string> fired;
	for (std::size_t i = 0; i < m_breaks.size(); ++i) {
		const play_break& entry = m_breaks[i];
		if (!entry.enabled) continue;
		const std::optional<std::uint64_t> found = count(entry.component);
		const bool more = found && *found > entry.count;
		if (more && !m_more[i] && !fired) fired = std::format("{}: {} > {}", entry.component, *found, entry.count);
		m_more[i] = more;
	}
	return fired;
}
