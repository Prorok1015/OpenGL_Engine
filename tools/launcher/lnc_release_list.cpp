#include <snk/launcher/lnc_release_list.h>
#include <boost/json.hpp>
#include <algorithm>
#include <utility>

namespace json = boost::json;

namespace {
	constexpr std::string_view k_download_prefix = "https://github.com/Prorok1015/OpenGL_Engine/releases/download/";
	constexpr std::string_view k_sums_name = "SHA256SUMS.txt";

	std::string text_of(const json::object& object, std::string_view key)
	{
		const json::value* value = object.if_contains(key);
		return value && value->is_string() ? std::string(value->as_string()) : std::string{};
	}

	bool flag_of(const json::object& object, std::string_view key)
	{
		const json::value* value = object.if_contains(key);
		return value && value->is_bool() && value->as_bool();
	}

	std::string as_sha256(std::string_view text)
	{
		std::string out;
		for (const char c : text) {
			if (c >= 'A' && c <= 'F') {
				out += static_cast<char>(c - 'A' + 'a');
			} else if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')) {
				out += c;
			} else {
				return {};
			}
		}
		return out.size() == 64 ? out : std::string{};
	}

	void take_asset(lnc::release_entry& entry, const json::object& asset)
	{
		const std::string name = text_of(asset, "name");
		const std::string url = text_of(asset, "browser_download_url");
		if (!url.starts_with(k_download_prefix)) return;

		if (name == k_sums_name) {
			entry.sums_url = url;
		} else if (name == entry.package_name) {
			entry.package_url = url;
			if (const json::value* size = asset.if_contains("size"); size && size->is_int64() && size->as_int64() > 0) {
				entry.package_size = static_cast<std::uint64_t>(size->as_int64());
			}
			constexpr std::string_view k_algorithm = "sha256:";
			if (const std::string digest = text_of(asset, "digest"); digest.starts_with(k_algorithm)) {
				entry.package_sha256 = as_sha256(std::string_view(digest).substr(k_algorithm.size()));
			}
		}
	}

	std::optional<lnc::release_entry> read_release(const json::object& release)
	{
		lnc::release_entry entry;
		entry.tag = text_of(release, "tag_name");
		const auto version = lnc::parse_tag(entry.tag);
		if (!version || flag_of(release, "draft")) return std::nullopt;

		entry.version = *version;
		entry.prerelease = flag_of(release, "prerelease") || version->candidate.has_value();
		entry.published_at = text_of(release, "published_at");
		entry.notes = text_of(release, "body");
		entry.package_name = "Snake-" + entry.tag + "-windows-x64.zip";
		if (const json::value* assets = release.if_contains("assets"); assets && assets->is_array()) {
			for (const json::value& asset : assets->as_array()) {
				if (asset.is_object()) take_asset(entry, asset.as_object());
			}
		}
		if (entry.package_url.empty() || entry.package_size == 0) return std::nullopt;
		return entry;
	}
}

lnc::release_list lnc::parse_release_list(std::string_view text)
{
	release_list out;
	json::error_code error;
	const json::value root = json::parse(text, error);
	if (error) {
		out.error = "The answer of GitHub is not JSON: " + error.message();
		return out;
	}
	if (!root.is_array()) {
		// A refusal, such as the hourly limit, is an object with a message.
		const std::string message = root.is_object() ? text_of(root.as_object(), "message") : std::string{};
		out.error = message.empty() ? "The answer of GitHub is not a list of releases" : "GitHub: " + message;
		return out;
	}
	for (const json::value& release : root.as_array()) {
		if (!release.is_object()) continue;
		if (auto entry = read_release(release.as_object())) out.releases.push_back(std::move(*entry));
	}
	std::ranges::sort(out.releases, [](const release_entry& a, const release_entry& b) { return a.version > b.version; });
	return out;
}

std::optional<std::string> lnc::find_sum(std::string_view sums, std::string_view file_name)
{
	while (!sums.empty()) {
		const auto end = sums.find('\n');
		std::string_view line = sums.substr(0, end);
		sums.remove_prefix(end == std::string_view::npos ? sums.size() : end + 1);
		if (line.ends_with('\r')) line.remove_suffix(1);

		// "<hash>  <name>", or "<hash> *<name>" for a binary read.
		if (line.size() < 66 || line[64] != ' ' || (line[65] != ' ' && line[65] != '*')) continue;
		if (line.substr(66) != file_name) continue;
		if (std::string hash = as_sha256(line.substr(0, 64)); !hash.empty()) return hash;
	}
	return std::nullopt;
}

lnc::release_list lnc::parse_release_answer(unsigned status, std::string_view body)
{
	release_list out;
	if (status == 200) return parse_release_list(body);
	json::error_code error;
	const json::value root = json::parse(body, error);
	const std::string message = !error && root.is_object() ? text_of(root.as_object(), "message") : std::string{};
	out.error = message.empty() ? "The answer is " + std::to_string(status) + ", not a list of releases"
		: "GitHub: " + message + " (" + std::to_string(status) + ")";
	return out;
}

std::string lnc::package_sum(const release_entry& release, const std::optional<std::string>& sums, std::string& error)
{
	if (!sums) {
		if (release.package_sha256.empty()) error = "The release has no checksum, so it is not installed";
		return release.package_sha256;
	}
	const std::string sum = find_sum(*sums, release.package_name).value_or("");
	if (sum.empty()) {
		error = "The checksums of the release do not name " + release.package_name + ", so it is not installed";
	} else if (!release.package_sha256.empty() && release.package_sha256 != sum) {
		error = "The release and GitHub give different checksums for " + release.package_name + ", so it is not installed";
	}
	return error.empty() ? sum : std::string{};
}
