#pragma once
#include "shipping_session.h"
#include <snk/application/app_loop_run.h>
#include <snk/application/app_module_loader.hpp>
#include <snk/common/ds/ds_store.hpp>
#include <snk/game_host/game_host.h>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>

// The run of a game in parts (#2281): run() goes through them in a row, a browser calls step() once a frame.
namespace snk::game_host::detail
{
	class game_run
	{
	public:
		// `argv` outlives the run.
		game_run(int argc, char* argv[], std::map<std::string, app::modules::module_entry> compiled_in, host_options options);
		game_run(const game_run&) = delete;
		game_run& operator=(const game_run&) = delete;

		// Called by start() with the services of the engine up and before the first game module, which may use them at once.
		void before_modules(std::function<void(ds::app_data_storage&)> hook) { m_before_modules = std::move(hook); }
		// Opens the project with its modules. False: the game cannot run, call finish().
		bool start();
		// One frame. False: the game is over, call finish(); a further call does nothing.
		bool step();
		// Closes everything, once. The exit code of the process.
		int finish();

	private:
		bool configure();
		bool open_project();
		void read_outcome();
		void close_services();
		// Nothing may escape the run: an exception becomes its exit code, and the result is false.
		template <class Work>
		bool guarded(Work&& work);

		int m_argc;
		char** m_argv;
		std::map<std::string, app::modules::module_entry> m_compiled_in;
		host_options m_options;
		std::function<void(ds::app_data_storage&)> m_before_modules;
		bool m_headless;
		shipping_session m_shipping;
		// The loader goes before the storage its modules registered into.
		std::optional<ds::app_data_storage> m_storage;
		std::optional<app::modules::module_loader> m_loader;
		std::optional<app::loop_run> m_frames;
		int m_result = -1;
		bool m_initialized = false;
		bool m_running = false;
	};
}
