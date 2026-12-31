#include <snk/launcher/lnc_version.h>
#include <boost/json.hpp>
#include <charconv>
#include <system_error>
#include <tuple>

namespace {
	std::optional<int> parse_number(std::string_view text)
	{
		if (text.empty() || (text.size() > 1 && text.front() == '0')) return std::nullopt;
		for (const char c : text) {
			if (c < '0' || c > '9') return std::nullopt;
		}
		int value = 0;
		const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
		if (error != std::errc{} || end != text.data() + text.size()) return std::nullopt;
		return value;
	}

	std::optional<lnc::release_version> parse_triple(std::string_view text)
	{
		const auto first = text.find('.');
		if (first == std::string_view::npos) return std::nullopt;
		const auto second = text.find('.', first + 1);
		if (second == std::string_view::npos) return std::nullopt;

		const auto major = parse_number(text.substr(0, first));
		const auto minor = parse_number(text.substr(first + 1, second - first - 1));
		const auto patch = parse_number(text.substr(second + 1));
		if (!major || !minor || !patch) return std::nullopt;
		return lnc::release_version{ *major, *minor, *patch, std::nullopt };
	}
}

std::strong_ordering lnc::release_version::operator<=>(const release_version& other) const
{
	if (const auto order = std::tie(major, minor, patch) <=> std::tie(other.major, other.minor, other.patch); order != 0) return order;
	if (candidate.has_value() != other.candidate.has_value()) {
		return candidate ? std::strong_ordering::less : std::strong_ordering::greater;
	}
	return candidate.value_or(0) <=> other.candidate.value_or(0);
}

std::optional<lnc::release_version> lnc::parse_tag(std::string_view tag)
{
	if (!tag.starts_with('v')) return std::nullopt;
	tag.remove_prefix(1);

	constexpr std::string_view k_candidate = "-rc.";
	const auto dash = tag.find(k_candidate);
	auto version = parse_triple(tag.substr(0, dash));
	if (version && dash != std::string_view::npos) {
		version->candidate = parse_number(tag.substr(dash + k_candidate.size()));
		if (!version->candidate) return std::nullopt;
	}
	return version;
}

lnc::project_fit lnc::compare_project(const release_version& project, const release_version& editor)
{
	const auto order = std::tie(project.major, project.minor) <=> std::tie(editor.major, editor.minor);
	if (order < 0) return project_fit::project_older;
	if (order > 0) return project_fit::project_newer;
	return project_fit::same;
}

std::optional<lnc::release_version> lnc::project_version(std::string_view manifest_json)
{
	namespace json = boost::json;
	json::error_code error;
	const json::value root = json::parse(manifest_json, error);
	if (error || !root.is_object()) return std::nullopt;
	const json::value* version = root.as_object().if_contains("engine_version");
	if (!version || !version->is_string()) return std::nullopt;
	return parse_triple(version->as_string());
}

std::optional<lnc::known_version> lnc::version_for(const release_version& project, const std::vector<known_version>& known)
{
	const known_version* best = nullptr;
	const auto better = [](const known_version& a, const known_version& b) {
		if (a.installed != b.installed) return a.installed;
		if (a.prerelease != b.prerelease) return b.prerelease;
		return a.version > b.version;
	};
	for (const known_version& entry : known) {
		if (compare_project(project, entry.version) != project_fit::same) continue;
		if (!best || better(entry, *best)) best = &entry;
	}
	return best ? std::optional(*best) : std::nullopt;
}
