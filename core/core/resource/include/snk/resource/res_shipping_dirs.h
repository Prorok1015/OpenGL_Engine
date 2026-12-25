#pragma once
#include <snk/common/snk_api.h>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ds { class app_data_storage; }

// Where a shipped game (#593, res/read_only_project) keeps what it writes: its project folder is read-only.
namespace core::res {
	// `name` (UTF-8) as one folder name on every platform: UTF-8 letters and [A-Za-z0-9 _.-] stay, any other character
	// becomes '_'; at most 64 bytes, cut on a character boundary; no trailing dots or spaces; a reserved Windows device
	// name (CON, NUL, COM1, "aux.txt"...) gets a '_' appended; "game" when nothing is left.
	SNK_API std::string safe_folder_name(std::string_view name);
	// user:// of the player: %LOCALAPPDATA%\<name> on Windows; $XDG_DATA_HOME/<name> elsewhere, $HOME/.local/share/<name>
	// when that is not set (or not absolute). Empty when none of them is set.
	SNK_API std::filesystem::path player_data_dir(std::string_view project_name);

	// Where the scratch folders of the runs are made: $XDG_RUNTIME_DIR when it is a folder of this user that nobody else
	// can write into (POSIX), else the OS temp folder. Empty (and `error` set) when there is none.
	SNK_API std::filesystem::path scratch_base_dir(std::string& error);

	struct scratch_folder_result
	{
		std::filesystem::path path;
		std::string error;
	};
	// memory:// of one run: a new folder <base>/snk-<name>-<pid>-<random> that this call made itself (POSIX: mkdir 0700,
	// then checked to be a directory of this user, not a link, with mode 0700; Windows: a fresh folder, never an existing
	// one). Nothing planted in a shared temp folder is reused. `path` empty and `error` set when it cannot be made.
	SNK_API scratch_folder_result make_scratch_dir(std::string_view project_name);
	// In the app_data_storage while a read-only project is mounted: memory:// of this run, and the copies of its game
	// modules (core_project_modules). resource_term removes it.
	struct run_scratch_folder
	{
		explicit run_scratch_folder(std::filesystem::path folder) : path(std::move(folder)) {}
		std::filesystem::path path;
	};
	// In the app_data_storage: scratch folders whose owner is gone while a library loaded from them still runs, which Windows
	// does not remove (#1898). resource_term removes them, after every library of the run is closed.
	struct left_scratch_folders
	{
		std::vector<std::filesystem::path> paths;
	};
	// What resource_term does with them: each is removed (a WARN when it cannot be) and the list leaves `data`.
	SNK_API void remove_left_scratch_folders(ds::app_data_storage& data);
	// Removes the scratch folders of this game whose process is gone (a run that crashed). Only a real directory is
	// walked; on POSIX also only one owned by this user with mode 0700, so a folder someone else put in a shared temp
	// folder is never walked. A link of this user at such a name (a run folder its child replaced) is removed as the
	// link, never followed. `<name>.quarantine` folders (remove_scratch_dir) are left and counted in a WARN. Returns how
	// many entries went.
	SNK_API std::size_t remove_stale_scratch_dirs(std::string_view project_name);
	// Removes a scratch folder (make_scratch_dir) and what it holds through platform::beneath::remove_tree_beneath from
	// the folder above it, resolved once (#1316): a link inside is removed as itself, never entered, so a child that
	// wrote the folder cannot point the removal at the user's files. A link at `folder` itself is removed as the link
	// (WARN). A tree nested too deep to walk is renamed to `<folder>.quarantine` (ERROR), which
	// remove_stale_scratch_dirs counts and leaves. Nothing there: success. Empty on success, else why not; what could be
	// removed is gone.
	SNK_API std::string remove_scratch_dir(const std::filesystem::path& folder);
	// Removes `path` and what it holds by path, without entering a link inside (#1054, #1099): an entry swapped for a link
	// between its check and its removal is not caught. False with `ec` set when something could not be removed.
	[[deprecated("remove_scratch_dir or platform::beneath::remove_tree_beneath; remove at the next major of "
		"SNK_MODULE_API_VERSION")]]
	SNK_API bool remove_tree_without_following(const std::filesystem::path& path, std::error_code& ec);
}
