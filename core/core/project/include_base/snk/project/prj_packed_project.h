#pragma once
#include <filesystem>
#include <string_view>
#include <snk/common/snk_api.h>
#include <snk/project/prj_project.h>

// Base only (include_base/, not installed in the SDK).
namespace prj
{
	// The project of a shipped game that runs from `pack` (EPIC-71): `manifest_json` is what the pack says project.snkproj
	// held. It has no folders: content_roots is empty, root is the folder of the pack and manifest_file the pack itself.
	SNK_API open_result open_packed_project(std::string_view manifest_json, const std::filesystem::path& pack);
}
