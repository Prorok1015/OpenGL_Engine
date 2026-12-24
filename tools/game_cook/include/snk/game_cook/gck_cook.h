#pragma once
#include <snk/game_cook/gck_report.h>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <stop_token>
#include <string>
#include <vector>

namespace desc { class desc_system; }

// The one entry of the cook (EPIC-71 sections 4 to 6): the command line, the editor's "Package Game", MCP and the tests
// call it.
namespace gck
{
	enum class cook_stage : std::uint8_t { scan, walk, write };

	struct cook_progress
	{
		cook_stage stage = cook_stage::scan;
		// Files of the stage. The walk finds its total as it goes, so `total` may grow.
		std::size_t done = 0;
		std::size_t total = 0;
	};

	// An asset a game module declared: a res:// file, or a folder with everything in it when it ends with '/'.
	struct declared_asset
	{
		std::string module;
		std::string tag;
	};

	struct cook_request
	{
		// The folder of project.snkproj.
		std::filesystem::path project;
		// The engine's resources (resource/base_path): they go into the pack whole.
		std::filesystem::path engine_resources;
		// The pack to write. It is replaced only by a cook that succeeded. Neither it nor `staging` may lie in a content root
		// of the project or in the engine's resources (place_problem): the next cook would find it there.
		std::filesystem::path output;
		std::vector<declared_asset> declared;
		// #771: outdated data is migrated in a copy of the project below `staging` instead of refused. Not there yet: a cook asked
		// for it is refused.
		bool allow_outdated = false;
		// A folder of the cook's own, emptied before and removed after; used with allow_outdated only.
		std::filesystem::path staging;
	};

	struct cook_context
	{
		// Of the game layer, so the types of the game module are known. Read on the cook's thread: the caller neither reloads
		// nor unloads a game module while a cook runs. The caller also makes sure that every module of the project is loaded;
		// the cook cannot tell, and reports the types of a missing one as unknown (invalid_file).
		const desc::desc_system& descs;
		// Both may be empty. Called on the thread that runs the cook.
		std::function<void(const cook_progress&)> on_progress;
		std::stop_token stop;
	};

	// Why `path` may not be written for the project whose content roots are `content_roots`, or empty.
	std::string place_problem(const std::filesystem::path& path, const std::vector<std::filesystem::path>& content_roots,
		const std::filesystem::path& engine_resources);

	// Blocks until the cook is done; any thread, one cook per output at a time. Never throws for what is wrong with the
	// project: that is in the report. Every problem is collected; one error is enough for no pack to be written.
	cook_report cook_project(const cook_request& request, const cook_context& context);
}
