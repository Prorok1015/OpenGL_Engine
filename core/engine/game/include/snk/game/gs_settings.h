#pragma once
#include <snk/common/snk_api.h>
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
// variable. Main thread only, like the configuration.
namespace gs {
	// What the menu of the game shows about a setting. The strings and the option list are copied when the setting is declared.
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
	};

	// The result of a declaration: id 0 is "refused" (the reason is in the log). `value` is the engine's own variable, valid until
	// the module's layer goes; the module reads it, changes go through game_settings::set.
	struct setting_bool {
		std::uint32_t id = 0;
		const bool* value = nullptr;
		bool valid() const noexcept { return id != 0 && value != nullptr; }
		bool get() const noexcept { return *value; }
	};

	struct setting_int {
		std::uint32_t id = 0;
		const int* value = nullptr;
		bool valid() const noexcept { return id != 0 && value != nullptr; }
		int get() const noexcept { return *value; }
	};

	struct setting_float {
		std::uint32_t id = 0;
		const float* value = nullptr;
		bool valid() const noexcept { return id != 0 && value != nullptr; }
		float get() const noexcept { return *value; }
	};

	// A text is read through game_settings::copy_text: the engine's string is not a type the module shares.
	struct setting_text {
		std::uint32_t id = 0;
		bool valid() const noexcept { return id != 0; }
	};

	// The settings of one module's layer, built by the engine into the layer's storage.
	class SNK_API game_settings {
	public:
		static constexpr std::size_t k_max_name_bytes = 80;
		static constexpr std::size_t k_max_settings = 512;

		game_settings();
		~game_settings();
		game_settings(const game_settings&) = delete;
		game_settings& operator=(const game_settings&) = delete;

		// Why `name` is not a name of a setting, or empty when it is: lowercase a-z, 0-9, '_' and '/' as a separator between
		// non-empty parts, at most k_max_name_bytes. The variable is game/<name>.
		[[nodiscard]] static std::string name_problem(std::string_view name);

		// Declares a setting; the same name and kind again gives the same setting. An invalid handle (logged) for a bad name,
		// a name taken by another kind, or too many settings. The default is the value of the lowest layer: a project file, the
		// player's file or --set over it decide the value it starts with.
		setting_bool declare_bool(std::string_view name, bool default_value, const setting_meta& meta = {});
		setting_int declare_int(std::string_view name, int default_value, const setting_meta& meta = {});
		setting_float declare_float(std::string_view name, float default_value, const setting_meta& meta = {});
		setting_text declare_text(std::string_view name, std::string_view default_value, const setting_meta& meta = {});

		// Sets the value the player chose (the user layer; --set still wins over it). A number is clamped into the range of the
		// meta, a text must be one of its options. False (logged) for a setting that is not here.
		bool set(setting_bool setting, bool value);
		bool set(setting_int setting, int value);
		bool set(setting_float setting, float value);
		bool set(setting_text setting, std::string_view value);
		// Takes the player's choice away: the value falls back to the lower layers.
		bool reset(std::uint32_t id);

		// Copies the text, cut to `capacity - 1` bytes and zero-terminated; returns its full length (0 and nothing written for a
		// setting that is not here or a null buffer).
		std::size_t copy_text(setting_text setting, char* destination, std::size_t capacity) const;

	private:
		struct impl;
		std::unique_ptr<impl> m_impl;
	};
}
