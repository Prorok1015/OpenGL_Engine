#pragma once
#include "edt_game_package.h"
#include <snk/editor/edt_action_registry.h>
#include <snk/editor/edt_job_service.h>
#include <snk/editor/edt_problem_list.h>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <variant>

namespace edt
{
	class dialog_service;

	// The rows of a cook's report: the file is the tag, the message starts with the JSON pointer.
	std::vector<problem> package_problems(const gck::cook_report& report);
	// Whether `path` lies inside `project`, both as the file system resolves them.
	bool inside_project(const std::filesystem::path& path, const std::filesystem::path& project);

	// Build > Package Game... and project.package (#224): the module is built and loaded first, then package_game runs in a
	// job. The agent's call starts it only for a trusted project with nothing unsaved and an output inside the project.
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
			// Builds the module the editor loads and loads it; `done` gets why it failed, or nullopt.
			std::function<void(std::function<void(std::optional<std::string>)> done)> build_module{};
			// source_stamp of code/.
			std::function<std::string()> sources{};
			// Main thread, after the module is loaded: the work of the job, or why there is none.
			std::function<std::variant<package_work, std::string>(const std::filesystem::path& output,
				const std::string& sources_before)> prepare{};
			// The window, drawn every frame while it returns true; null: none.
			std::function<void(std::string_view id, std::function<bool()> draw)> show_window{};
		};

		explicit game_package_component(ports from);
		~game_package_component();
		game_package_component(const game_package_component&) = delete;
		game_package_component& operator=(const game_package_component&) = delete;

		// Starts the pass; `output` empty: <project>/build/package. `person`: questions and dialogs are allowed.
		action_result start(std::filesystem::path output, bool person);
		// While the job runs the module may not be built or reloaded: the cook reads its types on another thread.
		std::optional<std::string> blocker() const;
		// From the start to the end of the pass.
		bool running() const;
		void cancel();

	private:
		void module_ready(const std::filesystem::path& output, const std::string& sources, bool person,
			const std::optional<std::string>& failed);
		void finished(const package_result& result, bool person);
		void fail(const std::string& why, bool person);
		void open_window();
		bool draw();

		ports m_ports;
		registration m_action;
		// The module of the pass is being built.
		bool m_building = false;
		std::uint64_t m_job = 0;
		std::stop_source m_stop;
		bool m_window_open = false;
		bool m_window_registered = false;
		std::string m_output_text;
		ds::lifetime m_lifetime{ ds::lifetime_option::cancel_on_destroy };
		std::shared_ptr<int> m_alive = std::make_shared<int>(0);
	};
}
