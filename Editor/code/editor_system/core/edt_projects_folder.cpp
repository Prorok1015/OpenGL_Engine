#include "edt_projects_folder.h"
#include "edt_data_protocol.h"
#include "edt_settings.h"
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <cstdlib>
#include <string>
#include <string_view>
#include <system_error>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#endif

namespace {
	constexpr std::string_view k_settings_file = "new_project.json";
	constexpr std::string_view k_folder_key = "folder";

	std::filesystem::path personal_folder()
	{
#ifdef _WIN32
		wchar_t documents[MAX_PATH] = {};
		if (FAILED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, SHGFP_TYPE_CURRENT, documents))) return {};
		return documents;
#else
		const char* home = std::getenv("HOME");
		return home ? std::filesystem::path{ home } : std::filesystem::path{};
#endif
	}

	std::filesystem::path real_path(const std::filesystem::path& path)
	{
		std::error_code ec;
		const std::filesystem::path absolute = std::filesystem::absolute(path, ec);
		std::filesystem::path real = std::filesystem::weakly_canonical(absolute, ec);
		return ec ? absolute.lexically_normal() : real;
	}
}

std::filesystem::path edt::editor_folder_of(const std::filesystem::path& program)
{
	const std::filesystem::path folder = program.parent_path();
	const std::filesystem::path package = folder.parent_path();
	return folder.filename() == "bin" && package.has_filename() ? package : folder;
}

std::filesystem::path edt::default_projects_folder()
{
	const std::filesystem::path personal = personal_folder();
	return personal.is_absolute() ? personal / "Snake Projects" : default_user_data_dir() / "projects";
}

bool edt::is_in_folder(const std::filesystem::path& folder, const std::filesystem::path& path)
{
	if (folder.empty() || path.empty()) return false;
#ifdef _WIN32
	return fs_paths::is_inside_any_case(real_path(folder), real_path(path));
#else
	return fs_paths::is_inside(real_path(folder), real_path(path));
#endif
}

std::filesystem::path edt::choose_projects_folder(const projects_folder_choices& choices)
{
	for (const std::filesystem::path* folder : { &choices.last_used, &choices.beside_open_project }) {
		std::error_code ec;
		if (std::filesystem::is_directory(*folder, ec) && !is_in_folder(choices.editor, *folder)) return *folder;
	}
	return choices.fallback;
}

std::filesystem::path edt::existing_folder_at(std::filesystem::path path)
{
	std::error_code ec;
	while (!std::filesystem::is_directory(path, ec) && path.has_relative_path()) path = path.parent_path();
	return path;
}

std::filesystem::path edt::read_projects_folder(res::resource_system& res)
{
	boost::json::error_code ec;
	const boost::json::value stored = boost::json::parse(read_setting(res, k_settings_file).value_or(std::string{}), ec);
	if (ec || !stored.is_object()) return {};
	const boost::json::value* folder = stored.as_object().if_contains(k_folder_key);
	return folder && folder->is_string() ? fs_paths::path_from_utf8(folder->as_string()) : std::filesystem::path{};
}

void edt::remember_projects_folder(res::resource_system& res, const std::filesystem::path& folder)
{
	const boost::json::object stored{ { k_folder_key, fs_paths::utf8_of(folder) } };
	if (!write_setting(res, k_settings_file, boost::json::serialize(stored))) {
		egLOG_WARN("Editor/Project", "the folder of the new project was not remembered");
	}
}
