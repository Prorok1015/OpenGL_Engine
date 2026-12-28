#pragma once
#include "edt_data_document.h"
#include "edt_timeline_clipboard.h"
#include "edt_desc_file_commands.h"
#include "edt_pipeline_live.h"
#include "edt_timeline_node_preview.h"
#include "edt_timeline_settings.h"
#include "edt_window_host.h"
#include "edt_asset_usages.h"
#include "edt_document_toolbar_model.h"
#include <snk/editor/edt_dialog_service.h>
#include <snk/editor/edt_document.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/editor/edt_problem_list.h>
#include <snk/editor/edt_registration.h>
#include <snk/model_codec/res_tag.h>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <set>
#include <map>
#include <unordered_map>
#include <utility>
#include <vector>

namespace inp { class input_router; }

namespace rnd { class text_services; }

namespace edt
{
	class data_document;
	class data_document_panel;
	class editor_context;
	class sound_preview;
	namespace picker { class catalog; }
	struct editor_services;

	// Which window a data document opens in (#1196): the one of its type (a material_desc has the material window, a
	// texture_2d_desc the texture window, #1205), or the
	// generic data window ("Open as data" of the asset browser, for diagnostics).
	enum class data_window_kind
	{
		by_type,
		generic,
	};

	// The data documents that are open (EPIC-56, #793): each is owned by the document_manager (adopt) and shown in a
	// window of its own, which the panel registry holds through the registration here; the window goes first, it holds
	// the document. Opening what is open already moves the focus; closing one with unsaved changes asks first.
	class data_document_host
	{
	public:
		// `focus_other` takes a document that is open but not ours (the scene's level file, the prefab preview).
		data_document_host(editor_context& context, editor_services& services, std::function<desc_file_layout()> layout,
			std::function<void(document&)> focus_other);
		~data_document_host();
		// Shows the field at `pointer` in the window of the data document of `tag`; false: none of ours is open for it.
		bool reveal(const res::tag& tag, std::string pointer);
		void clear_reveals();
		data_document_host(const data_document_host&) = delete;
		data_document_host& operator=(const data_document_host&) = delete;

		// Opens `tag` as a data document, or focuses the document that has it. A file that is no data document is a
		// message window, or with `quiet` (a problem, a link: not a double click) a line in the log. False: nobody was
		// told and nothing shows the file, a quiet open of a file that is no data document.
		// A document that is open already keeps the window it has, whatever `kind` asks.
		bool open(const res::tag& tag, bool quiet, data_window_kind kind = data_window_kind::by_type);
		// Opens the value of a record of `parent` as an `instance` link at `anchor` and shows it in a window of its own (EPIC-82 c, #1403): the
		// material an instance gives a node. The link that is open already for that pair is focused and returned. `why` says what failed (nullopt).
		std::optional<document_id> open_instance(data_document::embedded_value value, document_id parent, std::string_view anchor, bool quiet,
			std::string& why);
		// Whether "Open as data" is offered for `tag`: a file whose own `__type` has a window of its own (a material). Reads the
		// file (read_desc_file); false when it cannot be read.
		bool has_own_window(const res::tag& tag) const;
		// The window's close button: closes at once when clean, else asks to save, discard or keep.
		void request_close(document_id id);
		void close(document_id id);
		// The window's Save. A file that changed on disk is a question, not an error: reload it (the edits are lost),
		// overwrite it with this version, or cancel. Any other refusal is said in the window and the log. The save of the
		// close prompt asks the same, and Cancel keeps the window open.
		void request_save(document_id id);
		// The banner's buttons: Reload asks first when there are unsaved edits (they are lost), Overwrite always asks.
		void request_reload(document_id id);
		void request_overwrite(document_id id);
		// Ctrl+S (#1404): presses the default toolbar button of the active document's window when it is ours and
		// the button is on; true when it did. The window of a link (instance, orphan) takes Ctrl+S also when it
		// cannot save: the reason goes into the window, true, and the level is not saved. Otherwise nothing (false),
		// and Ctrl+S does what it did before.
		bool press_default_of_active();
		// Whether Play runs: the windows' Save and Revert are off meanwhile (#1404). Null: never.
		void set_edits_locked(std::function<bool()> locked) { m_edits_locked = std::move(locked); }
		// Revert of an `instance` link's window (#1404): nullopt once the value is read from its owner again, else why
		// not (shown in the window). Null: the document reads it itself (data_document::reload).
		void set_instance_revert(std::function<std::optional<std::string>(document_id link)> revert)
		{
			m_instance_revert = std::move(revert);
		}
		// The name of the node an instance link edits, for its window title and crumbs (#1580). Unset: the anchor tells links apart.
		void set_link_namer(link_namer namer) { m_link_namer = std::move(namer); }
		// Why the Save to instance of an `instance` link's window cannot write now (#1404); null: nothing stops it.
		void set_instance_write_blocker(std::function<std::optional<std::string>(document_id link)> blocker)
		{
			m_instance_write_blocker = std::move(blocker);
		}
		// Save to asset and Save as new... of an `instance` or orphan link's window (#1403 PR 4, #1404): the
		// asset_open_component calls of the same names; nullopt = done / may run, else the reason for the window.
		// Without `save_to_asset` / `save_as_new` the button is not offered. For the windows opened after.
		struct instance_asset_ports
		{
			std::function<std::optional<std::string>(document_id link)> save_to_asset;
			using save_as_new_call = std::optional<std::string>(document_id link, const std::string& folder,
				const std::string& name, res::tag& created);
			std::function<save_as_new_call> save_as_new;
			std::function<std::optional<std::string>(document_id link)> save_to_asset_blocker;
			std::function<std::optional<std::string>(document_id link)> save_as_new_blocker;
			std::function<std::optional<res::tag>(document_id link)> asset_of;
		};
		void set_instance_asset_ports(instance_asset_ports ports) { m_asset_ports = std::move(ports); }
		// Who else uses an asset (asset_component::usages_of); null or nullopt (no project): Save to asset says no
		// number and asks nothing.
		void set_usages(std::function<std::optional<usage_answer>(const res::tag& asset)> usages)
		{
			m_usages = std::move(usages);
		}
		// The toolbar's Save to asset: waits for the count of the users without blocking the window (tick), asks
		// first when the edit reaches more than one file, then writes; a refusal is said in the window.
		void request_save_to_asset(document_id id);
		// The toolbar's Save as new...: asks for the new file's path under res:// (the base's folder first), then makes
		// it. An orphan's window is replaced by a window of the new file; an instance's window stays, on the new file.
		void request_save_as_new(document_id id);
		// Once a frame: a Save to asset whose users were still counted goes on once the count is there.
		void tick();
		// How long a Save to asset waits for a count that does not come before it asks without a number.
		static constexpr std::chrono::seconds k_usages_wait{ 5 };
		// A crumb was clicked: brings the window of the document to the front (the data window, or the level's / prefab's through `focus_other`).
		void show_link(document_id id);
		bool owns(document_id id) const { return m_windows.contains(id); }
		// The files a reference field of any window may point at, asked for at each frame (null: no picker). Set once, also
		// for the windows already open.
		void set_asset_source(std::function<const picker::catalog*()> source);
		// Which texture desc a picture dropped on a material's texture slot stands for (#1205). For the windows opened after.
		void set_picture_texture(std::function<res::tag(const res::tag& picture)> lookup) { m_picture_texture = std::move(lookup); }
		// The text services whose glyph atlas a font window shows (#1658); null at a call: none.
		void set_text_services(std::function<const rnd::text_services*()> source) { m_text_services = std::move(source); }
		// What the sound windows listen with (#1976); null: a sound opens as plain data. For the windows opened after; outlives them.
		void set_sound_preview(sound_preview* preview) { m_sound_preview = preview; }
		// The snap step of the timeline windows (#1989); unset: each window keeps its own.
		// The widths of the timeline windows' columns (names, key panel), shared the same way.
		void set_timeline_sizes(std::function<timeline_settings()> get, std::function<std::string(const timeline_settings&)> set)
		{
			m_timeline_sizes = std::move(get);
			m_set_timeline_sizes = std::move(set);
		}
		void set_timeline_snap(std::function<float()> get, std::function<std::string(float)> set)
		{
			m_timeline_snap = std::move(get);
			m_set_timeline_snap = std::move(set);
		}

		std::vector<document_id> dirty() const;
		// Saves every dirty one; the first that cannot be saved is told to the person and stops it (false). A file that
		// changed on disk is asked about (Reload / Overwrite / Cancel) and stops it too: whatever is answered, the person
		// exits again (the answer comes later, the exit does not wait for it).
		bool save_all();
		// The question of a document Save All (edt_save_all.h) could not write: the one about a file that changed on disk (Reload /
		// Overwrite / Cancel) or about a migrated file's version. `resolved(true)` once it was reloaded or written, `resolved(false)`
		// after Cancel, a failure or when it has no question (a document that is not ours included).
		void resolve_unsaved(document_id id, std::function<void(bool resolved)> resolved);
		// The windows and the subscription go before the documents do.
		void shutdown();

		// The one place that decides which document is active: the window that has the focus (ImGui's navigation window)
		// when it changed. A data window gives its document, the prefab editor window the preview's, a service window (the
		// dockspace host that holds the main menu bar, a popup, a tooltip, a modal, anything that takes no navigation focus,
		// a `##` name) or none changes nothing, any other window (viewport, hierarchy, inspector...) gives the scene. Windows
		// whose focus moved on record what they have not recorded yet. Called once per frame, with the frame's windows known.
		void follow_focus();
		// Once a frame (#1574): a document whose generation moved makes the documents that inherit from its file
		// read their chain again, so a window below an open parent shows that parent's unsaved edits; a parent closed
		// without saving takes them back at once.
		void follow_parents();
		// The mesh the modeller's window shows (0: none): the window has no document of its own here, so a focus on it activates that
		// document, and Ctrl+S saves the mesh, not the level (EPIC-77, #1011).
		void set_shown_mesh(std::function<document_id()> shown_mesh) { m_shown_mesh = std::move(shown_mesh); }
		// The same for the GLSL editor's window (#1202).
		void set_shown_shader_source(std::function<document_id()> shown) { m_shown_shader_source = std::move(shown); }
		// The same for the string table window (EPIC-76).
		void set_shown_strings(std::function<document_id()> shown) { m_shown_strings = std::move(shown); }
		// The same for the prefab editor's window: its shown prefab, not the active preview (a mesh may be the active one). Without it the window gives the scene.
		void set_shown_prefab(std::function<document_id()> shown_prefab) { m_shown_prefab = std::move(shown_prefab); }
		// Where the material and texture windows' preview cameras take the mouse from (#1196); null: no orbit. For the windows opened after.
		void set_input_router(inp::input_router* router) { m_input_router = router; }
		// The game layer goes / came: the material and texture windows' preview stages (sets of its context manager) are dropped and made
		// again, as the modeller's (modeller_component::park_for_layer_change).
		void release_previews();
		// Nothing of a timeline preview stays in the live worlds: Play starts, the game module changes.
		void end_timeline_previews(std::string_view reason);
		// The timeline window of the document holds typed text it has not written (#1993).
		bool person_is_typing_in(document_id id) const;
		// "Animate" of the Inspector's field menu (#1991): one item for every open timeline window, for the selected node.
		void draw_animate_menu(std::string_view component, std::string_view pointer);
		void rebuild_previews();

	private:
		std::function<const picker::catalog*()> m_asset_source;
		std::function<res::tag(const res::tag& picture)> m_picture_texture;
		std::function<const rnd::text_services*()> m_text_services;
		sound_preview* m_sound_preview = nullptr;
		std::function<float()> m_timeline_snap;
		std::function<std::string(float)> m_set_timeline_snap;
		std::function<timeline_settings()> m_timeline_sizes;
		std::function<std::string(const timeline_settings&)> m_set_timeline_sizes;

		struct window
		{
			std::shared_ptr<data_document_panel> panel;
			data_document* data = nullptr;
			std::shared_ptr<window_host> host;
			registration registered;
			// The document's generation follow_parents last looked at.
			std::uint64_t seen_generation = 0;
			// Tells this window from a later one of the same document id: an answer asked for in one never acts in
			// the other.
			std::uint64_t serial = 0;
		};

		void focus(document& open);
		// Moves when the window title of link `id` may read otherwise (link_title).
		std::uint64_t title_revision(document_id id, const data_document& data);
		// The window of an adopted data document: the panel by its type, the header of its link, the callbacks; the link is recorded by the caller.
		void attach_window(document_id id, data_document& data, bool quiet, data_window_kind kind);
		void publish_pipeline_rows(const res::tag& file, std::vector<problem> rows);
		pipeline_live_publisher::ports live_pipeline_ports();
		void follow_live_pipeline(document_id id, const data_document& data);
		// What the renderer alone says about the unsaved copies (a pass that cannot be made), under their files.
		void append_live_pipeline_rows(std::vector<problem>& rows) const;
		// The windows' rows but those the renderer says already: of a saved file a view draws with (#1622).
		void refresh_pipeline_problems();
		// Closes the document and everything opened from it after one Save / Discard / Cancel question.
		void close_chain(document_id id);
		// The toolbar's Discard of an orphan: its edits have nowhere to go, so its window closes without a question for
		// them (#1404); what was opened from it still gets the chain's question.
		void discard_orphan(document_id id);
		void commit_pending_except(std::string_view focused_window);
		bool reload_now(document_id id);
		// Writes the document over a file that changed on disk; `done(true)` once it is written (after the version question
		// when it has one), `done(false)` after Cancel or a failure.
		void overwrite_now(document_id id, std::function<void(bool resolved)> done);
		// Reload / Overwrite / Cancel for a file that changed on disk; `done(true)` after a reload or an overwrite that
		// worked, `done(false)` after Cancel or a failure (empty `done`: nothing follows).
		void ask_conflict(document_id id, std::function<void(bool resolved)> done);
		bool in_conflict(document_id id) const;
		// A migrated file is written in its new version only after a yes (S56-6): `over` is the overwrite of a file that changed on
		// disk. `done(true)` after it was written, `done(false)` after Cancel or a refusal (empty `done`: nothing follows).
		void ask_version(document_id id, bool over, std::function<void(bool saved)> done);
		void show_error(document_id id, const std::string& text);
		// The unsaved `own` of the data document open for `file` (#1574); null when none is open or it is clean.
		const boost::json::object* open_parent(const res::tag& file) const;
		void refresh_children_of(const std::vector<res::tag>& parents);
		toolbar_usages usages_for(document_id id) const;
		void confirm_save_to_asset(document_id id, const res::tag& asset, const usage_answer& users, bool counted);
		void run_save_to_asset(document_id id);
		std::uint64_t serial_of(document_id id) const;
		// "Make my own copy" of an imported clip: asks, then copies, opens the copy and switches `player` to it.
		void offer_own_clip(document_id id, const std::optional<timeline_node_preview::target>& node);
		void make_own_clip(document_id id, const std::optional<timeline_node_preview::target>& player);
		// Whether `id` has a Save to asset / Save as new... question on screen or queued (a cancelled Save as path
		// dialog says nothing: it is seen gone here).
		bool asks(document_id id);
		// Takes the question of `id` asked by window `serial` off the list; false when that window is gone or another
		// one of the id asked since: the answer does nothing.
		bool answered(document_id id, std::uint64_t serial);

		// The root window that had the navigation focus at the last follow_focus (ImGuiID; 0: none).
		unsigned int m_focused_window = 0;
		editor_context& m_context;
		editor_services& m_services;
		std::function<desc_file_layout()> m_layout;
		std::function<void(document&)> m_focus_other;
		std::function<document_id()> m_shown_mesh;
		std::function<document_id()> m_shown_shader_source;
		std::function<document_id()> m_shown_prefab;
		std::function<document_id()> m_shown_strings;
		inp::input_router* m_input_router = nullptr;
		std::function<bool()> m_edits_locked;
		// Before the windows: a window stops its preview through it.
		std::unique_ptr<timeline_node_preview> m_timeline_preview;
		std::shared_ptr<timeline_clipboard> m_timeline_clipboard = std::make_shared<timeline_clipboard>();
		std::function<std::optional<std::string>(document_id)> m_instance_write_blocker;
		std::function<std::optional<std::string>(document_id)> m_instance_revert;
		link_namer m_link_namer;
		// Before m_windows: a window going gives its rows up through the host.
		// The rows of each open pipeline window's check, by its file: together they are the source "render.pipeline" of Problems (#1628).
		std::map<std::string, std::vector<problem>> m_pipeline_rows;
		std::string m_published_pipeline_rows;
		pipeline_live_publisher m_live_pipelines;
		std::unordered_map<document_id, window> m_windows;
		// The documents a chain question is open for: a second close click asks nothing more.
		std::set<document_id> m_chain_questions;
		// The documents whose Save question (changed on disk, a new version) is open.
		std::set<document_id> m_save_questions;
		// The orphans whose Discard was pressed: their window's close asks nothing about their own edits.
		std::set<document_id> m_discarding;
		instance_asset_ports m_asset_ports;
		std::function<std::optional<usage_answer>(const res::tag&)> m_usages;
		// The Save to asset presses that wait for their count, with when they were pressed.
		std::map<document_id, std::chrono::steady_clock::time_point> m_waiting_count;
		// The Save to asset / Save as new... questions open now, by document, with the serial of the window that
		// asked: one at a time per window, so two answers never write twice.
		struct asset_question
		{
			std::uint64_t serial = 0;
			dialog_service::dialog_id dialog = 0;
		};
		std::map<document_id, asset_question> m_asset_questions;
		std::uint64_t m_window_serials = 0;
		std::shared_ptr<int> m_alive = std::make_shared<int>(0);
		connection m_closed;
	};
}
