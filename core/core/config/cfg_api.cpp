#include <snk/config/cfg_variables.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/fs_paths.h>
#include <algorithm>
#include <map>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <thread>
#include <unordered_set>
#include <snk/common/engine_assert.h>
#include <stdexcept>
#include <unordered_map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>
#include <yaml-cpp/yaml.h>
#include <boost/program_options.hpp>
#include <cstdio>
#include <sstream>

namespace po = boost::program_options;

bool is_initialized = false;
namespace {
	std::filesystem::path loaded_config_file;
	std::vector<std::filesystem::path> loaded_config_chain;
	std::vector<std::pair<std::string, std::string>> given_sets;
	// Deeper is a mistake, not a configuration: a chain of links that leads back to itself under other names ends here.
	constexpr std::size_t k_max_extends_depth = 16;
}

constexpr auto EXTENDS_KEY = "extends";
constexpr auto SEPARATOR = '/';

namespace {
std::optional<std::vector<std::string>> parse_list_argument(std::string_view name, std::string_view value);
}

namespace cfg {
	struct config_manager
	{
		static config_manager& instance()
		{
			static config_manager instance;
			return instance;
		}

		// Several variables may share a name: every one is updated, and each one leaves on its own.
		std::unordered_map<std::string, std::vector<cfg::variable_base*>> registered_variables;
		std::unordered_map<std::string, std::vector<cfg::variable_map*>>  registered_prefixes;

		// A value of a layer: what the file or the command line wrote, and what a path in it is relative to.
		struct layer_entry {
			std::string text;
			std::filesystem::path location;
			std::optional<std::vector<std::string>> list;
		};
		static constexpr cfg::value_layer k_bottom_up[] = { cfg::value_layer::project, cfg::value_layer::user,
			cfg::value_layer::cli };
		static constexpr cfg::value_layer k_top_down[] = { cfg::value_layer::cli, cfg::value_layer::user,
			cfg::value_layer::project };

		struct layered_name {
			std::optional<layer_entry> project, user, cli;
			// The project value was read from a config file (not set through set_layer_value): a file read again owns it.
			bool project_from_file = false;
			// The text of the layer was not taken by a variable of the name when it was last applied
			// (cfg::refuse_value). A text not applied yet is not refused: that is known once a variable has it.
			bool refused[3] = { false, false, false };

			// What wins: the highest layer whose text was not refused. A refused text leaves the value of the layer
			// below, so a change below it shows (#1531).
			const std::optional<layer_entry>& winning() const
			{
				for (const cfg::value_layer layer : k_top_down) {
					const std::optional<layer_entry>& entry = at(layer);
					if (entry && !refused[index(layer)]) {
						return entry;
					}
				}
				return none();
			}

			static std::size_t index(cfg::value_layer layer) { return static_cast<std::size_t>(layer); }
			static const std::optional<layer_entry>& none()
			{
				static const std::optional<layer_entry> empty;
				return empty;
			}

			const std::optional<layer_entry>& at(cfg::value_layer layer) const
			{
				return layer == cfg::value_layer::project ? project : layer == cfg::value_layer::user ? user : cli;
			}
			std::optional<layer_entry>& at(cfg::value_layer layer)
			{
				return layer == cfg::value_layer::project ? project : layer == cfg::value_layer::user ? user : cli;
			}
		};
		std::unordered_map<std::string, layered_name> layers;

		bool keeps_layers(std::string_view name) const
		{
			return (name.starts_with("game/") && name.size() > 5) || user_settings.contains(std::string{ name });
		}

		// The engine variables the player may set, with their kinds.
		std::unordered_map<std::string, cfg::user_setting_kind> user_settings;
		bool user_settings_sealed = false;
		std::uint64_t user_revision = 0;
		// What the player's layer changed since the last clear (nullopt: taken away), and the kinds of values.
		std::map<std::string, std::optional<std::string>> user_changes;
		std::unordered_map<std::string, cfg::user_setting_kind> value_kinds;
		// engine/ values a file or --set gave before the name was opened to the player: put into its layers when it is.
		struct dropped_value {
			std::optional<layer_entry> project, cli;
		};
		std::unordered_map<std::string, dropped_value> dropped;
		static constexpr std::size_t k_max_dropped = 4096;

		void remember_dropped(cfg::value_layer layer, const std::string& name, layer_entry entry)
		{
			if (!name.starts_with("engine/") || keeps_layers(name)) return;
			if (dropped.size() >= k_max_dropped && !dropped.contains(name)) return;
			dropped_value& value = dropped[name];
			(layer == cfg::value_layer::project ? value.project : value.cli) = std::move(entry);
		}

		static void apply_entry(std::string_view name, cfg::variable_base& var, const layer_entry& entry, bool from_command_line,
			bool from_player = false);

		// Marks the layer refused when a variable does not take its text (refuse_value during apply_entry).
		void apply_layers(std::string_view name, cfg::variable_base& var, layered_name& named)
		{
			for (const cfg::value_layer layer : k_bottom_up) {
				const std::optional<layer_entry>& entry = named.at(layer);
				if (!entry.has_value()) {
					continue;
				}
				applying = &named;
				applying_name = name;
				applying_layer = layer;
				apply_entry(name, var, *entry, layer == cfg::value_layer::cli, layer == cfg::value_layer::user);
				applying = nullptr;
			}
		}

		void mark_refused(std::string_view name)
		{
			require_main_thread();
			if (applying && name == applying_name) {
				applying->refused[layered_name::index(applying_layer)] = true;
			}
		}

		// Every variable of the name goes back to its own default and takes the layers in order.
		void reapply(const std::string& name)
		{
			const auto named = layers.find(name);
			const auto vars = registered_variables.find(name);
			if (named == layers.end() || vars == registered_variables.end()) {
				return;
			}
			replaying = true;
			std::fill(std::begin(named->second.refused), std::end(named->second.refused), false);
			for (auto* var : vars->second) {
				var->reset_to_default();
				apply_layers(name, *var, named->second);
				var->layers_applied();
			}
			replaying = false;
		}

		static bool same(const std::optional<layer_entry>& a, const std::optional<layer_entry>& b)
		{
			if (a.has_value() != b.has_value()) {
				return false;
			}
			// Not the location: the same text from another layer wins the same way (a path relative to another folder is the
			// one case this misses, and only when two layers write the same relative path).
			return !a || (a->text == b->text && a->list == b->list);
		}

		// The variables are touched only when what wins for the name changes: a layer hidden under a higher one, or the same
		// value written again, leaves a value the code set alone.
		void record(cfg::value_layer layer, const std::string& name, layer_entry entry, bool from_file = false)
		{
			require_main_thread();
			if (layer == cfg::value_layer::project) {
				stale_project.erase(name);
			}
			layered_name& named = layers[name];
			if (layer == cfg::value_layer::project) {
				named.project_from_file = from_file;
			}
			const std::optional<layer_entry> before = named.winning();
			// The same text again keeps what is known of it: a refused one stays refused.
			const bool changed = !same(named.at(layer), entry);
			// One variable of the name refusing the text does not mean all did: another one may hold it.
			const bool was_refused = named.refused[layered_name::index(layer)];
			if (changed) {
				named.refused[layered_name::index(layer)] = false;
			}
			if (layer == cfg::value_layer::user && changed) {
				++user_revision;
				user_changes[name] = entry.text;
			}
			named.at(layer) = std::move(entry);
			if (!same(before, named.winning()) || (changed && was_refused)) {
				reapply(name);
			}
		}

		void clear(cfg::value_layer layer, const std::string& name)
		{
			const auto found = layers.find(name);
			if (found == layers.end() || !found->second.at(layer)) {
				return;
			}
			const std::optional<layer_entry> before = found->second.winning();
			const bool was_refused = found->second.refused[layered_name::index(layer)];
			if (layer == cfg::value_layer::user) {
				++user_revision;
				user_changes[name] = std::nullopt;
			}
			found->second.at(layer).reset();
			found->second.refused[layered_name::index(layer)] = false;
			if (!same(before, found->second.winning()) || was_refused) {
				reapply(name);
			}
		}

		void on_registered(const std::string& name, cfg::variable_base& var)
		{
			if (!keeps_layers(name)) {
				return;
			}
			const auto named = layers.find(name);
			if (named != layers.end()) {
				replaying = true;
				apply_layers(name, var, named->second);
				replaying = false;
			}
		}

		void require_main_thread() const
		{
			ASSERT_MSG(!main_thread || std::this_thread::get_id() == *main_thread, "the layers of the configuration are for the main thread only");
		}

		// The project layer is what the config files hold: a file read again replaces it whole. The names it held are marked,
		// each one written again is unmarked, and the ones left are cleared when the read is done: a value that is the same
		// is not touched, and one the file no longer has goes.
		void begin_project_reload()
		{
			require_main_thread();
			stale_project.clear();
			for (const auto& [name, named] : layers) {
				if (named.project && named.project_from_file) {
					stale_project.insert(name);
				}
			}
		}

		void end_project_reload(bool finished)
		{
			std::unordered_set<std::string> left;
			left.swap(stale_project);
			if (finished) {
				for (const std::string& name : left) {
					clear(cfg::value_layer::project, name);
				}
			}
		}

		// Set by the host (initialize_configs, bind_main_thread): the first use of the manager may be a static initializer or a
		// library load on any thread, so it is not taken from there. Not set: nothing is checked.
		std::optional<std::thread::id> main_thread;
		// While a layer is applied again, a text a variable does not take is warned about once, not at every application.
		bool replaying = false;
		// The layer apply_layers is putting on a variable now: what refuse_value marks.
		layered_name* applying = nullptr;
		std::string_view applying_name;
		cfg::value_layer applying_layer = cfg::value_layer::project;
		std::unordered_set<std::string> warned;
		std::unordered_set<std::string> stale_project;
		std::size_t wrong_kind_logged = 0;

		void update_variable(std::string_view name, const std::filesystem::path& location, std::string_view value)
		{
			if (auto it = registered_variables.find(std::string{ name }); it != registered_variables.end()) {
				for (auto* var : it->second) {
					var->update(location, value);
				}
			}
		}

		// Every variable of the name takes the list; one that is not a list reports it and keeps its value.
		void update_list(std::string_view name, const std::vector<std::string>& values)
		{
			if (auto it = registered_variables.find(std::string{ name }); it != registered_variables.end()) {
				for (auto* var : it->second) {
					if (!var->update_list(values)) {
						cfg::warn_wrong_kind(name, "a list was given but the variable is not a list");
					}
				}
			}
		}
	};

	inline void config_manager::apply_entry(std::string_view name, cfg::variable_base& var, const layer_entry& entry, bool from_command_line,
		bool from_player)
	{
		if (from_player && (var.is_list() || var.is_path())) {
			cfg::refuse_value(name, "the player's file cannot set a path or a list");
			return;
		}
		if (entry.list) {
			if (!var.update_list(*entry.list)) {
				cfg::refuse_value(name, "a list was given but the variable is not a list");
			}
		} else if (var.is_list() && from_command_line) {
			if (const auto values = parse_list_argument(name, entry.text)) {
				var.update_list(*values);
			} else {
				instance().mark_refused(name);
			}
		} else {
			var.update(entry.location, entry.text);
		}
	}

	template<class T>
	void remove_registration(std::unordered_map<std::string, std::vector<T*>>& map, std::string_view name, T* var)
	{
		const auto it = map.find(std::string{ name });
		if (it == map.end()) {
			return;
		}
		std::erase(it->second, var);
		if (it->second.empty()) {
			map.erase(it);
		}
	}

} // namespace cfg

namespace {

// Empty when `sequence` is a flat list of scalars (copied to `values`); otherwise why it is not one.
std::string read_flat_list(const YAML::Node& sequence, std::vector<std::string>& values)
{
	for (const auto& element : sequence) {
		if (element.IsNull()) {
			return "null elements are not allowed in a list";
		}
		if (!element.IsScalar()) {
			return "nested lists and maps are not allowed in a list";
		}
		values.push_back(element.as<std::string>());
	}
	return {};
}

void load_map(const std::filesystem::path& config_location, const std::string& parent, YAML::Node map_node)
{
	for (auto it = map_node.begin(); it != map_node.end(); ++it) {
		std::string current = it->first.as<std::string>();
		if (!parent.empty()) {
			current = parent + SEPARATOR + current;
		}

		YAML::Node value = it->second;
		if (value.IsScalar()) {
			std::string val_str = value.as<std::string>();
			auto& mgr = cfg::config_manager::instance();
			if (cfg::config_manager::instance().keeps_layers(current)) {
				mgr.record(cfg::value_layer::project, current, { val_str, config_location, std::nullopt }, true);
			} else if (mgr.registered_variables.contains(current)) {
				mgr.remember_dropped(cfg::value_layer::project, current, { val_str, config_location, std::nullopt });
				mgr.update_variable(current, config_location, val_str);
			} else {
				mgr.remember_dropped(cfg::value_layer::project, current, { val_str, config_location, std::nullopt });
				// Check prefix variables by walking up the path.
				// "a/b/c/d" → try "a/b/c" (suffix "d"), then "a/b" (suffix "c/d"), then "a" (suffix "b/c/d").
				// The suffix preserves the '/' separators so categories like "editor/asset/import" work.
				std::string path = current;
				while (true) {
					auto sep = path.rfind(SEPARATOR);
					if (sep == std::string::npos) break;
					std::string prefix = path.substr(0, sep);
					std::string suffix = current.substr(sep + 1);
					auto pfx_it = mgr.registered_prefixes.find(prefix);
					if (pfx_it != mgr.registered_prefixes.end()) {
						for (auto* map : pfx_it->second) {
							map->update_entry(suffix, val_str);
						}
						break;
					}
					path = prefix;
				}
			}
		} else if (value.IsSequence()) {
			std::vector<std::string> values;
			if (const std::string problem = read_flat_list(value, values); !problem.empty()) {
				cfg::warn_wrong_kind(current, problem);
			} else if (cfg::config_manager::instance().keeps_layers(current)) {
				cfg::config_manager::instance().record(cfg::value_layer::project, current, { {}, config_location, values }, true);
			} else if (cfg::config_manager::instance().registered_variables.contains(current)) {
				cfg::config_manager::instance().update_list(current, values);
			}
		} else if (value.IsMap()) {
			load_map(config_location, current, value);
		}
	}
}

YAML::Node load_yaml_file(const std::filesystem::path& file)
{
	// Not YAML::LoadFile: its narrow file name cannot hold, on MSVC, a path outside the active code page.
	std::ifstream in(file, std::ios::binary);
	if (!in) {
		throw YAML::BadFile(fs_paths::utf8_of(file));
	}
	return YAML::Load(in);
}

// `visiting` holds the files of the chain above this one: a file that extends one of them, itself included, is a cycle.
// `read` gets every file loaded, the top one first, each as written (a link stays a link, #1090).
void load_config_file_with_extends(const std::filesystem::path& file_path, std::vector<std::filesystem::path>& visiting,
	std::vector<std::filesystem::path>* read)
{
	const std::filesystem::path file = std::filesystem::absolute(file_path).lexically_normal();
	if (std::find(visiting.begin(), visiting.end(), file) != visiting.end()) {
		throw std::runtime_error("'" + fs_paths::utf8_of(file) + "' extends itself through its extends chain");
	}
	if (visiting.size() >= k_max_extends_depth) {
		throw std::runtime_error("the extends chain of '" + fs_paths::utf8_of(visiting.front()) + "' is deeper than "
			+ std::to_string(k_max_extends_depth) + " files");
	}
	YAML::Node config = load_yaml_file(file);
	if (read != nullptr) {
		read->push_back(file);
	}
	visiting.push_back(file);
	if (const YAML::Node bases = config[EXTENDS_KEY]) {
		if (!bases.IsSequence()) {
			throw std::runtime_error("'extends' in '" + fs_paths::utf8_of(file) + "' is not a list of files");
		}
		for (const YAML::Node& base : bases) {
			load_config_file_with_extends(file.parent_path() / base.as<std::string>(), visiting, read);
		}
	}
	visiting.pop_back();

	config.remove(EXTENDS_KEY);
	load_map(file_path.parent_path(), "", config);
}
}

void cfg::bind_main_thread()
{
	cfg::config_manager::instance().main_thread = std::this_thread::get_id();
}

void cfg::initialize_configs(std::filesystem::path init_file)
{
	bind_main_thread();
	if (is_initialized) {
		return;
	}
	is_initialized = true;

	loaded_config_file = std::filesystem::absolute(init_file).lexically_normal();
	std::vector<std::filesystem::path> visiting;
	load_config_file_with_extends(init_file, visiting, &loaded_config_chain);
}

std::vector<std::pair<std::string, std::string>> cfg::command_line_sets()
{
	return given_sets;
}

std::filesystem::path cfg::loaded_config_path()
{
	return loaded_config_file;
}

std::vector<std::filesystem::path> cfg::loaded_config_files()
{
	return loaded_config_chain;
}

std::vector<std::filesystem::path> cfg::config_files_of(const std::filesystem::path& file)
{
	std::vector<std::filesystem::path> files;
	std::vector<std::filesystem::path> visiting;
	const auto walk = [&files, &visiting](const auto& self, const std::filesystem::path& path) -> void {
		std::error_code ec;
		const std::filesystem::path normal = std::filesystem::absolute(path, ec).lexically_normal();
		if (ec || visiting.size() >= k_max_extends_depth || std::find(visiting.begin(), visiting.end(), normal) != visiting.end()) {
			return;
		}
		files.push_back(normal);
		// Whatever is there, a link checked out as text or a file that is no config, ends this branch, never the caller.
		YAML::Node bases;
		try {
			const YAML::Node config = load_yaml_file(normal);
			if (!config.IsMap()) return;
			bases = config[EXTENDS_KEY];
		} catch (const std::exception&) {
			return;
		}
		if (!bases || !bases.IsSequence()) {
			return;
		}
		visiting.push_back(normal);
		for (const YAML::Node& base : bases) {
			if (base.IsScalar()) self(self, normal.parent_path() / base.as<std::string>());
		}
		visiting.pop_back();
	};
	walk(walk, file);
	return files;
}

std::optional<std::filesystem::path> cfg::config_to_load(const std::optional<std::filesystem::path>& explicit_config,
	const std::filesystem::path& default_config)
{
	if (explicit_config) {
		return explicit_config;
	}
	// A relative default would resolve against the working directory and could load someone else's config.
	std::error_code ec;
	if (default_config.is_absolute() && std::filesystem::is_regular_file(default_config, ec)) {
		return default_config;
	}
	return std::nullopt;
}

std::string cfg::no_config_message(const std::filesystem::path& default_config)
{
	if (!default_config.is_absolute()) {
		return "no configuration: pass --config <file> (the program's own folder could not be found, so there is no "
			"default config)";
	}
	return "no configuration: pass --config <file>, or keep the config next to the program (" +
		fs_paths::generic_utf8_of(default_config.lexically_normal()) + ")";
}

std::string cfg::startup_error_message(const std::exception& error)
{
	if (loaded_config_file.empty()) {
		return std::string("command line: ") + error.what();
	}
	return "config " + fs_paths::generic_utf8_of(loaded_config_file) + " could not be loaded: " + error.what();
}

bool cfg::initialize_configs(int argc, char* argv[])
{
	return initialize_configs(argc, argv, {});
}

bool cfg::initialize_configs(int argc, char* argv[], const std::filesystem::path& default_config)
{
	bind_main_thread();
	po::options_description desc("Allowed options");
	desc.add_options()
		("help,h", "call list of variables")
		("config,c", po::value<std::string>(), "set a path to a config entry")
		("set,s", po::value<std::vector<std::string>>()->multitoken()->composing(), "set a config var")
		("project", po::value<std::string>(), "open a game project: its project.snkproj or the directory holding it")
		("allow-engine-version-mismatch", "open a project made for an older engine version without asking")
		("trust-project", "trust the project opened at start: its game and editor modules from build/bin are loaded "
			"without asking (project/trust)")
		("non-interactive,n", "do not wait for answers, take the safe one (this is not --yes). Today it covers the "
			"engine version check: a project made for another engine version is refused with exit code 3 instead of "
			"asking; an older one still opens with --allow-engine-version-mismatch")
		("headless", "run the editor without a display: no window, no GPU, no ImGui panels; needs --project and "
			"implies --non-interactive. The log goes to stderr")
		("mcp-stdio", "serve MCP to an agent over stdin/stdout (newline-delimited JSON-RPC, one client). stdout carries "
			"the protocol only: the log and everything else go to stderr. Closing stdin ends the session; with --headless "
			"it also ends the editor (unsaved changes are dropped)")
		("agent-policy", po::value<std::string>(), "a JSON file of answers given in advance to the agent policy's questions, "
			"used only with --headless: it may turn \"ask\" into \"allow\" and tighten, never lift a deny. "
			"The file is chosen by whoever launches the editor: do not pass a file from the project's repository, "
			"otherwise the permission comes from the repository. Missing or broken: every agent request is denied")
		("agent-play-input", "editor only: an agent may send input to the game while Play runs (play.input), for a project that "
			"is trusted. The game's code acts on the input with your rights: give it only for a project you know")
		("game", po::value<std::string>()->implicit_value(std::string{}, ""), "start the editor in game mode: once the "
			"start level has loaded, Play starts and the Game view fills the window (F11 switches to the editor and back). "
			"--game=res://<level> or --game res://<level> also sets the level to start (editor/game_level; only a res:// tag)")
		("migrate", "editor only, with --headless: migrate the project's data to this engine and exit (EPIC-58). Exit code: "
			"0 done or nothing to do, 1 a migration is needed (--dry-run), 2 refused, 4 files left as they are (unknown type, "
			"newer, or invalid with --force), 5 failed and rolled back, 6 failed and the rollback did not finish, -1 (255) an "
			"unexpected error")
		("dry-run", "with --migrate: print the plan, write nothing; with --migrate-prune: print what would be deleted")
		("force", "with --migrate: leave invalid files as they are instead of refusing the migration")
		("report", po::value<std::string>(), "with --migrate: also write the report (or the plan) to this file, outside the project")
		("migrate-rollback", po::value<std::string>(), "editor only, with --headless: put the project back as it was before "
			"migration <id> (.snk/migrations/<id>) and exit")
		("migrate-prune", "editor only, with --headless: delete the folders of finished migrations in .snk/migrations "
			"but the newest --keep <N> (by when they ran) and exit; unfinished ones and unreadable journals stay")
		("keep", po::value<int>(), "with --migrate-prune: how many finished migrations stay")
		("package", "editor only, with --headless: build the game and its resource pack into a folder that runs on its own, try it "
			"and exit (EPIC-71; needs --trust-project). Exit code: 0 done, 2 refused, 4 errors in the data (see report.md), "
			"5 the build failed, 6 the packaged game did not run, -1 (255) an unexpected error")
		("cook-only", "with --package: write only the resource pack, build no executable")
		("allow-outdated", "with --package: migrate outdated data in a copy of the project and pack that; the project is not changed")
		("output", po::value<std::string>(), "with --package: the folder for the package and its report, outside the content roots; "
			"<project>/build/package by default")
		("replay", po::value<std::string>(), "editor only, with --headless: replay a recording of the input of Play (a .replay file of "
			"this project) and exit. Exit code: 0 the state was the recorded one at every check, 1 it was another (the log names the "
			"frame, the world and the component), 2 the replay did not run to its end, 3 the project "
			"is of another engine version, -1 (255) an unexpected error")
		("open-migration", "editor only: once the project is open, build its game modules and open the Project Migration window (what "
			"Upgrade Project... of the engine version question restarts the editor with); ignored with --headless");
	
	po::variables_map vm;
	// No abbreviations: main picks the log stream from the exact spellings of --headless/--mcp-stdio before this.
	const int style = po::command_line_style::default_style & ~po::command_line_style::allow_guessing;
	const po::parsed_options parsed = po::command_line_parser(argc, argv).options(desc).style(style).run();
	po::store(parsed, vm);
	po::notify(vm);

	if (vm.count("help")) {
		std::ostringstream help_text;
		help_text << desc << "\nConfig variables:\n";
		for (const auto& [name, var] : cfg::config_manager::instance().registered_variables) {
			help_text << "--set " << name << "\n";
		}
		std::fputs(help_text.str().c_str(), stdout);
		return false;
	}

	std::optional<std::filesystem::path> explicit_config;
	if (vm.count("config")) {
		explicit_config = vm["config"].as<std::string>();
	}
	if (const auto file = config_to_load(explicit_config, default_config)) {
		cfg::initialize_configs(*file);
	}

	// Before --set, so that `--set project/...` still wins like every other --set.
	const auto set_registered = [](std::string_view name, std::string_view value) {
		cfg::config_manager::instance().update_variable(name, std::filesystem::current_path(), value);
	};
	if (vm.count("project")) {
		set_registered("project/file", vm["project"].as<std::string>());
	}
	// Always written here: a config file must not trust a project, only this flag (or --set) can (#921).
	set_registered("project/trust", vm.count("trust-project") ? "true" : "false");
	// The same: a config file must not let an agent play.
	set_registered("editor/agent_play_input", vm.count("agent-play-input") ? "true" : "false");
	if (vm.count("allow-engine-version-mismatch")) {
		set_registered("project/allow_engine_version_mismatch", "true");
	}
	if (vm.count("non-interactive") || vm.count("headless")) {
		set_registered("app/non_interactive", "true");
	}
	if (vm.count("mcp-stdio")) {
		set_registered("editor/mcp_stdio", "true");
	}
	if (vm.count("open-migration")) {
		set_registered("editor/open_migration", "true");
	}
	if (vm.count("agent-policy")) {
		set_registered("editor/agent_policy_file", vm["agent-policy"].as<std::string>());
	}
	if (vm.count("game")) {
		set_registered("editor/start_mode", "game");
		// Its own key: the editor checks it is a res:// tag, which editor/startup_level is not held to.
		if (const auto& level = vm["game"].as<std::string>(); !level.empty()) {
			set_registered("editor/game_level", level);
		}
	}
	const bool migrate = vm.count("migrate") > 0;
	const bool rollback = vm.count("migrate-rollback") > 0;
	const bool prune = vm.count("migrate-prune") > 0;
	if (!migrate && (vm.count("force") || vm.count("report"))) {
		throw std::invalid_argument("--force and --report go with --migrate");
	}
	if (!migrate && !prune && vm.count("dry-run")) {
		throw std::invalid_argument("--dry-run goes with --migrate or --migrate-prune");
	}
	if (prune != (vm.count("keep") > 0)) {
		throw std::invalid_argument("--migrate-prune takes --keep <N>, and --keep goes with --migrate-prune");
	}
	if (prune && vm["keep"].as<int>() < 0) {
		throw std::invalid_argument("--keep <N> is a count of migrations, not a negative number");
	}
	if (int(migrate) + int(rollback) + int(prune) > 1) {
		throw std::invalid_argument("--migrate, --migrate-rollback and --migrate-prune are separate runs");
	}
	if (migrate || rollback || prune) {
		if (!vm.count("headless")) {
			throw std::invalid_argument("--migrate, --migrate-rollback and --migrate-prune run with --headless (from the editor's window: S8 of EPIC-58)");
		}
		if (vm.count("mcp-stdio") || vm.count("game")) {
			throw std::invalid_argument("--migrate, --migrate-rollback and --migrate-prune take neither --mcp-stdio nor --game");
		}
		set_registered("migration/command", migrate ? "migrate" : rollback ? "rollback" : "prune");
		if (rollback) set_registered("migration/rollback_id", vm["migrate-rollback"].as<std::string>());
		if (prune) set_registered("migration/keep", std::to_string(vm["keep"].as<int>()));
		if (vm.count("dry-run")) set_registered("migration/dry_run", "true");
		if (vm.count("force")) set_registered("migration/force", "true");
		if (vm.count("report")) set_registered("migration/report", vm["report"].as<std::string>());
		// A migration is how a project of an older engine is brought to this one. It writes into the project only
		// through its own writer: no log file, no .cache or user folders (mounted read-only, as a shipped game is),
		// and nothing reloads under it.
		set_registered("project/allow_engine_version_mismatch", "true");
		set_registered("logger/file", "");
		set_registered("res/read_only_project", "true");
		set_registered("res/watch_files", "false");
		set_registered("scene/hot_reload", "false");
	}
	const bool package = vm.count("package") > 0;
	if (!package && (vm.count("cook-only") || vm.count("output") || vm.count("allow-outdated"))) {
		throw std::invalid_argument("--cook-only, --allow-outdated and --output go with --package");
	}
	if (package) {
		if (!vm.count("headless")) {
			throw std::invalid_argument("--package runs with --headless");
		}
		if (migrate || rollback || prune || vm.count("mcp-stdio") || vm.count("game")) {
			throw std::invalid_argument("--package is a run of its own: no --migrate, --mcp-stdio or --game");
		}
		set_registered("package/command", vm.count("cook-only") ? "cook" : "package");
		if (vm.count("allow-outdated")) {
			set_registered("package/allow_outdated", "true");
			// The project of an older engine opens: it is migrated in the copy.
			set_registered("project/allow_engine_version_mismatch", "true");
		}
		if (vm.count("output")) set_registered("package/output", vm["output"].as<std::string>());
		// Only <output> is written: the project itself is mounted as a shipped game mounts it.
		set_registered("logger/file", "");
		set_registered("res/read_only_project", "true");
		set_registered("res/watch_files", "false");
		set_registered("scene/hot_reload", "false");
	}
	if (vm.count("replay")) {
		if (!vm.count("headless")) {
			throw std::invalid_argument("--replay runs with --headless (in the editor's window: Play > Replay Input...)");
		}
		if (migrate || rollback || prune || package || vm.count("mcp-stdio") || vm.count("game")) {
			throw std::invalid_argument("--replay is a run of its own: no --migrate, --package, --mcp-stdio or --game");
		}
		set_registered("editor/replay_file", vm["replay"].as<std::string>());
		// Every frame takes the time that was recorded: nothing to wait for.
		set_registered("app/headless_target_fps", "0");
	}
	if (vm.count("headless")) {
		set_registered("editor/headless", "true");
		set_registered("project/required", "true");
		set_registered("window/system", "null");
		set_registered("render/backend", "null");
	}

	given_sets.clear();
	if (vm.count("set")) {
		auto& tokens = vm["set"].as<std::vector<std::string>>();
		for (std::size_t i = 1; i < tokens.size(); i += 2) {
			cfg::set_variable(tokens[i - 1], tokens[i]);
			given_sets.emplace_back(tokens[i - 1], tokens[i]);
		}
	}

	return true;
}

bool cfg::load_config_file(const std::filesystem::path& file)
{
	auto& manager = cfg::config_manager::instance();
	manager.begin_project_reload();
	try {
		std::vector<std::filesystem::path> visiting;
		load_config_file_with_extends(file, visiting, nullptr);
		manager.end_project_reload(true);
		return true;
	} catch (const std::exception& e) {
		manager.end_project_reload(false);
		egLOG_ERROR("config", "cannot load '{}': {}", fs_paths::utf8_of(file), e.what());
		return false;
	}
}

bool cfg::load_config_text(std::string_view yaml_text, const std::filesystem::path& location)
{
	try {
		load_map(location, "", YAML::Load(std::string{ yaml_text }));
		return true;
	} catch (const YAML::Exception& e) {
		egLOG_ERROR("config", "invalid yaml: {}", e.what());
		return false;
	}
}

namespace {

// nullopt (after a warning) when `value` starts a flow sequence that is not a flat list of scalars.
std::optional<std::vector<std::string>> parse_list_argument(std::string_view name, std::string_view value)
{
	const auto first = value.find_first_not_of(" \t");
	if (first == std::string_view::npos || value[first] != '[') {
		return std::vector<std::string>{ std::string{ value } };
	}
	try {
		const YAML::Node node = YAML::Load(std::string{ value });
		if (node.IsSequence()) {
			std::vector<std::string> values;
			if (const std::string problem = read_flat_list(node, values); problem.empty()) {
				return values;
			} else {
				cfg::warn_wrong_kind(name, "--set: " + problem);
				return std::nullopt;
			}
		}
	} catch (const YAML::Exception&) {
	}
	cfg::warn_wrong_kind(name, "--set expects a flat list such as \"[a, b]\" (quote elements that start with '*' or hold ',')");
	return std::nullopt;
}

}

void cfg::set_variable(std::string_view name, std::string_view value)
{
	if (cfg::config_manager::instance().keeps_layers(name)) {
		cfg::config_manager::instance().record(cfg::value_layer::cli, std::string{ name }, { std::string{ value }, std::filesystem::current_path(), std::nullopt });
		return;
	}
	cfg::config_manager::instance().remember_dropped(cfg::value_layer::cli, std::string{ name },
		{ std::string{ value }, std::filesystem::current_path(), std::nullopt });
	const auto& vars = cfg::config_manager::instance().registered_variables;
	const auto it = vars.find(std::string{ name });
	if (it == vars.end()) {
		return;
	}
	bool list_parsed = false;
	std::optional<std::vector<std::string>> list;
	for (auto* var : it->second) {
		if (!var->is_list()) {
			var->update(std::filesystem::current_path(), value);
			continue;
		}
		if (!list_parsed) {
			list = parse_list_argument(name, value);
			list_parsed = true;
		}
		if (list) {
			var->update_list(*list);
		}
	}
}

std::string cfg::format_list(const std::vector<std::string>& values)
{
	std::string out = "[";
	for (std::size_t i = 0; i < values.size(); ++i) {
		if (i != 0) {
			out += ',';
		}
		out += '"';
		for (const char ch : values[i]) {
			switch (ch) {
			case '"': out += "\\\""; break;
			case '\\': out += "\\\\"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			default:
				if (static_cast<unsigned char>(ch) < 0x20) {
					char escaped[8];
					std::snprintf(escaped, sizeof(escaped), "\\u%04x", static_cast<unsigned>(static_cast<unsigned char>(ch)));
					out += escaped;
				} else {
					out += ch;
				}
			}
		}
		out += '"';
	}
	out += ']';
	return out;
}

void cfg::warn_wrong_kind(std::string_view name, std::string_view problem)
{
	auto& manager = cfg::config_manager::instance();
	if (manager.replaying && !manager.warned.insert(std::string{ name } + '\n' + std::string{ problem }).second) {
		return;
	}
	++manager.wrong_kind_logged;
	egLOG_WARN("config", "'{}': {}; the value is ignored", name, problem);
}

void cfg::refuse_value(std::string_view name, std::string_view problem)
{
	cfg::config_manager::instance().mark_refused(name);
	warn_wrong_kind(name, problem);
}

std::size_t cfg::wrong_kind_warnings_for_tests()
{
	return cfg::config_manager::instance().wrong_kind_logged;
}

namespace {
	// std::sto* skip leading blanks and stop at the first character that is not part of the number; only blanks may
	// follow it here.
	template<class T, class Parse>
	std::optional<T> parse_number(std::string_view text, Parse parse)
	{
		const std::string owned{ text };
		try {
			std::size_t used = 0;
			const T value = parse(owned, &used);
			if (owned.find_first_not_of(" \t", used) != std::string::npos) {
				return std::nullopt;
			}
			return value;
		} catch (const std::invalid_argument&) {
			return std::nullopt;
		} catch (const std::out_of_range&) {
			return std::nullopt;
		}
	}
}

std::optional<int> cfg::parse_int(std::string_view text)
{
	return parse_number<int>(text, [](const std::string& s, std::size_t* used) { return std::stoi(s, used); });
}

std::optional<float> cfg::parse_float(std::string_view text)
{
	return parse_number<float>(text, [](const std::string& s, std::size_t* used) { return std::stof(s, used); });
}

void cfg::registrate_variable(std::string_view name, variable_base* var)
{
	auto& manager = cfg::config_manager::instance();
	manager.registered_variables[std::string{ name }].push_back(var);
	manager.on_registered(std::string{ name }, *var);
}

bool cfg::set_layer_value(value_layer layer, std::string_view name, std::string_view text, const std::filesystem::path& location)
{
	if (!cfg::config_manager::instance().keeps_layers(name)) {
		return false;
	}
	cfg::config_manager::instance().record(layer, std::string{ name }, { std::string{ text }, location, std::nullopt });
	return true;
}

bool cfg::clear_layer_value(value_layer layer, std::string_view name)
{
	auto& manager = cfg::config_manager::instance();
	manager.require_main_thread();
	const auto found = manager.layers.find(std::string{ name });
	if (found == manager.layers.end() || !found->second.at(layer)) {
		return false;
	}
	manager.clear(layer, found->first);
	return true;
}

std::optional<std::string> cfg::layer_value(value_layer layer, std::string_view name)
{
	auto& manager = cfg::config_manager::instance();
	manager.require_main_thread();
	const auto found = manager.layers.find(std::string{ name });
	if (found == manager.layers.end() || !found->second.at(layer)) {
		return std::nullopt;
	}
	const auto& entry = *found->second.at(layer);
	return entry.list ? format_list(*entry.list) : entry.text;
}

std::vector<std::string> cfg::unused_layer_names()
{
	auto& manager = cfg::config_manager::instance();
	manager.require_main_thread();
	std::vector<std::string> names;
	for (const auto& [name, named] : manager.layers) {
		if ((named.project || named.user || named.cli) && !manager.registered_variables.contains(name)) {
			names.push_back(name);
		}
	}
	std::sort(names.begin(), names.end());
	return names;
}

void cfg::warn_unused_layers()
{
	auto& manager = cfg::config_manager::instance();
	for (const std::string& name : unused_layer_names()) {
		if (manager.warned.insert("unused\n" + name).second) {
			egLOG_WARN("config", "'{}' has a value but no variable of that name is registered (a typo, or a module that is not loaded)", name);
		}
	}
}

namespace {
	void layer_entry_pair_move(cfg::config_manager& manager, const std::string& name, cfg::config_manager::dropped_value& dropped)
	{
		if (dropped.project) manager.record(cfg::value_layer::project, name, std::move(*dropped.project), true);
		if (dropped.cli) manager.record(cfg::value_layer::cli, name, std::move(*dropped.cli));
	}
}

bool cfg::allow_user_setting(std::string_view name, user_setting_kind kind)
{
	auto& manager = cfg::config_manager::instance();
	manager.require_main_thread();
	if (manager.user_settings_sealed) {
		egLOG_ERROR("config", "'{}' is not opened to the player: the engine has started and a game module may be loaded", name);
		return false;
	}
	if (!name.starts_with("engine/") || name.size() <= 7) {
		egLOG_ERROR("config", "'{}' is not opened to the player: only engine/ variables can be", name);
		return false;
	}
	if (const auto vars = manager.registered_variables.find(std::string{ name }); vars != manager.registered_variables.end()) {
		for (const auto* var : vars->second) {
			if (var->is_path() || var->is_list()) {
				egLOG_ERROR("config", "'{}' is not opened to the player: it is a path or a list", name);
				return false;
			}
		}
	}
	const std::string key{ name };
	manager.user_settings[key] = kind;
	manager.value_kinds[key] = kind;
	if (const auto found = manager.dropped.find(key); found != manager.dropped.end()) {
		layer_entry_pair_move(manager, key, found->second);
		manager.dropped.erase(found);
	}
	return true;
}

void cfg::seal_user_settings()
{
	cfg::config_manager::instance().user_settings_sealed = true;
}

void cfg::note_value_kind(std::string_view name, user_setting_kind kind)
{
	cfg::config_manager::instance().value_kinds[std::string{ name }] = kind;
}

std::optional<cfg::user_setting_kind> cfg::value_kind_of(std::string_view name)
{
	const auto& kinds = cfg::config_manager::instance().value_kinds;
	const auto found = kinds.find(std::string{ name });
	return found == kinds.end() ? std::nullopt : std::optional<user_setting_kind>{ found->second };
}

std::vector<std::pair<std::string, std::optional<std::string>>> cfg::user_layer_changes()
{
	const auto& changes = cfg::config_manager::instance().user_changes;
	return { changes.begin(), changes.end() };
}

void cfg::clear_user_layer_changes()
{
	cfg::config_manager::instance().user_changes.clear();
}

std::optional<cfg::user_setting_kind> cfg::user_setting_kind_of(std::string_view name)
{
	const auto& allowed = cfg::config_manager::instance().user_settings;
	const auto found = allowed.find(std::string{ name });
	return found == allowed.end() ? std::nullopt : std::optional<user_setting_kind>{ found->second };
}

std::vector<std::pair<std::string, std::string>> cfg::user_layer_values()
{
	auto& manager = cfg::config_manager::instance();
	manager.require_main_thread();
	std::vector<std::pair<std::string, std::string>> values;
	for (const auto& [name, named] : manager.layers) {
		if (named.user) {
			values.emplace_back(name, named.user->list ? format_list(*named.user->list) : named.user->text);
		}
	}
	std::sort(values.begin(), values.end());
	return values;
}

std::uint64_t cfg::user_layer_revision()
{
	return cfg::config_manager::instance().user_revision;
}

void cfg::reapply_layers(std::string_view name)
{
	auto& manager = cfg::config_manager::instance();
	manager.require_main_thread();
	manager.reapply(std::string{ name });
}

void cfg::reset_unused_warnings()
{
	auto& manager = cfg::config_manager::instance();
	manager.warned.clear();
}

void cfg::assert_main_thread()
{
	cfg::config_manager::instance().require_main_thread();
}

void cfg::reset_layers_for_tests()
{
	auto& manager = cfg::config_manager::instance();
	manager.layers.clear();
	manager.warned.clear();
	manager.wrong_kind_logged = 0;
	manager.user_settings.clear();
	manager.user_settings_sealed = false;
	manager.user_revision = 0;
	manager.user_changes.clear();
	manager.value_kinds.clear();
	manager.dropped.clear();
}

void cfg::unregistrate_variable(std::string_view name, variable_base* var)
{
	auto& manager = cfg::config_manager::instance();
	cfg::remove_registration(manager.registered_variables, name, var);
	// What the variables that are gone refused says nothing of the next ones (another type may take the text).
	if (!manager.registered_variables.contains(std::string{ name })) {
		if (const auto named = manager.layers.find(std::string{ name }); named != manager.layers.end()) {
			std::fill(std::begin(named->second.refused), std::end(named->second.refused), false);
		}
	}
}

void cfg::registrate_prefix(std::string_view prefix, variable_map* var)
{
	cfg::config_manager::instance().registered_prefixes[std::string{ prefix }].push_back(var);
}

void cfg::unregistrate_prefix(std::string_view prefix, variable_map* var)
{
	cfg::remove_registration(cfg::config_manager::instance().registered_prefixes, prefix, var);
}

std::optional<std::vector<std::string>> cfg::config_view::list(std::string_view name) const
{
	const auto& vars = cfg::config_manager::instance().registered_variables;
	const auto it = vars.find(std::string{ name });
	if (it == vars.end()) {
		return std::nullopt;
	}
	for (const auto* var : it->second) {
		if (auto values = var->list()) {
			return values;
		}
	}
	return std::nullopt;
}

std::vector<std::string> cfg::unlayered_variable_names_for_tests()
{
	const auto& manager = cfg::config_manager::instance();
	std::vector<std::string> names;
	for (const auto& [name, vars] : manager.registered_variables) {
		if (!vars.empty() && !manager.keeps_layers(name)) names.push_back(name);
	}
	std::ranges::sort(names);
	return names;
}

const cfg::variable_base* cfg::find_variable(const std::string& name)
{
	const auto& vars = cfg::config_manager::instance().registered_variables;
	const auto it = vars.find(name);
	return it == vars.end() || it->second.empty() ? nullptr : it->second.front();
}

std::optional<std::string> cfg::config_view::value(std::string_view name) const
{
	const auto& vars = cfg::config_manager::instance().registered_variables;
	const auto it = vars.find(std::string{ name });
	if (it == vars.end() || it->second.empty()) {
		return std::nullopt;
	}
	return it->second.front()->text();
}
