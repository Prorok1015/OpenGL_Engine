#pragma once
#include <snk/common/engine_assert.h>
#include <snk/common/snk_api.h>
#include <snk/scene/scn_setting_changed.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

// The settings of a game (#1170, EPIC-66): variables of the engine's configuration under game/, declared by a game module and
// owned by the engine. A module declares a setting in its register_content through the gs::game_settings of its layer
// (data.require<gs::game_settings>()), gets a plain handle back and reads the value through it; the engine puts the layers of
// the value on it (the default of the declaration, the project's config files, the player's file, --set) and takes the
// variable away when the module's layer goes. The module never defines a variable of its own: no type of the configuration
// with a vtable crosses the module boundary, and the name it gives is always put under game/, so it cannot name an engine
// variable. Main thread only, like the configuration: the declarations, set(), copy_text() and the handles' get() are not
// synchronised (the value is the engine's variable, read where it lives). The engine checks every value a layer puts on a
// setting (the default, the project's files, the player's file, --set): a number is clamped into the meta's range (a NaN or
// an infinity is refused), a text must be one of the options; a value that fails is logged and the layer below stays.
namespace gs {
	class user_settings;
	class settings_engine_access;

	// What the menu of the game shows about a setting. The strings and the option list are copied when the setting is declared.
	// Passed to an export by reference, so it does not grow (#1412): description, category and the reserved words are here for
	// what the editor and the menu will ask for later.
	struct setting_meta {
		// The caption in the menu; null: none.
		const char* label = nullptr;
		// The range of a number (a value given to set() is clamped into it); max <= min: no range.
		double min = 0.0;
		double max = 0.0;
		// The step of a slider; 0: none.
		double step = 0.0;
		// The choices of a text setting: set() takes only one of them. Null or 0: any text.
		const char* const* options = nullptr;
		std::uint32_t option_count = 0;
		// Must be zero (for later): a declaration with a bit set is refused.
		std::uint32_t flags = 0;
		// A line under the caption, and the group the setting is shown in (audio, video, controls...); null: none.
		const char* description = nullptr;
		const char* category = nullptr;
		// Must be zero (for later): a declaration with a word set is refused.
		std::uint64_t reserved[4] = {};
	};

	// The result of a declaration: id 0 is "refused" (the reason is in the log). `value` is the engine's own variable, valid until
	// the module's layer goes; the module reads it, changes go through game_settings::set.
	struct setting_bool {
		std::uint32_t id = 0;
		const bool* value = nullptr;
		bool valid() const noexcept { return id != 0 && value != nullptr; }
		// With asserts on, get() of a handle that was not declared aborts; without them (NDEBUG) it returns the type's zero.
		bool get() const noexcept { ASSERT_MSG(value != nullptr, "get() of a setting that was not declared"); return value ? *value : false; }
	};

	struct setting_int {
		std::uint32_t id = 0;
		const int* value = nullptr;
		bool valid() const noexcept { return id != 0 && value != nullptr; }
		int get() const noexcept { ASSERT_MSG(value != nullptr, "get() of a setting that was not declared"); return value ? *value : 0; }
	};

	struct setting_float {
		std::uint32_t id = 0;
		const float* value = nullptr;
		bool valid() const noexcept { return id != 0 && value != nullptr; }
		float get() const noexcept { ASSERT_MSG(value != nullptr, "get() of a setting that was not declared"); return value ? *value : 0.0f; }
	};

	// A text is read through game_settings::copy_text: the engine's string is not a type the module shares.
	struct setting_text {
		std::uint32_t id = 0;
		bool valid() const noexcept { return id != 0; }
	};

	enum class setting_kind : std::uint8_t { boolean, integer, real, text };
	// The layer whose value the setting has now: its default, the project's files, the player's file, or --set.
	enum class setting_source : std::uint8_t { default_value, project, user, command_line };

	// What the menu or the editor shows about a setting; the strings belong to the engine and live as long as the module's
	// layer. A module may build one (a plain struct), the engine fills it by reference, so it does not grow (#1412).
	struct setting_info {
		setting_kind kind = setting_kind::boolean;
		setting_source source = setting_source::default_value;
		char name[96] = {};
		const char* label = nullptr;
		const char* description = nullptr;
		const char* category = nullptr;
		double min = 0.0;
		double max = 0.0;
		double step = 0.0;
		std::uint32_t option_count = 0;
		std::uint32_t reserved32 = 0;
		std::uint64_t reserved[4] = {};
	};

	// The settings of one module's layer, built by the engine into the layer's storage.
	class SNK_API game_settings {
	public:
		static constexpr std::size_t k_max_name_bytes = 80;
		static_assert(k_max_name_bytes < sizeof(setting_changed::name) && k_max_name_bytes < sizeof(setting_info::name),
			"a setting's name and its zero must fit the event and the info");
		static constexpr std::size_t k_max_settings = 512;

		// `file`: the host's file of the player's settings, for save(); null: none (the values stay in memory).
		explicit game_settings(user_settings* file = nullptr);
		~game_settings();
		game_settings(const game_settings&) = delete;
		game_settings& operator=(const game_settings&) = delete;

		// Why `name` is not a name of a setting, or empty when it is: lowercase a-z, 0-9, '_' and '/' as a separator between
		// non-empty parts, at most k_max_name_bytes. The variable is game/<name>. The switches of the game host, start_level and
		// exit_after_level_loaded, are no settings.
		[[nodiscard]] static std::string name_problem(std::string_view name);

		// Declares a setting; the same name and kind again gives the first handle (a different default or meta is logged, the
		// first stays). An invalid handle (logged) for a bad name, a name taken by another kind, too many settings, or a meta
		// that does not fit the type (an int's range outside int or not whole, a NaN or an infinity). The default is the value
		// of the lowest layer, clamped into the range (a project file, the player's file or --set over it decide the value it
		// starts with).
		setting_bool declare_bool(std::string_view name, bool default_value, const setting_meta& meta = {});
		setting_int declare_int(std::string_view name, int default_value, const setting_meta& meta = {});
		setting_float declare_float(std::string_view name, float default_value, const setting_meta& meta = {});
		setting_text declare_text(std::string_view name, std::string_view default_value, const setting_meta& meta = {});

		// Sets the value the player chose (the user layer; --set still wins over it, see pinned_by_command_line). A number is
		// clamped into the range of the meta; false for a NaN or an infinity, for a text that is not one of the options, and for
		// a setting that is not here (logged).
		bool set(setting_bool setting, bool value);
		bool set(setting_int setting, int value);
		bool set(setting_float setting, float value);
		bool set(setting_text setting, std::string_view value);
		// Takes the player's choice away: the value falls back to the lower layers.
		bool reset(std::uint32_t id);

		// Writes the player's settings to their file now (it is also written when the application ends). True when every change
		// is on disk; false (warned) when there is no file for them, it is one this build must not write over, or the write
		// failed: the change holds for this run only.
		bool save();
		// True while --set holds the setting's value: set() is stored for the player's file but does not show.
		bool pinned_by_command_line(std::uint32_t id) const;

		// Copies the text, cut to `capacity - 1` bytes and zero-terminated; returns its full length, also with a null buffer or
		// capacity 0 (nothing is written then): the way to ask how long the buffer must be. 0 for a setting that is not here.
		std::size_t copy_text(setting_text setting, char* destination, std::size_t capacity) const;

		// The change signal. gs::setting_changed reaches the worlds of the module's layer once per frame, one per setting, and only
		// while the world's set runs (Play, Step); in Pause the events queue up with the bus, and in Edit they are not delivered
		// at all, so a module that must not miss a change polls generation(). The value itself is read from the handle (or
		// copy_value), never from the event or describe().
		// Main thread only, like the rest.
		//
		// Counts the changes of any value (a set(), a reset, a project file read again, never a value that stays what it was):
		// poll it to learn that something changed, also in a world made after the change. Starts at 0.
		std::uint64_t generation() const;
		// How many settings are declared; their ids are 1..count() (#1544).
		std::uint32_t count() const;
		// Fills `info` for a setting (kind, source, meta; not the value, see copy_value); false (logged) for an id that is not here.
		bool describe(std::uint32_t id, setting_info& info) const;
		// The current value as text (true/false, a number, or the text itself), copied like copy_text: cut to `capacity - 1`
		// bytes, zero-terminated, the full length returned (also with a null buffer or capacity 0). 0 for an id that is not here.
		std::size_t copy_value(std::uint32_t id, char* destination, std::size_t capacity) const;
		// The `index`th option of a text setting, or null.
		const char* option(std::uint32_t id, std::uint32_t index) const;

	private:
		friend class settings_engine_access;
		// The engine's (gs_setting_delivery.h): the settings that changed since the last call, each name once, at most
		// `capacity`; returns how many were written. The engine posts them as setting_changed.
		std::size_t take_changes(setting_changed* destination, std::size_t capacity);
		std::size_t pending_changes() const;

		struct impl;
		std::unique_ptr<impl> m_impl;
	};

	// The id of the setting `name` (without game/), 0 when there is none. With it a setting somebody else declared is set, those of
	// the engine for example, which are there once the module has loaded:
	//   settings.set(gs::setting_float{ gs::find_setting(settings, "audio/music") }, 0.5f);
	inline std::uint32_t find_setting(const game_settings& settings, std::string_view name)
	{
		setting_info info;
		for (std::uint32_t id = 1; id <= settings.count(); ++id) {
			if (settings.describe(id, info) && name == info.name) return id;
		}
		return 0;
	}
}
