#include "edt_engine_version_prompt.h"
#include <cstddef>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

void edt::ask_about_held_project(dialog_service& dialogs, prj::held_project& project, std::function<void()> quit,
	std::function<void()> open_anyway, std::function<void()> migrate)
{
	const std::string versions = std::format("The project '{}' was made for engine {}; this editor is engine {}.",
		project.name, prj::to_string(project.engine), prj::to_string(prj::current_engine_version()));
	const bool older = project.action == prj::version_action::ask_open_or_quit;
	const bool can_open = older && open_anyway;
	const bool can_migrate = older && migrate;
	std::string advice = !older
		? "It was not opened: open it with that editor version or a newer one."
		: can_open
		? "It was not opened. Open Anyway restarts the editor with it, without migrating anything (as "
		  "--allow-engine-version-mismatch does); files saved then may no longer open in the older engine."
		: "It was not opened. To open it without migrating anything, start the editor with --allow-engine-version-mismatch.";
	if (can_migrate) {
		advice += " Upgrade Project... restarts the editor with it, builds its game code against this engine and opens the "
			"Project Migration window; no data file changes until you press Migrate there, which keeps a backup.";
	}

	std::vector<std::string> options;
	if (can_open) options.push_back("Open Anyway");
	const std::size_t migrate_index = options.size();
	if (can_migrate) options.push_back("Upgrade Project...");
	const std::size_t continue_index = options.size();
	options.push_back("Continue Without Project");
	const std::size_t quit_index = options.size();
	options.push_back("Quit");

	dialogs.choose("Engine Version", versions + "\n" + advice, std::move(options),
		[&project, quit = std::move(quit), open_anyway = std::move(open_anyway), migrate = std::move(migrate), can_migrate, migrate_index,
			continue_index, quit_index](
			std::optional<std::size_t> picked) {
			if (picked == quit_index) {
				project.answer = prj::held_project::decision::quit;
				quit();
				return;
			}
			const bool reopen = picked && *picked < continue_index;
			// Continue or a cancel (the headless auto answer) of a run that needs its project: a project error, never exit 0.
			if (project.required && !reopen) {
				project.answer = prj::held_project::decision::no_project;
				quit();
				return;
			}
			project.answer = prj::held_project::decision::continue_without_project;
			if (reopen && can_migrate && *picked == migrate_index) {
				migrate();
			} else if (reopen) {
				open_anyway();
			}
		});
}
