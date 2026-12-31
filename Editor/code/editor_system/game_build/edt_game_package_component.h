#pragma once
#include "edt_game_package.h"
#include <snk/editor/edt_action_registry.h>
#include <snk/editor/edt_job_service.h>
#include <snk/editor/edt_problem_list.h>
#include <boost/json/value.hpp>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>
#include <variant>

namespace edt
{
	class dialog_service;

	// The rows of a cook's report: the file is the tag, the message starts with the JSON pointer.
	std::vector<problem> package_problems(const gck::cook_report& report);
	// The JSON pointer a row of package_problems starts with, or empty.
	std::string_view package_pointer(const problem& row);
	// The node a pointer into a level, world or prefab file passes through: the world's index in a level and the node ids.
	// For a pointer into a component: its key, the pointer of the field inside it and the id of the node that has it.
	struct package_node
	{
		std::optional<std::size_t> world;
		std::vector<std::uint64_t> path;
		std::uint64_t node_id = 0;
		std::string component;
		std::string field;
	};
	package_node package_node_of(const boost::json::value& document, std::string_view pointer);
	// Whether `path` lies inside `project`, both as the file system resolves them.
	bool inside_project(const std::filesystem::path& path, const std::filesystem::path& project);

	// Build > Package Game... and project.package (#224): one job builds the module, has it loaded on the main thread and
	// runs package_game, so its progress and its cancel are the whole pass's. The agent's call starts it only for a trusted project with nothing unsaved and an output inside the project.
	class game_package_component
	{
	public:
		static constexpr const char* k_action_id = "project.package";
		static constexpr const char* k_problem_source = "package";

		// package_game on the job's thread.
		using package_work = std::function<package_result(std::stop_token, const std::function<void(package_stage)>&)>;

		struct ports
		{
			job_service& jobs;
			problem_list& problems;
			dialog_service& dialogs;
			action_registry& actions;
			// The folder of the open project; empty: none.
			std::filesystem::path project_root{};
			// Why this editor cannot package at all (no project, no code); empty: it can.
			std::function<std::string()> disabled_reason{};
			std::function<bool()> trusted{};
			std::function<void(std::function<void()>)> ask_trust{};
			std::function<std::optional<std::string>()> unsaved_reason{};
			// Why nothing may be built now (a build, a migration, a load); nullopt: it may.
			std::function<std::optional<std::string>()> busy_reason{};
			// The refusals that need no build, on the main thread; what it returns is held until the job ends (the lock of
			// the project).
			std::function<std::variant<std::shared_ptr<void>, std::string>(const std::filesystem::path& output)> precheck{};
			// source_stamp of code/.
			std::function<std::string()> sources{};
			// The job's thread: builds the module the editor loads; why it failed, or empty.
			std::function<std::string(std::stop_token, std::vector<problem>& problems)> build_module{};
			// Runs `fn` on the main thread; safe from the job's thread.
			std::function<void(std::function<void()> fn)> post_main{};
			// Main thread, after the module is built: loads it and gathers the work of the rest, or says why there is none.
			std::function<std::variant<package_work, std::string>(const std::filesystem::path& output,
				const std::string& sources_before)> prepare{};
			// Save All, for the person's "Save All and Package".
			std::function<void()> save_all{};
			// A new pass starts: what the last one showed goes (the outlined fields). Null: nothing.
			std::function<void()> started{};
			// The window, drawn every frame while it returns true; null: none.
			std::function<void(std::string_view id, std::function<bool()> draw)> show_window{};
		};

		explicit game_package_component(ports from);
		~game_package_component();
		game_package_component(const game_package_component&) = delete;
		game_package_component& operator=(const game_package_component&) = delete;

		// Starts the pass; `output` empty: <project>/build/package. `person`: questions and dialogs are allowed.
		action_result start(std::filesystem::path output, bool person);
		// While the job runs the module may not be built or reloaded, but by the job itself: the cook reads its types on
		// another thread.
		std::optional<std::string> blocker() const;
		bool running() const;
		std::uint64_t job() const { return running() ? m_job : 0; }
		void cancel();

	private:
		void finished(const package_result& result, bool person);
		void fail(const std::string& why, bool person);
		// The person pressed Package: asks to save first when something is unsaved, and about trust.
		void package_by_person(const std::filesystem::path& folder);
		void open_window();
		bool draw();

		ports m_ports;
		registration m_action;
		// The job is loading the module it built: the reload is its own.
		bool m_loading = false;
		std::uint64_t m_job = 0;
		std::stop_source m_stop;
		bool m_window_open = false;
		bool m_window_registered = false;
		std::string m_output_text;
		ds::lifetime m_lifetime{ ds::lifetime_option::cancel_on_destroy };
		std::shared_ptr<int> m_alive = std::make_shared<int>(0);
	};
}
