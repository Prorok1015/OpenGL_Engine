#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <type_traits>
#include <optional>
#include <unordered_map>
#include <vector>
#include <snk/common/snk_api.h>
#include <snk/config/cfg_api.h>

// Base only (include_base/, not installed in the SDK): defining a variable registers it in the process-wide
// configuration, and its value can be written. A game module reads through cfg::config_view (MODULE_LAYER.md).

namespace cfg {

	// The thread the layers of the configuration (value_layer below) are for: the caller's. The initialize_configs functions
	// do it, so the host's main thread is the one.
	SNK_API void bind_main_thread();

	SNK_API void initialize_configs(std::filesystem::path init_file);
	SNK_API bool initialize_configs(int argc, char* args[]);
	// As above, but without --config it loads `default_config` when that file exists (#160). Throws when the file
	// chosen cannot be read or is not valid yaml, and on an unknown or malformed option.
	SNK_API bool initialize_configs(int argc, char* args[], const std::filesystem::path& default_config);
	// The file to load: `explicit_config` (--config) when given, else `default_config` when it is an absolute path to a
	// regular file, else none.
	SNK_API std::optional<std::filesystem::path> config_to_load(const std::optional<std::filesystem::path>& explicit_config,
		const std::filesystem::path& default_config);
	// Why a program that needs a config file has none: no --config and no `default_config` (#160).
	SNK_API std::string no_config_message(const std::filesystem::path& default_config);
	// What a host logs when initialize_configs throws: the config file it was loading (loaded_config_path) and why,
	// or, before any file, what is wrong with the command line (#731).
	SNK_API std::string startup_error_message(const std::exception& error);
	// The `--set name value` pairs of this process, as given. The editor passes them on when it restarts itself (#1085).
	SNK_API std::vector<std::pair<std::string, std::string>> command_line_sets();
	// The absolute path of the file initialize_configs loaded (--config); empty when none was. The editor passes it on
	// when it restarts itself into another project (EPIC-42 #158).
	SNK_API std::filesystem::path loaded_config_path();
	// Every file initialize_configs read: loaded_config_path first, then its `extends` chain depth first, each absolute
	// as written (a link is listed as the link, not its target). The editor guards them all against an agent's checkout
	// or pull (#1090). Empty when none was read.
	SNK_API std::vector<std::filesystem::path> loaded_config_files();
	// The files a config `file` would read, itself first, then its `extends` chain, as loaded_config_files lists them,
	// without loading any: a file that cannot be read ends its branch, a cycle or a chain deeper than 16 files stops.
	// The editor guards the default config's chain this way when --config chose another file (#1090).
	SNK_API std::vector<std::filesystem::path> config_files_of(const std::filesystem::path& file);

	// Loads a config file with its `extends` chain (a later file replaces what an earlier one set, lists included),
	// without the once-per-process guard of initialize_configs. False when a file is missing or is not valid yaml, or
	// the chain extends a file of itself or is deeper than 16 files (initialize_configs throws then).
	SNK_API bool load_config_file(const std::filesystem::path& file);

	// Loads yaml text the way a config file is loaded (without `extends`, and without the once-per-process guard of
	// initialize_configs). False when the text is not valid yaml. Paths are relative to `location`.
	SNK_API bool load_config_text(std::string_view yaml_text, const std::filesystem::path& location);

	// What `--set name value` does: a scalar variable parses `value`; a list variable takes `value` as a flow yaml
	// sequence ("[a, b]", "[]") or, without a leading '[', as a list of that one element. Always replaces. Yaml rules
	// apply inside the brackets: an element holding ',' is quoted ("[\"a,b\", c]"; "[a\\, b]" is the two elements `a\` and `b`),
	// and so is one that starts with '*'. Null (`~`), nested lists and maps are refused, the list is left as it was.
	SNK_API void set_variable(std::string_view name, std::string_view value);

	// A list as the JSON array text config_view::value() returns.
	SNK_API std::string format_list(const std::vector<std::string>& values);

	// Reports a value of the wrong kind (a scalar for a list variable or the other way round); the value is ignored.
	SNK_API void warn_wrong_kind(std::string_view name, std::string_view problem);
	// The same report from a variable that did not take the text a layer gave it (its value stays): the layer below
	// then decides the value, and a change there shows (#1531). A value taken changed (clamped) is warn_wrong_kind.
	SNK_API void refuse_value(std::string_view name, std::string_view problem);

	// The whole of `text` as a number of that type; nullopt when it is not one ("abc", "1.5" for an int, "12px") or
	// does not fit. Never throws: a bad value in a config file or --set must not stop the program (#415).
	SNK_API std::optional<int> parse_int(std::string_view text);
	// true, false (in any case), 1 or 0; nullopt for anything else.
	inline std::optional<bool> parse_bool(std::string_view text)
	{
		const auto is = [text](std::string_view word) {
			return text.size() == word.size() && std::equal(text.begin(), text.end(), word.begin(),
				[](char a, char b) { return (a >= 'A' && a <= 'Z' ? char(a - 'A' + 'a') : a) == b; });
		};
		if (is("true") || text == "1") return true;
		if (is("false") || text == "0") return false;
		return std::nullopt;
	}
	SNK_API std::optional<float> parse_float(std::string_view text);

	struct variable_base
	{
		virtual ~variable_base() = default;
		virtual void update(const std::filesystem::path& location, std::string_view val) = 0;
		// The current value as text, what config_view reads.
		virtual std::string text() const = 0;
		// List variables only (variable<std::vector<std::string>>): the whole list is replaced.
		virtual bool is_list() const { return false; }
		virtual bool is_path() const { return false; }
		virtual bool update_list(const std::vector<std::string>& /*values*/) { return false; }
		virtual std::optional<std::vector<std::string>> list() const { return std::nullopt; }
		// The value the variable was made with, exactly (not through text()): what the layers of a game variable start from.
		virtual void reset_to_default() {}
		// Called once after the layers of the name were put on the variable again (reset_to_default, then every layer in order): the
		// place to compare what the variable holds now with what it held before.
		virtual void layers_applied() {}
	};

	// Variables of the same name (a test standing in for a module's variable) are all updated; removing one leaves the
	// others registered.
	SNK_API void registrate_variable(std::string_view name, variable_base* var);
	SNK_API void unregistrate_variable(std::string_view name, variable_base* var);
	// The variable `name` whose value config_view reads; null when there is none. Allocates nothing: the lookup of a
	// frame's check. Main thread.
	SNK_API const variable_base* find_variable(const std::string& name);

	// The layers a value of a game variable (`game/...`) comes from, each over the one before: the default in the code, the
	// project (the config files), the player (user://settings), the command line (--set). They are kept by name, whether
	// or not a variable of the name exists: a game module's variable is made when its library is loaded, long after the
	// files and --set were read, and gets the values when it registers (also again after a code reload). Other names keep
	// no layers: a value for a variable that is not there is dropped, as before. Main thread only, like the rest of the
	// configuration (it has no lock): an entry point asserts it. The highest layer whose text the variables took
	// decides the value: a text one refuses (cfg::refuse_value) leaves the layer below it (#1531). A change that
	// leaves that text, and touches no refused one, leaves the variables alone: a value the code set stays.
	enum class value_layer : std::uint8_t { project, user, cli };

	// Sets `text` as the value of `layer` for the name and applies the layers to the variables of the name. `location`
	// is what a path value is relative to. False (nothing stored) when the name keeps no layers.
	SNK_API bool set_layer_value(value_layer layer, std::string_view name, std::string_view text,
		const std::filesystem::path& location = {});
	// Takes the value of `layer` away (the variables fall back to the layers below). True when there was one.
	SNK_API bool clear_layer_value(value_layer layer, std::string_view name);
	// The text the layer holds for the name; nullopt when none (a list is its JSON text).
	SNK_API std::optional<std::string> layer_value(value_layer layer, std::string_view name);
	// Puts the layers on the variables of the name again, from their defaults. A variable whose class checks a value in update()
	// calls it once it is built (the layers are first applied while its base is being made, before its own update exists).
	SNK_API void reapply_layers(std::string_view name);
	// Which engine variables the player may set (their volume, their graphics): only the ones named here, with the kind of value
	// they take. A game/ name is the player's by nature; no other name is, so a file of the player cannot set project/trust or
	// the like. Only engine/ names are accepted; a path or a list is never a user setting (a variable of the name that is one
	// refuses the player's layer). Main thread. The name keeps layers from now on, like a game/ one; a value a config file or
	// --set gave it earlier is put into its layers. The engine calls it while it starts: it is sealed when the first game module
	// loads (seal_user_settings), and later calls are refused (ERROR), so a module cannot open a variable to the player's file.
	enum class user_setting_kind : std::uint8_t { boolean, integer, real, text };
	SNK_API bool allow_user_setting(std::string_view name, user_setting_kind kind);
	SNK_API void seal_user_settings();
	SNK_API std::optional<user_setting_kind> user_setting_kind_of(std::string_view name);
	// The kind a setting's value has (what its declaration or the player's file said); the file writes a value as that JSON type.
	SNK_API void note_value_kind(std::string_view name, user_setting_kind kind);
	SNK_API std::optional<user_setting_kind> value_kind_of(std::string_view name);
	// What the player's layer changed since the last clear_user_layer_changes: a value, or nothing for a value taken away.
	SNK_API std::vector<std::pair<std::string, std::optional<std::string>>> user_layer_changes();
	SNK_API void clear_user_layer_changes();
	// The values the player's layer holds, by name (sorted); and a number that changes with every change of that layer, for
	// whoever saves them.
	SNK_API std::vector<std::pair<std::string, std::string>> user_layer_values();
	SNK_API std::uint64_t user_layer_revision();

	// Names that hold a layer value but no variable has registered (a typo in --set, a module not loaded): one WARN each,
	// once. Called after the modules are loaded.
	SNK_API std::vector<std::string> unused_layer_names();
	SNK_API void warn_unused_layers();
	// Forgets the warnings already given once (the unused names, the texts a variable did not take): a module loaded again
	// gets them again.
	SNK_API void reset_unused_warnings();
	// Asserts the caller is on the main thread the host bound (nothing is checked before one is).
	SNK_API void assert_main_thread();
	// Tests only: forgets every layer, and the warnings already given.
	SNK_API void reset_layers_for_tests();
	// Tests only: how many "wrong kind" warnings the log was given.
	SNK_API std::size_t wrong_kind_warnings_for_tests();
	// Tests only: the names of the registered variables that keep no layers, sorted.
	SNK_API std::vector<std::string> unlayered_variable_names_for_tests();

	template<class T>
	struct variable : public variable_base
	{
		variable(std::string_view name, T default_value)
		: name_(name), value_(default_value), default_(default_value) {
			registrate_variable(name, this);
		}

		virtual ~variable() override {
			unregistrate_variable(name_, this);
		}

		virtual void update(const std::filesystem::path& location, std::string_view val) override {
			if constexpr (std::is_same_v<T, int>) {
				if (const auto number = parse_int(val)) {
					value_ = *number;
				} else {
					refuse_value(name_, "'" + std::string(val) + "' is not an int in range");
				}
			} else if constexpr (std::is_same_v<T, float>) {
				if (const auto number = parse_float(val)) {
					value_ = *number;
				} else {
					refuse_value(name_, "'" + std::string(val) + "' is not a float in range");
				}
			} else if constexpr (std::is_same_v<T, bool>) {
				if (const auto flag = parse_bool(val)) {
					value_ = *flag;
				} else {
					refuse_value(name_, "'" + std::string(val) + "' is not true, false, 1 or 0");
				}
			} else if constexpr (std::is_same_v<T, std::string>) {
				value_ = std::string(val);
			} else if constexpr (std::is_same_v<T, std::filesystem::path>) {
				// An empty value is an empty path, not the directory of the config file.
				value_ = val.empty() ? std::filesystem::path{} : location / val;
			} else if constexpr (std::is_same_v<T, std::vector<std::string>>) {
				refuse_value(name_, "the variable is a list: write a yaml sequence (--set takes \"[a, b]\")");
			} else {
				value_ = T{ val };
			}
		}
		
		std::string text() const override {
			if constexpr (std::is_same_v<T, bool>) {
				return value_ ? "true" : "false";
			} else if constexpr (std::is_arithmetic_v<T>) {
				return std::to_string(value_);
			} else if constexpr (std::is_same_v<T, std::filesystem::path>) {
				return value_.string();
			} else if constexpr (std::is_same_v<T, std::vector<std::string>>) {
				return format_list(value_);
			} else if constexpr (std::is_convertible_v<const T&, std::string>) {
				return std::string(value_);
			} else {
				return {};
			}
		}

		bool is_list() const override { return std::is_same_v<T, std::vector<std::string>>; }
		bool is_path() const override { return std::is_same_v<T, std::filesystem::path>; }

		void reset_to_default() override { value_ = default_; }

		bool update_list(const std::vector<std::string>& values) override {
			if constexpr (std::is_same_v<T, std::vector<std::string>>) {
				value_ = values;
				return true;
			} else {
				(void)values;
				return false;
			}
		}

		std::optional<std::vector<std::string>> list() const override {
			if constexpr (std::is_same_v<T, std::vector<std::string>>) {
				return value_;
			} else {
				return std::nullopt;
			}
		}

		T& operator*() {
			return value_;
		}

		const T& value() const {
			return value_;
		}

		T* operator->() {
			return &value_;
		}

		operator T() const {
			return value_;
		}

	private:
		const std::string name_;
		T value_;// TODO: atomic?
		const T default_;
	};

	// Forward declarations for variable_map
	struct variable_map;
	SNK_API void registrate_prefix(std::string_view prefix, variable_map* var);
	SNK_API void unregistrate_prefix(std::string_view prefix, variable_map* var);

	// A map variable that captures all sub-keys under a given prefix.
	// E.g. prefix "logger/file" captures "logger/file/edt" → entries["edt"] = value.
	struct variable_map : public variable_base
	{
		variable_map(std::string_view prefix)
			: prefix_(prefix)
		{
			registrate_prefix(prefix, this);
		}

		virtual ~variable_map() override
		{
			unregistrate_prefix(prefix_, this);
		}

		// Called by the config parser with the full key path.
		// Extracts the suffix after the prefix separator.
		virtual void update(const std::filesystem::path& /*location*/, std::string_view /*val*/) override {}
		std::string text() const override { return {}; }

		void update_entry(std::string_view suffix, std::string_view val)
		{
			entries_[std::string(suffix)] = std::string(val);
		}

		const std::unordered_map<std::string, std::string>& entries() const { return entries_; }

	private:
		const std::string prefix_;
		std::unordered_map<std::string, std::string> entries_;
	};

} // namespace cfg


#define CFG_VAR_DEF_INT(var, path, default_val) cfg::variable<int> var{path, default_val}
#define CFG_VAR_DEF_FLOAT(var, path, default_val) cfg::variable<float> var{path, default_val}
#define CFG_VAR_DEF_BOOL(var, path, default_val) cfg::variable<bool> var{path, default_val}
#define CFG_VAR_DEF_STRING(var, path, default_val) cfg::variable<std::string> var{path, default_val}
#define CFG_VAR_DEF_PATH(var, name, default_val) cfg::variable<std::filesystem::path> var{name, default_val}
// The default is the list of the remaining arguments: CFG_VAR_DEF_STRING_LIST(v, "a/b", "x", "y") or without elements.
#define CFG_VAR_DEF_STRING_LIST(var, name, ...) cfg::variable<std::vector<std::string>> var{name, std::vector<std::string>{__VA_ARGS__}}
#define CFG_VAR_EXT_INT(var) extern cfg::variable<int> var
#define CFG_VAR_EXT_FLOAT(var) extern cfg::variable<float> var
#define CFG_VAR_EXT_BOOL(var) extern cfg::variable<bool> var
#define CFG_VAR_EXT_STRING(var) extern cfg::variable<std::string> var
#define CFG_VAR_EXT_PATH(var) extern cfg::variable<std::filesystem::path> var
#define CFG_VAR_EXT_STRING_LIST(var) extern cfg::variable<std::vector<std::string>> var
