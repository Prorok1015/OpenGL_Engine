#pragma once
#include "edt_game_package.h"
#include "edt_toolchain.h"
#include <snk/project/prj_project.h>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <variant>
#include <vector>

// The real ports of package_game (#224): CMake, the packaged game, the files of this editor.
namespace edt
{
	struct package_tools
	{
		std::filesystem::path sdk_dir;
		toolchain_settings toolchain;
	};

	// cfg build/sdk_dir, build/cmake, build/vs_path, build/vs_min_version, as Build Game reads them.
	package_tools configured_package_tools();

	// While it lives, Ctrl+C and SIGTERM ask token() to stop instead of ending this process alone: what it started (CMake,
	// the trial run) is stopped with the run, not left running. A kill that cannot be caught still leaves them.
	class interrupt_stop
	{
	public:
		interrupt_stop();
		~interrupt_stop();
		interrupt_stop(const interrupt_stop&) = delete;
		interrupt_stop& operator=(const interrupt_stop&) = delete;
		std::stop_token token() const;

	private:
		struct state;
		std::unique_ptr<state> m_state;
	};

	// `cmake --preset` and `cmake --build --preset` in <root>/code against `tools.sdk_dir`; why it failed, or empty.
	// `problems`, when given, gets what its output says about a failed build (build_output_parser).
	std::string build_preset(const std::filesystem::path& root, const std::string& preset, const package_tools& tools,
		std::stop_token stop, std::vector<problem>* problems = nullptr);
	// The preset of the module the editor loads.
	std::string module_preset(const prj::project_context& project);
	std::variant<std::filesystem::path, std::string> build_shipping_host(const std::filesystem::path& root,
		const std::string& module, const package_tools& tools, std::stop_token stop, std::vector<problem>* problems = nullptr);

	// The request for `project`; `output` empty: <root>/build/package. An error names the field of the manifest.
	std::variant<package_request, std::string> make_package_request(const prj::project_context& project,
		const std::filesystem::path& engine_resources, const std::filesystem::path& sdk_dir, std::filesystem::path output);

	// Runs the packaged game headless, without SNAKE_SDK_DIR, until its start level loaded; why it failed, or empty.
	std::string trial_run_game(const std::filesystem::path& exe, std::stop_token stop,
		std::chrono::seconds limit = k_package_trial_limit);

	// cook_context::on_main of a cook on a worker: `fn` is posted to the main thread and waited for. A stop before the main
	// thread took it gives false: the main thread may be the one waiting for this cook to end.
	std::function<bool(const std::function<void()>& fn)> main_thread_hops(
		std::function<void(std::function<void()>)> post_main, std::stop_token stop);

	// Everything but build_module, cook and on_stage.
	package_ports make_package_ports(const package_request& request, const package_tools& tools);
}
