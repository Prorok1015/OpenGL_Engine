#include "edt_sdk_configure.h"
#include "edt_path_text.h"
#include <snk/project/prj_cmake_presets.h>
#include <boost/json/object.hpp>
#include <boost/json/value.hpp>
#include <format>
#include <fstream>
#include <system_error>

namespace json = boost::json;
namespace fs = std::filesystem;

namespace {
	constexpr const char* k_sdk_stamp = "snk_sdk_version.txt";

	std::string first_line_with(const fs::path& file, std::string_view prefix)
	{
		std::ifstream in(file);
		for (std::string line; std::getline(in, line);) {
			if (!line.empty() && line.back() == '\r') line.pop_back();
			if (line.starts_with(prefix)) return line.substr(prefix.size());
		}
		return {};
	}

	std::string sdk_version_of(const fs::path& sdk_dir)
	{
		std::string value = first_line_with(sdk_dir / "snake_sdkConfigVersion.cmake", "set(PACKAGE_VERSION \"");
		return value.substr(0, value.find('"'));
	}

	void replace_all(std::string& text, std::string_view what, const std::string& with)
	{
		for (std::size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + with.size())) {
			text.replace(at, what.size(), with);
		}
	}

	std::string user_binary_dir_of(const fs::path& code, const std::string& preset)
	{
		const auto user = prj::read_user_presets(code);
		if (!user.doc.is_object()) return {};
		const json::value* list = user.doc.as_object().if_contains("configurePresets");
		if (!list || !list->is_array()) return {};
		for (const json::value& entry : list->as_array()) {
			const json::object* object = entry.if_object();
			const json::value* name = object ? object->if_contains("name") : nullptr;
			if (!name || !name->is_string() || std::string_view(name->as_string()) != preset) continue;
			const json::value* dir = object->if_contains("binaryDir");
			return dir && dir->is_string() ? std::string(dir->as_string()) : std::string{};
		}
		return {};
	}

	// Where CMake configures `preset`: its binaryDir, the one of user-<cfg> included (Build Settings makes those build in
	// <cfg>'s tree). The template's build/<cfg> when the presets do not say; empty when it holds a macro not expanded here.
	fs::path preset_build_dir(const fs::path& root, const std::string& preset)
	{
		constexpr std::string_view k_user_prefix = "user-";
		const fs::path code = root / "code";
		const std::string cfg = preset.starts_with(k_user_prefix) ? preset.substr(k_user_prefix.size()) : preset;
		std::string dir = cfg != preset ? user_binary_dir_of(code, preset) : std::string{};
		if (dir.empty()) {
			const auto main = prj::load_cmake_presets(code / prj::k_cmake_presets_file_name);
			const prj::configure_preset* found = main.presets ? main.presets->find_configure(cfg) : nullptr;
			if (found) dir = found->binary_dir;
		}
		if (dir.empty()) return root / "build" / cfg;
		const std::u8string code_text = code.generic_u8string();
		const std::u8string root_text = root.generic_u8string();
		replace_all(dir, "${sourceDir}", { code_text.begin(), code_text.end() });
		replace_all(dir, "${sourceParentDir}", { root_text.begin(), root_text.end() });
		replace_all(dir, "${sourceDirName}", "code");
		replace_all(dir, "${presetName}", preset);
		if (dir.find('$') != std::string::npos) return {};
		const fs::path path(std::u8string(dir.begin(), dir.end()));
		return (path.is_absolute() ? path : code / path).lexically_normal();
	}

	// The folder the entry `prefix` of a cache names when it is not `now`; empty when it is, or when there is no such entry.
	std::string other_folder(const fs::path& cache, std::string_view prefix, const fs::path& now)
	{
		const std::string cached = first_line_with(cache, prefix);
		std::error_code ec;
		if (cached.empty() || (fs::equivalent(fs::path(std::u8string(cached.begin(), cached.end())), now, ec) && !ec)) return {};
		return cached;
	}

	// CMake refuses a cache that came with a copied or moved project (#2133). Empty when it was made for these folders.
	std::string moved_from(const fs::path& build_dir, const fs::path& code)
	{
		const fs::path cache = build_dir / "CMakeCache.txt";
		std::string from = other_folder(cache, "CMAKE_CACHEFILE_DIR:INTERNAL=", build_dir);
		return from.empty() ? other_folder(cache, "CMAKE_HOME_DIRECTORY:INTERNAL=", code) : from;
	}

	// Empty when the preset's cache was made with this SDK, or when there is no cache to tell.
	std::string sdk_change(const fs::path& build_dir, const fs::path& sdk_dir, const std::string& version)
	{
		const std::string entry = first_line_with(build_dir / "CMakeCache.txt", "snake_sdk_DIR:");
		const std::size_t equals = entry.find('=');
		if (equals == std::string::npos) return {};
		const std::string cached = entry.substr(equals + 1);
		if (cached.empty() || cached.ends_with("-NOTFOUND")) return {};
		std::error_code ec;
		if (!fs::equivalent(fs::path(std::u8string(cached.begin(), cached.end())), sdk_dir, ec) || ec) {
			return std::format("it was configured with the SDK in '{}', now '{}'", cached, edt::utf8_of(sdk_dir));
		}
		const std::string built_with = first_line_with(build_dir / k_sdk_stamp, "");
		// No note of the version: an editor older than the note configured it.
		if (version.empty() || built_with == version) return {};
		return std::format("it was configured with SDK {}, now {}", built_with.empty() ? "of an unknown version" : built_with, version);
	}
}

edt::sdk_configure::sdk_configure(const fs::path& root, const std::string& preset, const fs::path& sdk_dir)
	: m_preset(preset)
	, m_sdk_dir(sdk_dir)
{
	// Absolute: CMake would read a relative one from code/, not from where the editor runs.
	std::error_code ec;
	if (const fs::path absolute = fs::absolute(sdk_dir, ec); !ec) m_sdk_dir = absolute;
	m_build_dir = preset_build_dir(root, preset);
	m_version = sdk_version_of(m_sdk_dir);
	if (m_build_dir.empty()) return;
	if (const std::string from = moved_from(m_build_dir, root / "code"); !from.empty()) {
		m_notice = std::format("-- The project of preset '{}' moved (it was configured in '{}'): configuring from scratch, "
			"cache settings made by hand are dropped", preset, from);
	} else if (const std::string changed = sdk_change(m_build_dir, m_sdk_dir, m_version); !changed.empty()) {
		m_notice = std::format("-- The engine SDK of preset '{}' changed ({}): configuring from scratch, "
			"cache settings made by hand are dropped", preset, changed);
	}
}

std::vector<std::string> edt::sdk_configure::args(bool fresh) const
{
	// A cached snake_sdk_DIR wins over the environment, so an updated editor would build against its old SDK.
	const std::u8string sdk_text = m_sdk_dir.generic_u8string();
	std::vector<std::string> out{ "--preset", m_preset, "-Dsnake_sdk_DIR:PATH=" + std::string(sdk_text.begin(), sdk_text.end()) };
	if (fresh || !m_notice.empty()) out.push_back("--fresh");
	return out;
}

void edt::sdk_configure::note_configured() const
{
	std::error_code ec;
	if (!m_version.empty() && fs::is_directory(m_build_dir, ec)) {
		std::ofstream(m_build_dir / k_sdk_stamp, std::ios::trunc) << m_version << '\n';
	}
}
