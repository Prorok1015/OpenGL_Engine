#include <snk/launcher/lnc_install_store.h>
#include <algorithm>
#include <chrono>
#include <fstream>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <utility>

namespace fs = std::filesystem;

namespace {
	constexpr std::string_view k_staging = ".staging-";
	constexpr std::string_view k_checked = ".checked-";
	constexpr std::string_view k_download = ".download-";
	constexpr std::string_view k_partial = ".part";
	constexpr std::string_view k_ready = ".zip";
	// What the package brought where a person works, one line a file.
	constexpr std::string_view k_record = ".launcher-files";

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

	bool is_manifest(const fs::path& file)
	{
		std::string extension = ascii_name(file.extension());
		for (char& c : extension) {
			if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
		}
		return extension == ".snkproj";
	}

	// The sandbox and any project beside it, without what the editor and the build make there: .cache and build at the root of the
	// project or of its code, and the address of the agent server, which a crash leaves behind.
	bool is_project_file(const fs::path& relative)
	{
		if (relative.empty() || *relative.begin() != "projects") return false;
		const std::vector<fs::path> parts(relative.begin(), relative.end());
		const auto at = [&parts](std::size_t i) { return i < parts.size() ? parts[i] : fs::path{}; };
		if (at(2) == ".cache" || at(2) == "build" || (at(2) == "code" && at(3) == "build")) return false;
		return !(at(2) == ".snk" && at(3) == "mcp.json");
	}

	// Asks the file itself: Windows updates the times in a folder's listing late.
	std::string line_of(const fs::path& file, const fs::path& relative, std::error_code& error)
	{
		const auto size = fs::file_size(file, error);
		if (error) return {};
		const auto time = fs::last_write_time(file, error);
		if (error) return {};
		const std::u8string name = relative.generic_u8string();
		return std::to_string(size) + " " + std::to_string(time.time_since_epoch().count()) + " " + std::string(name.begin(), name.end());
	}

	// Calls `take(file, relative)` for every file a person may have made or changed.
	template <class Take>
	std::error_code each_file(const fs::path& version, const Take& take)
	{
		std::error_code error;
		for (fs::recursive_directory_iterator it(version, error), end; !error && it != end; it.increment(error)) {
			std::error_code status;
			if (it->is_directory(status)) continue;
			const fs::path relative = it->path().lexically_relative(version);
			if (is_manifest(relative) || is_project_file(relative)) take(it->path(), relative);
		}
		return error;
	}

	// A program that runs, or a library it uses, cannot be opened for writing. The folder around it can be moved all the same.
	bool is_in_use(const fs::path& version)
	{
		std::error_code error;
		for (fs::directory_iterator it(version / "bin", error), end; !error && it != end; it.increment(error)) {
			const fs::path extension = it->path().extension();
			if (extension != ".exe" && extension != ".dll") continue;
			if (!std::fstream(it->path(), std::ios::in | std::ios::out | std::ios::binary)) return true;
		}
		return false;
	}

	std::string write_record(const fs::path& version)
	{
		std::string text;
		std::error_code unreadable;
		const std::error_code error = each_file(version, [&](const fs::path& file, const fs::path& relative) {
			std::error_code failed;
			text += line_of(file, relative, failed) + "\n";
			if (failed) unreadable = failed;
		});
		std::ofstream out(version / k_record, std::ios::binary | std::ios::trunc);
		out << text;
		out.close();
		if (error || unreadable || !out) return "Cannot list the files of the package";
		return {};
	}

	lnc::removal find_persons_files(const fs::path& version, const std::string& tag)
	{
		lnc::removal out;
		std::ifstream in(version / k_record, std::ios::binary);
		if (!in) {
			out.error = "The launcher did not install " + tag + ", so it cannot tell your files in it from its own";
			out.persons.push_back(version);
			return out;
		}
		std::unordered_set<std::string> packaged;
		for (std::string line; std::getline(in, line);) packaged.insert(line);

		const std::error_code error = each_file(version, [&](const fs::path& file, const fs::path& relative) {
			std::error_code failed;
			if (!packaged.contains(line_of(file, relative, failed)) || failed) out.persons.push_back(file);
		});
		if (error) out.error = "Cannot look through the files of " + tag + ": " + error.message();
		else if (!out.persons.empty()) out.error = "The folder of " + tag + " holds your projects or changes";
		std::ranges::stable_partition(out.persons, is_manifest);
		return out;
	}
}

std::error_code lnc::move_folder(const fs::path& from, const fs::path& to, const try_again& again)
{
	std::error_code error;
	do {
		fs::rename(from, to, error);
	} while (error && again && again());
	return error;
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
		if (!version || !fs::is_directory(it->path(), ignored)) continue;
		const fs::path editor = editor_in(it->path());
		out.push_back({ std::move(tag), *version, editor, !fs::is_regular_file(editor, ignored) });
	}
	std::ranges::sort(out, [](const installed_version& a, const installed_version& b) { return a.version > b.version; });
	return out;
}

std::string lnc::install_store::place_problem(const std::string& tag) const
{
	if (!parse_tag(tag)) return "'" + tag + "' is not a version";
	std::error_code error;
	if (!fs::exists(m_root / tag, error)) return {};
	return fs::is_regular_file(editor_in(m_root / tag), error) ? tag + " is already installed"
		: "What is left of a damaged " + tag + " has to be removed first";
}

fs::path lnc::install_store::staging(const std::string& tag) const
{
	return m_root / (std::string(k_staging) + tag);
}

fs::path lnc::install_store::partial_download(const std::string& tag) const
{
	return m_root / (std::string(k_download) + tag + std::string(k_partial));
}

fs::path lnc::install_store::ready_download(const std::string& tag) const
{
	return m_root / (std::string(k_download) + tag + std::string(k_ready));
}

std::optional<fs::path> lnc::install_store::begin_install(const std::string& tag, std::string& error) const
{
	error = place_problem(tag);
	if (!error.empty()) return std::nullopt;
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

std::string lnc::install_store::finish_install(const std::string& tag, const try_again& again) const
{
	if (std::string problem = place_problem(tag); !problem.empty()) return problem;
	const fs::path unpacked = staging(tag) / "Snake" / tag;
	std::error_code error;
	if (!fs::is_regular_file(editor_in(unpacked), error)) return "The package holds no editor of " + tag;
	if (std::string problem = write_record(unpacked); !problem.empty()) return problem;
	if (const std::error_code failed = move_folder(unpacked, m_root / tag, again)) {
		return "Cannot move " + tag + " into place, another program may be reading its files: " + failed.message();
	}
	fs::remove_all(staging(tag), error);
	return {};
}

lnc::removal lnc::install_store::remove(const std::string& tag, const recycle_folder& recycle, const try_again& again) const
{
	if (!parse_tag(tag)) return { "'" + tag + "' is not a version", {} };
	const fs::path version = m_root / tag;
	std::error_code error;
	if (!fs::is_directory(version, error)) return { tag + " is not installed", {} };
	removal found = find_persons_files(version, tag);
	if (!found.error.empty()) return found;

	const std::string in_use = "Cannot remove " + tag + ", is its editor running?";
	if (is_in_use(version)) return { in_use, {} };
	// Windows refuses to move a folder with an open file in it, and the Recycle Bin could take only a part of it.
	const fs::path checked = m_root / (std::string(k_checked) + tag);
	fs::rename(version, checked, error);
	if (error) return { in_use + " " + error.message(), {} };
	if (const std::error_code failed = move_folder(checked, version, again)) {
		return { "Another program took hold of " + tag + ", start the launcher again: " + failed.message(), {} };
	}
	if (std::string problem = recycle(version); !problem.empty()) return { "Cannot remove " + tag + ": " + problem, {} };
	return {};
}

void lnc::install_store::remove_leftovers() const
{
	// The person may never try that version again.
	const auto old = fs::file_time_type::clock::now() - std::chrono::days(7);
	std::vector<fs::path> entries;
	std::error_code error;
	for (fs::directory_iterator it(m_root, error), end; !error && it != end; it.increment(error)) entries.push_back(it->path());

	for (const fs::path& path : entries) {
		const std::string name = ascii_name(path);
		if (name.starts_with(k_checked)) {
			// A whole version: the launcher ended between the two moves of remove().
			const fs::path version = m_root / name.substr(k_checked.size());
			if (!fs::exists(version, error)) fs::rename(path, version, error);
		} else if (name.starts_with(k_staging) || (name.starts_with(k_download) && name.ends_with(k_partial))) {
			fs::remove_all(path, error);
		} else if (name.starts_with(k_download) && name.ends_with(k_ready)) {
			if (const auto written = fs::last_write_time(path, error); !error && written < old) fs::remove(path, error);
		}
	}
}
