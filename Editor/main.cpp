#include <snk/application/application.h>
#include <snk/config/cfg_variables.h>
#include <snk/application/app_module_loader.hpp>
#include <snk/common/ds/ds_store.hpp>
#include <snk/core/core_module.h>
#include <snk/core/core_project_modules.h>
#include <snk/engine/engine_module.h>
#include <snk/common/logger/engine_log.h>
#include <snk/editor/edt_editor_context.h>
#include <snk/editor/edt_editor_extension.h>
#include <snk/editor/editor_module.h>
#include <snk/game/gs_module_layout.h>
#include <snk/game/gs_package_assets.h>
#include <snk/game_cook/gck_command.h>
#include "edt_game_package_ports.h"
#include <edt_decode_runner.h>
#include <snk/common/fs_paths.h>
#include <snk/platform/plt_process.h>
#include <snk/platform/plt_stdio.h>
#include <snk/project/prj_project.h>
#include <snk/desc/desc_system.h>
#include <snk/project_migration/pmg_asset_steps.h>
#include <snk/project_migration/pmg_command.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/scn_scene_layer.h>
#include <string>
#include <vector>
#include <string_view>
#include <utility>

namespace
{
	// Set by --migrate / --migrate-rollback (cfg_api.cpp, EPIC-58 S6).
	CFG_VAR_DEF_STRING(cfg_migration_command, "migration/command", "");
	CFG_VAR_DEF_STRING(cfg_migration_rollback_id, "migration/rollback_id", "");
	CFG_VAR_DEF_BOOL(cfg_migration_dry_run, "migration/dry_run", false);
	CFG_VAR_DEF_BOOL(cfg_migration_force, "migration/force", false);
	CFG_VAR_DEF_STRING(cfg_migration_report, "migration/report", "");
	CFG_VAR_DEF_INT(cfg_migration_keep, "migration/keep", 0);
	// Set by --package (cfg_api.cpp, EPIC-71).
	CFG_VAR_DEF_STRING(cfg_package_command, "package/command", "");
	CFG_VAR_DEF_STRING(cfg_package_output, "package/output", "");
	CFG_VAR_DEF_BOOL(cfg_package_allow_outdated, "package/allow_outdated", false);
	CFG_VAR_DEF_BOOL(cfg_package_archive, "package/archive", false);
	// --trust-project (#921): the project's modules load and build without the person's answer, for this run only.
	// Rewritten from the command line by the core; a config file cannot set it.
	CFG_VAR_DEF_BOOL(cfg_trust_project, "project/trust", false);

	bool trust_project_flag()
	{
		return static_cast<bool>(cfg_trust_project);
	}

	int run_headless_editor(const std::vector<std::string>& arguments, std::stop_token stop)
	{
		std::vector<std::string> args{ "--headless", "--config", fs_paths::utf8_of(cfg::loaded_config_path()) };
		if (trust_project_flag()) args.push_back("--trust-project");
		args.insert(args.end(), arguments.begin(), arguments.end());
		// Last: --set takes every word after it.
		args.insert(args.end(), { "--set", "resource/base_path", fs_paths::utf8_of(res::resource_system::configured_engine_base()) });
		const platform::process_result result = platform::run_process(platform::current_executable(), args, {},
			[](std::string_view line) { egLOG_INFO("project/package", "  {}", line); }, stop);
		if (!result.error.empty()) egLOG_ERROR("project/package", "the editor did not start: {}", result.error);
		return result.error.empty() && !result.cancelled ? result.exit_code : -1;
	}

	// What a cook of the console needs of the opened project: its game layer's types, resources and assembler.
	gck::cook_context console_cook_context(ds::app_data_storage& storage, std::stop_token stop)
	{
		scn::scene_layer* layer = storage.require<scn::context_manager>().game_layer();
		gck::cook_context context{ layer ? layer->descs() : storage.require<desc::desc_system>(), {}, std::move(stop) };
		context.resources = layer ? &layer->resources() : &storage.require<res::resource_system>();
		context.assembler = layer ? &layer->assembler() : &storage.require<scn::ecs_assembler>();
		context.run_editor = run_headless_editor;
		return context;
	}

	int run_package_command(ds::app_data_storage& storage)
	{
		const auto& project = storage.require<prj::project_context>();
		std::string why;
		const auto lock = edt::lock_packaging(project.root, why);
		if (!lock) {
			egLOG_ERROR("project/package", "refused: {}", why);
			return gck::k_exit_refused;
		}
		edt::interrupt_stop interrupt;
		gck::cook_command command;
		command.project = project.root;
		command.project_name = project.data.name;
		command.engine_resources = res::resource_system::configured_engine_base();
		command.output = fs_paths::path_from_utf8(*cfg_package_output);
		for (const gs::package_assets::entry& declared : storage.require<gs::package_assets>().all()) {
			command.declared.push_back({ declared.module, declared.tag });
		}
		command.allow_outdated = cfg_package_allow_outdated;
		return gck::run_cook(command, console_cook_context(storage, interrupt.token()));
	}

	// A whole package of `editor --headless --package` (#224), from its refusals to the replacement.
	struct console_package
	{
		edt::interrupt_stop interrupt;
		std::optional<platform::file_lock> lock;
		edt::package_tools tools;
		edt::package_request request;
	};

	// Everything that refuses comes before the module is built; then it is, before it is loaded. 0, or the exit code.
	int prepare_game_package(ds::app_data_storage& storage, console_package& out)
	{
		const auto& project = storage.require<prj::project_context>();
		const auto refused = [](const std::string& why) {
			egLOG_ERROR("project/package", "refused: {}", why);
			return edt::k_package_refused;
		};
		if (!trust_project_flag()) return refused("packaging runs the project's CMake code: pass --trust-project");
		std::string why;
		out.lock = edt::lock_packaging(project.root, why);
		if (!out.lock) return refused(why);
		out.tools = edt::configured_package_tools();
		auto made = edt::make_package_request(project, res::resource_system::configured_engine_base(), out.tools.sdk_dir,
			fs_paths::path_from_utf8(*cfg_package_output));
		if (const std::string* error = std::get_if<std::string>(&made)) return refused(*error);
		out.request = std::get<edt::package_request>(std::move(made));
		out.request.archive = cfg_package_archive;
		if (why = edt::package_refusal(out.request, edt::make_package_ports(out.request, out.tools).is_running); !why.empty()) {
			return refused(why);
		}
		out.request.sources_before = edt::source_stamp(project.root / "code");
		if (why = edt::build_preset(project.root, edt::module_preset(project), out.tools, out.interrupt.token()); !why.empty()) {
			egLOG_ERROR("project/package", "{}", why);
			return out.interrupt.token().stop_requested() ? edt::k_package_refused : edt::k_package_build;
		}
		return 0;
	}

	int run_game_package(ds::app_data_storage& storage, const console_package& prepared)
	{
		const edt::package_request& request = prepared.request;
		edt::package_ports ports = edt::make_package_ports(request, prepared.tools);
		std::vector<gck::declared_asset> declared;
		for (const gs::package_assets::entry& entry : storage.require<gs::package_assets>().all()) {
			declared.push_back({ entry.module, entry.tag });
		}
		ports.cook = [&](const std::filesystem::path& pack, std::stop_token stop) {
			return gck::cook_project({ request.root, request.engine_resources, pack, declared, cfg_package_allow_outdated, {} },
				console_cook_context(storage, std::move(stop)));
		};
		const edt::package_result result = edt::package_game(request, ports, prepared.interrupt.token());
		if (result.report) {
			for (const gck::problem& found : result.report->problems) egLOG_WARN("project/package", "{}", gck::to_text(found));
		}
		if (result.code == edt::k_package_done) {
			egLOG_INFO("project/package", "{}", result.message);
		} else {
			egLOG_ERROR("project/package", "{}", result.message);
		}
		return result.code;
	}

	// With the game layer of the project's module: its types decide what is unknown and what is outdated.
	int run_migration_command(ds::app_data_storage& storage)
	{
		const auto& project = storage.require<prj::project_context>();
		scn::scene_layer* layer = storage.require<scn::context_manager>().game_layer();
		desc::desc_system& descs = layer ? layer->descs() : storage.require<desc::desc_system>();
		res::resource_system& resources = layer ? layer->resources() : storage.require<res::resource_system>();
		prj::migration::project_step_registry steps;
		prj::migration::register_project_steps(steps);
		const prj::migration::command_context context{ project.root, descs, resources, &steps, {}, {}, {}, {}, {},
			&storage.require<res::resource_system>() };
		if (*cfg_migration_command == "rollback") {
			return prj::migration::run_migrate_rollback(*cfg_migration_rollback_id, context);
		}
		if (*cfg_migration_command == "prune") {
			prj::migration::prune_command command;
			command.keep = static_cast<std::size_t>(static_cast<int>(cfg_migration_keep));
			command.dry_run = cfg_migration_dry_run;
			return prj::migration::run_migrate_prune(command, context);
		}
		prj::migration::migrate_command command;
		command.dry_run = cfg_migration_dry_run;
		command.force = cfg_migration_force;
		command.report = fs_paths::path_from_utf8(*cfg_migration_report);
		return prj::migration::run_migrate(command, context);
	}
}

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

#if defined(_WIN32) && !defined(ENGINE_CONSOLE_MODE)
// Add SAL annotations to match the Windows header definition
int WINAPI WinMain(
    _In_ HINSTANCE hInstance,         // The instance
    _In_opt_ HINSTANCE hPrevInstance, // Previous instance
    _In_ LPSTR lpCmdLine,             // Command Line Parameters
    _In_ int nShowCmd                 // Window Show State
)
#else
int main(int argc, char* argv[])
#endif
{
#if defined(_WIN32) && !defined(ENGINE_CONSOLE_MODE)
	int argc;
	LPCWSTR lpArgvW = GetCommandLineW();
	LPWSTR* szArglist = CommandLineToArgvW(lpArgvW, &argc);
	std::vector<std::string> args;
	for (int i = 0; i < argc; ++i) {
		int size_needed = WideCharToMultiByte(CP_UTF8, 0, szArglist[i], -1, NULL, 0, NULL, NULL);
		std::string arg(size_needed, 0);
		WideCharToMultiByte(CP_UTF8, 0, szArglist[i], -1, arg.data(), size_needed, NULL, NULL);
		args.push_back(arg);
	}
	LocalFree(szArglist);

	auto argvu = std::make_unique<char*[]>(argc);
	for (int i = 0; i < argc; ++i) {
		argvu[i] = args[i].data();
	}
	char** argv = argvu.get();
#endif

	// Before the configs are parsed, so the first line already goes there: stdout belongs to a protocol (or to
	// nobody) when the editor runs without a display.
	bool log_to_stderr = false;
	bool mcp_stdio = false;
	for (int i = 1; i < argc; ++i) {
		const std::string_view arg = argv[i];
		if (arg == "--headless" || arg == "--mcp-stdio") {
			log_to_stderr = true;
		}
		if (arg == "--mcp-stdio") {
			mcp_stdio = true;
		}
	}
	// MCP over stdio: only the protocol may reach the real stdout, so whatever else writes there (a library's printf,
	// --help) lands on stderr from here on.
	const int protocol_fd = mcp_stdio ? platform::take_stdout_for_protocol() : -1;
	engine::init_logger(log_to_stderr ? engine::console_target::stderr_ : engine::console_target::stdout_);
	if (mcp_stdio && protocol_fd < 0) {
		egLOG_ERROR("app", "--mcp-stdio: stdout could not be taken for the protocol");
	}
#if defined(_WIN32)
	// The manifest asks for UTF-8 (snk_utf8_code_page); Windows older than 10 1903 ignores it.
	if (::GetACP() != CP_UTF8) {
		egLOG_WARN("app", "this Windows cannot run the editor in UTF-8 (it needs Windows 10 1903 or later): files and folders "
			"with letters outside English may not open");
	}
#endif

	// The package's layout (bin/, config/editor.cfg): from the executable's folder, whatever the working directory (#160).
	// An unknown executable path leaves no default rather than one relative to the working directory.
	const std::filesystem::path executable = platform::current_executable();
	const std::filesystem::path default_config =
		executable.empty() ? std::filesystem::path{} : executable.parent_path() / ".." / "config" / "editor.cfg";
	try {
		if (!cfg::initialize_configs(argc, argv, default_config)) {
			return -1;
		}
	} catch (const std::exception& e) {
		egLOG_ERROR("app", "{}", cfg::startup_error_message(e));
		return 2;
	}
	if (cfg::loaded_config_path().empty()) {
		egLOG_ERROR("app", "{}", cfg::no_config_message(default_config));
		return 2;
	}
	egLOG_INFO("app", "config: {}", fs_paths::generic_utf8_of(cfg::loaded_config_path()));

	// What the editor defaults after the configs: the window layout goes to the user's folder, not to the current one.
	editor::apply_default_settings();

	ds::app_data_storage app_storage;
	if (protocol_fd >= 0) {
		app_storage.construct<platform::protocol_stdout>(protocol_fd);
	}

	// A migration runs without the editor: nothing of it starts, so nothing of it writes into the project (S6).
	const bool migration = !cfg_migration_command->empty();
	// Reads only the journals: no code of the project is loaded for it.
	const bool prune = *cfg_migration_command == "prune";
	const bool cook = !cfg_package_command->empty();
	// Runs one command over the project's data, with its game modules but without the editor.
	const bool data_command = migration || cook;

	app::modules::module_loader module_loader;
	module_loader.add_module(std::make_unique<core::core_module>());
	module_loader.add_module(std::make_unique<engine::engine_module>());
	if (!data_command) {
		module_loader.add_module(std::make_unique<editor::editor_module>());
	}

	// Exception perimeter: nothing may escape main(). initialize_all_services rolls back
	// the modules it already initialized if one throws, so shutdown below only runs
	// once initialization has fully succeeded.
	int result = -1;
	bool initialized = false;
	try {
		module_loader.register_all_services(app_storage);
		module_loader.initialize_all_services(app_storage);
		initialized = true;
		// After the host's own modules: initialize_all_services must not see the loader grow.
		core::project_modules_options project_modules;
		project_modules.with_editor_modules = !data_command;
		// A game.dll built against other layouts of the engine's types is refused, not loaded (#614).
		project_modules.layout_key = gs::engine_module_layout_key();
		project_modules.check_editor_module = [](const app::modules::module_entry& entry) {
			return edt::check_editor_api_version(entry.editor_api_version, entry.editor_layout_key);
		};
		// #921: nothing of build/bin loads unless the person trusts the project, the editor built it, or
		// --trust-project. A migration or a cook runs without the editor: only the flag counts there.
		if (data_command) {
			const bool trusted = trust_project_flag();
			project_modules.trust_library = [trusted](std::string_view, const core::library_copy&) {
				return trusted;
			};
		} else {
			project_modules.trust_library = editor::project_trust_gate(app_storage, trust_project_flag());
		}
		project_modules.editor_unload_refusal = [&app_storage]() -> std::string {
			return app_storage.has_value<edt::editor_context>() ? app_storage.require<edt::editor_context>().module_unload_refusal() : std::string{};
		};
		// In the storage, so the editor can reload a module from a new build (#435).
		auto& project_host = app_storage.construct<core::project_module_host>(module_loader, app_storage, std::move(project_modules));
		// A full package builds the module the cook reads the types of, so before it is loaded.
		const bool full_package = cook && *cfg_package_command == "package";
		std::optional<console_package> package;
		int package_refusal = 0;
		if (full_package) {
			package.emplace();
			package_refusal = prepare_game_package(app_storage, *package);
		}
		const core::project_modules_report modules = prune || package_refusal != 0 ? core::project_modules_report{}
			: project_host.load_all();
		if (data_command) {
			const std::string_view log = cook ? "project/package" : "project/migrate";
			// Without a module it needs, its types would read as unknown_type and the migration as partial (4): refused.
			if (package_refusal != 0) {
				result = package_refusal;
			} else if (prune) {
				result = run_migration_command(app_storage);
			} else if (!modules.untrusted.empty()) {
				egLOG_ERROR(log, "refused: project modules are not trusted: pass --trust-project "
					"(not loaded: {})", cfg::format_list(modules.untrusted));
				result = prj::migration::k_exit_refused;
			} else if (!modules.missing_required.empty() || !modules.refused.empty()) {
				egLOG_ERROR(log, "refused: a game module of the project is not loaded (missing: {}; refused: {}); "
					"build it first", cfg::format_list(modules.missing_required), cfg::format_list(modules.refused));
				result = prj::migration::k_exit_refused;
			} else {
				result = full_package ? run_game_package(app_storage, *package)
					: cook ? run_package_command(app_storage) : run_migration_command(app_storage);
			}
		} else {
			// After `game`: a game_editor registers into the editor on top of it (#588).
			const core::project_modules_report editor_modules = project_host.load_editor_modules();
			// For the editor's Problems: what was refused, the editor modules included.
			auto& report = app_storage.construct<core::project_modules_report>(modules);
			report.refused.insert(report.refused.end(), editor_modules.refused.begin(), editor_modules.refused.end());
			// The run folders of model decoders whose editor crashed (#647).
			try {
				edt::decode_runner::remove_stale_folders();
			} catch (const std::exception& e) {
				egLOG_WARN("app", "cleanup of the folders of ended model decoders failed: {}", e.what());
			}

			app::application editor;
			result = editor.run(app_storage);
			if (const int code = editor::replay_exit_code(app_storage); result == 0 && code != 0) result = code;
			editor::leave_application(app_storage);
			// Read before shutdown, which removes it.
			if (app_storage.has_value<prj::held_project>()) {
				const auto& held = app_storage.require<prj::held_project>();
				if (const int code = prj::exit_code_for(held); code != 0) {
					if (held.answer == prj::held_project::decision::no_project) {
						egLOG_ERROR("app", "no project: '{}' was not opened (engine {}) and this run needs a project",
							held.name, prj::to_string(held.engine));
					} else {
						egLOG_ERROR("app", "project '{}' was not opened: its engine version {} does not match this editor",
							held.name, prj::to_string(held.engine));
					}
					result = code;
				}
			}
		}
	} catch (const prj::engine_version_error& e) {
		egLOG_ERROR("app", "{}", e.what());
		result = prj::k_exit_engine_version;
	} catch (const prj::project_error& e) {
		egLOG_ERROR("app", "{}", e.what());
		result = prj::k_exit_project_error;
	} catch (const std::exception& e) {
		egLOG_ERROR("app", "fatal error: {}", e.what());
		result = -1;
	} catch (...) {
		egLOG_ERROR("app", "fatal error: unknown exception");
		result = -1;
	}

	if (initialized) {
		try {
			// It refers to the loader, which goes after the storage.
			if (app_storage.has_value<core::project_module_host>()) {
				app_storage.destruct<core::project_module_host>();
			}
			module_loader.shutdown_all_services(app_storage);
		} catch (const std::exception& e) {
			egLOG_ERROR("app", "error during shutdown: {}", e.what());
			result = -1;
		} catch (...) {
			egLOG_ERROR("app", "error during shutdown: unknown exception");
			result = -1;
		}
	}

	engine::shutdown_logger();
	return result;
}
