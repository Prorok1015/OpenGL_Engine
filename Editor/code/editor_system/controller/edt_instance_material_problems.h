#pragma once
#include "edt_desc_file_commands.h"
#include "edt_desc_location.h"
#include "edt_instance_material.h"
#include <snk/resource/res_diagnostics.h>
#include "edt_desc_problems.h"
#include <snk/editor/edt_document.h>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <span>
#include <unordered_map>
#include <string>

namespace res { class resource_system; }

namespace edt
{
	struct editor_services;
	class document_manager;
	class problem_list;
	class scene_document;

	// One tree of nodes the records live in: a world of the level (`world` names it) or the working copy of a prefab (`world` empty).
	struct instance_material_scan_root
	{
		std::string world;
		const scn::prefab_desc::prefab_node* root = nullptr;
	};

	struct instance_material_scan
	{
		std::vector<res::diagnostic> rows;
		// Where a row leads, by its `json_path` (the node, found by ids that later edits do not move).
		std::map<std::string, desc_target> targets;
		// How many different embedded values the records hold.
		std::size_t distinct = 0;
		// The files the values name as `__parent` and the chains above them (also those that could not be read): a change of one is a reason to scan again.
		std::set<std::string> parents;
	};

	// The records `/material` that hold an embedded desc, EPIC-82 c: a row (severity error, kind `reference`) for each record whose `__parent`
	// chain cannot be read, and one warning row when the different values are more than `limit` (0 = no limit). A value is read once however many
	// records hold it (a value is told by its text), so the cost is one walk plus one read of the chain per different value. `file` is the file the
	// records live in (the level's, the prefab's); `level` is the level file for the targets of its rows.
	// What reading the chain of one value said: why it cannot be read (empty: it can) and the files the chain names.
	struct instance_material_chain
	{
		std::string problem;
		std::set<std::string> parents;
	};
	// The chains by the text of the value. A scan reads the ones it has not got and keeps only the ones it met (what no record holds goes), so a
	// scan after an edit that touched no `__parent` reads no chain.
	using instance_material_chain_cache = std::unordered_map<std::string, instance_material_chain>;

	// `cache` null: every chain is read. `offers_save_as_new`: the limit row says to merge edits into a variant (not under a prefab: the window has no such way there yet).
	instance_material_scan scan_instance_materials(editor_services& services, std::span<const instance_material_scan_root> roots, const res::tag& file,
		const res::tag& level, std::size_t limit, const desc_file_layout& files, instance_material_chain_cache* cache = nullptr, bool offers_save_as_new = true);

	// Keeps the rows of scan_instance_materials in the Problems panel (source `desc`, scope "instance materials" for the level and
	// "instance materials <prefab source>" for each open prefab): `tick()` once a frame looks at the generation of the level and of each prefab's
	// working copy and scans only what moved, so a quiet frame costs a few comparisons.
	class instance_material_problem_source
	{
	public:
		struct ports
		{
			editor_services& services;
			scene_document& scene;
			document_manager& documents;
			problem_list& problems;
			desc_problem_publisher& publisher;
			std::function<std::size_t()> limit;
			// Where a chain's files are looked for (the layers of the project): a document that reads a `__parent` needs them.
			std::function<desc_file_layout()> files;
		};

		explicit instance_material_problem_source(ports ports) : m_ports(std::move(ports)) {}
		~instance_material_problem_source();
		instance_material_problem_source(const instance_material_problem_source&) = delete;
		instance_material_problem_source& operator=(const instance_material_problem_source&) = delete;
		void tick();
		// How many scans ran (of the level or of a prefab): a frame with nothing changed adds none.
		std::size_t scans() const { return m_scans; }

	private:
		struct scope_state
		{
			instance_material_chain_cache chains;
			std::set<std::string> wanted;
		};
		void scan_level();
		void scan_prefabs();
		void publish(const std::string& scope, instance_material_scan scan);
		void sync_watches();

		ports m_ports;
		std::uint64_t m_level_generation = 0;
		res::tag m_level_tag;
		std::map<document_id, std::uint64_t> m_prefab_generations;
		std::map<document_id, std::string> m_prefab_scopes;
		std::map<std::string, scope_state> m_scopes;
		std::size_t m_last_limit = 0;
		std::size_t m_scans = 0;
		// The files a scanned value has as parents, watched so that a parent deleted or broken on disk is seen without a change of the level. The base
		// resource system outlives the editor's components (as for a data document's watches).
		res::resource_system* m_watching = nullptr;
		std::set<std::string> m_watched;
		std::atomic<bool> m_files_changed = false;
	};
}
