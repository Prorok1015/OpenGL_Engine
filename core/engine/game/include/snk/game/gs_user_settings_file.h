#pragma once
#include <snk/common/snk_api.h>
#include <snk/game/gs_input_bindings_file.h>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace desc { class desc_system; }

// The player's settings on disk (#1170, EPIC-66): the values the player chose for game/... settings and for the engine
// variables that are open to the player (cfg::allow_user_setting), one JSON document:
//   { "__type": "user_settings", "__version": 1, "values": { "game/volume": 40, "game/quality": "high", "game/audio/mute": false } }
// A value is a boolean, a number or a string; the name is the whole variable name. The values go into the player's layer of
// the configuration (cfg::value_layer::user), where --set still wins; they are written back from it.
namespace gs {
	// A value as the configuration reads it (its text).
	using user_setting_values = std::vector<std::pair<std::string, std::string>>;

	// Reads text as write_user_settings writes it. A name that is neither a game/ name nor one open to the player, a value that is
	// not a boolean, a number or a string (or does not fit the kind of an engine variable), and more than 1024 values are warned
	// about with `source` and skipped. Text that is no such document gives no values.
	SNK_API user_setting_values parse_user_settings(std::string_view text, std::string_view source, const desc::desc_system* descs,
		user_file_state& state);
	SNK_API std::string write_user_settings(const user_setting_values& values);
	// Empty when the version write_user_settings writes is the one the steps `descs` has for user_settings lead to.
	SNK_API std::string user_settings_version_problem(const desc::desc_system& descs);

	// A file that is not there reads as no values without a warning; a link, a folder or a file over 256 KiB is warned about. An
	// unreadable one is moved aside (gs::move_user_file_aside); `keep_file` is set when the file must not be written over: it is
	// newer, cannot be read from disk, or could not be moved aside. Main thread.
	SNK_API user_setting_values load_user_settings(const std::filesystem::path& file, const desc::desc_system* descs, bool& keep_file);
	// The folder and the file are opened without following a link, the new text goes to a temp file renamed over the old one.
	SNK_API bool save_user_settings(const std::filesystem::path& file, const user_setting_values& values);

	// The player's settings file of a host: built by the engine into the application's storage; the host gives it the file. Main
	// thread.
	class SNK_API user_settings {
	public:
		explicit user_settings(const desc::desc_system* descs = nullptr);
		~user_settings();
		user_settings(const user_settings&) = delete;
		user_settings& operator=(const user_settings&) = delete;

		// Reads the file and puts its values into the player's layer; the file is written from there from now on. An empty path:
		// no file, the values stay in memory.
		void set_file(std::filesystem::path file);
		// Writes the player's layer when it changed since the last read or write; true when it is saved or nothing needed saving.
		// False (warned) when the file is one this build must not write over, or the write failed.
		bool save_if_changed();
		bool kept() const;
		const std::filesystem::path& file() const;

	private:
		struct impl;
		std::unique_ptr<impl> m_impl;
	};
}
