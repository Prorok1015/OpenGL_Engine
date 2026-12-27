#pragma once
#include "edt_data_document_host.h"
#include "edt_desc_file_commands.h"
#include "edt_document_creator.h"
#include "edt_instance_material.h"
#include "edt_instance_material_save.h"
#include "edt_link_follower.h"
#include "edt_nested_edit_commands.h"
#include "edt_texture_viewer_host.h"
#include <snk/desc/desc_base.hpp>
#include <snk/editor/edt_editor_events.h>
#include <snk/editor/edt_registration.h>
#include <snk/model_codec/res_tag.h>
#include <snk/resource/resources/res_resource_handle.hpp>
#include <functional>
#include <map>
#include <unordered_map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace res { class resource_system; }
namespace cmd { struct log_read_filter; }

namespace edt
{
	class instance_material_problem_source;
	class asset_browser_panel;
	class desc_problem_publisher;
	class editor_context;
	class editor_layer;
	class level_controller;
	class scene_document;
	class scene_editor;
	struct editor_services;
	namespace picker { class catalog; }

	// Opening an asset and adding one to the scene, whole: the data documents (EPIC-56: their windows and the questions about their
	// unsaved changes), the kinds of the asset registry (a module's `.desc` kind, the prefab editor, "add to the scene"), the asset
	// browser's double click and Create Document, where the project's desc files are (`desc_layout`), and the load of a dropped or
	// just exported asset that ends in a new node. editor_system creates it after the prefab editor, calls `install()` and asks
	// it `open()` wherever a file or a problem leads to an asset.
	class asset_open_component
	{
	public:
		struct ports
		{
			editor_context& context;
			editor_services& services;
			editor_layer& layer;
			res::resource_system& resources;
			scene_document& state;
			scene_editor& scene;
			level_controller& level_ctrl;
			desc_problem_publisher& desc_problems;
			asset_browser_panel& browser;
			std::function<void(const res::tag&)> open_prefab;
			// A data document that is the prefab editor's preview was opened: shows its window.
			std::function<void()> show_prefab;
			std::function<bool()> play_active;
			// Tells the person why Play refuses `text`; true when it did.
			std::function<bool(std::string text)> refused_during_play;
			// Why the project's files may not be written now (a migration runs or stopped half way). Null/empty: none.
			std::function<std::optional<std::string>()> write_blocker;
			// Why an agent's guid cannot be judged yet (#968); read when asked: the asset index exists only with a project.
			std::function<std::optional<std::string>()> asset_index_wait;
			// What the reference pickers choose from; null without a project.
			std::function<const picker::catalog*()> asset_catalog;
			// What an agent's answers pass (#935); may be null.
			const cmd::log_read_filter* agent_filter = nullptr;
			// editor.open of an agent (#1499): each kind's quiet open, without a window or a new active
			// document. Unset: that kind is not_openable.
			std::function<open_outcome(const res::tag&)> open_prefab_quietly{};
			std::function<open_outcome(const res::tag&)> open_mesh_quietly{};
			std::function<open_outcome(const res::tag&)> open_shader_source_quietly{};
			// How many files use an asset (asset.usages); nullopt while it is not counted. Null: unknown. For what an agent is asked before
			// `editor.save_to_asset`.
			std::function<std::optional<std::size_t>(const res::tag&)> asset_users{};
			// The window of a .wav or .ogg (#1976). Unset: a double click on one does nothing.
			std::function<void(const res::tag&)> open_sound_file{};
			// A level: it replaces the open one, with the question about unsaved changes. Unset: a double click on one shows a message.
			std::function<void(const res::tag&)> open_level{};
		};

		explicit asset_open_component(ports from);
		~asset_open_component();
		asset_open_component(const asset_open_component&) = delete;
		asset_open_component& operator=(const asset_open_component&) = delete;

		// The asset kinds, and the asset browser's double click and Create Document.
		void install(std::vector<registration>& out);

		// The links that follow the generation of the document they were opened from (EPIC-82 14); `tick()` runs every frame.
		link_follower& link_followers() { return m_link_follower; }

		// The kinds of the asset registry first, then any `.desc` as a data document. `quiet`: a problem or a link, not a double
		// click: a file that is no data document is a log line, no window. False when nothing opens the file.
		bool open(const res::tag& tag, bool quiet);
		// A double click in the asset browser: open(), and a level takes the place of the open one.
		void open_from_browser(const res::tag& tag);
		// `editor.open` of an agent: a document that does not become the active one, with no window of the person's
		// coming to the front (decide_agent_open).
		open_outcome open_for_agent(const res::tag& tag);
		// The material an instance gives a node as an `instance` link of the level (EPIC-82 c, #1403): the record's value in a window of its
		// own, a save is the one `set /material` record of the instance node (one history step of the level). The link that is open for that
		// record is focused (`site.world` empty: the active world). Nullopt with `why` when the node is no instance, the mesh node or its material is not there, or the level is not open.
		std::optional<document_id> open_instance_material(instance_material_site site, bool quiet, std::string& why,
			const res::tag* expected_parent = nullptr);
		// The same for a node of an open prefab document `prefab` (the record lives in its working copy; a save is one step of the prefab's own
		// history and the prefab is saved by its own Apply). Nullopt with `why` when the prefab is not open or the node is not there.
		std::optional<document_id> open_prefab_instance_material(document_id prefab, instance_material_site site, bool quiet, std::string& why);
		// What `editor.open` of an instance asks (EPIC-82 14, #1405): the material record `anchor` names in the active level, which must
		// be a link of `parent`, the level, and have `source` as its `__parent` (an embedded material with none takes any).
		std::optional<document_id> open_instance_for_agent(document_id parent, const std::string& anchor, const res::tag& source, std::string& why);
		// The window of an `instance` link of the level, brought back to the record's value in the level (its edits are lost; a clean one is read
		// again as well; the level's history is not touched). `instance_write_blocker`: why its save cannot write now (Play, a `__parent` it
		// cannot read), nullopt when it can, "not a link of an instance value" for any other document.
		// Nullopt when the window was reverted, else why not (a document that is no instance value of this level, or a record that cannot be read now).
		std::optional<std::string> revert_instance(document_id link);
		std::optional<std::string> instance_write_blocker(document_id link) const;
		// "Save to asset" and "Save as new" of an `instance` link of the level (EPIC-82 8.2, 8.3; edt_instance_material_save.h). Their outcome says what was done: `why` is empty when it all went through, else
		// why not for the window; after a save the window has read the record again (it is clean). `*_blocker`: why the button is off, nullopt when
		// the call may run. `save_instance_as_new` names the folder under res:// and the name of the new material file (checked as Create Document
		// checks them); `created` is the new file. A link whose node is gone (an orphan) can only "Save as new": the file is made, no record changes.
		save_outcome save_instance_to_asset(document_id link);
		save_outcome save_instance_as_new(document_id link, const std::string& folder, const std::string& name, res::tag& created);
		// The names of the window's own (not `__`) fields: what "Save to asset" writes into the file.
		std::vector<std::string> instance_own_fields(document_id link) const;
		std::optional<std::string> save_to_asset_blocker(document_id link) const;
		std::optional<std::string> save_as_new_blocker(document_id link) const;
		// The material file under the link's value (to count its users); nullopt for a document that is no instance value or has none.
		std::optional<res::tag> instance_asset_of(document_id link) const;
		// Tests: see instance_material_save_ports::fail_step.
		void set_instance_save_fail_step(std::function<std::string(std::string_view)> fail) { m_save_fail_step = std::move(fail); }
		// What `editor.save` of the link reads first: the blocker above, then a record the link did not read.
		std::optional<save_refusal> instance_save_refusal(document_id link) const;
		// True while an open() asked quietly (a link, an agent, a recovery) is running: what a kind's open callback may read.
		bool open_is_quiet() const { return m_open_quiet; }
		desc_file_layout desc_layout() const;
		// Create Document's names (suffixes by asset kind, name checks), shared with desc.create (#1198).
		std::shared_ptr<const document_creator> document_names() const { return m_creator; }
		data_document_host& data_documents() { return *m_data_documents; }
		// The name of the node the instance link `link` edits (`Card#3`), for its titles (#1580); nullopt for any other document, a node that is
		// gone or unnamed, a parent that is closed.
		std::optional<std::string> node_name_of(document_id link) const;
		// The read-only texture viewers (#1205): pictures and the texture descs of lower layers.
		texture_viewer_host& texture_viewers() { return *m_texture_viewers; }
		// The game layer goes / came: the preview stages of the data windows and of the texture viewers.
		void release_previews();
		void rebuild_previews();
		// The windows go before the documents do.
		void shutdown_windows();

		// An asset dropped onto the scene, or just exported by the import dialog: loads it, then adds it as a new node.
		void add_to_scene(const res::tag& tag, std::string_view name = {});
		void add_exported_to_scene(const res::tag& tag);
		// A game layer change or a migration: nothing of the old layer may be waited for, and what the last drop reported goes
		// (the level it was added to reports its own).
		void drop_pending();
		bool adding_to_scene() const { return m_pending_handle.is_valid(); }

	private:
		// The Problems row (source `desc`) of an `instance` window whose `__parent` cannot be read: one scope per link, set when the link opens and
		// whenever its document changes (the parent file came or went), dropped when it closes.
		void report_chain(document_id link);
		// The window of an `instance` link of this level; null for any other document.
		data_document* instance_window(document_id link) const;
		instance_material_save_ports save_ports(document_id link) const;
		// The document that holds the record of `link` (its parent: the level, or a prefab document); nullopt for a link of anything else.
		std::optional<instance_material_owner> owner_of(document_id link) const;
		// node_name_of's last answer per link and the revision it was read at.
		mutable std::unordered_map<document_id, std::pair<std::uint64_t, std::optional<std::string>>> m_node_names;
		std::optional<document_id> open_instance_over(instance_material_owner owner, document_id parent, instance_material_site site, bool quiet,
			std::string& why, const res::tag* expected_parent = nullptr);

		void start_pending(const res::tag& tag, std::string key, std::string_view implicit_id);
		// A texture desc: the texture window, or the read-only viewer when a lower layer holds it (#1205).
		void open_texture(const res::tag& tag);
		bool poll_pending();

		ports m_ports;
		std::unique_ptr<data_document_host> m_data_documents;
		// Create Document's, shared with the asset browser and the texture viewers' Create Texture.
		std::shared_ptr<document_creator> m_creator;
		std::unique_ptr<texture_viewer_host> m_texture_viewers;
		// The `quiet` of the open() running now: a kind's open callback has no parameter for it.
		bool m_open_quiet = false;
		// Set by the desc kind when a quiet open left the file shown nowhere.
		bool m_open_refused = false;
		link_follower m_link_follower;
		// The rows of Problems about the embedded materials of the level and of each open prefab (EPIC-82 c).
		std::unique_ptr<instance_material_problem_source> m_material_problems;
		std::map<document_id, std::string> m_instance_scopes;
		std::map<document_id, instance_material_site> m_instance_sites;
		std::function<std::string(std::string_view)> m_save_fail_step;
		std::vector<connection> m_connections;
		std::shared_ptr<int> m_alive = std::make_shared<int>(0);
		res::res_handle<desc::desc_base> m_pending_handle;
		res::tag m_pending_tag;
		std::string m_pending_key;
	};
}
