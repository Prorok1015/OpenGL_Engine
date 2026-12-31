#pragma once
#include <filesystem>
#include <snk/resource/res_system.h>

namespace edt {

	// Where File > New Project proposes to make a project (#2316). Never inside the editor's own folder: a person deletes it
	// with that version of the editor, and the project with it.

	// The unpacked package of an editor whose program is <package>/bin/editor; the program's folder in a build tree.
	std::filesystem::path editor_folder_of(const std::filesystem::path& program);

	// "Snake Projects" in the person's Documents (Windows) or home folder. Not created here.
	std::filesystem::path default_projects_folder();

	// Links resolved; on Windows the case of ASCII letters does not matter.
	bool is_in_folder(const std::filesystem::path& folder, const std::filesystem::path& path);

	struct projects_folder_choices
	{
		std::filesystem::path editor;
		// Empty: none was made yet.
		std::filesystem::path last_used;
		// Empty: no project is open.
		std::filesystem::path beside_open_project;
		std::filesystem::path fallback;
	};

	// The first of last_used and beside_open_project that exists and is not the editor's, else the fallback.
	std::filesystem::path choose_projects_folder(const projects_folder_choices& choices);

	// `path`, else the nearest folder above it that exists.
	std::filesystem::path existing_folder_at(std::filesystem::path path);

	// The folder a person made their last project in, kept per user in edt://settings/new_project.json; empty when there is
	// none. Main thread only.
	std::filesystem::path read_projects_folder(res::resource_system& res);
	// A failed write is logged and only costs the change.
	void remember_projects_folder(res::resource_system& res, const std::filesystem::path& folder);
}
