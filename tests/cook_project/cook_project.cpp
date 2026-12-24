#include <snk/application/app_module_loader.hpp>
#include <snk/common/ds/ds_store.hpp>
#include <snk/common/logger/engine_log.h>
#include <snk/config/cfg_variables.h>
#include <snk/core/core_module.h>
#include <snk/desc/desc_system.h>
#include <snk/engine/engine_module.h>
#include <snk/game_cook/gck_command.h>
#include <snk/project/prj_project.h>
#include <snk/resource/res_system.h>
#include <exception>
#include <memory>

// test_cook_project --config <game.cfg> --headless --project <dir> --set test/cook_output <dir>: what `editor --headless
// --package --cook-only` does, for a project without a game module.
namespace {
	CFG_VAR_DEF_PATH(cfg_cook_output, "test/cook_output", "");
}

int main(int argc, char* argv[])
{
	engine::init_logger(engine::console_target::stderr_);
	try {
		if (!cfg::initialize_configs(argc, argv)) {
			return -1;
		}
		cfg::set_variable("logger/file", "");
		cfg::set_variable("res/read_only_project", "true");
		cfg::set_variable("res/watch_files", "false");
		cfg::set_variable("scene/hot_reload", "false");

		ds::app_data_storage storage;
		app::modules::module_loader modules;
		modules.add_module(std::make_unique<core::core_module>());
		modules.add_module(std::make_unique<engine::engine_module>());
		modules.register_all_services(storage);
		modules.initialize_all_services(storage);

		const auto& project = storage.require<prj::project_context>();
		gck::cook_command command;
		command.project = project.root;
		command.project_name = project.data.name;
		command.engine_resources = res::resource_system::configured_engine_base();
		command.output = *cfg_cook_output;
		const int result = gck::run_cook(command, { storage.require<desc::desc_system>(), {}, {} });

		modules.shutdown_all_services(storage);
		return result;
	} catch (const std::exception& e) {
		egLOG_ERROR("app", "fatal error: {}", e.what());
		return -1;
	}
}
