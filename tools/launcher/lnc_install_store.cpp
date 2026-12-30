#include <snk/launcher/lnc_install_store.h>
#include <algorithm>
#include <string_view>
#include <system_error>
#include <utility>

namespace fs = std::filesystem;

namespace {
	constexpr std::string_view k_staging = ".staging-";
	constexpr std::string_view k_removed = ".removed-";
	constexpr std::string_view k_download = ".download-";

	fs::path editor_in(const fs::path& version)
	{
		return version / "bin" / "editor.exe";
	}

	// path::string() throws on Windows for a name outside the code page; no folder of ours has one.
	std::string ascii_name(const fs::path& path)
	{
		std::string out;
		const fs::path name = path.filename();
		for (const auto c : name.native()) {
			if (c <= 0 || c > 0x7E) return {};
			out += static_cast<char>(c);
		}
		return out;
	}
}

lnc::install_store::install_store(fs::path root)
	: m_root(std::move(root))
{
}

std::vector<lnc::installed_version> lnc::install_store::installed() const
{
	std::vector<installed_version> out;
	std::error_code error;
	for (fs::directory_iterator it(m_root, error), end; !error && it != end; it.increment(error)) {
		std::string tag = ascii_name(it->path());
		const auto version = parse_tag(tag);
		std::error_code ignored;
		if (!version || !fs::is_regular_file(editor_in(it->path()), ignored)) continue;
		out.push_back({ std::move(tag), *version, editor_in(it->path()) });
	}
	std::ranges::sort(out, [](const installed_version& a, const installed_version& b) { return a.version > b.version; });
	return out;
}

fs::path lnc::install_store::staging(const std::string& tag) const
{
	return m_root / (std::string(k_staging) + tag);
}

fs::path lnc::install_store::download_file(const std::string& tag) const
{
	return m_root / (std::string(k_download) + tag + ".part");
}

std::optional<fs::path> lnc::install_store::begin_install(const std::string& tag, std::string& error) const
{
	if (!parse_tag(tag)) {
		error = "'" + tag + "' is not a version";
		return std::nullopt;
	}
	const fs::path folder = staging(tag);
	std::error_code failed;
	fs::remove_all(folder, failed);
	if (!failed) fs::create_directories(folder, failed);
	if (failed) {
		error = "Cannot prepare the install folder: " + failed.message();
		return std::nullopt;
	}
	return folder;
}

std::string lnc::install_store::finish_install(const std::string& tag) const
{
	if (!parse_tag(tag)) return "'" + tag + "' is not a version";
	const fs::path unpacked = staging(tag) / "Snake" / tag;
	std::error_code error;
	if (!fs::is_regular_file(editor_in(unpacked), error)) return "The package holds no editor of " + tag;
	if (fs::exists(m_root / tag, error)) return tag + " is already installed";
	fs::rename(unpacked, m_root / tag, error);
	if (error) return "Cannot move " + tag + " into place: " + error.message();
	fs::remove_all(staging(tag), error);
	return {};
}

std::string lnc::install_store::remove(const std::string& tag) const
{
	if (!parse_tag(tag)) return "'" + tag + "' is not a version";
	const fs::path removed = m_root / (std::string(k_removed) + tag);
	std::error_code error;
	fs::remove_all(removed, error);
	// Windows refuses to rename a folder with a running program in it, so a version in use stays whole.
	fs::rename(m_root / tag, removed, error);
	if (error) return "Cannot remove " + tag + ", is its editor running? " + error.message();
	fs::remove_all(removed, error);
	return {};
}

void lnc::install_store::remove_leftovers() const
{
	std::vector<fs::path> leftovers;
	std::error_code error;
	for (fs::directory_iterator it(m_root, error), end; !error && it != end; it.increment(error)) {
		const std::string name = ascii_name(it->path());
		if (name.starts_with(k_staging) || name.starts_with(k_removed) || name.starts_with(k_download)) leftovers.push_back(it->path());
	}
	for (const fs::path& path : leftovers) {
		fs::remove_all(path, error);
	}
}
