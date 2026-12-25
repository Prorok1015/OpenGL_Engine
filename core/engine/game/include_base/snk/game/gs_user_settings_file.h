#pragma once
#include <snk/common/snk_api.h>
#include <snk/config/cfg_variables.h>
#include <snk/game/gs_input_bindings_file.h>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace desc { class desc_system; }

// Base only (include_base/, not installed in the SDK): a game module never sees the player's file or this service.
//
// The player's settings on disk (#1170, EPIC-66): the values the player chose for game/... settings and for the engine
// variables that are open to the player (cfg::allow_user_setting), one JSON document:
//   { "__type": "user_settings", "__version": 1, "values": { "game/volume": 40, "game/quality": "high", "game/audio/mute": false } }
// A value is a boolean, a number or a string, written as the JSON type of the setting's kind (a text "12" stays a string); the
// name is the whole variable name. The values go into the player's layer of the configuration (cfg::value_layer::user), where
// --set still wins; they are written back from it.
namespace gs {
	// A value as the configuration reads it (its text), with the kind the file gave it or the setting was declared with.
	struct user_setting_value {
		std::string name;
		std::string text;
		std::optional<cfg::user_setting_kind> kind;
	};
	using user_setting_values = std::vector<user_setting_value>;

	// An entry the file holds that this build does not use (a key it does not know, a newer build's), kept as it was written so a
	// save does not erase it.
	struct user_setting_extra {
		std::string name;
		std::string json;
	};

	struct user_settings_document {
		user_setting_values values;
		std::vector<user_setting_extra> kept;
	};

	inline constexpr std::size_t k_max_user_setting_text_bytes = 1024;
	inline constexpr std::uint64_t k_max_user_settings_file_bytes = 256u * 1024u;

	// Why `text` cannot be the value of a setting the player's file holds (not valid UTF-8, over k_max_user_setting_text_bytes);
	// empty when it can. What the file refuses to read must not be written.
	SNK_API std::string user_setting_text_problem(std::string_view text);

	// Reads text as write_user_settings writes it (a UTF-8 BOM in front is skipped). A name that is neither a game/ name nor one
	// open to the player, a value that is not a boolean, a number or a string (or does not fit the kind of an engine variable), and
	// more than 1024 values are warned about with `source`, skipped and kept in `kept`. Text that is no such document gives nothing.
	SNK_API user_settings_document parse_user_settings(std::string_view text, std::string_view source, const desc::desc_system* descs,
		user_file_state& state);
	// Values whose text the file would refuse to read are left out (warned); the extras go back as they were.
	SNK_API std::string write_user_settings(const user_settings_document& document);
	// Empty when the version write_user_settings writes is the one the steps `descs` has for user_settings lead to.
	SNK_API std::string user_settings_version_problem(const desc::desc_system& descs);

	// A file that is not there reads as an empty document without a warning; a link, a folder or a file over 256 KiB is warned about.
	// An unreadable one is moved aside (gs::move_user_file_aside); `keep_file` is set when the file must not be written over: it is
	// newer, cannot be read from disk, or could not be moved aside. Main thread.
	SNK_API user_settings_document load_user_settings(const std::filesystem::path& file, const desc::desc_system* descs, bool& keep_file);
	// The folder and the file are opened without following a link, the new text goes to a temp file renamed over the old one. False
	// (warned) when the text is over 256 KiB or the write failed.
	SNK_API bool save_user_settings(const std::filesystem::path& file, const user_settings_document& document);

	// The player's settings file of a host: built by the engine into the application's storage; the host gives it the file. Main
	// thread.
	class SNK_API user_settings {
	public:
		explicit user_settings(const desc::desc_system* descs = nullptr);
		~user_settings();
		user_settings(const user_settings&) = delete;
		user_settings& operator=(const user_settings&) = delete;

		// Reads the file and puts its values into the player's layer; the file is written from there from now on. An empty path:
		// no file, the values stay in memory. The engine variables open to the player (cfg::allow_user_setting) are named before
		// this is called: a value of the file for a name that is not open yet is ignored.
		void set_file(std::filesystem::path file);
		// Writes what this session changed in the player's layer: the file is read again first and only those names are put over
		// it, so another instance's changes and the entries this build does not use stay. True when it is saved or nothing needed
		// saving; false (warned once) when there is a change and no file, the file is one this build must not write over, or the write failed. Two instances that
		// save in the same instant can lose the changes of one of them (the rename is atomic, the merge is not).
		bool save_if_changed();
		bool kept() const;
		const std::filesystem::path& file() const;

	private:
		struct impl;
		std::unique_ptr<impl> m_impl;
	};
}
