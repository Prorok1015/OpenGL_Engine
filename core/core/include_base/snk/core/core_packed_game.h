#pragma once
#include <filesystem>
#include <snk/common/snk_api.h>

namespace ds { class app_data_storage; }

// Base only (include_base/, not installed in the SDK).
namespace core
{
	// Opens the pack a shipped game runs from (EPIC-71) and puts it (res::mounted_pack) and its project
	// (prj::project_context) into `data`, for resource_init to mount. Throws prj::project_error for a pack that cannot be
	// used, prj::engine_version_error for one of another engine.
	SNK_API void open_packed_game(ds::app_data_storage& data, const std::filesystem::path& file);
}
