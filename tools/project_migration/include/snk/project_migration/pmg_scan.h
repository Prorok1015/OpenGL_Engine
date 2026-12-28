#pragma once
#include <snk/desc/desc_system.h>
#include <snk/project_migration/pmg_assets.h>
#include <snk/project_migration/pmg_geometry_check_cache.h>
#include <snk/project/prj_manifest.h>
#include <snk/project/prj_version.h>
#include <snk/resource/res_asset_meta.h>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// What a project holds and what a migration of it would do, without writing anything (EPIC-58 S2, #752).
namespace prj::migration
{
	enum class file_class
	{
		current,
		outdated,
		newer,
		// A type nobody registers in the game layer (a module that is not loaded): the file is left as it is.
		unknown_type,
		invalid,
		// An asset file without its <name>.resource sidecar (EPIC-57 creates them). A sidecar itself is classified as a
		// desc of the pseudo-type resource_meta (classify_sidecar).
		missing_resource,
	};

	std::string_view to_string(file_class kind);

	// One object with a __type, where it is in its file.
	struct typed_object
	{
		std::string pointer;
		std::string type;
		int version = 1;
		// The game layer's current version; 0 for an unknown type.
		int current = 0;
		bool known = true;
	};

	struct scanned_file;

	// The files assets.ids gives a .resource: no .resource pairs with it and it is not invalid. assets.refs counts a
	// reference to such a file as one with an ID.
	bool gets_resource_from_ids(const scanned_file& file);
	// A desc assets.refs reads (and the scan counts): not invalid, newer or unknown_type.
	bool reads_references(const scanned_file& file);
	// The text holds a res:// path or a "guid" key: every reference assets.refs changes does.
	bool may_hold_references(std::string_view text);

	struct scanned_file
	{
		// Relative to the project root, with '/'.
		std::string path;
		file_class kind = file_class::current;
		std::vector<typed_object> objects;
		std::vector<std::string> unknown_types;
		// Why the file is invalid or newer; empty otherwise.
		std::string reason;
		// A file that is no .resource has one beside it, paired as the editor's asset database pairs them
		// (res::asset_name_key of its owner); false is what EPIC-57's assets.ids step gives one (#776).
		bool has_resource = true;
		// A desc whose root has a "__guid", whatever its value: what assets.ids_drop_desc_guid takes out (#772).
		bool root_guid = false;
		// The .resource of this folder that pairs with the file (project-relative); empty when the folder has none.
		std::string resource_path;
		// The .resource that pairs with the file does not read (has_resource is true): it has no ID to replace a __guid.
		bool resource_unreadable = false;
		// Its .resource holds the ID of a file of a read-only layer (the engine's), which keeps it: the res:// tag of
		// that file; assets.ids_below gives this one a new ID (#902). Empty: none.
		std::string id_held_below;
		// The .resource assets.ids_below rewrites: the one the walk paired with the file (project-relative), which
		// may be in another content root than the file.
		std::string id_held_below_meta;
		// The res:// paths this desc names that become {guid, path} only because assets.ids_below gives their file an
		// ID in the same migration (#902).
		std::vector<std::string> references_to_copies;
		// The references of a desc that assets.refs changes (#776), by desc::write_references_with over the scan's index: a
		// res:// path whose file has an ID, or gets one from assets.ids, and a {guid, path} whose path is stale. Read from
		// the file as it is, with the current schemas.
		std::size_t reference_fixes = 0;
		// An outdated desc that holds a reference anywhere (a res:// string under any key but "__parent", or an object with
		// a "guid"): its type migration may move one into a tag field, which reference_fixes, read by the current schemas
		// from the file as it is, cannot see. assets.refs is planned for it, so one run is enough.
		bool outdated_references = false;
		// A geometry_desc of triangles whose vertices and indices are still JSON arrays, named <name>.<ext>.desc
		// (holds_convertible_geometry): engine.geometry_blobs moves its data to a binary file beside it (EPIC-79, #1129).
		bool geometry_arrays = false;
		// Why engine.geometry_blobs leaves such a desc in JSON arrays (geometry_conversion_problem, or too big for the
		// scan); skipped_by lists it as not migrated. Empty otherwise.
		std::string geometry_left;
		// An animation_collection_desc inside holds a clip that engine.anim_clips can move to a .anim.desc, or an
		// animation_controller_desc it can make a timeline_player_desc (#1474).
		bool inline_clips = false;
		// The clips and controllers it cannot move and the override records that change a clip by its place in the old list, with what to
		// do; skipped_by lists the desc with it. Empty: none.
		std::string clips_left;
		// A material_desc object at version 1 (the file's root or an inline one) has shader stages the type step refuses
		// (refused_material_stages): engine.material_shaders writes a .shader.desc for them before the type migrations, so
		// the plan dry-runs the type steps on a copy whose refused materials have a placeholder "shader" instead (#1200).
		// False for an invalid file, which the step leaves.
		bool material_stages = false;
		// The JSON pointers of those materials, in the file as the scan read it.
		std::vector<std::string> material_stage_pointers;
	};

	struct manifest_state
	{
		int format_version = 0;
		std::string engine_version;
		std::optional<prj::version_match> engine;
		file_class kind = file_class::current;
		std::string reason;
		// What the last migration wrote (EPIC-58 2): the engine it ran with and every project step that ever ran.
		std::string migrated_with;
		std::vector<std::string> applied_steps;
		// Its "prefab_limits", the defaults without them.
		prj::prefab_spawn_limits prefab_limits;
	};

	struct scan_options
	{
		// A file larger than this is invalid and is not read.
		std::uintmax_t max_file_bytes = std::uintmax_t{ 64 } << 20;
		// The .resource version the engine reads. Only a test sets another one: it stands for an engine whose
		// res::asset_meta_version was raised with the step under test.
		std::int64_t resource_meta_version = res::asset_meta_version;
		// Asked before each entry of a folder: true stops the scan there (scan_result::incomplete). Empty: never stopped.
		std::function<bool()> stop;
		// The layers of res:// below the project, lowest first (prj::migration::read_only_layers, taken on the main
		// thread): their .resource files give IDs to references, nothing in them is scanned or written (#776).
		std::vector<std::filesystem::path> read_only_layers;
		// What geometry_conversion_problem said of a desc text in an earlier scan (#1155), kept by the caller between
		// scans; null: every desc that holds geometry arrays is encoded again.
		geometry_check_cache* geometry_checks = nullptr;
	};

	struct scan_result
	{
		manifest_state manifest;
		std::vector<scanned_file> files;
		// scan_options::stop ended the scan early: the files are only part of the project.
		bool incomplete = false;
		// Every .resource of scan_options::read_only_layers, by layer and path: the plan's fingerprint stats them (#759).
		std::vector<read_only_resource> read_only_resources;

		std::size_t count(file_class kind) const;
		const scanned_file* find(std::string_view path) const;
	};

	// The class of a desc file's text, as scan_project gives it (a file just written is checked with it). `path` is kept as given.
	scanned_file classify_desc(std::string path, std::string_view text, const desc::desc_system& game_layer);

	// A .resource sidecar as a desc of the pseudo-type resource_meta, known at its root only: its steps are the game
	// layer's migrations of "resource_meta" (EPIC-58 3.4), and what is under "settings" belongs to the importer. A
	// sidecar at the steps' current version must also read with res::read_asset_meta of an engine reading
	// `readable_version`; one the engine does not read is newer.
	scanned_file classify_sidecar(std::string path, std::string_view text, const desc::desc_system& game_layer,
		std::int64_t readable_version = res::asset_meta_version);

	// The steps of resource_meta on a sidecar's root; typed objects under "settings" are neither migrated nor stamped.
	void migrate_sidecar(const desc::desc_system& game_layer, json::object& root, std::string_view file,
		std::vector<desc::migration_warning>* warnings = nullptr);

	// The game layer's types as a scan asks about them (known: registered or with a schema; current_version; the schema),
	// taken on the main thread so that a scan can run on another one (#761). A type it does not list is unknown, at
	// version 1, without a schema, as the game layer answers for it.
	class type_catalog
	{
	public:
		struct entry
		{
			bool known = false;
			int current_version = 1;
		};

		static type_catalog from(const desc::desc_system& game_layer);

		void add(std::string type, entry value);
		bool is_known(std::string_view type) const;
		int current_version(std::string_view type) const;
		const std::map<std::string, entry, std::less<>>& types() const { return m_types; }

		// A copy of the schema `type` names: what the scan reads references by (assets.refs, #776).
		void add_schema(std::string type, desc::type_schema schema);
		const desc::type_schema* find_schema(std::string_view type) const;

	private:
		std::map<std::string, entry, std::less<>> m_types;
		std::map<std::string, desc::type_schema, std::less<>> m_schemas;
	};

	// Reads project.snkproj under `root` and every file of its content roots (not the engine's layer; hidden folders,
	// links and other non-regular files are not followed). `game_layer` decides which types are known and their versions
	// (through type_catalog::from). Writes nothing.
	scan_result scan_project(const std::filesystem::path& root, const desc::desc_system& game_layer, const scan_options& options = {});

	// The same scan with a snapshot of the types: it touches no engine service, so it may run on a worker thread.
	scan_result scan_project(const std::filesystem::path& root, const type_catalog& types, const scan_options& options = {});

	// Leaves (JSON pointers of non-container values) added, removed and changed by a migration.
	struct diff_stat
	{
		std::size_t added = 0;
		std::size_t removed = 0;
		std::size_t changed = 0;
	};

	struct step_use
	{
		std::string type;
		int from_version = 0;
		std::string summary;
		std::size_t objects = 0;
	};

	struct file_plan
	{
		std::string path;
		std::vector<step_use> steps;
		std::vector<desc::migration_warning> warnings;
		diff_stat diff;
		// Line diff of the pretty JSON before and after, with plan_options::full_diff.
		std::optional<std::string> full_diff;
	};

	class project_step_registry;

	struct plan_options
	{
		bool full_diff = false;
		scan_options scan;
		// The project steps to plan (pmg_project_steps.h); none without it.
		const project_step_registry* project_steps = nullptr;
		// --force (S6): an invalid file is left as it is and reported, instead of refusing the whole migration.
		bool force = false;
	};

	struct planned_project_step
	{
		std::string id;
		std::string phase;
		std::string summary;
	};

	struct migration_plan
	{
		// The scan the plan was made from; a file whose migration failed in memory is invalid here.
		scan_result scan;
		std::vector<file_plan> files;
		// Every step the plan runs, over the whole project.
		std::vector<step_use> steps;
		// The project steps whose `needed` holds, pre ones first, each phase in the order of the registry.
		std::vector<planned_project_step> project_steps;
		// Why apply_migration refuses the plan; empty when it may run.
		std::string refused;
		// scan_options::resource_meta_version of the plan: what apply checks a migrated sidecar against.
		std::int64_t resource_meta_version = res::asset_meta_version;
		// plan_options::force.
		bool force = false;
		// scan_options::read_only_layers of the plan: the index of the project steps reads them too.
		std::vector<std::filesystem::path> read_only_layers;

		// An older engine_version keeps the version dialog.
		bool manifest_outdated() const { return scan.manifest.kind == file_class::outdated; }
		// The old engine_version stays, and the dialog with it, only for what a later run may still migrate: files of a
		// module that is not loaded and files that could not be read (EPIC-58 4.1). Whatever else is left behind is named
		// in the report. The plan, the apply and the exit codes all ask here (#2128).
		bool completes() const { return scan.count(file_class::unknown_type) == 0 && scan.count(file_class::invalid) == 0; }
		// "Nothing to do": no file, no project step, and no engine_version to bring to this engine.
		bool empty() const { return files.empty() && project_steps.empty() && !(manifest_outdated() && completes()); }
	};

	// Migrates every outdated file of `scan` in memory with `game_layer` and lists the project steps it needs. Writes nothing.
	migration_plan plan_migration(const std::filesystem::path& root, const scan_result& scan, const desc::desc_system& game_layer,
		const plan_options& options = {});
}
