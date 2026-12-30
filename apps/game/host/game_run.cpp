#include "game_run.h"
#include "game_host_module.h"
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
#include <string_view>
#include <utility>
#include <vector>

namespace {
	bool has_headless(int argc, char* argv[])
	{
		for (int i = 1; i < argc; ++i) {
			if (std::string_view{ argv[i] } == "--headless") {
				return true;
			}
		}
		return false;
	}

	std::string join(const std::vector<std::string>& names)
	{
		std::string text;
		for (const auto& name : names) {
			text += (text.empty() ? "'" : ", '") + name + "'";
		}
		return text;
	}
}

snk::game_host::detail::game_run::game_run(int argc, char* argv[], std::map<std::string, app::modules::module_entry> compiled_in,
	host_options options)
	: m_argc(argc)
	, m_argv(argv)
	, m_compiled_in(std::move(compiled_in))
	, m_options(options)
	, m_headless(has_headless(argc, argv))
	, m_shipping(options, m_headless, argc > 0 ? argv[0] : "game")
{
}

template <class Work>
bool snk::game_host::detail::game_run::guarded(Work&& work)
{
	try {
		return work();
	} catch (const prj::engine_version_error& e) {
		egLOG_ERROR("app", "{}", e.what());
		m_result = prj::k_exit_engine_version;
	} catch (const prj::project_error& e) {
		egLOG_ERROR("app", "{}", e.what());
		m_result = prj::k_exit_project_error;
	} catch (const std::exception& e) {
		egLOG_ERROR("app", "fatal error: {}", e.what());
		m_result = -1;
	} catch (...) {
		egLOG_ERROR("app", "fatal error: unknown exception");
		m_result = -1;
	}
	return false;
}

bool snk::game_host::detail::game_run::start()
{
	// Before the configs are parsed, so the first line already goes there.
	engine::init_logger(m_shipping.console());
	m_shipping.start();
	m_running = configure() && guarded([this] { return open_project(); });
	return m_running;
}

bool snk::game_host::detail::game_run::configure()
{
	// The shared parser knows the editor's migration flags (EPIC-58 S6); a game migrates nothing.
	for (int i = 1; i < m_argc; ++i) {
		const std::string_view arg{ m_argv[i] };
		for (const std::string_view flag : { "--migrate", "--migrate-rollback", "--migrate-prune", "--keep", "--dry-run", "--force", "--report" }) {
			if (arg == flag || (arg.starts_with(flag) && arg.size() > flag.size() && arg[flag.size()] == '=')) {
				egLOG_ERROR("app", "{}: a project is migrated by the editor (editor --headless --project <dir> --migrate)", flag);
				m_result = 2;
				return false;
			}
		}
	}

	try {
		if (!cfg::initialize_configs(m_argc, m_argv)) {
			m_result = -1;
			return false;
		}
	} catch (const std::exception& e) {
		egLOG_ERROR("app", "{}", cfg::startup_error_message(e));
		m_result = 2;
		return false;
	}
	// Whatever the config files and --set say: a shipped game reloads nothing, writes nothing into its project (#593),
	// cannot ask about a project of another engine version and cannot run without a project.
	cfg::set_variable("res/watch_files", "false");
	cfg::set_variable("res/read_only_project", "true");
	cfg::set_variable("scene/hot_reload", "false");
	cfg::set_variable("app/non_interactive", "true");
	cfg::set_variable("project/required", "true");
	// The module draws none (SNK_DEBUG_DRAW=0); a library in it may be built without the macro.
	if (m_options.shipping) cfg::set_variable("debug/draw", "false");

	const std::filesystem::path executable = platform::current_executable();
	std::filesystem::path pack = pack_beside(executable);
	if (const auto* project = cfg::find_variable("project/file"); pack.empty() && (!project || project->text().empty())) {
		egLOG_ERROR("app", "{}", no_project_reason(executable, m_headless));
		m_result = prj::k_exit_project_error;
		return false;
	}

	m_storage.emplace();
	// core_module takes it only when no project is given.
	if (!pack.empty()) {
		m_storage->construct<res::pack_to_open>(res::pack_to_open{ std::move(pack) });
	}

	m_loader.emplace();
	m_loader->add_module(std::make_unique<core::core_module>());
	m_loader->add_module(std::make_unique<engine::engine_module>());
	m_loader->add_module(std::make_unique<game_host_module>());
	return true;
}

bool snk::game_host::detail::game_run::open_project()
{
	// initialize_all_services rolls back the modules it already initialized if one throws, so shutdown only runs once
	// initialization has fully succeeded.
	m_loader->register_all_services(*m_storage);
	m_loader->initialize_all_services(*m_storage);
	m_initialized = true;
	m_shipping.log_is_chosen(m_storage->has_value<prj::project_context>() ? m_storage->require<prj::project_context>().data.name : std::string{});
	if (m_before_modules) m_before_modules(*m_storage);
	// After the host's own modules: initialize_all_services must not see the loader grow. The game modules are
	// compiled in (#592); nothing is opened from the project's build output.
	core::project_modules_options project_modules{ .compiled_in = std::move(m_compiled_in), .with_editor_modules = false,
		.check_editor_module = {}, .editor_unload_refusal = {}, .compiled_only = true, .layout_key = 0,
		.trust_library = {} };
	auto& modules = m_storage->construct<core::project_module_host>(*m_loader, *m_storage, std::move(project_modules));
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
		m_result = k_exit_missing_module;
		read_outcome();
		return false;
	}
	m_frames.emplace(*m_storage);
	return true;
}

bool snk::game_host::detail::game_run::step()
{
	if (!m_running) {
		return false;
	}
	m_running = guarded([this] {
		if (m_frames->step()) {
			return true;
		}
		m_result = 0;
		read_outcome();
		return false;
	});
	return m_running;
}

// Before shutdown, which removes what it reads.
void snk::game_host::detail::game_run::read_outcome()
{
	if (m_storage->has_value<prj::held_project>()) {
		const auto& held = m_storage->require<prj::held_project>();
		if (const int code = prj::exit_code_for(held); code != 0) {
			if (held.answer == prj::held_project::decision::no_project) {
				egLOG_ERROR("app", "no project: '{}' was not opened (engine {}) and this run needs a project",
					held.name, prj::to_string(held.engine));
			} else {
				egLOG_ERROR("app", "project '{}' was not opened: its engine version {} does not match this game",
					held.name, prj::to_string(held.engine));
			}
			m_result = code;
		}
	}
	if (const int code = m_storage->require<run_outcome>().exit_code; m_result == 0 && code != 0) {
		m_result = code;
	}
}

int snk::game_host::detail::game_run::finish()
{
	m_running = false;
	m_frames.reset();
	if (m_initialized) {
		if (m_storage->require<run_outcome>().started) m_shipping.game_started();
		close_services();
	}
	const int exit_code = m_shipping.finish(m_result);
	// A run refused before it had services leaves the logger to the end of the process.
	if (m_storage) engine::shutdown_logger();
	return exit_code;
}

void snk::game_host::detail::game_run::close_services()
{
	try {
		// It refers to the loader, which goes after the storage.
		if (m_storage->has_value<core::project_module_host>()) {
			m_storage->destruct<core::project_module_host>();
		}
		m_loader->shutdown_all_services(*m_storage);
	} catch (const std::exception& e) {
		egLOG_ERROR("app", "error during shutdown: {}", e.what());
		m_result = -1;
	} catch (...) {
		egLOG_ERROR("app", "error during shutdown: unknown exception");
		m_result = -1;
	}
}
