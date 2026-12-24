#pragma once
#include "edt_game_builder.h"
#include <snk/core/core_project_modules.h>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace edt
{
	// The upgrade of a project made for an older engine (#1814, EPIC-72): its modules are built against this editor's SDK
	// and loaded, then the Project Migration window opens. Nothing of the project's data changes here: a failed step ends
	// the flow before the migration, which the person starts in that window.
	class project_upgrade
	{
	public:
		struct ports
		{
			// False: the project has no code this editor builds.
			std::function<bool()> can_build;
			// The person said they do not trust the project: nothing is built and they are not asked again. Null: never.
			std::function<bool()> declined;
			// The runtime modules of the manifest the host does not run: with one, the migration would not know its types.
			std::function<std::vector<std::string>()> unloaded;
			// The person's build, after the question about trust; a question left unanswered ends the flow silently.
			std::function<void(std::function<void(const build_outcome&)>)> build;
			std::function<void(const std::string& module, std::function<void(const core::reload_report&)>)> reload;
			std::function<void()> open_migration;
			std::function<void(const std::string& why)> stopped;
		};

		explicit project_upgrade(ports from);

		void start();

	private:
		void finish();
		void reload_from(std::shared_ptr<const std::vector<std::string>> modules, std::size_t index);

		ports m_ports;
		std::shared_ptr<int> m_alive = std::make_shared<int>(0);
	};
}
