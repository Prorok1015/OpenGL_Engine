#include "edt_prefab_document.h"
#include "edt_asset_open_component.h"
#include "edt_instance_material_problems.h"
#include "edt_asset_browser_panel.h"
#include "edt_builtin_asset_kinds.h"
#include "edt_desc_problems.h"
#include "edt_nested_edit_commands.h"
#include "edt_document_creator.h"
#include "edt_editor_layer.h"
#include "edt_level_controller.h"
#include "edt_level_load_component.h"
#include "edt_prefab_variant_creator.h"
#include "edt_scene_document.h"
#include "edt_scene_editor.h"
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/config/cfg_variables.h>
#include <snk/editor/edt_editor_context.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/resource/res_system.h>
#include <imgui.h>
#include <boost/json.hpp>
#include <filesystem>
#include <format>
#include <string>
#include <utility>
#include <vector>

namespace {

	// How many different embedded materials the records of a level may hold (0: none, a negative value is read as 0 with a warning); see
	// instance_material_of. A guard of the editor's own save of a record: a level that is loaded, a `component.set` or a paste of records is not held to it.
	CFG_VAR_DEF_INT(cfg_instance_material_limit, "editor/instance_material_limit", 256);

	std::size_t instance_material_limit()
	{
		const int limit = cfg_instance_material_limit;
		if (limit < 0) egLOG_WARN("editor", "editor/instance_material_limit is {}: a negative value is no limit, use 0", limit);
		return static_cast<std::size_t>(std::max(0, limit));
	}

}

namespace {

// Levels have no suffix of their own: the file says it.
bool is_level_file(const res::resource_system& resources, const res::tag& tag)
{
	const auto raw = resources.fetch_data(tag);
	if (!raw) return false;
	raw->wait();
	return raw->is_ready() && edt::is_level_text(raw->data);
}

// The panel's buttons ask for a reason or nothing: a save that failed halfway is a reason there, whatever it did before.
std::optional<std::string> failure_of(const edt::save_outcome& done)
{
	return done.why.empty() ? std::nullopt : std::optional<std::string>(done.why);
}

}

edt::asset_open_component::asset_open_component(ports from)
	: m_ports(std::move(from)), m_link_follower(m_ports.context.documents())
{
	m_data_documents = std::make_unique<data_document_host>(m_ports.context, m_ports.services, [this] { return desc_layout(); },
		[this](document& open) {
			if (dynamic_cast<const prefab_document*>(&open)) m_ports.show_prefab();
		});
	m_connections.push_back(m_ports.context.events().document_changed.subscribe([this](document_id id, std::uint64_t) { report_chain(id); }));
	m_connections.push_back(m_ports.context.events().document_closed.subscribe([this](document_id id) {
		const auto scope = m_instance_scopes.find(id);
		if (scope == m_instance_scopes.end()) return;
		m_ports.desc_problems.clear(m_ports.context.problems(), scope->second);
		m_instance_scopes.erase(scope);
		m_instance_sites.erase(id);
	}));
	m_material_problems = std::make_unique<instance_material_problem_source>(instance_material_problem_source::ports{
		m_ports.services, m_ports.state, m_ports.context.documents(), m_ports.context.problems(), m_ports.desc_problems, instance_material_limit, [this] { return desc_layout(); } });
	m_data_documents->set_edits_locked([this] { return m_ports.play_active && m_ports.play_active(); });
	m_data_documents->set_instance_write_blocker([this](document_id link) { return instance_write_blocker(link); });
	m_data_documents->set_instance_revert([this](document_id link) { return revert_instance(link); });
	m_data_documents->set_link_namer([this](document_id link) { return node_name_of(link); });
	m_data_documents->set_instance_asset_ports({
		.save_to_asset = [this](document_id link) { return failure_of(save_instance_to_asset(link)); },
		.save_as_new = [this](document_id link, const std::string& folder, const std::string& name, res::tag& created) {
			return failure_of(save_instance_as_new(link, folder, name, created));
		},
		.save_to_asset_blocker = [this](document_id link) { return save_to_asset_blocker(link); },
		.save_as_new_blocker = [this](document_id link) { return save_as_new_blocker(link); },
		.asset_of = [this](document_id link) { return instance_asset_of(link); },
	});
	m_data_documents->set_asset_source(m_ports.asset_catalog);
	m_creator = std::make_shared<document_creator>(document_creator::ports{
		[this] { return m_ports.services.descs(); },
		[this] { return m_ports.services.writable_resources(); },
		[this] { return m_ports.resources.get_resource_layers(); },
		[this] { return m_ports.write_blocker(); },
		[this] { return edt::desc_kind_suffixes(m_ports.context.asset_kinds()); },
		[](std::string_view type) { return edt::initial_document_fields(type); } });
	m_texture_viewers = std::make_unique<texture_viewer_host>(texture_viewer_host::ports{
		.context = m_ports.context,
		.services = m_ports.services,
		.layout = [this] { return desc_layout(); },
		.creator = [this]() -> const document_creator* { return m_creator.get(); },
		.open_texture = [this](const res::tag& tag) { open(tag, false); } });
	m_data_documents->set_picture_texture([this](const res::tag& picture) { return m_texture_viewers->texture_of_picture(picture); });
}

edt::asset_open_component::~asset_open_component() = default;

void edt::asset_open_component::install(std::vector<registration>& out)
{
	asset_kind_hooks asset_hooks;
	asset_hooks.open_prefab = m_ports.open_prefab;
	asset_hooks.desc_layout = [this] { return desc_layout(); };
	asset_hooks.edits_locked = m_ports.play_active;
	asset_hooks.add_desc_to_scene = [this](const res::tag& tag) { add_to_scene(tag); };
	asset_hooks.open_desc = [this](const res::tag& tag) { m_open_refused = !m_data_documents->open(tag, m_open_quiet); };
	asset_hooks.open_texture = [this](const res::tag& tag) { open_texture(tag); };
	asset_hooks.open_picture = [this](const res::tag& tag) { m_texture_viewers->open_picture(tag); };
	asset_hooks.open_sound = m_ports.open_sound_file;
	for (auto& kind : register_builtin_asset_kinds(m_ports.context.asset_kinds(), std::move(asset_hooks))) out.push_back(std::move(kind));
	register_nested_edit_commands(m_ports.context.actions().commands(),
		nested_edit_ports{ .documents = m_ports.context.documents(),
			.open_asset = [this](const res::tag& tag) { return open_for_agent(tag); },
			.lock_reason = [this] { return m_ports.play_active() ? std::string{ "Play is running: stop it to open documents" } : std::string{}; },
			.log_filter = m_ports.agent_filter,
			.open_instance = [this](document_id parent, const std::string& anchor, const res::tag& source, std::string& why) {
				return open_instance_for_agent(parent, anchor, source, why);
			},
			.instance_save_refusal = [this](document_id link) { return instance_save_refusal(link); },
			.save_to_asset_blocker = [this](document_id link) { return save_to_asset_blocker(link); },
			.save_as_new_blocker = [this](document_id link) { return save_as_new_blocker(link); },
			.save_to_asset = [this](document_id link) { return save_instance_to_asset(link); },
			.save_as_new = [this](document_id link, const std::string& folder, const std::string& name, res::tag& created) {
				return save_instance_as_new(link, folder, name, created);
			},
			.new_name_problem = [this](const std::string& folder, const std::string& name) { return m_creator->check(folder, "material_desc", name); },
			.new_file_of = [this](const std::string& folder, const std::string& name) {
				return (folder.empty() ? std::string{} : folder + "/") + m_creator->file_name_of("material_desc", name);
			},
			.instance_fields = [this](document_id link) { return instance_own_fields(link); },
			.instance_asset = [this](document_id link) { return instance_asset_of(link); },
			.asset_users = m_ports.asset_users },
		out);
	m_ports.layer.register_implicit("edt/link_follower", [this, alive = std::weak_ptr<int>(m_alive)] {
		if (alive.lock()) {
			m_link_follower.tick();
			m_material_problems->tick();
		}
		return true;
	});
	m_ports.browser.set_document_creator(m_creator, [this](const res::tag& tag) { open(tag, false); });
	m_ports.browser.set_on_file_double_clicked([this](const std::filesystem::path& res_rel) {
		open_from_browser(res::tag::make(fs_paths::generic_utf8_of(res_rel)));
	});
	// A material opens in the material window (#1196); this is the way to its generic data window.
	m_ports.browser.set_open_as_data([this](const res::tag& tag) { return m_data_documents->has_own_window(tag); },
		[this](const res::tag& tag) { m_data_documents->open(tag, false, data_window_kind::generic); });
	document_creator::ports names{
		[this] { return m_ports.services.descs(); },
		[this] { return m_ports.services.writable_resources(); },
		[this] { return m_ports.resources.get_resource_layers(); },
		[this] { return m_ports.write_blocker(); } };
	m_ports.browser.set_variant_creator(std::make_shared<prefab_variant_creator>(std::move(names), [this](const res::tag& tag) {
			desc::desc_system* descs = m_ports.services.descs();
			res::resource_system* resources = m_ports.services.resources();
			return descs && resources ? open_level_claim(*resources, *descs, desc_layout(), tag) : std::string{};
		}),
		[this](const res::tag& tag) { m_ports.open_prefab(tag); });
}

edt::open_outcome edt::asset_open_component::open_for_agent(const res::tag& tag)
{
	const asset_kind_desc* kind = m_ports.context.asset_kinds().kind_for_open(tag.relative());
	const std::string_view kind_id = kind ? std::string_view{ kind->id } : std::string_view{};
	const std::string lock = m_ports.play_active() ? std::string{ "Play is running: stop it to open documents" } : std::string{};
	const bool lower_layer = kind_id == "texture_2d_desc" && m_texture_viewers->is_lower_layer_desc(tag);
	const open_decision decision = decide_agent_open(tag, kind_id, m_ports.resources.exists(tag), lock, lower_layer);
	switch (decision.status) {
	case open_status::not_found: return { open_outcome::code::not_found, decision.why };
	case open_status::not_openable: return { open_outcome::code::not_openable, decision.why };
	case open_status::locked: return { open_outcome::code::locked, decision.why };
	case open_status::open_it: break;
	}
	const auto through = [&tag](const std::function<open_outcome(const res::tag&)>& open) {
		if (open) return open(tag);
		return open_outcome{ open_outcome::code::not_openable, "this editor opens no such document for an agent" };
	};
	switch (decision.route) {
	case agent_open_route::prefab: return through(m_ports.open_prefab_quietly);
	case agent_open_route::mesh: return through(m_ports.open_mesh_quietly);
	case agent_open_route::shader_source: return through(m_ports.open_shader_source_quietly);
	case agent_open_route::data: break;
	}
	m_data_documents->open(tag, true);
	if (!m_ports.context.documents().find_by_source(tag)) {
		return { open_outcome::code::failed, "the file did not open as a data document (see the log)" };
	}
	return { open_outcome::code::opened, {} };
}

std::optional<edt::document_id> edt::asset_open_component::open_instance_material(instance_material_site site, bool quiet, std::string& why,
	const res::tag* expected_parent)
{
	if (site.world.empty()) {
		const scn::world_desc* active = m_ports.state.active_world_desc();
		if (!active) {
			why = "the level has no active world";
			return std::nullopt;
		}
		site.world = m_ports.state.world_names[static_cast<std::size_t>(m_ports.state.active_world_idx)];
	}
	return open_instance_over(level_owner(m_ports.state), m_ports.state.id(), std::move(site), quiet, why, expected_parent);
}

std::optional<edt::document_id> edt::asset_open_component::open_prefab_instance_material(document_id prefab_id, instance_material_site site, bool quiet,
	std::string& why)
{
	auto* prefab = dynamic_cast<prefab_document*>(m_ports.context.documents().find(prefab_id));
	if (!prefab) {
		why = "the prefab is not open";
		return std::nullopt;
	}
	site.world.clear();
	site.prefab = std::string(prefab->source_tag().view());
	return open_instance_over(prefab_owner(m_ports.context.documents(), prefab_id), prefab_id, std::move(site), quiet, why);
}

std::optional<edt::document_id> edt::asset_open_component::open_instance_over(instance_material_owner owner, document_id parent, instance_material_site site,
	bool quiet, std::string& why, const res::tag* expected_parent)
{
	instance_material_value material = instance_material_of(std::move(owner), m_ports.services, site,
		instance_material_limit);
	if (!material.error.empty()) {
		why = std::move(material.error);
		return std::nullopt;
	}
	if (expected_parent) {
		if (std::optional<std::string> mismatch = instance_parent_mismatch(material.value.value, *expected_parent)) {
			why = std::move(*mismatch);
			return std::nullopt;
		}
	}
	// An orphan's edits have nowhere to go: whatever saves it (Save All, the close question) is refused by its sink.
	// This guard is the instance material's own: another kind of instance link needs one in its sink.
	auto opened_as = std::make_shared<document_id>(0);
	material.value.sink = [&documents = m_ports.context.documents(), opened_as, sink = std::move(material.value.sink)](
		const boost::json::object& previous, const boost::json::object& canonical) {
		if (*opened_as != 0 && documents.link_kind_of(*opened_as) == link_kind::orphan) {
			return save_result::failure("the instance this material belonged to is gone: Discard the window");
		}
		return sink(previous, canonical);
	};
	const std::optional<document_id> link = m_data_documents->open_instance(std::move(material.value), parent,
		instance_material_anchor(site), quiet, why);
	if (link && *opened_as == 0) *opened_as = *link;
	if (link && !m_instance_scopes.contains(*link)) {
		m_instance_scopes.emplace(*link, "instance " + instance_material_anchor(site));
		m_instance_sites.emplace(*link, site);
	}
	if (link) report_chain(*link);
	if (link && !m_link_follower.following(*link)) {
		// A clean window takes the record again when its parent changes it (a level undo, component.set, a prefab's undo); one with edits keeps them and its
		// save is refused until the person reloads it (the record is not what the window read).
		m_link_follower.follow(*link, [this, site, parent](document_id id) {
			const instance_material_owner owner = parent == m_ports.state.id() ? level_owner(m_ports.state) : prefab_owner(m_ports.context.documents(), parent);
			follow_instance_material(m_ports.context.documents(), owner, site, id, parent);
		});
	}
	return link;
}

std::optional<edt::save_refusal> edt::asset_open_component::instance_save_refusal(document_id link) const
{
	return instance_save_refusal_of(m_ports.state, m_ports.context.documents(), link);
}

std::vector<std::string> edt::asset_open_component::instance_own_fields(document_id link) const
{
	std::vector<std::string> names;
	if (const data_document* window = instance_window(link)) {
		for (const auto& entry : window->own()) {
			const std::string_view key(entry.key().data(), entry.key().size());
			if (!key.starts_with("__")) names.emplace_back(key);
		}
	}
	return names;
}

std::optional<edt::document_id> edt::asset_open_component::open_instance_for_agent(document_id parent, const std::string& anchor,
	const res::tag& source, std::string& why)
{
	if (parent != m_ports.state.id()) {
		why = dynamic_cast<prefab_document*>(m_ports.context.documents().find(parent)) ? std::string{ k_agent_under_prefab_text }
			: std::string{ "only the document of the open level has an instance to open: `context.parent` is another document" };
		return std::nullopt;
	}
	std::optional<instance_material_site> site = parse_instance_material_anchor(anchor);
	if (!site) {
		why = "`context.anchor` names no material of an instance; it reads `world:<name>/node:<ids>[/<target ids>]/<component>/material`";
		return std::nullopt;
	}
	return open_instance_material(std::move(*site), true, why, &source);
}

void edt::asset_open_component::report_chain(document_id link)
{
	const auto scope = m_instance_scopes.find(link);
	if (scope == m_instance_scopes.end()) return;
	const auto* window = dynamic_cast<const data_document*>(m_ports.context.documents().find(link));
	// The row leads to the file the record lives in: the level's, or the prefab's.
	const auto site = m_instance_sites.find(link);
	const res::tag record_file = site != m_instance_sites.end() && !site->second.prefab.empty() ? res::tag{ site->second.prefab } : m_ports.state.level_tag;
	m_ports.desc_problems.report(m_ports.context.problems(), scope->second,
		window ? instance_chain_rows(*window, record_file) : std::vector<res::diagnostic>{});
}

std::optional<std::string> edt::asset_open_component::revert_instance(document_id link)
{
	auto* window = dynamic_cast<data_document*>(m_ports.context.documents().find(link));
	if (!window || !window->embedded() || !owner_of(link)) {
		return std::string{ "not a link of an instance value" };
	}
	if (const open_result reread = window->reload(); !reread.opened) {
		egLOG_WARN("editor", "'{}' was not reverted: {}", window->title(), reread.error);
		return reread.error;
	}
	return std::nullopt;
}

std::optional<std::string> edt::asset_open_component::instance_write_blocker(document_id link) const
{
	const auto* window = dynamic_cast<const data_document*>(m_ports.context.documents().find(link));
	const std::optional<instance_material_owner> owner = window && window->embedded() ? owner_of(link) : std::nullopt;
	if (!owner) {
		return std::string{ "not a link of an instance value" };
	}
	return edt::instance_write_blocker(owner->locked(), *window);
}

std::optional<edt::instance_material_owner> edt::asset_open_component::owner_of(document_id link) const
{
	const document_id parent = m_ports.context.documents().link_parent(link);
	if (parent == m_ports.state.id()) {
		return level_owner(m_ports.state);
	}
	if (dynamic_cast<prefab_document*>(m_ports.context.documents().find(parent))) {
		return prefab_owner(m_ports.context.documents(), parent);
	}
	return std::nullopt;
}

std::optional<std::string> edt::asset_open_component::node_name_of(document_id link) const
{
	document_manager& documents = m_ports.context.documents();
	if (!documents.has_link(link) || documents.link_kind_of(link) != link_kind::instance) return std::nullopt;
	// Asked every frame by the tabs and the crumbs: read again only when the links or the parent changed (a rename is a new generation).
	const document* parent = documents.find(documents.link_parent(link));
	const std::uint64_t revision = (documents.links_revision() * 0x100000001b3ull) ^ (parent ? parent->generation() + 1 : 0);
	if (const auto cached = m_node_names.find(link); cached != m_node_names.end() && cached->second.first == revision) {
		return cached->second.second;
	}
	// The site kept at open covers a prefab parent too; the parser reads `world:` anchors only.
	const auto kept = m_instance_sites.find(link);
	const std::optional<instance_material_site> site =
		kept != m_instance_sites.end() ? std::optional{ kept->second } : parse_instance_material_anchor(documents.link_anchor(link));
	const std::optional<instance_material_owner> owner = site ? owner_of(link) : std::nullopt;
	const scn::prefab_desc::prefab_node* node = owner && owner->node ? owner->node(*site) : nullptr;
	std::optional<std::string> name;
	if (node && !node->name.empty()) {
		// ImGui ends a label's text at "##": a node named so would cut the window title and the tab.
		std::string shown = node->name;
		for (std::size_t at = shown.find("##"); at != std::string::npos; at = shown.find("##", at + 2)) shown.replace(at, 2, "# ");
		name = std::move(shown);
	}
	if (m_node_names.size() > 256) m_node_names.clear();
	m_node_names.insert_or_assign(link, std::pair{ revision, name });
	return name;
}

edt::data_document* edt::asset_open_component::instance_window(document_id link) const
{
	auto* window = dynamic_cast<data_document*>(m_ports.context.documents().find(link));
	if (!window || !window->embedded() || !m_instance_sites.contains(link) || !owner_of(link)) {
		return nullptr;
	}
	return window;
}

edt::instance_material_save_ports edt::asset_open_component::save_ports(document_id link) const
{
	return instance_material_save_ports{ *owner_of(link), m_ports.services,
		desc_layout(),
		[this](const res::tag& tag) -> const document* { return m_ports.context.documents().find_by_source(tag); },
		m_save_fail_step };
}

std::optional<res::tag> edt::asset_open_component::instance_asset_of(document_id link) const
{
	const data_document* window = instance_window(link);
	return window ? edt::instance_asset_of(*window) : std::nullopt;
}

std::optional<std::string> edt::asset_open_component::save_to_asset_blocker(document_id link) const
{
	const data_document* window = instance_window(link);
	if (!window) {
		return std::string{ "not a link of an instance value" };
	}
	return edt::save_to_asset_blocker(save_ports(link), *window);
}

std::optional<std::string> edt::asset_open_component::save_as_new_blocker(document_id link) const
{
	const data_document* window = instance_window(link);
	if (!window) {
		return std::string{ "not a link of an instance value" };
	}
	const instance_material_site& site = m_instance_sites.at(link);
	const bool orphan = !instance_node_exists(*owner_of(link), site);
	return edt::save_as_new_blocker(save_ports(link), *m_creator, *window, orphan ? nullptr : &site);
}

edt::save_outcome edt::asset_open_component::save_instance_to_asset(document_id link)
{
	data_document* window = instance_window(link);
	if (!window) {
		return { "not a link of an instance value" };
	}
	save_progress progress;
	if (std::optional<std::string> why = edt::save_to_asset(save_ports(link), *window, m_instance_sites.at(link), &progress)) {
		return { std::move(*why), progress.file_written, progress.node_changed };
	}
	if (const open_result reread = window->reload(); !reread.opened) {
		return { std::format("saved, but the window could not read the record again: {}", reread.error), true, true };
	}
	report_chain(link);
	return { {}, true, true };
}

edt::save_outcome edt::asset_open_component::save_instance_as_new(document_id link, const std::string& folder, const std::string& name,
	res::tag& created)
{
	data_document* window = instance_window(link);
	if (!window) {
		return { "not a link of an instance value" };
	}
	const instance_material_site& site = m_instance_sites.at(link);
	const bool orphan = !instance_node_exists(*owner_of(link), site);
	save_progress progress;
	if (std::optional<std::string> why = edt::save_as_new(save_ports(link), *m_creator, *window, orphan ? nullptr : &site, folder, name, created, &progress)) {
		return { std::move(*why), progress.file_written, progress.node_changed };
	}
	if (!orphan) {
		if (const open_result reread = window->reload(); !reread.opened) {
			return { std::format("saved, but the window could not read the record again: {}", reread.error), true, true };
		}
		report_chain(link);
	}
	return { {}, true, true };
}

bool edt::asset_open_component::open(const res::tag& tag, bool quiet)
{
	m_open_quiet = quiet;
	m_open_refused = false;
	const bool opened_by_kind = m_ports.context.asset_kinds().open(m_ports.context, tag);
	m_open_quiet = false;
	if (opened_by_kind) return !m_open_refused;
	if (!tag.relative().ends_with(".desc")) return false;
	return m_data_documents->open(tag, quiet);
}

void edt::asset_open_component::open_from_browser(const res::tag& tag)
{
	const bool may_be_level = tag.relative().ends_with(".desc") && !m_ports.context.asset_kinds().kind_for_open(tag.relative());
	if (may_be_level && m_ports.open_level && is_level_file(m_ports.resources, tag)) {
		m_ports.open_level(tag);
		return;
	}
	open(tag, false);
}

void edt::asset_open_component::open_texture(const res::tag& tag)
{
	// An engine or package texture is no data document of the project: it is shown, not refused with a message.
	if (m_texture_viewers->is_lower_layer_desc(tag)) {
		m_texture_viewers->open_desc(tag);
		return;
	}
	m_data_documents->open(tag, m_open_quiet);
}

void edt::asset_open_component::release_previews()
{
	m_data_documents->release_previews();
	m_texture_viewers->release_previews();
}

void edt::asset_open_component::rebuild_previews()
{
	m_data_documents->rebuild_previews();
	m_texture_viewers->rebuild_previews();
}

void edt::asset_open_component::shutdown_windows()
{
	m_texture_viewers->shutdown();
	m_data_documents->shutdown();
}

edt::desc_file_layout edt::asset_open_component::desc_layout() const
{
	desc_file_layout layout;
	layout.top_layer = [this] { return m_ports.resources.get_resources_path(); };
	layout.layers = [this] { return m_ports.resources.get_resource_layers(); };
	layout.engine_base = [] { return res::resource_system::configured_engine_base(); };
	layout.open_level_files = [this] {
		std::vector<std::string> open;
		for (const res::tag* tag : { &m_ports.state.level_tag, &m_ports.state.editor_tag }) {
			if (!tag->view().empty()) open.emplace_back(tag->relative());
		}
		return open;
	};
	layout.write_blocker = m_ports.write_blocker;
	layout.asset_index_wait = m_ports.asset_index_wait;
	return layout;
}

void edt::asset_open_component::add_to_scene(const res::tag& tag, std::string_view name)
{
	if (m_ports.refused_during_play("Stop Play to add an asset to the scene.")) return;
	const std::string stem = fs_paths::utf8_of(fs_paths::path_from_utf8(tag.relative()).stem());
	const std::string wanted = !name.empty() ? std::string(name) : stem.empty() ? "Asset" : stem;
	start_pending(tag, m_ports.scene.make_unique_key(wanted), "edt/drop_loading");
}

void edt::asset_open_component::add_exported_to_scene(const res::tag& tag)
{
	if (m_ports.refused_during_play("The asset is exported; stop Play to add it to the scene.")) return;
	const std::string name = std::string(tag.pure_name());
	start_pending(tag, m_ports.scene.make_unique_key(name.empty() ? "ImportedModel" : name), "edt/export_add");
}

void edt::asset_open_component::start_pending(const res::tag& tag, std::string key, std::string_view implicit_id)
{
	m_pending_handle = m_ports.services.resources()->require<desc::desc_base>(tag);
	m_pending_tag = tag;
	m_pending_key = std::move(key);
	m_ports.layer.register_implicit(implicit_id, [this] { return poll_pending(); });
}

void edt::asset_open_component::drop_pending()
{
	m_pending_handle = {};
	m_ports.desc_problems.clear(m_ports.context.problems(), "drop");
}

bool edt::asset_open_component::poll_pending()
{
	// Dropped when the game layer changed under the load.
	if (!m_pending_handle.is_valid()) return false;
	if (m_pending_handle.has_error()) {
		egLOG_ERROR("Editor/Drop", "Failed to load desc '{}'", m_pending_tag.view());
		m_ports.desc_problems.report(m_ports.context.problems(), "drop", diagnostics_of(m_pending_handle));
		m_pending_handle = {};
		return false;
	}

	if (!m_pending_handle.is_ready()) {
		ImGui::OpenPopup("Loading Asset##edt_drop");
		if (ImGui::BeginPopupModal("Loading Asset##edt_drop", nullptr,
			ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoScrollbar))
		{
			if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
				ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
				m_pending_handle = {};
				ImGui::CloseCurrentPopup();
				ImGui::EndPopup();
				return false;
			}
			ImGui::Text("Loading '%s'...", m_pending_key.c_str());
			ImGui::EndPopup();
		}
		return true;
	}

	ImGui::OpenPopup("Loading Asset##edt_drop");
	if (ImGui::BeginPopupModal("Loading Asset##edt_drop", nullptr,
		ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoScrollbar))
	{
		ImGui::CloseCurrentPopup();
		ImGui::EndPopup();
	}

	m_ports.desc_problems.report(m_ports.context.problems(), "drop", diagnostics_of(m_pending_handle));
	m_ports.level_ctrl.add_desc_to_scene(m_pending_handle, m_pending_key);
	m_pending_handle = {};
	return false;
}
