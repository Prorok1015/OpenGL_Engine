#pragma once
#include "edt_strings_exchange.h"

#include <snk/editor/edt_registration.h>

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace desc { class desc_system; }
namespace res { class resource_system; }

namespace edt
{
	class action_registry;
	class dialog_service;
	class editor_events;
	struct desc_file_layout;

	struct strings_exchange_deps
	{
		res::resource_system& resources;
		const desc::desc_system& descs;
		dialog_service& dialogs;
		editor_events& events;
		std::function<desc_file_layout()> layout;
		std::function<std::filesystem::path()> project_root;
		// The file is open with changes nobody saved.
		std::function<bool(const res::tag&)> has_unsaved;
	};

	// Where the .csv of a command is. A relative path is of the project's folder. `inside_project` (an agent, a script):
	// only a relative path that stays in it, links followed. Empty with `error` set when the path is refused.
	std::filesystem::path csv_path(std::string_view text, const std::filesystem::path& project_root, bool inside_project,
		std::string& error);

	// The manifest and the texts of the tables it names; `read_only` gets the files that are not the project's to write.
	// Empty, or why there is nothing to read.
	std::string load_project_tables(res::resource_system& resources, const desc::desc_system& descs, const desc_file_layout& layout,
		strings_exchange::project_tables& out, std::vector<res::tag>& read_only);

	// Writes `text` into a file that did not exist: empty, or why not.
	std::string write_new_file(const std::filesystem::path& path, std::string_view text);

	// The report of an import as a person reads it: the rows not taken first, then the warnings.
	std::string import_report_text(const strings_exchange::import_plan& plan, std::size_t max_lines);

	// localization.export, localization.import and the two items of the File menu.
	[[nodiscard]] std::vector<registration> register_strings_exchange(action_registry& actions, strings_exchange_deps deps);
}
