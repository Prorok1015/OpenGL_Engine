#pragma once
#include "../autosave/edt_autosave_source.h"
#include <snk/editor/edt_document.h>
#include <snk/model_codec/res_tag.h>
#include <snk/resource/resources/res_resource_handle.hpp>
#include <snk/desc/desc_base.hpp>
#include <snk/scene/level/scn_world_desc.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <functional>
#include <boost/json/object.hpp>
#include <boost/json/value.hpp>

namespace res { class resource_system; }
namespace scn { class level_desc; }

namespace edt
{
	class scene_document;
	struct editor_services;
	class scene_editor;
	class world_controller;

	// Derives the parallel multi-world arrays (names, per-world system lists) from the
	// ordered world list, keeping all three scene_document arrays index-aligned.
	// The world list is the single source of truth for world order (desc order), so deriving
	// names/systems from it avoids the hash-order desync that scn::context_set::for_each
	// (backed by an unordered_map) would otherwise introduce when there are >=2 worlds.
	// Templated on any "world-like" type exposing get_name() and get_systems().
	template<typename World>
	void derive_world_arrays(
		const std::vector<World>& worlds,
		std::vector<std::string>& out_names,
		std::vector<std::vector<std::string>>& out_systems)
	{
		out_names.clear();
		out_systems.clear();
		out_names.reserve(worlds.size());
		out_systems.reserve(worlds.size());
		for (const auto& w : worlds) {
			out_names.emplace_back(w.get_name());
			out_systems.push_back(w.get_systems());
		}
	}

	// World list after a level hot reload: the desc worlds in desc order, then the previous worlds that
	// are not in the desc but still alive in the level (created in the editor, not saved yet).
	// Worlds the reload dropped (is_alive false) are not kept.
	template<typename World, typename Alive>
	std::vector<World> merge_reloaded_worlds(
		const std::vector<World>& desc_worlds,
		const std::vector<World>& previous,
		Alive&& is_alive)
	{
		std::vector<World> merged = desc_worlds;
		for (const auto& p : previous) {
			const bool in_desc = std::any_of(desc_worlds.begin(), desc_worlds.end(),
				[&p](const World& w) { return w.get_name() == p.get_name(); });
			if (!in_desc && is_alive(p)) merged.push_back(p);
		}
		return merged;
	}

	// Replaces the editor's world list by merge_reloaded_worlds(desc_worlds, worlds, is_alive) and re-derives the
	// parallel arrays. Returns the index of the world to keep active: the one called `active_name`, else the first,
	// -1 when no world is left (the arrays are then empty too).
	template<typename World, typename Alive>
	int resync_world_arrays(
		const std::vector<World>& desc_worlds,
		std::vector<World>& out_worlds,
		std::vector<std::string>& out_names,
		std::vector<std::vector<std::string>>& out_systems,
		std::string_view active_name,
		Alive&& is_alive)
	{
		out_worlds = merge_reloaded_worlds(desc_worlds, out_worlds, is_alive);
		derive_world_arrays(out_worlds, out_names, out_systems);
		if (out_names.empty()) return -1;
		const auto it = std::find(out_names.begin(), out_names.end(), active_name);
		return it == out_names.end() ? 0 : static_cast<int>(it - out_names.begin());
	}

	// The editor side of a level reload: realigns the world arrays of `state` with the reloaded level and tells the
	// world controller which world is active (none at all, or the one to switch to). `desc_tags`: the file of each of
	// `desc_worlds`, same order (scene_document::world_tags). `desc_lists_worlds` is whether
	// the level desc names any world; if it does but none of them loaded (`desc_worlds` empty) the state is kept.
	void apply_world_resync(
		scene_document& state,
		world_controller& worlds,
		const std::vector<scn::world_desc>& desc_worlds,
		const std::vector<res::tag>& desc_tags,
		bool desc_lists_worlds,
		const std::function<bool(const scn::world_desc&)>& is_alive);

	// The file of Editor/data/templates that New Level makes a level of. Light numbers that suit the classic pipeline look
	// dim in linear light, so a project in linear light has a template of its own (#2208).
	std::string_view new_level_template(std::string_view project_pipeline);

	class level_controller
	{
	public:
		level_controller(scene_document& state, editor_services& services, scene_editor& scene_ed, world_controller& world_ctrl);
		~level_controller();

		void new_level();
		// Writes the level to `rel_path` and makes it the level's saved path; false if nothing is loaded or the write failed.
		bool save_level_as(const std::string& rel_path);
		bool quick_save_level();

		// True when the level is in the context manager and its worlds are known. `file_version`: the root __version of
		// the bytes the load read (desc_root_version; 0 unknown), kept for the warning of a save over an older file.
		// `disk_version`: code_version_of the level file's bytes the load read (#1188); nullopt: the file is read now.
		bool finish_level_load(res::res_handle<scn::level_desc>& handle, int file_version = 0,
			std::optional<std::string> disk_version = std::nullopt);
		// The document takes `level_tag` (read from its working copy `editor_tag`) only when finish_level_load takes it;
		// a refusal leaves the document's tags as they were and watches its level again (#613).
		bool take_loaded_level(res::res_handle<scn::level_desc>& handle, const res::tag& level_tag, const res::tag& editor_tag,
			int file_version = 0, std::optional<std::string> disk_version = std::nullopt);

		boost::json::object load_desc_template(const std::string& filename);
		boost::json::object build_level_json() const;
		// `over_disk_change`: the person chose to overwrite a level file that changed on disk (overwrite_disk_change);
		// otherwise a write over the level's own file is refused while it is not the version the editor knows (#1188).
		bool write_level_to_disk(const std::string& rel_path, bool over_disk_change = false);
		// The file form of a level of `worlds` written as `target`, before it is printed (serialize_to_bytes): what Save
		// writes. Reads the descs and the level's parent, changes nothing. Main thread (schemas).
		boost::json::value level_file_json(const std::vector<scn::world_desc>& worlds, std::string_view level_name,
			std::string_view guid, const res::tag& target) const;
		// What autosave writes for the level (#1186): the same form, of a copy of the worlds with the live transforms
		// written into it; the document, its history and its save point stay as they are. An untitled level is "untitled".
		autosave_snapshot capture_autosave() const;
		// Returns how many records of the worlds' prefab instances it moved to the current versions of their types (#1255).
		std::size_t populate_worlds_from_level(const res::res_handle<scn::level_desc>& level_res);
		// The level manager rebuilt the desc worlds on a hot reload: realign the world arrays with the level.
		void resync_worlds_after_reload();

		void add_desc_to_scene(const res::res_handle<desc::desc_base>& handle, const std::string& key);
		// Where the next add of the asset `tag` goes: the point it was dropped on. Used once.
		void set_drop_position(const res::tag& tag, const glm::vec3& position) { m_drop = { tag, position }; }
		// The node add_desc_to_scene made (#2090).
		std::function<void(std::uint64_t)> on_asset_added;

		// Hot reload of the edited level (editor_tag): watched on the resource system of the layer that loaded it, and
		// unwatched there even after the game layer changed. The level's own file (level_tag) is watched with it (#1188).
		void watch_level();
		void unwatch_level();
		// A level load unwatches the open level when it starts; one that ends without a new level watches it again.
		void resume_watch();
		const res::tag& watched_tag() const { return m_watched_tag; }

		// The game layer is about to be replaced (a game module loads or unloads): keeps the edited level as JSON,
		// built with the old layer's descs, and lets go of everything that refers to that layer (the watch, the world
		// descs and their handles); no world is active then.
		void detach_from_game_layer();
		// The new game layer is in place: rebuilds the level kept by detach_from_game_layer in it and returns to the
		// world that was active. Desc types the new layer does not know are dropped (logged by the desc system).
		void attach_to_game_layer();
		// Between detach_from_game_layer and attach_to_game_layer.
		bool is_detached() const { return m_detached_level.has_value(); }

		// The level file changed on disk (#1188).
		// The editor's working copy (editor_tag) never follows the file by itself: the controller watches level_tag on the
		// base resource system and tells its own writes from outside ones by code_version_of alone. A clean level outside
		// Play takes the new file at once; a dirty one, or any during Play, gets scene_document::changed_on_disk.
		// code_version_of the level file as the editor last read or wrote it; empty for an untitled level.
		const std::string& disk_version() const { return m_disk_version; }
		// The file is watched (a level with a file of its own; not while a load runs or the level is detached).
		const res::tag& watched_file() const { return m_file_watch_tag; }
		// The signal of a change of the level file (the watcher calls it).
		void on_level_file_changed();
		// Once a frame, outside the UI: a check of the file that had to wait (a re-armed watch: a load ended, the game layer
		// came back; a person dragging a gizmo or typing into a field while a clean level would be reloaded).
		void tick_disk_change();
		bool disk_check_pending() const { return m_disk_check_pending; }
		// Reads the file again and makes it the level: the bytes must load as a level first (else the level stays, the
		// working copy is not touched, on_disk_problem tells why). Drops unsaved edits; the history starts again, the
		// selection and the active world are taken again (#33). Refused during Play or while write_blocker says so. Returns
		// why it did not reload; empty: reloaded. Rebuilds the level: never call it while a panel holds its registry.
		std::string reload_from_disk();
		// Writes the editor's level over a file that changed on disk, unless it changed again since it was flagged: then the
		// flag is set anew (another serial) and nothing is written.
		save_result overwrite_disk_change();
		// Why the level's own file must not be written now: it is flagged, or it is not the version the editor knows (a missed
		// signal: the flag is set then). nullopt: it may.
		std::optional<std::string> disk_conflict();
		// The level was restored from an autosave made over another file than the one on disk (#1823): the flag stays through
		// every check until the file is reloaded or overwritten.
		void raise_conflict();
		// Play stopped: a clean level flagged meanwhile takes the file at the next tick_disk_change (same checks as
		// reload_from_disk): Stop may be pressed inside the UI. Not when it stopped for a module reload
		// (`for_module_reload`): the game layer is being swapped, the check follows the attach.
		void on_play_stopped(bool for_module_reload = false);

		// Set by the coordinator. A level load is in progress: a change of the file is ignored (the load reads it).
		std::function<bool()> load_in_progress;
		// A person is in the middle of an edit (a gizmo drag, a field being typed into): a silent reload waits a frame.
		std::function<bool()> person_is_editing;
		// Why the level may not be written now (a level loading, a migration, a detached level; #761): Reload and Overwrite
		// of a file that changed on disk are refused with it.
		std::function<std::optional<std::string>()> write_blocker;
		// The bytes of an outside change did not load as a level: one row of Problems with the reason. An empty reason: the
		// level took its file (or another level was loaded), the row goes.
		std::function<void(const std::string&)> on_disk_problem;

		// Callbacks set by the coordinator
		std::function<void()> on_editor_world_reloaded;
		// The worlds of the level were replaced or dropped (a new level, a game layer change, a hot reload): what is
		// derived from their plans has to be read again.
		std::function<void()> on_worlds_replaced;
		// The default pipeline of the project's manifest; unset or empty, the engine's.
		std::function<std::string()> project_pipeline;
		// The level was read again in a new game layer, or failed to: what its load reports depends on the types of that layer.
		std::function<void(const res::res_handle<scn::level_desc>&)> on_level_rebuilt;
		// A save wrote the level over a file of an older version; the text says so (it is in the log as a WARN already).
		std::function<void(const std::string&)> on_file_upgraded;

	private:
		// Watches the level file (level_tag) when it has one of its own; drops a previous watch.
		void watch_level_file();
		void unwatch_level_file();
		// The level file's bytes as they are on disk now; nullopt when it cannot be read (gone).
		std::optional<std::vector<std::byte>> read_level_file() const;
		// Compares the file with m_disk_version and acts on it (on_level_file_changed); may leave a retry for the next tick.
		void check_level_file();
		void settle_after_play();
		// Checks that `bytes` load as a level (a probe copy) and makes them the level; false (and the row) when they do not.
		bool take_disk_bytes(const std::vector<std::byte>& bytes, const std::string& version);
		// An outside version of the file the editor cannot take now: flagged, the serial grows once per version.
		void flag_disk_version(const std::string& version);
		void forget_disk_change();

		scene_document& m_state;
		editor_services& m_services;
		scene_editor& m_scene_editor;
		std::optional<std::pair<res::tag, glm::vec3>> m_drop;
		world_controller& m_world_ctrl;
		res::resource_system* m_watched_resources = nullptr;
		res::tag m_watched_tag;
		std::optional<boost::json::object> m_detached_level;
		int m_detached_world = -1;
		res::resource_system* m_file_watch_resources = nullptr;
		res::tag m_file_watch_tag;
		std::string m_disk_version;
		// The outside version the flag was set for (empty: not flagged).
		std::string m_flagged_version;
		std::uint32_t m_probe_serial = 0;
		bool m_disk_check_pending = false;
		bool m_play_stop_pending = false;
		// Why the last write_level_to_disk did not write; empty after one that did.
		std::string m_last_write_error;
	};
}
