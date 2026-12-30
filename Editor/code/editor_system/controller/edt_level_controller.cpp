#include "edt_level_controller.h"
#include "../settings/edt_project_settings.h"
#include <snk/desc/desc_node_id.h>
#include "edt_code_commands.h"
#include "edt_desc_file_commands.h"
#include "edt_document_parts.h"
#include "edt_override_edit.h"
#include "edt_scene_document.h"
#include "edt_version_notice.h"
#include <snk/editor/edt_editor_services.h>
#include "edt_scene_editor.h"
#include "edt_world_controller.h"
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_level_desc.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/desc/desc_system.h>
#include <snk/resource/res_diagnostics.h>
#include <snk/resource/res_path_sanitize.h>
#include <snk/resource/res_system.h>
#include <snk/resource/resources/res_resource_text.h>
#include <boost/json.hpp>
#include <cstdint>
#include <filesystem>
#include <format>
#include <optional>
#include <system_error>
#include <utility>
#include <vector>
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/resource/res_pretty_json.h>

namespace
{
	// Names the level that has no file yet; nothing is read from or written to it.
	constexpr std::string_view k_untitled_level_file = "untitled.desc";
	// Where the bytes of an outside change of the level file are tried as a level before the level takes them (#1188).
	constexpr std::string_view k_disk_probe_prefix = "memory://editor/disk_probe/";

	// Why bytes read from the level file cannot be a level, before they are loaded: no JSON object, or a desc of another
	// type (reading that as a level asserts in the desc adapter). Empty: they may be tried.
	std::string level_bytes_problem(const std::vector<std::byte>& bytes)
	{
		boost::json::error_code ec;
		boost::json::parse_options options;
		options.max_depth = 64;
		const boost::json::value parsed = boost::json::parse(
			std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), ec, {}, options);
		if (ec) return std::format("it is no valid JSON ({})", ec.message());
		if (!parsed.is_object()) return "it is no JSON object";
		const boost::json::value* type = parsed.as_object().if_contains("__type");
		if (type != nullptr && (!type->is_string() || std::string_view(type->as_string()) != scn::level_desc::__type)) {
			return std::format("its __type is not '{}'", scn::level_desc::__type);
		}
		return {};
	}

	// The first error a load left on its handle, else its first diagnostic; empty when there is none.
	std::string first_load_problem(const res::res_handle<scn::level_desc>& handle)
	{
		res::diagnostics_collector collector;
		handle.collect_into(collector);
		const std::vector<res::diagnostic>& items = collector.items();
		const auto error = std::ranges::find_if(items, [](const res::diagnostic& item) { return item.severity == res::diagnostic_severity::error; });
		if (error != items.end()) return error->reason;
		return items.empty() ? std::string{} : items.front().reason;
	}

	// The records an instance holds are written against the version of their component's type the file had; the editor shows and
	// edits them at the current one (#1255). Returns how many moved their path or value.
	std::size_t migrate_worlds(const edt::editor_services& services, std::vector<scn::world_desc>& worlds)
	{
		const scn::ecs_assembler* assembler = services.assembler();
		if (!assembler) return 0;
		std::size_t moved = 0;
		for (scn::world_desc& world : worlds) {
			std::size_t in_world = 0;
			edt::override_edit::migrate_instance_records(*assembler, world.get_root(), &in_world);
			moved += in_world;
		}
		return moved;
	}
}

edt::level_controller::level_controller(
	scene_document& state, editor_services& services, scene_editor& scene_ed, world_controller& world_ctrl)
	: m_state(state)
	, m_services(services)
	, m_scene_editor(scene_ed)
	, m_world_ctrl(world_ctrl)
{
}

edt::level_controller::~level_controller()
{
	unwatch_level();
	if (auto ctx_mgr = m_services.ctx_manager.lock())
		ctx_mgr->set_on_reload(nullptr);
}

void edt::level_controller::watch_level()
{
	unwatch_level();
	m_watched_resources = m_services.resources();
	m_watched_tag = m_state.editor_tag;
	m_watched_resources->watch(m_watched_tag, this, [this](const res::tag&) {
		if (on_editor_world_reloaded) on_editor_world_reloaded();
	});
	watch_level_file();
}

void edt::level_controller::resume_watch()
{
	if (m_state.editor_tag.is_valid()) watch_level();
}

void edt::level_controller::unwatch_level()
{
	if (m_watched_resources) {
		m_watched_resources->unwatch(m_watched_tag, this);
		m_watched_resources = nullptr;
		m_watched_tag = res::tag{};
	}
	unwatch_level_file();
}

void edt::level_controller::watch_level_file()
{
	unwatch_level_file();
	const res::tag file = m_state.level_tag;
	// A level read straight from its file (no working copy) follows it through the hot reload of editor_tag already.
	if (!file.is_valid() || file == m_state.editor_tag) return;
	// The base system: it outlives a game layer, and a change of a project file is signalled there.
	m_file_watch_resources = m_services.writable_resources();
	if (!m_file_watch_resources) return;
	m_file_watch_tag = file;
	m_file_watch_resources->watch(m_file_watch_tag, this, [this](const res::tag&) { on_level_file_changed(); });
	// A change while nothing watched (a load running, the game layer away) is found by the next tick.
	m_disk_check_pending = true;
}

void edt::level_controller::unwatch_level_file()
{
	if (m_file_watch_resources) {
		m_file_watch_resources->unwatch(m_file_watch_tag, this);
		m_file_watch_resources = nullptr;
	}
	m_file_watch_tag = res::tag{};
	m_disk_check_pending = false;
}

// ─── New / Save / Quick-save ─────────────────────────────────────────────────

namespace {
	// A level read on top of a parent is saved as its __parent and what differs from the parent (#812), as the desc
	// adapter saves any other desc. The worlds the editor holds are the level as it is shown.
	void keep_level_parent(desc::desc_system& descs, const res::tag& parent, const res::tag& tag, boost::json::object& level_json)
	{
		const auto level = descs.create_instance(scn::level_desc::__type, tag);
		if (!level) return;
		level->set_parent(parent);
		boost::json::object file;
		boost::json::object body;
		for (auto& member : level_json) {
			(member.key().starts_with("__") ? file : body).emplace(member.key(), std::move(member.value()));
		}
		descs.reduce_to_parent(*level, body);
		for (auto& member : body) {
			file.insert_or_assign(member.key(), std::move(member.value()));
		}
		descs.stamp_tree(file);
		level_json = std::move(file);
	}

	// A level file this big is no level a save replaces: Save As over it is refused rather than read.
	constexpr std::uintmax_t k_replaced_level_limit = std::uintmax_t{ 64 } << 20;

	struct replaced_guid
	{
		std::string guid;
		// Its root __version (0: no file there).
		int version = 0;
		// Why the save must not go on: the file is there, but its __guid cannot be read and would be lost.
		std::string error;
	};

	// The root __guid of the file a save replaces: the one res:// reads, from the highest layer that has it (a lower
	// layer's file is replaced by a copy in the top one, which keeps its .resource). Empty when there is none.
	replaced_guid root_guid_of_replaced(const res::resource_system& resources, const std::string& rel_path)
	{
		const std::vector<std::filesystem::path> layers = resources.get_resource_layers();
		for (auto layer = layers.rbegin(); layer != layers.rend(); ++layer) {
			const std::optional<std::filesystem::path> path = res::path_within_dir(*layer, rel_path);
			std::error_code ec;
			if (!path || !std::filesystem::is_regular_file(*path, ec)) continue;
			const std::uintmax_t size = std::filesystem::file_size(*path, ec);
			if (!ec && size > k_replaced_level_limit) {
				return { {}, 0, std::format("it is bigger than {} MiB", k_replaced_level_limit >> 20) };
			}
			const auto bytes = res::read_regular_file_capped(*path, k_replaced_level_limit);
			if (!bytes) return { {}, 0, "it could not be read" };
			return { edt::desc_root_guid(*bytes), edt::desc_root_version(*bytes), {} };
		}
		return {};
	}

	// Tells the coordinator that the worlds were replaced, on every way out of the function.
	struct notify_worlds_replaced
	{
		const std::function<void()>& hook;
		~notify_worlds_replaced() { if (hook) hook(); }
	};
}

std::string_view edt::new_level_template(std::string_view project_pipeline)
{
	return project_pipeline == project_settings::k_linear_pipeline ? "level_linear.desc" : "level.desc";
}

void edt::level_controller::new_level()
{
	const notify_worlds_replaced notify{ on_worlds_replaced };
	auto ctx_mgr = m_services.ctx_manager.lock();
	if (!ctx_mgr) return;

	namespace json = boost::json;

	json::object level_json = load_desc_template(std::string{ new_level_template(project_pipeline ? project_pipeline() : std::string{}) });
	if (level_json.empty()) {
		egLOG("Editor/NewLevel", "the level template is missing: aborting");
		return;
	}

	res::tag mem_tag{ "memory://editor/new_level.desc" };

	unwatch_level();
	m_state.editor_tag = mem_tag;

	m_services.writable_resources()->store(mem_tag, m_services.descs()->serialize_to_bytes(json::value{ level_json }));
	m_services.resources()->signal_changed(mem_tag);

	if (!ctx_mgr->load_level(mem_tag)) {
		egLOG("Editor/NewLevel", "Failed to create new level via desc pipeline");
		return;
	}

	// The new level replaces one a detach kept (a stopped migration's): attach_to_game_layer must not bring that back.
	m_detached_level.reset();
	watch_level();

	auto level_res = m_services.resources()->require_sync<scn::level_desc>(m_state.editor_tag);
	if (!level_res.is_ready()) {
		egLOG_ERROR("Editor/NewLevel", "Level desc '{}' failed to load after creation", m_state.editor_tag.view());
		return;
	}
	populate_worlds_from_level(level_res);
	m_state.level_name = "new_level";

	m_state.level_tag = res::tag{};
	m_state.level_guid.clear();
	m_state.level_parent = res::tag{};
	m_state.level_file_version = 0;
	// An untitled level has no file to watch.
	unwatch_level_file();
	m_disk_version.clear();
	forget_disk_change();
	if (on_disk_problem) on_disk_problem({});
	// world_names/descs/systems already populated (index-aligned) by populate_worlds_from_level.

	m_state.active_world_idx = m_state.world_names.empty() ? -1 : 0;
	m_state.commit("New level", commit_mode::state_only);
	m_world_ctrl.select_world(m_state.active_world_idx);
	egLOG("Editor/NewLevel", "Created a new level with {} world(s)", m_state.world_names.size());
}

bool edt::level_controller::save_level_as(const std::string& rel_path)
{
	if (!m_state.editor_tag.is_valid()) {
		egLOG("Editor/Save", "No scene loaded - nothing to save.");
		return false;
	}
	if (!write_level_to_disk(rel_path))
		return false;
	const res::tag written = res::tag::make(rel_path);
	if (written != m_state.level_tag) {
		// The level belongs to another file now: that one is watched, what the old one did is no longer its business.
		m_state.level_tag = written;
		if (m_watched_resources) watch_level_file();
		if (on_disk_problem) on_disk_problem({});
	}
	return true;
}

bool edt::level_controller::quick_save_level()
{
	if (!m_state.level_tag.is_valid())
		return false;

	return write_level_to_disk(std::string(m_state.level_tag.relative()));
}

// ─── Level load finish ──────────────────────────────────────────────────────

bool edt::level_controller::finish_level_load(res::res_handle<scn::level_desc>& handle, int file_version,
	std::optional<std::string> disk_version)
{
	auto ctx_mgr = m_services.ctx_manager.lock();
	if (!ctx_mgr) return false;

	// Everything that can refuse the level first (#613): a refusal leaves the worlds, the document and the watched file as
	// they were, so the caller puts the old tags back on a level that is still the old one.
	auto level_res = m_services.resources()->require_sync<scn::level_desc>(m_state.editor_tag);
	if (!level_res.is_ready()) {
		egLOG_ERROR("Editor/LoadLevel", "Level desc '{}' failed to load", m_state.editor_tag.view());
		return false;
	}
	if (ctx_mgr->load_level(m_state.editor_tag)) {
		// A loaded level replaces one a detach kept (a stopped migration's), so it can be saved again.
		m_detached_level.reset();
		if (disk_version) {
			m_disk_version = std::move(*disk_version);
		} else {
			const auto bytes = read_level_file();
			m_disk_version = bytes ? code_version_of(*bytes) : std::string{};
		}
		forget_disk_change();
		if (on_disk_problem) on_disk_problem({});
		watch_level();
		m_state.level_guid = level_res->get_guid();
		m_state.level_parent = level_res->get_parent();
		m_state.level_file_version = file_version;
		const std::size_t migrated = populate_worlds_from_level(level_res);
		m_state.level_name = std::string(m_state.level_tag.relative());
		if (auto p = m_state.level_name.rfind('.'); p != std::string::npos) m_state.level_name.resize(p);
		if (auto p = m_state.level_name.rfind('/');  p != std::string::npos) m_state.level_name = m_state.level_name.substr(p + 1);

		// world_names/descs/systems already populated (index-aligned) by populate_worlds_from_level.
		m_state.mark_clean();
		if (migrated > 0 && !m_state.edits_locked()) {
			// Only a moved record makes the level differ from its file; a record that only got the current version is written with
			// it by the next save, whenever that is.
			egLOG("Editor/LoadLevel", "{} override record(s) of prefab instances follow a newer version of their component's type: save the level to keep them",
				migrated);
			m_state.commit("Migrate override records", commit_mode::state_only);
		}
		if (m_state.world_names.empty()) {
			egLOG_WARN("Editor/LoadLevel", "Level '{}' has no worlds", m_state.level_name);
			m_world_ctrl.clear_active_world();
		} else {
			m_state.active_world_idx = 0;
			m_world_ctrl.select_world(0);
		}
		return true;
	}
	return false;
}

bool edt::level_controller::take_loaded_level(res::res_handle<scn::level_desc>& handle, const res::tag& level_tag,
	const res::tag& editor_tag, int file_version, std::optional<std::string> disk_version)
{
	const res::tag level_tag_before = m_state.level_tag;
	const res::tag editor_tag_before = m_state.editor_tag;
	m_state.level_tag = level_tag;
	m_state.editor_tag = editor_tag;
	if (finish_level_load(handle, file_version, std::move(disk_version))) return true;
	m_state.level_tag = level_tag_before;
	m_state.editor_tag = editor_tag_before;
	resume_watch();
	return false;
}

// ─── Game layer change ──────────────────────────────────────────────────────

void edt::level_controller::detach_from_game_layer()
{
	const notify_worlds_replaced notify{ on_worlds_replaced };
	unwatch_level();
	m_detached_level.reset();
	m_detached_world = m_state.active_world_idx;
	if (!m_state.editor_tag.is_valid()) {
		// No level: the new layer has no worlds for the editor either.
		m_world_ctrl.clear_active_world();
		return;
	}

	if (auto ctx_mgr = m_services.ctx_manager.lock(); ctx_mgr && m_world_ctrl.on_save_camera) {
		const std::string* name = m_state.active_world_name();
		if (auto* world = name ? ctx_mgr->level_set().find(*name) : nullptr) {
			m_world_ctrl.on_save_camera(world->state());
		}
	}
	m_detached_level = build_level_json();
	// The world descs hold handles into the old layer's cache, whose desc types may belong to the module going away.
	m_state.world_descs.clear();
	m_state.world_names.clear();
	m_state.worlds_systems_list.clear();
	m_state.world_tags.clear();
	m_state.reset_history();
	m_world_ctrl.clear_active_world();
}

void edt::level_controller::attach_to_game_layer()
{
	const notify_worlds_replaced notify{ on_worlds_replaced };
	if (!m_detached_level) return;
	// Kept until the level is rebuilt: a failed rebuild stays detached, so no save writes its empty worlds (#761).
	const boost::json::object level_json = *m_detached_level;

	auto ctx_mgr = m_services.ctx_manager.lock();
	if (!ctx_mgr) return;
	auto& resources = *m_services.resources();
	if (const std::optional<std::string> pointer = res::first_non_finite(boost::json::value{ level_json })) {
		egLOG_ERROR("Editor/GameLayer", "Level '{}' not rebuilt in the new game layer: {}", m_state.editor_tag.view(),
			res::non_finite_message(m_state.editor_tag.view(), *pointer));
		return;
	}
	m_services.writable_resources()->store(m_state.editor_tag, m_services.descs()->serialize_to_bytes(boost::json::value{ level_json }));
	resources.signal_changed(m_state.editor_tag);
	// Held through load_level: it settles the worlds, whose diagnostics on_level_rebuilt reads; the cache alone keeps no level.
	const auto level_res = resources.require_sync<scn::level_desc>(m_state.editor_tag);
	const bool rebuilt = ctx_mgr->load_level(m_state.editor_tag);
	if (on_level_rebuilt) on_level_rebuilt(level_res);
	if (!rebuilt) {
		egLOG_ERROR("Editor/GameLayer", "Level '{}' could not be rebuilt in the new game layer", m_state.editor_tag.view());
		return;
	}
	watch_level();
	if (!level_res.is_ready()) {
		egLOG_ERROR("Editor/GameLayer", "Level desc '{}' failed to load in the new game layer", m_state.editor_tag.view());
		return;
	}
	m_detached_level.reset();
	populate_worlds_from_level(level_res);
	const int world_count = static_cast<int>(m_state.world_names.size());
	const int world = m_detached_world >= 0 && m_detached_world < world_count ? m_detached_world : 0;
	m_world_ctrl.select_world(world_count == 0 ? -1 : world);
}

// ─── Desc-to-scene (asset drop / export auto-add) ──────────────────────────

void edt::level_controller::add_desc_to_scene(const res::res_handle<desc::desc_base>& handle, const std::string& key)
{
	if (!m_state.editor_tag.is_valid() || !handle.is_ready()) return;

	scn::prefab_desc::prefab_comp_node comp;
	comp.parent_desc = handle;

	scn::prefab_desc::prefab_node node;
	node.name = key;
	node.components[key] = std::move(comp);
	node.node_id = desc::new_node_id();

	std::optional<glm::vec3> position;
	if (m_drop && m_drop->first == handle.get_tag()) position = m_drop->second;
	else if (m_scene_editor.placement) position = m_scene_editor.placement();
	m_drop.reset();
	if (position) {
		const auto* prefab = dynamic_cast<const scn::prefab_desc*>(handle.get().get());
		scene_editor::place_node(node, *position, prefab ? &prefab->get_root() : nullptr);
	}

	const std::uint64_t id = node.node_id;
	m_scene_editor.create_entity_from_node(std::move(node));
	if (on_asset_added) on_asset_added(id);
	egLOG("Editor/Drop", "Added '{}' to scene", key);
}

// ─── Template & serialization helpers ───────────────────────────────────────

boost::json::object edt::level_controller::load_desc_template(const std::string& filename)
{
	namespace json = boost::json;
	auto tag = res::tag("edt://templates/" + filename);
	auto text = m_services.resources()->require_sync<res::text_resource>(tag);
	if (text.is_ready()) {
		try {
			json::parse_options opts;
			opts.max_depth = 128;
			return json::parse(text->str(), {}, opts).as_object();
		} catch (...) {
			egLOG("Editor/Template", "Failed to parse template '{}'", filename);
		}
	}
	egLOG("Editor/Template", "Template '{}' not found", filename);
	return {};
}

boost::json::object edt::level_controller::build_level_json() const
{
	const std::string name = m_state.level_name.empty() ? "level" : m_state.level_name;
	return scn::level_desc::build_json(name, m_state.world_descs, *m_services.descs(), m_state.level_guid);
}

bool edt::level_controller::write_level_to_disk(const std::string& rel_path, bool over_disk_change)
{
	m_last_write_error.clear();
	// Detached, the worlds are gone (detach_from_game_layer): a save would write an empty level over the file (#761).
	if (is_detached()) {
		egLOG_ERROR("Editor/Save", "Level not saved to '{}': the level is detached (a game layer change or a project migration)", rel_path);
		m_last_write_error = "the level is detached (a game layer change or a project migration)";
		return false;
	}
	// A path typed into Save As (or sent by an agent) becomes a res:// tag; one that already names a protocol cannot.
	if (rel_path.find("://") != std::string::npos) {
		egLOG_ERROR("Editor/Save", "Level not saved: '{}' must be a path inside the project, without a protocol", rel_path);
		m_last_write_error = std::format("'{}' must be a path inside the project, without a protocol", rel_path);
		return false;
	}
	// The file is read again before it is replaced: a signal may have been missed (#1188).
	if (!over_disk_change && m_state.level_tag.is_valid() && rel_path == m_state.level_tag.relative()) {
		if (std::optional<std::string> conflict = disk_conflict()) {
			egLOG_ERROR("Editor/Save", "Level not saved: {}", *conflict);
			m_last_write_error = std::move(*conflict);
			return false;
		}
	}
	m_scene_editor.sync_ecs_transforms_to_desc();
	// Live transforms written back are the level as it is, not an edit to undo.
	m_state.rebase_history();

	const std::filesystem::path frel = fs_paths::path_from_utf8(rel_path);
	const std::string stem = fs_paths::utf8_of(frel.stem());
	const std::string level_name = stem.empty() ? m_state.level_name : stem;

	// The level's ID is its .resource (EPIC-57): a save keeps the __guid the file had until the project's migration takes
	// it out, and makes none up (#772). Save As to a new file writes none, the asset database gives the file a new ID;
	// Save As over another file keeps that file's.
	const bool same_file = m_state.level_tag.is_valid() && rel_path == m_state.level_tag.relative();
	std::string guid = m_state.level_guid;
	int replaced_version = same_file ? m_state.level_file_version : 0;
	if (!same_file) {
		replaced_guid replaced = root_guid_of_replaced(*m_services.writable_resources(), rel_path);
		if (!replaced.error.empty()) {
			egLOG_ERROR("Editor/Save", "Level not saved over '{}': {}, so its __guid would be lost", res::tag::make(rel_path).view(), replaced.error);
			m_last_write_error = std::format("'{}': {}, so its __guid would be lost", res::tag::make(rel_path).view(), replaced.error);
			return false;
		}
		guid = std::move(replaced.guid);
		replaced_version = replaced.version;
	}

	const auto tag = res::tag::make(rel_path);
	const json::value file = level_file_json(m_state.world_descs, level_name, guid, tag);
	if (const std::optional<std::string> pointer = res::first_non_finite(file)) {
		m_last_write_error = res::non_finite_message(tag.view(), *pointer) + "; the changes are kept";
		egLOG_ERROR("Editor/Save", "Level not saved: {}", m_last_write_error);
		return false;
	}
	// Same writer as every other desc save, so level files are indented and diff well.
	const auto bytes = m_services.descs()->serialize_to_bytes(file);
	// Through the resolver, which keeps the file (and its temp file) inside the resource root: a Save As path with
	// "..", an absolute path or a symlinked leaf is refused there. Waits for the write: the document is marked clean
	// only once the level is on disk, or exit would no longer ask about the changes.
	if (!m_services.writable_resources()->store_sync(tag, bytes)) {
		egLOG_ERROR("Editor/Save", "Level not saved: '{}' could not be written; the changes are kept", tag.view());
		m_last_write_error = std::format("'{}' could not be written; the changes are kept", tag.view());
		return false;
	}
	m_state.level_guid = guid;
	m_state.level_name = level_name;
	m_state.mark_clean();
	// The signal of this write finds the file as the editor knows it.
	m_disk_version = code_version_of(bytes);
	forget_disk_change();
	egLOG("Editor/Save", "Level saved to {}", tag.view());
	const int current = m_services.descs()->current_version(scn::level_desc::__type);
	if (replaced_version > 0 && replaced_version < current) {
		const std::string upgraded = version_upgrade_text(tag.view(), replaced_version, current);
		egLOG_WARN("Editor/Save", "{}", upgraded);
		if (on_file_upgraded) on_file_upgraded(upgraded);
	}
	m_state.level_file_version = current;
	return true;
}

boost::json::value edt::level_controller::level_file_json(const std::vector<scn::world_desc>& worlds, std::string_view level_name,
	std::string_view guid, const res::tag& target) const
{
	desc::desc_system& descs = *m_services.descs();
	auto level_json = scn::level_desc::build_json(level_name, worlds, descs, guid);
	if (m_state.level_parent.is_valid()) {
		keep_level_parent(descs, m_state.level_parent, target, level_json);
	}
	boost::json::value level_file{ std::move(level_json) };
	if (scn::ecs_assembler* assembler = m_services.assembler()) {
		override_edit::write_record_references(descs, *assembler, worlds, m_state.world_tags, level_file);
	}
	descs.write_references(level_file);
	return level_file;
}

edt::autosave_snapshot edt::level_controller::capture_autosave() const
{
	autosave_snapshot out;
	if (is_detached()) {
		out.error = "the level is detached (a game layer change or a project migration)";
		return out;
	}
	if (!m_state.editor_tag.is_valid() || !m_services.descs()) {
		out.error = "no level is loaded";
		return out;
	}
	std::vector<scn::world_desc> worlds = m_state.world_descs;
	m_scene_editor.write_live_transforms_into(worlds);
	// As quick_save_level names the level: the stem of its file, the same __guid.
	std::string name = m_state.level_name.empty() ? std::string{ "untitled" } : m_state.level_name;
	res::tag target = res::tag::make(k_untitled_level_file);
	if (m_state.level_tag.is_valid()) {
		target = m_state.level_tag;
		const std::string stem = fs_paths::utf8_of(fs_paths::path_from_utf8(target.relative()).stem());
		if (!stem.empty()) name = stem;
	}
	out.tree = level_file_json(worlds, name, m_state.level_guid, target);
	if (m_state.level_tag.is_valid()) out.file_version = m_disk_version;
	return out;
}

void edt::level_controller::resync_worlds_after_reload()
{
	const notify_worlds_replaced notify{ on_worlds_replaced };
	auto ctx_mgr = m_services.ctx_manager.lock();
	if (!ctx_mgr) return;
	scn::context_set& lvl = ctx_mgr->level_set();

	auto level_res = m_services.resources()->require_sync<scn::level_desc>(lvl.tag());
	if (!level_res.is_ready()) {
		egLOG_WARN("Editor/Reload", "Level desc '{}' not ready after reload, world arrays not resynced", lvl.tag().view());
		return;
	}

	std::vector<scn::world_desc> desc_worlds;
	std::vector<res::tag> desc_tags;
	for (const auto& wh : level_res->get_worlds()) {
		const auto world = wh.get_sync();
		if (!ENGINE_VERIFY(world, "level '{}': world desc failed to load, skipping", level_res.get_tag().view())) {
			continue;
		}
		desc_worlds.push_back(*world);
		desc_tags.push_back(world->get_tag());
	}
	// In memory only: the dirty flag stays as the reload leaves it.
	migrate_worlds(m_services, desc_worlds);

	apply_world_resync(m_state, m_world_ctrl, desc_worlds, desc_tags, !level_res->get_worlds().empty(),
		[&lvl](const scn::world_desc& w) { return lvl.has(w.get_name()); });
}

void edt::apply_world_resync(
	scene_document& state,
	world_controller& worlds,
	const std::vector<scn::world_desc>& desc_worlds,
	const std::vector<res::tag>& desc_tags,
	bool desc_lists_worlds,
	const std::function<bool(const scn::world_desc&)>& is_alive)
{
	// Worlds the desc lists but that failed to load are skipped by the caller; those must not wipe the editor's worlds.
	if (desc_worlds.empty() && desc_lists_worlds) {
		egLOG_WARN("Editor/Reload", "No world of the level loaded after reload, world arrays not resynced");
		return;
	}
	state.touch_descs();

	std::string active_name;
	if (const std::string* active = state.active_world_name()) active_name = *active;

	const std::vector<std::string> names_before = state.world_names;
	const std::vector<res::tag> tags_before = state.world_tags;
	// An empty list is a valid state (idx -1): the arrays are cleared so nothing can index a world that is gone.
	const int idx = resync_world_arrays(desc_worlds, state.world_descs, state.world_names, state.worlds_systems_list, active_name, is_alive);
	// A world the reload lists has the file it came from now; one kept from before keeps its own (#993).
	// The listed ones come first, in desc order: by index, so two worlds of one name keep their own files (#1039).
	state.world_tags.clear();
	for (std::size_t i = 0; i < state.world_names.size(); ++i) {
		const std::string& name = state.world_names[i];
		res::tag tag;
		if (i < desc_worlds.size()) {
			if (i < desc_tags.size()) tag = desc_tags[i];
		} else if (const auto kept = std::ranges::find(names_before, name); kept != names_before.end()) {
			const auto at = static_cast<std::size_t>(kept - names_before.begin());
			if (at < tags_before.size()) tag = tags_before[at];
		}
		state.world_tags.push_back(std::move(tag));
	}
	// The worlds were reloaded from the files: what the edits changed is gone from them.
	state.reset_history();
	if (idx < 0) {
		if (!active_name.empty()) {
			egLOG_WARN("Editor/Reload", "Active world '{}' is gone after reload, the level has no worlds", active_name);
		}
		worlds.clear_active_world();
		return;
	}
	if (!active_name.empty() && state.world_names[idx] != active_name) {
		egLOG_WARN("Editor/Reload", "Active world '{}' is gone after reload, switching to '{}'", active_name, state.world_names[idx]);
	}
	state.active_world_idx = idx;
	// The world list was replaced, so every pointer into it is stale: the panels are told even if the switch is refused.
	worlds.select_world(idx); // the active world may have been rebuilt without the editor camera
}

std::size_t edt::level_controller::populate_worlds_from_level(const res::res_handle<scn::level_desc>& level_res)
{
	m_state.touch_descs();
	m_state.world_descs.clear();
	m_state.world_names.clear();
	m_state.worlds_systems_list.clear();
	m_state.world_tags.clear();
	if (!level_res.is_ready()) {
		m_state.reset_history();
		return 0;
	}
	// world_descs is the single ordered source of truth (desc order); names and systems
	// are derived from it so all three parallel arrays stay index-aligned.
	for (const auto& wh : level_res->get_worlds()) {
		const auto world = wh.get_sync();
		if (!ENGINE_VERIFY(world, "level '{}': world desc failed to load, skipping", level_res.get_tag().view())) {
			continue;
		}
		m_state.world_descs.push_back(*world);
		m_state.world_tags.push_back(world->get_tag());
	}
	const std::size_t migrated = migrate_worlds(m_services, m_state.world_descs);
	derive_world_arrays(m_state.world_descs, m_state.world_names, m_state.worlds_systems_list);
	m_state.reset_history();
	return migrated;
}

// ─── The level file changed on disk (#1188) ─────────────────────────────────

std::optional<std::vector<std::byte>> edt::level_controller::read_level_file() const
{
	res::resource_system* resources = m_services.resources();
	if (!resources || !m_state.level_tag.is_valid() || !resources->exists(m_state.level_tag)) return std::nullopt;
	// Through the resolver, as a level load reads it: the bytes on disk now, not a cached copy.
	const auto raw = resources->fetch_data(m_state.level_tag);
	if (!raw) return std::nullopt;
	raw->wait();
	if (!raw->is_ready()) return std::nullopt;
	return raw->data;
}

void edt::level_controller::flag_disk_version(const std::string& version)
{
	if (m_state.changed_on_disk() && version == m_flagged_version) return;
	m_flagged_version = version;
	m_state.flag_changed_on_disk();
	egLOG_WARN("Editor/DiskChange", "the level file '{}' changed on disk while the level {}: the editor keeps its version until "
		"you reload or overwrite the file", m_state.level_tag.view(), m_state.edits_locked() ? "plays" : "has unsaved changes");
}

void edt::level_controller::forget_disk_change()
{
	m_flagged_version.clear();
	m_state.clear_changed_on_disk();
}

void edt::level_controller::on_level_file_changed()
{
	m_disk_check_pending = false;
	check_level_file();
}

void edt::level_controller::tick_disk_change()
{
	if (std::exchange(m_play_stop_pending, false)) settle_after_play();
	if (!m_disk_check_pending) return;
	m_disk_check_pending = false;
	check_level_file();
}

void edt::level_controller::check_level_file()
{
	if (load_in_progress && load_in_progress()) {
		// The load re-arms the watch when it ends, which checks the file again.
		egLOG_DEBUG("Editor/DiskChange", "'{}' changed during a level load: looked at when the load ends", m_state.level_tag.view());
		return;
	}
	if (is_detached() || !m_state.level_tag.is_valid()) return;
	const std::optional<std::vector<std::byte>> bytes = read_level_file();
	if (!bytes) {
		egLOG_DEBUG("Editor/DiskChange", "'{}' cannot be read (gone?): the level stays as it is", m_state.level_tag.view());
		return;
	}
	const std::string version = code_version_of(*bytes);
	if (version == m_disk_version) {
		// The editor's own write, or the file went back to the version the editor has: nothing is wrong with it any more.
		if (m_state.changed_on_disk()) forget_disk_change();
		if (on_disk_problem) on_disk_problem({});
		return;
	}
	if (m_state.is_dirty() || m_state.edits_locked()) {
		flag_disk_version(version);
		return;
	}
	if (person_is_editing && person_is_editing()) {
		// Swapping the worlds under a gizmo drag or a field being typed into would drop what the person holds.
		m_disk_check_pending = true;
		return;
	}
	take_disk_bytes(*bytes, version);
}

bool edt::level_controller::take_disk_bytes(const std::vector<std::byte>& bytes, const std::string& version)
{
	auto ctx_mgr = m_services.ctx_manager.lock();
	res::resource_system* resources = m_services.resources();
	res::resource_system* writable = m_services.writable_resources();
	if (!ctx_mgr || !resources || !writable || !m_state.editor_tag.is_valid()) return false;
	const auto refuse = [this](const std::string& reason) {
		egLOG_WARN("Editor/DiskChange", "the level file '{}' changed on disk and does not load as a level, the level stays as it was: {}",
			m_state.level_tag.view(), reason);
		if (on_disk_problem) on_disk_problem(reason);
		return false;
	};
	if (const std::string why = level_bytes_problem(bytes); !why.empty()) return refuse(why);

	// Tried under a tag of its own first: bytes that do not load never reach the working copy the level is read from.
	std::string stem = fs_paths::utf8_of(fs_paths::path_from_utf8(m_state.level_tag.relative()).stem());
	if (stem.empty()) stem = "level";
	const res::tag probe{ std::string(k_disk_probe_prefix) + std::to_string(++m_probe_serial) + "/" + stem + ".desc" };
	writable->store(probe, bytes);
	std::string probe_error;
	{
		auto probed = resources->require_sync<scn::level_desc>(probe);
		if (!probed.is_ready()) {
			probe_error = first_load_problem(probed);
			if (probe_error.empty()) probe_error = "it does not load as a level";
		} else {
			for (const auto& world : probed->get_worlds()) {
				if (!world.get_sync()) {
					probe_error = "a world of it does not load";
					break;
				}
			}
		}
	}
	writable->erase(probe);
	if (!probe_error.empty()) return refuse(probe_error);

	std::optional<std::vector<std::byte>> old_copy;
	if (const auto raw = writable->fetch_data(m_state.editor_tag)) {
		raw->wait();
		if (raw->is_ready()) old_copy = raw->data;
	}
	// A step after the probe failed: the working copy gets its bytes back; `rebuilt`: the set "level" had taken the new ones.
	const auto restore = [&](const std::string& reason, bool rebuilt) {
		if (old_copy) {
			writable->store(m_state.editor_tag, *old_copy);
			resources->signal_changed(m_state.editor_tag);
			if (rebuilt && !ctx_mgr->load_level(m_state.editor_tag)) {
				egLOG_ERROR("Editor/DiskChange", "level '{}' could not be rebuilt from the editor's copy either", m_state.editor_tag.view());
			}
		}
		return refuse(reason);
	};

	const notify_worlds_replaced notify{ on_worlds_replaced };
	std::string active_name;
	if (const std::string* active = m_state.active_world_name()) active_name = *active;
	// The same in-place path as a change of the game layer: the working copy gets the bytes, the set "level" is rebuilt.
	if (!writable->store(m_state.editor_tag, bytes)) return restore("its bytes could not be put into the editor's copy of the level", false);
	resources->signal_changed(m_state.editor_tag);
	// load_level leaves the set as it was when it refuses.
	if (!ctx_mgr->load_level(m_state.editor_tag)) return restore("the level could not be rebuilt from it", false);
	auto level_res = resources->require_sync<scn::level_desc>(m_state.editor_tag);
	if (!level_res.is_ready()) return restore("the level desc did not load after the rebuild", true);
	const std::size_t migrated = populate_worlds_from_level(level_res);
	m_state.level_guid = level_res->get_guid();
	m_state.level_parent = level_res->get_parent();
	m_state.level_file_version = desc_root_version(bytes);
	m_state.mark_clean();
	m_disk_version = version;
	forget_disk_change();
	if (on_disk_problem) on_disk_problem({});
	if (migrated > 0 && !m_state.edits_locked()) m_state.commit("Migrate override records", commit_mode::state_only);
	// The selection goes with the worlds; the active world is kept by its name when the file still has it (#33 keeps more).
	if (m_state.world_names.empty()) {
		m_world_ctrl.clear_active_world();
	} else {
		const auto found = std::ranges::find(m_state.world_names, active_name);
		const int world = found == m_state.world_names.end() ? 0 : static_cast<int>(found - m_state.world_names.begin());
		m_state.active_world_idx = world;
		m_world_ctrl.select_world(world);
	}
	egLOG_INFO("Editor/DiskChange", "level '{}' took its file as it is on disk now", m_state.level_tag.view());
	return true;
}

std::string edt::level_controller::reload_from_disk()
{
	std::string why;
	if (!m_state.level_tag.is_valid()) {
		why = "the level has no file yet";
	} else if (m_state.edits_locked()) {
		why = "stop Play first";
	} else if (std::optional<std::string> blocked = write_blocker ? write_blocker() : std::nullopt) {
		why = std::move(*blocked);
	} else if (is_detached()) {
		why = "the level is detached (a game layer change or a project migration)";
	} else if (const std::optional<std::vector<std::byte>> bytes = read_level_file(); !bytes) {
		why = std::format("'{}' cannot be read", m_state.level_tag.view());
	} else if (!take_disk_bytes(*bytes, code_version_of(*bytes))) {
		why = "the file does not load as a level: Problems says why";
	}
	if (!why.empty()) egLOG_WARN("Editor/DiskChange", "level not reloaded: {}", why);
	return why;
}

edt::save_result edt::level_controller::overwrite_disk_change()
{
	if (!m_state.level_tag.is_valid()) return save_result::failure("the level has no file yet: use Save Level As");
	if (m_state.edits_locked()) return save_result::failure("stop Play first");
	if (std::optional<std::string> blocked = write_blocker ? write_blocker() : std::nullopt) return save_result::failure(std::move(*blocked));
	const bool flagged = m_state.changed_on_disk();
	if (flagged) {
		// The person decided on the version that was flagged; one that came while they did is looked at first.
		if (const std::optional<std::vector<std::byte>> bytes = read_level_file()) {
			const std::string now = code_version_of(*bytes);
			if (now != m_flagged_version && now != m_disk_version) {
				flag_disk_version(now);
				return save_result::failure("the level file changed on disk again: look at it before you overwrite it");
			}
		}
	}
	if (!write_level_to_disk(std::string(m_state.level_tag.relative()), flagged)) return save_result::failure(m_last_write_error);
	return save_result::ok();
}

std::optional<std::string> edt::level_controller::disk_conflict()
{
	if (!m_state.level_tag.is_valid()) return std::nullopt;
	if (!m_state.changed_on_disk()) {
		// Gone: a save writes it again.
		const std::optional<std::vector<std::byte>> bytes = read_level_file();
		if (!bytes) return std::nullopt;
		const std::string version = code_version_of(*bytes);
		if (version == m_disk_version) return std::nullopt;
		flag_disk_version(version);
	}
	return std::format("the level file '{}' changed on disk: reload it or overwrite it", m_state.level_tag.view());
}

void edt::level_controller::raise_conflict()
{
	if (!m_state.level_tag.is_valid()) return;
	// A file that cannot be read now (another program writes it) is flagged too: Overwrite looks at it again.
	const std::optional<std::vector<std::byte>> bytes = read_level_file();
	m_disk_version = disk_state::unknown_version;
	flag_disk_version(bytes ? code_version_of(*bytes) : m_disk_version);
}

void edt::level_controller::on_play_stopped(bool for_module_reload)
{
	m_play_stop_pending = !for_module_reload;
}

void edt::level_controller::settle_after_play()
{
	if (!m_state.changed_on_disk() || m_state.is_dirty() || m_state.edits_locked() || is_detached()) return;
	if (load_in_progress && load_in_progress()) return;
	const std::optional<std::vector<std::byte>> bytes = read_level_file();
	if (!bytes) return;
	const std::string version = code_version_of(*bytes);
	if (version == m_disk_version) {
		forget_disk_change();
		return;
	}
	// A clean level is no reason for a banner: bytes that do not load leave their row in Problems instead.
	if (!take_disk_bytes(*bytes, version)) forget_disk_change();
}
