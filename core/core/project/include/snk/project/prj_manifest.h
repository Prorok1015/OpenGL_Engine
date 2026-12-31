#pragma once
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <snk/common/snk_api.h>
#include <snk/project/prj_version.h>

// project.snkproj: the manifest of a game project (ADR-02, docs/roadmap/design/EPIC-42-PLAN.md sec. 2.1).
namespace prj
{
	// 2 (EPIC-58 S4, #754): migrated_with and applied_steps, written by a project migration; format 1 still reads.
	inline constexpr int k_manifest_format_version = 2;
	inline constexpr std::string_view k_manifest_file_name = "project.snkproj";

	enum class module_kind
	{
		runtime,
		editor,
	};

	struct module_ref
	{
		std::string name;
		module_kind kind = module_kind::runtime;
		bool optional = false;
	};

	// How far one spawn of prefabs goes (#924, #1031): "prefab_limits" of the manifest. Out of the bounds: the default.
	struct prefab_spawn_limits
	{
		static constexpr std::size_t k_min_nesting_depth = 1;
		static constexpr std::size_t k_max_nesting_depth = 64;
		// Not a setting: how many instances stand one inside another on one path of the tree, whatever file each is from. It
		// ends prefabs that add each other through records (#2021) before the stack of Windows (1 MB) does.
		static constexpr std::size_t k_max_instances_on_path = 96;
		static constexpr std::size_t k_min_nodes_per_spawn = 1'000;
		static constexpr std::size_t k_max_nodes_per_spawn = 100'000'000;

		// Prefab instances open one inside another; plain children and the file a spawn starts from do not count.
		std::size_t nesting_depth = 16;
		// Nodes one spawn or hot reload builds: a few small files that fan out would otherwise build K^depth entities.
		std::size_t nodes_per_spawn = 1'000'000;
	};

	struct manifest
	{
		int format_version = k_manifest_format_version;
		std::string name;
		engine_version engine;
		// A res:// tag, or empty when the manifest names no start scene.
		std::string start_scene;
		// Relative to the project root, highest priority first; the first one receives writes.
		std::vector<std::filesystem::path> content_roots;
		std::vector<module_ref> modules;
		std::vector<std::string> platforms;
		// A res:// tag of the game actions (input_actions_desc, WORLD_BUS.md 4.1), or empty: the project has none.
		std::string input_actions;
	};

	struct manifest_error
	{
		// JSONPath-like location of the offending value ("$.modules[1].kind"); empty for file-level errors.
		std::string json_path;
		std::string reason;
	};

	struct manifest_result
	{
		std::optional<manifest> data;
		// Set exactly when data is empty.
		std::optional<manifest_error> error;
		// Non-fatal findings, such as unknown fields kept for forward compatibility.
		std::vector<std::string> warnings;
		// "prefab_limits" of the manifest; project_context holds it beside the manifest (#1031).
		prefab_spawn_limits prefab_limits;
		// "default_pipeline" of the manifest: a res:// tag of the pipeline desc cameras draw with, or empty.
		std::string default_pipeline;
		// "bloom" of the manifest: how strongly light above white glows, 0 for not at all; none: what the pipeline says (#2045).
		std::optional<float> bloom;
		// "first_picture_wait" of the manifest: how many seconds a game may wait to show a level whole, 0 for not at all (#2195).
		std::optional<float> first_picture_wait;
		// "package.version" of the manifest (#2131): "a.b.c" or "a.b.c.d", or empty when it has none or a wrong one.
		std::string game_version;
	};

	// Strict JSON (no comments, no trailing commas).
	SNK_API manifest_result parse_manifest(std::string_view json);

	// `path` is the manifest file or the project directory holding project.snkproj. Runs before the resource system
	// exists (the manifest decides its mount points), so this is a plain capped file read. Warnings are also logged.
	SNK_API manifest_result load_manifest(const std::filesystem::path& path);

	SNK_API std::string to_string(const manifest_error& error);
}
