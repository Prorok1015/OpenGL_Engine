#include <snk/game_host/game_host.h>
#include "game_host_module.h"
#include "shipping_session.h"
#include <snk/application/application.h>
#include <snk/application/app_module_loader.hpp>
#include <snk/common/ds/ds_store.hpp>
#include <snk/common/logger/engine_log.h>
#include <snk/config/cfg_variables.h>
#include <snk/core/core_module.h>
#include <snk/core/core_project_modules.h>
#include <snk/engine/engine_module.h>
#include <snk/platform/plt_process.h>
#include <snk/project/prj_project.h>
#include <snk/resource/res_pack.h>
#include <algorithm>
#include <exception>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
	std::string join(const std::vector<std::string>& names)
	{
		std::string text;
		for (const auto& name : names) {
			text += (text.empty() ? "'" : ", '") + name + "'";
		}
		return text;
	}
}

int snk::game_host::run(int argc, char* argv[], std::map<std::string, app::modules::module_entry> compiled_in,
	host_options options)
{
	// Before the configs are parsed, so the first line already goes there.
	bool log_to_stderr = false;
	for (int i = 1; i < argc; ++i) {
		if (std::string_view{ argv[i] } == "--headless") {
			log_to_stderr = true;
		}
	}
	detail::shipping_session shipping{ options, log_to_stderr, argc > 0 ? argv[0] : "game" };
	engine::init_logger(shipping.console());
	shipping.start();

	// The shared parser knows the editor's migration flags (EPIC-58 S6); a game migrates nothing.
	for (int i = 1; i < argc; ++i) {
		const std::string_view arg{ argv[i] };
		for (const std::string_view flag : { "--migrate", "--migrate-rollback", "--migrate-prune", "--keep", "--dry-run", "--force", "--report" }) {
			if (arg == flag || (arg.starts_with(flag) && arg.size() > flag.size() && arg[flag.size()] == '=')) {
				egLOG_ERROR("app", "{}: a project is migrated by the editor (editor --headless --project <dir> --migrate)", flag);
				return shipping.finish(2);
			}
		}
	}

	try {
		if (!cfg::initialize_configs(argc, argv)) {
			return shipping.finish(-1);
		}
	} catch (const std::exception& e) {
		egLOG_ERROR("app", "{}", cfg::startup_error_message(e));
		return shipping.finish(2);
	}
	// Whatever the config files and --set say: a shipped game reloads nothing, writes nothing into its project (#593),
	// cannot ask about a project of another engine version and cannot run without a project.
	cfg::set_variable("res/watch_files", "false");
	cfg::set_variable("res/read_only_project", "true");
	cfg::set_variable("scene/hot_reload", "false");
	cfg::set_variable("app/non_interactive", "true");
	cfg::set_variable("project/required", "true");
	// The module draws none (SNK_DEBUG_DRAW=0); a library in it may be built without the macro.
	if (options.shipping) cfg::set_variable("debug/draw", "false");

	const std::filesystem::path executable = platform::current_executable();
	std::filesystem::path pack = pack_beside(executable);
	if (const auto* project = cfg::find_variable("project/file"); pack.empty() && (!project || project->text().empty())) {
		egLOG_ERROR("app", "{}", no_project_reason(executable, log_to_stderr));
		return shipping.finish(prj::k_exit_project_error);
	}

	ds::app_data_storage app_storage;
	// core_module takes it only when no project is given.
	if (!pack.empty()) {
		app_storage.construct<res::pack_to_open>(res::pack_to_open{ std::move(pack) });
	}

	app::modules::module_loader module_loader;
	module_loader.add_module(std::make_unique<core::core_module>());
	module_loader.add_module(std::make_unique<engine::engine_module>());
	module_loader.add_module(std::make_unique<game_host_module>());

	// Exception perimeter: nothing may escape run(). initialize_all_services rolls back
	// the modules it already initialized if one throws, so shutdown below only runs
	// once initialization has fully succeeded.
	int result = -1;
	bool initialized = false;
	try {
		module_loader.register_all_services(app_storage);
		module_loader.initialize_all_services(app_storage);
		initialized = true;
		shipping.log_is_chosen(app_storage.has_value<prj::project_context>() ? app_storage.require<prj::project_context>().named() : std::string{ "''" });
		// After the host's own modules: initialize_all_services must not see the loader grow. The game modules are
		// compiled in (#592); nothing is opened from the project's build output.
		core::project_modules_options project_modules{ .compiled_in = std::move(compiled_in), .with_editor_modules = false,
			.check_editor_module = {}, .editor_unload_refusal = {}, .compiled_only = true, .layout_key = 0,
			.trust_library = {} };
		auto& modules = app_storage.construct<core::project_module_host>(module_loader, app_storage, std::move(project_modules));
		const core::project_modules_report report = modules.load_all();

		for (const std::string& name : report.missing_optional) {
			egLOG_WARN("app", "this game was built without the optional module '{}': nothing it registers is there", name);
		}
		// A required module that is not built in, and any compiled-in one that was refused: "optional" is for a project
		// opened without its module built, and here a refusal means a broken build (#1870).
		std::vector<std::string> failed = modules.failed_required(report);
		for (const std::string& name : report.refused) {
			if (std::ranges::find(failed, name) == failed.end()) failed.push_back(name);
		}
		if (!failed.empty()) {
			egLOG_ERROR("app", "game modules of the project did not load in this game: {}", join(failed));
			result = k_exit_missing_module;
		} else {
			app::application game;
			result = game.run(app_storage);
		}
		// Read before shutdown, which removes them.
		if (app_storage.has_value<prj::held_project>()) {
			const auto& held = app_storage.require<prj::held_project>();
			if (const int code = prj::exit_code_for(held); code != 0) {
				if (held.answer == prj::held_project::decision::no_project) {
					egLOG_ERROR("app", "no project: '{}' was not opened (engine {}) and this run needs a project",
						held.name, prj::to_string(held.engine));
				} else {
					egLOG_ERROR("app", "project '{}' was not opened: its engine version {} does not match this game",
						held.name, prj::to_string(held.engine));
				}
				result = code;
			}
		}
		if (const int code = app_storage.require<run_outcome>().exit_code; result == 0 && code != 0) {
			result = code;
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
		if (app_storage.require<run_outcome>().started) shipping.game_started();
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

	result = shipping.finish(result);
	engine::shutdown_logger();
	return result;
}
