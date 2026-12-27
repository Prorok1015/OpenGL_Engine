#include "edt_data_document_host.h"
#include "edt_imported_clip.h"
#include "edt_render_pipeline_problems.h"
#include "edt_breadcrumbs.h"
#include "edt_data_document.h"
#include "edt_data_document_panel.h"
#include "edt_link_close.h"
#include "edt_source_key.h"
#include "edt_material_window_panel.h"
#include "edt_texture_window_panel.h"
#include "edt_font_window_panel.h"
#include "edt_timeline_window_panel.h"
#include "../audio/edt_sound_window_panel.h"
#include "edt_timeline_node_preview.h"
#include "edt_pipeline_window_panel.h"
#include <snk/desc/desc_node_id.h>
#include <snk/render/rnd_render_system.h>
#include <snk/common/logger/engine_log.h>
#include <snk/editor/edt_action_registry.h>
#include <snk/editor/edt_dialog_service.h>
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_editor_context.h>
#include <snk/editor/edt_panel_registry.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/render/rnd_material_desc.h>
#include <boost/json/parse.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <format>
#include <initializer_list>
#include <optional>
#include <string>

edt::data_document_host::data_document_host(editor_context& context, editor_services& services,
	std::function<desc_file_layout()> layout, std::function<void(document&)> focus_other)
	: m_context(context)
	, m_services(services)
	, m_layout(std::move(layout))
	, m_focus_other(std::move(focus_other))
	, m_live_pipelines(live_pipeline_ports())
{
	m_timeline_preview = std::make_unique<timeline_node_preview>(m_services, [this] { return m_edits_locked && m_edits_locked(); });
	m_closed = m_context.events().document_closed.subscribe([this](document_id id) {
		const auto found = m_windows.find(id);
		const res::tag source = found != m_windows.end() ? found->second.data->source() : res::tag{};
		m_live_pipelines.forget(id);
		m_timeline_preview->stop(id);
		m_windows.erase(id);
		m_asset_questions.erase(id);
		m_waiting_count.erase(id);
		// Its unsaved edits are no longer what the documents below it show: they read its file again.
		if (!source.view().empty()) refresh_children_of({ source });
	});
}

void edt::data_document_host::follow_parents()
{
	std::vector<res::tag> changed;
	for (auto& [id, open] : m_windows) {
		// An edit moves the generation without an announcement: it is seen here, once a frame.
		if (open.data->source().view().empty() || open.data->generation() == open.seen_generation) continue;
		open.seen_generation = open.data->generation();
		changed.push_back(open.data->source());
	}
	if (!changed.empty()) refresh_children_of(changed);
}

const boost::json::object* edt::data_document_host::open_parent(const res::tag& file) const
{
	const document* open = m_context.documents().find_by_source(file);
	if (!open) return nullptr;
	const auto found = m_windows.find(open->id());
	if (found == m_windows.end() || !found->second.data->is_dirty()) return nullptr;
	return &found->second.data->own();
}

void edt::data_document_host::refresh_children_of(const std::vector<res::tag>& parents)
{
	std::set<std::string> keys;
	for (const res::tag& parent : parents) keys.insert(source_key(parent));
	const auto names_one = [&keys](const std::vector<res::tag>& files) {
		return std::ranges::any_of(files, [&keys](const res::tag& file) { return keys.contains(source_key(file)); });
	};
	std::vector<data_document*> children;
	for (const auto& [id, open] : m_windows) {
		if (names_one(open.data->parents()) || names_one(open.data->shown_parents())) children.push_back(open.data);
	}
	// A refresh announces a change, which may reach this again for the child's own children: the list is taken first,
	// and each child is read once however many of its parents changed.
	for (data_document* child : children) child->refresh_parents();
}

edt::data_document_host::~data_document_host()
{
	shutdown();
}

void edt::data_document_host::shutdown()
{
	m_closed.disconnect();
	m_live_pipelines.clear();
	m_windows.clear();
}

bool edt::data_document_host::reveal(const res::tag& tag, std::string pointer)
{
	for (auto& [id, shown] : m_windows) {
		if (shown.data->source() == tag) {
			shown.panel->reveal(std::move(pointer));
			return true;
		}
	}
	return false;
}

void edt::data_document_host::clear_reveals()
{
	for (auto& [id, shown] : m_windows) shown.panel->clear_reveal();
}

void edt::data_document_host::focus(document& open)
{
	m_context.documents().set_active(open.id());
	if (const auto found = m_windows.find(open.id()); found != m_windows.end()) {
		found->second.panel->set_open(true);
		found->second.panel->request_focus();
		return;
	}
	if (m_focus_other) m_focus_other(open);
}

void edt::data_document_host::show_link(document_id id)
{
	if (document* open = m_context.documents().find(id)) focus(*open);
}

void edt::data_document_host::commit_pending_except(std::string_view focused_window)
{
	for (auto& entry : m_windows) {
		if (entry.second.panel->get_title() != focused_window) entry.second.data->commit_pending();
	}
}

void edt::data_document_host::follow_focus()
{
	const ImGuiContext* imgui = ImGui::GetCurrentContext();
	if (imgui == nullptr) return;
	const ImGuiWindow* focused = imgui->NavWindow != nullptr ? imgui->NavWindow->RootWindow : nullptr;
	const unsigned int id = focused != nullptr ? focused->ID : 0u;
	if (id == m_focused_window) return;
	m_focused_window = id;
	if (focused == nullptr) return;

	// An edit in the middle of a drag is recorded before another window takes over: it must not be folded into an edit made there.
	const std::string_view name = focused->Name;
	commit_pending_except(name);

	// The main menu bar lives in a window of the dockspace host: a click on a menu moves the focus there, and closing the menu
	// leaves it there. None of these is a window the person works in, so the document they came from stays active.
	constexpr ImGuiWindowFlags service = ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_Popup | ImGuiWindowFlags_Tooltip
		| ImGuiWindowFlags_ChildMenu | ImGuiWindowFlags_Modal;
	if ((focused->Flags & service) != 0 || name.starts_with("##")) return;

	document_manager& manager = m_context.documents();
	const auto data_window = std::find_if(m_windows.begin(), m_windows.end(),
		[name](const auto& entry) { return entry.second.panel->get_title() == name; });
	if (data_window != m_windows.end()) {
		manager.set_active(data_window->first);
		return;
	}
	const std::vector<panel_info> panels = m_context.panels().panels();
	// A window whose text changes keeps its ImGui id after "###" (the prefab editor shows its document and its [*] in the title).
	const std::string_view stable_id = name.rfind("###") != std::string_view::npos ? name.substr(name.rfind("###") + 3) : std::string_view{};
	const auto taken = std::find_if(panels.begin(), panels.end(),
		[name, stable_id](const panel_info& panel) { return panel.title == name || (!stable_id.empty() && panel.id == stable_id); });
	if (taken != panels.end() && taken->id == "prefab_editor") {
		const document_id shown = m_shown_prefab ? m_shown_prefab() : document_id{};
		if (shown != document_id{}) {
			manager.set_active(shown);
			return;
		}
	}
	if (taken != panels.end() && taken->id == "mesh_editor" && m_shown_mesh) {
		if (const document_id shown = m_shown_mesh(); shown != document_id{}) {
			manager.set_active(shown);
			return;
		}
	}
	if (taken != panels.end() && taken->id == "shader_editor" && m_shown_shader_source) {
		if (const document_id shown = m_shown_shader_source(); shown != document_id{}) {
			manager.set_active(shown);
			return;
		}
	}
	manager.set_active(manager.scene().id());
}

namespace {

constexpr std::string_view k_texture_type = "texture_2d_desc";
constexpr std::string_view k_font_type = "font_desc";
constexpr std::string_view k_pipeline_type = "pipeline_desc";
constexpr std::string_view k_timeline_type = "timeline_desc";
constexpr std::string_view k_sound_type = "sound_desc";
// The problems of the open pipeline windows (the renderer's own rows of a pipeline file are another source).
constexpr const char* k_pipeline_problem_source = "render.pipeline";

// Why an orphan's edits cannot be saved (#1404); empty for any other document.
std::string orphan_note(edt::orphan_reason reason)
{
	switch (reason) {
	case edt::orphan_reason::anchor_gone:
		return "The instance this window edited is gone: its edits cannot be saved (Discard drops them).";
	case edt::orphan_reason::parent_closed:
		return "The document this window was opened from was closed: its edits cannot be saved (Discard drops them).";
	case edt::orphan_reason::none: break;
	}
	return {};
}

bool has_window_of_its_own(std::string_view type)
{
	return type == rnd::material_desc::__type || type == k_texture_type || type == k_font_type || type == k_timeline_type
		|| type == k_sound_type;
}

edt::preview_stage* stage_of(edt::data_document_panel& panel)
{
	if (auto* material = dynamic_cast<edt::material_window_panel*>(&panel)) return &material->stage();
	if (auto* texture = dynamic_cast<edt::texture_window_panel*>(&panel)) return &texture->stage();
	if (auto* font = dynamic_cast<edt::font_window_panel*>(&panel)) return &font->stage();
	return nullptr;
}

}

bool edt::data_document_host::has_own_window(const res::tag& tag) const
{
	res::resource_system* resources = m_services.resources();
	const desc::desc_system* descs = m_services.descs();
	if (!resources || !descs) return false;
	const desc_file_read read = read_desc_file(*resources, *descs, m_layout(), tag);
	if (!read.error.empty()) return false;
	boost::system::error_code ec;
	const std::string_view text(reinterpret_cast<const char*>(read.bytes.data()), read.bytes.size());
	const boost::json::value parsed = boost::json::parse(text, ec);
	if (ec || !parsed.is_object()) return false;
	const boost::json::value* type = parsed.as_object().if_contains("__type");
	return type && type->is_string() && has_window_of_its_own(std::string_view(type->as_string()));
}

bool edt::data_document_host::open(const res::tag& tag, bool quiet, data_window_kind kind)
{
	document_manager& documents = m_context.documents();
	if (document* open = documents.find_by_source(tag)) {
		focus(*open);
		return true;
	}
	auto created = std::make_unique<data_document>(m_services, m_layout());
	created->set_open_parents([this](const res::tag& file) { return open_parent(file); });
	if (const open_result opened = created->open(tag); !opened.opened) {
		if (quiet) {
			egLOG_INFO("editor", "'{}' is not opened as a data document: {}", tag.view(), opened.error);
			return !opened.unsuitable;
		}
		// Nothing is wrong with such a file: said, not warned about.
		if (opened.unsuitable) {
			m_context.dialogs().message(message_level::info, std::format("'{}' is not edited here: {}", tag.view(), opened.error));
			return true;
		}
		egLOG_WARN("editor", "{}", opened.error);
		m_context.dialogs().message(message_level::warning, std::format("'{}' cannot be opened as a data document:\n{}", tag.view(), opened.error));
		return true;
	}
	data_document& data = *created;
	const document_id id = documents.adopt(std::move(created)).id();
	if (!quiet) documents.set_active(id);
	documents.link_asset(id);
	attach_window(id, data, quiet, kind);
	return true;
}

std::optional<edt::document_id> edt::data_document_host::open_instance(data_document::embedded_value value, document_id parent,
	std::string_view anchor, bool quiet, std::string& why)
{
	document_manager& documents = m_context.documents();
	if (const std::optional<document_id> existing = documents.find_link(parent, anchor)) {
		if (document* open = documents.find(*existing)) focus(*open);
		return existing;
	}
	auto created = std::make_unique<data_document>(m_services, m_layout());
	created->set_open_parents([this](const res::tag& file) { return open_parent(file); });
	data_document& data = *created;
	if (const open_result opened = created->open_embedded(std::move(value)); !opened.opened) {
		why = opened.error;
		return std::nullopt;
	}
	const document_id id = documents.open_instance(std::move(created), parent, anchor);
	if (id == 0) {
		why = "the parent is not open";
		return std::nullopt;
	}
	if (!quiet) documents.set_active(id);
	attach_window(id, data, quiet, data_window_kind::by_type);
	return id;
}

void edt::data_document_host::publish_pipeline_rows(const res::tag& file, std::vector<problem> rows)
{
	const std::string key(file.view());
	if (rows.empty()) {
		m_pipeline_rows.erase(key);
	} else {
		m_pipeline_rows[key] = std::move(rows);
	}
	refresh_pipeline_problems();
}

edt::pipeline_live_publisher::ports edt::data_document_host::live_pipeline_ports()
{
	return {
		.write = [this](const res::tag& copy, const std::vector<std::byte>& bytes) {
			res::resource_system* writer = m_services.writable_resources();
			if (!writer || !writer->store(copy, bytes)) return false;
			writer->signal_changed(copy);
			return true;
		},
		.erase = [this](const res::tag& copy) {
			if (res::resource_system* writer = m_services.writable_resources()) writer->erase(copy);
		},
		.set_live = [this](const res::tag& file, const res::tag& copy) { m_context.render().set_live_pipeline(file, copy); },
		.clear_live = [this](const res::tag& file) { m_context.render().clear_live_pipeline(file); },
		.building = [this](const res::tag& file) { return m_context.render().live_pipeline_building(file); },
	};
}

void edt::data_document_host::follow_live_pipeline(document_id id, const data_document& data)
{
	m_live_pipelines.follow(id, data.source(), data.generation(), data.is_dirty(), [this, &data]() -> std::optional<std::vector<std::byte>> {
		desc::desc_system* descs = m_services.descs();
		return descs ? live_pipeline_bytes(data, *descs) : std::nullopt;
	});
}

void edt::data_document_host::append_live_pipeline_rows(std::vector<problem>& rows) const
{
	// A row is one code at one pointer, which its message starts with.
	const auto place = [](const problem& row) { return row.file + '\n' + row.code + '\n' + row.message.substr(0, row.message.find(": ")); };
	m_live_pipelines.for_each_file([&](const res::tag& file) {
		// The copy of a saved file is that file: the renderer's own rows of it are shown already.
		const document* open = m_context.documents().find_by_source(file);
		if (!open || !open->is_dirty()) return;
		for (problem& row : pipeline_problem_publisher::to_problems(m_context.render().live_pipeline_problems(file))) {
			if (std::ranges::none_of(rows, [&](const problem& told) { return place(told) == place(row); })) {
				rows.push_back(std::move(row));
			}
		}
	});
}

void edt::data_document_host::refresh_pipeline_problems()
{
	std::vector<problem> all;
	std::string signature;
	for (const auto& [name, items] : m_pipeline_rows) {
		const res::tag file{ name };
		const document* open = m_context.documents().find_by_source(file);
		if ((!open || !open->is_dirty()) && m_context.render().draws_pipeline(file)) {
			continue;
		}
		for (const problem& row : items) {
			signature += row.file + '\n' + row.code + '\n' + row.message + '\n';
		}
		all.insert(all.end(), items.begin(), items.end());
	}
	const std::size_t from_windows = all.size();
	append_live_pipeline_rows(all);
	for (std::size_t i = from_windows; i < all.size(); ++i) {
		signature += all[i].file + '\n' + all[i].code + '\n' + all[i].message + '\n';
	}
	if (signature == m_published_pipeline_rows) {
		return;
	}
	m_published_pipeline_rows = std::move(signature);
	if (all.empty()) {
		m_context.problems().clear(k_pipeline_problem_source);
	} else {
		m_context.problems().set(k_pipeline_problem_source, std::move(all));
	}
}

void edt::data_document_host::attach_window(document_id id, data_document& data, bool quiet, data_window_kind kind)
{
	document_manager& documents = m_context.documents();
	std::shared_ptr<data_document_panel> panel;
	const preview_view view{ .render = &m_context.render(), .gui = &m_context.gui(), .input = m_input_router };
	if (kind == data_window_kind::by_type && data.type() == k_texture_type) {
		panel = std::make_shared<texture_window_panel>(data, m_services, id, quiet, view);
	} else if (kind == data_window_kind::by_type && data.type() == k_pipeline_type) {
		auto pipeline = std::make_shared<pipeline_window_panel>(data, m_services, id, quiet);
		pipeline->set_pass_types(m_context.render().pass_registry());
		pipeline->set_problem_sink([this](const res::tag& file, std::vector<problem> rows) { publish_pipeline_rows(file, std::move(rows)); });
		panel = std::move(pipeline);
	} else if (kind == data_window_kind::by_type && data.type() == k_font_type) {
		auto font = std::make_shared<font_window_panel>(data, m_services, id, quiet, view);
		font->set_text_services(m_text_services);
		panel = std::move(font);
	} else if (kind == data_window_kind::by_type && data.type() == k_timeline_type) {
		auto timeline = std::make_shared<timeline_window_panel>(data, m_services, id, quiet);
		timeline->set_snap_port({ m_timeline_snap, m_set_timeline_snap });
		timeline->set_width_port({ m_timeline_widths, m_set_timeline_widths });
		timeline->set_clipboard(m_timeline_clipboard);
		const auto node_of_clip = [this, &data]() -> std::optional<timeline_node_preview::target> {
			const selection& selected = m_context.selection().current();
			// Nothing of the level selected: the node that plays this clip.
			if (selected.empty() || selected.document != m_context.documents().scene().id() || !selected.target.empty()) {
				return m_timeline_preview->node_playing(data.source());
			}
			return timeline_node_preview::target{ selected.world, { selected.path.begin(), selected.path.end() } };
		};
		timeline->set_preview_port({ m_timeline_preview.get(),
			node_of_clip,
			[&data] {
				const std::string text = boost::json::serialize(data.own());
				const std::byte* first = reinterpret_cast<const std::byte*>(text.data());
				return std::vector<std::byte>(first, first + text.size());
			},
			[this, &data, id](const scn::timeline_desc& clip) {
				const selection& selected = m_context.selection().current();
				std::optional<timeline_node_preview::target> level_node;
				if (!selected.empty() && selected.document == m_context.documents().scene().id()) {
					level_node = timeline_node_preview::target{ selected.world, selected.path };
				}
				return timeline_offer_of(m_services, *m_timeline_preview, id, data.source(), level_node, clip);
			},
			[this, node_of_clip](const std::vector<std::string>& below) -> std::optional<std::string> {
				std::optional<timeline_node_preview::target> node = node_of_clip();
				if (!node) return std::nullopt;
				for (const std::string& id : below) node->path.push_back(desc::parse_node_id(id).value_or(0));
				return m_timeline_preview->node_name(*node);
			} });
		timeline->set_copy_port([this, id, node_of_clip] { offer_own_clip(id, node_of_clip()); return std::string{}; });
		panel = std::move(timeline);
	} else if (kind == data_window_kind::by_type && data.type() == k_sound_type && m_sound_preview && m_services.writable_resources()) {
		panel = std::make_shared<sound_window_panel>(data, m_services, *m_sound_preview, *m_services.writable_resources(), id, quiet);
	} else if (kind == data_window_kind::by_type && data.type() == rnd::material_desc::__type) {
		auto material = std::make_shared<material_window_panel>(data, m_services, id, quiet, view);
		material->set_picture_texture(m_picture_texture);
		panel = std::move(material);
	} else {
		panel = std::make_shared<data_document_panel>(data, m_services, id, quiet);
	}
	// The window is a host of its link; its crumbs lead to the other windows, none is dragged out yet (a data window shows its own document only).
	auto host = std::make_shared<window_host>(documents, id, window_host::ports{ [this](document_id link) { show_link(link); }, false, m_link_namer });
	panel->set_header([host](const gui::theme_semantic_colors& colors) { host->draw(colors); });
	panel->set_on_close([this, id] { request_close(id); });
	panel->set_on_save([this, id] { request_save(id); });
	panel->set_has_project_migration([this] { return m_context.actions().contains("project.migrate"); });
	panel->set_asset_source(m_asset_source);
	panel->set_on_reload([this, id] { request_reload(id); });
	panel->set_on_overwrite([this, id] { request_overwrite(id); });
	panel->set_on_revert([this, id] { request_reload(id); });
	panel->set_write_blocker(m_layout().write_blocker);
	panel->set_edits_locked([this] { return m_edits_locked && m_edits_locked(); });
	panel->set_link_context([this, id] {
		switch (m_context.documents().link_kind_of(id)) {
		case link_kind::instance: return toolbar_context::instance;
		case link_kind::orphan: return toolbar_context::orphan;
		case link_kind::asset: break;
		}
		return toolbar_context::asset;
	});
	panel->set_parent_write_blocker([this, id]() -> std::optional<std::string> {
		return m_instance_write_blocker ? m_instance_write_blocker(id) : std::nullopt;
	});
	panel->set_on_discard([this, id] { discard_orphan(id); });
	data_document_panel::asset_actions actions;
	if (m_asset_ports.save_to_asset) {
		actions.save_to_asset = [this, id] { request_save_to_asset(id); };
		actions.usages = [this, id] { return usages_for(id); };
	}
	if (m_asset_ports.save_as_new) actions.save_as_new = [this, id] { request_save_as_new(id); };
	if (m_asset_ports.save_to_asset_blocker) {
		actions.save_to_asset_blocker = [this, id] { return m_asset_ports.save_to_asset_blocker(id); };
	}
	if (m_asset_ports.save_as_new_blocker) {
		actions.save_as_new_blocker = [this, id] { return m_asset_ports.save_as_new_blocker(id); };
	}
	panel->set_asset_actions(std::move(actions));
	panel->set_orphan_note([this, id] { return orphan_note(m_context.documents().orphan_reason_of(id)); });
	panel->set_link_title([this, id] { return link_title(m_context.documents(), id, m_link_namer); }, [this, id, &data] { return title_revision(id, data); });
	registration registered = m_context.panels().add({
		.id = panel->get_id(), .title = panel->get_title(), .slot = dock_slot::floating, .open_by_default = true,
		.show_in_view_menu = false, .panel = panel });
	m_windows.emplace(id,
		window{ std::move(panel), &data, std::move(host), std::move(registered), data.generation(),
			++m_window_serials });
}

std::uint64_t edt::data_document_host::title_revision(document_id id, const data_document& data)
{
	return link_title_revision(m_context.documents(), id) ^ (data.generation() * 0x9e3779b97f4a7c15ull);
}

void edt::data_document_host::end_timeline_previews(std::string_view reason)
{
	if (m_timeline_preview) m_timeline_preview->end_all(reason);
}

bool edt::data_document_host::person_is_typing_in(document_id id) const
{
	const auto found = m_windows.find(id);
	if (found == m_windows.end()) return false;
	const auto* timeline = dynamic_cast<const timeline_window_panel*>(found->second.panel.get());
	return timeline && timeline->has_typed_text();
}

void edt::data_document_host::offer_own_clip(document_id id, const std::optional<timeline_node_preview::target>& node)
{
	const auto found = m_windows.find(id);
	if (found == m_windows.end() || asks(id)) return;
	const res::tag original = found->second.data->source();
	const std::optional<timeline_node_preview::target> player =
		node ? m_timeline_preview->player_above(original, *node) : std::nullopt;
	std::vector<std::string> options{ "Make a copy", "Cancel" };
	std::string text = std::format("Copy '{}' into a file of your own, beside it?", original.view());
	if (player) {
		options = { "Copy and switch the player", "Copy only", "Cancel" };
		text += std::format("\n\n'{}' plays the imported clip: it can play the copy instead (undo switches it back).",
			m_timeline_preview->node_name(*player));
	}
	// A dialog, so the new window opens outside the drawing of this one.
	const std::uint64_t serial = serial_of(id);
	const std::size_t cancel = options.size() - 1;
	const dialog_service::dialog_id asked = m_context.dialogs().choose("Make my own copy", std::move(text), std::move(options),
		[this, id, serial, player, cancel, alive = std::weak_ptr<int>(m_alive)](std::optional<std::size_t> answer) {
			if (!alive.lock() || !answered(id, serial) || !answer || *answer == cancel) return;
			make_own_clip(id, player && *answer == 0 ? player : std::nullopt);
		});
	m_asset_questions[id] = asset_question{ serial, asked };
}

void edt::data_document_host::make_own_clip(document_id id, const std::optional<timeline_node_preview::target>& player)
{
	const auto found = m_windows.find(id);
	res::resource_system* writer = m_services.writable_resources();
	const desc::desc_system* descs = m_services.descs();
	if (found == m_windows.end() || !writer || !descs) return;
	const data_document& original = *found->second.data;
	const clip_copy copy = copy_imported_clip(*writer, *descs, m_layout(), original.source(), original.own());
	if (!copy.error.empty()) {
		m_context.dialogs().message(message_level::error, copy.error);
		return;
	}
	open(copy.file, false);
	if (!player) return;
	boost::json::array path;
	for (const std::uint64_t node : player->path) path.emplace_back(desc::format_node_id(node));
	const cmd::result switched = m_context.actions().commands().invoke("timeline.player.set_clip",
		boost::json::object{ { "ref", boost::json::object{ { "context", player->world }, { "path", std::move(path) } } },
			{ "clip", copy.file.view() } }, cmd::origin::ui());
	if (!switched.ok) {
		m_context.dialogs().message(message_level::error,
			std::format("The copy is made; the player was not switched: {}", switched.error));
	}
}

void edt::data_document_host::draw_animate_menu(std::string_view component, std::string_view pointer)
{
	const selection& selected = m_context.selection().current();
	// The popup is open already: it says why when there is nothing to animate, never stays empty.
	if (selected.empty() || selected.document != m_context.documents().scene().id()) {
		ImGui::MenuItem("Animate", nullptr, false, false);
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Only a node of the level can be animated.");
		return;
	}
	if (!ImGui::BeginMenu("Animate")) return;
	bool any = false;
	std::optional<document_id> added;
	for (const auto& [id, shown] : m_windows) {
		if (auto* timeline = dynamic_cast<timeline_window_panel*>(shown.panel.get())) {
			ImGui::PushID(static_cast<int>(id));
			if (timeline->draw_animate_item(selected.path, component, pointer)) added = id;
			ImGui::PopID();
			any = true;
		}
	}
	if (!any) ImGui::TextDisabled("Open the timeline of a clip first.");
	ImGui::EndMenu();
	if (added) show_link(*added);
}

void edt::data_document_host::release_previews()
{
	end_timeline_previews("the game module changed");
	for (auto& [id, open] : m_windows) {
		if (preview_stage* stage = stage_of(*open.panel)) stage->release_world();
	}
}

void edt::data_document_host::rebuild_previews()
{
	for (auto& [id, open] : m_windows) {
		if (preview_stage* stage = stage_of(*open.panel)) stage->rebuild_world();
	}
}

void edt::data_document_host::set_asset_source(std::function<const picker::catalog*()> source)
{
	m_asset_source = std::move(source);
	for (auto& [id, open] : m_windows) {
		open.panel->set_asset_source(m_asset_source);
	}
}

void edt::data_document_host::request_close(document_id id)
{
	document* open = m_context.documents().find(id);
	const auto found = m_windows.find(id);
	if (!open || found == m_windows.end()) return;
	const bool discarded = m_discarding.erase(id) > 0;
	// What was opened from this document goes with it: one question for the chain.
	if (!m_context.documents().descendants_of(id).empty()) {
		found->second.panel->set_open(true);
		close_chain(id);
		return;
	}
	if (discarded || !open->is_dirty()) {
		close(id);
		return;
	}
	// The window stays while the question is open (closing it asked, nothing was decided).
	found->second.panel->set_open(true);
	m_context.dialogs().confirm_unsaved([this, id, alive = std::weak_ptr<int>(m_alive)](unsaved_choice choice) {
		if (!alive.lock()) return;
		document* still_open = m_context.documents().find(id);
		if (!still_open || choice == unsaved_choice::cancel) return;
		if (choice == unsaved_choice::save) {
			if (const std::string orphan = orphan_note(m_context.documents().orphan_reason_of(id)); !orphan.empty()) {
				show_error(id, orphan);
				return;
			}
			if (const save_result saved = still_open->save(); !saved.saved) {
				if (in_conflict(id)) {
					ask_conflict(id, [this, id](bool resolved) {
						if (resolved) close(id);
					});
					return;
				}
				if (const auto window = m_windows.find(id); window != m_windows.end() && window->second.data->needs_version_confirmation()) {
					ask_version(id, false, [this, id](bool saved_now) {
						if (saved_now) close(id);
					});
					return;
				}
				egLOG_WARN("editor", "{}", saved.error);
				m_context.dialogs().message(message_level::error, std::format("'{}' was not saved and stays open:\n{}", still_open->title(), saved.error));
				return;
			}
		}
		close(id);
	});
}

void edt::data_document_host::discard_orphan(document_id id)
{
	const auto found = m_windows.find(id);
	if (m_context.documents().link_kind_of(id) != link_kind::orphan || found == m_windows.end()) return;
	// The press runs inside the panel: the window goes through its own close, which finds the id here. What was
	// opened from the orphan still gets the chain's question; the orphan itself is never saved by it.
	m_discarding.insert(id);
	found->second.panel->set_open(false);
}

void edt::data_document_host::close_chain(document_id id)
{
	// A second close click while the question is open asks nothing more.
	if (!m_chain_questions.insert(id).second) return;
	chain_close_ports ports;
	auto asked = std::make_shared<bool>(false);
	ports.ask = [this, id, asked, alive = std::weak_ptr<int>(m_alive)](const std::vector<std::string>&, std::function<void(chain_answer)> answer) {
		*asked = true;
		m_chain_questions.insert(id);
		m_context.dialogs().confirm_unsaved([this, id, alive, answer = std::move(answer)](unsaved_choice choice) {
			if (!alive.lock()) return;
			m_chain_questions.erase(id);
			answer(choice == unsaved_choice::save ? chain_answer::save : choice == unsaved_choice::discard ? chain_answer::discard : chain_answer::cancel);
		});
	};
	// The window's own save flow asks its questions (a file changed on disk, a migrated file's version) in its window: a chain save does not
	// ask them for several documents at once, it leaves such a document unsaved and open.
	ports.save = [this](document_id member) -> std::string {
		document* open = m_context.documents().find(member);
		if (!open) return {};
		if (const std::string orphan = orphan_note(m_context.documents().orphan_reason_of(member)); !orphan.empty()) {
			return orphan;
		}
		if (in_conflict(member)) return "the file changed on disk: save it from its own window (Reload / Overwrite)";
		if (const auto window = m_windows.find(member); window != m_windows.end() && window->second.data->needs_version_confirmation()) {
			return "the file is in an older version: save it from its own window to confirm the new one";
		}
		const save_result saved = open->save();
		return saved.saved ? std::string{} : (saved.error.empty() ? std::string("not saved") : saved.error);
	};
	request_close_link(m_context.documents(), id, ports, [this](const std::string& why) {
		egLOG_WARN("editor", "{}", why);
		m_context.dialogs().message(message_level::error, why);
	});
	// No question was asked (nothing unsaved, or nothing to close): nothing is pending.
	if (!*asked) m_chain_questions.erase(id);
}

edt::toolbar_usages edt::data_document_host::usages_for(document_id id) const
{
	const std::optional<res::tag> asset = m_asset_ports.asset_of ? m_asset_ports.asset_of(id) : std::nullopt;
	if (!asset || !m_usages) return {};
	const std::optional<usage_answer> users = m_usages(*asset);
	if (!users) return {};
	if (!users->ready) return toolbar_usages{ usages_state::counting, 0, {} };
	return toolbar_usages{ usages_state::ready, users->count, users->first_files };
}

void edt::data_document_host::request_save_to_asset(document_id id)
{
	// A press while its question is open or its count is awaited asks nothing more.
	if (!m_windows.contains(id) || !m_asset_ports.save_to_asset || asks(id) || m_waiting_count.contains(id)) {
		return;
	}
	const std::optional<res::tag> asset = m_asset_ports.asset_of ? m_asset_ports.asset_of(id) : std::nullopt;
	const std::optional<usage_answer> users = asset && m_usages ? m_usages(*asset) : std::nullopt;
	// Nothing to count (no asset under the value, no database): the call says why or writes.
	if (!users) {
		run_save_to_asset(id);
		return;
	}
	if (!users->ready) {
		m_waiting_count.try_emplace(id, std::chrono::steady_clock::now());
		return;
	}
	confirm_save_to_asset(id, *asset, *users, true);
}

void edt::data_document_host::tick()
{
	if (m_timeline_preview) m_timeline_preview->tick();
	refresh_pipeline_problems();
	// The pipeline windows' checks follow their documents drawn or not: a window in a hidden tab keeps its Problems rows right.
	for (const auto& [id, shown] : m_windows) {
		auto* pipeline = dynamic_cast<pipeline_window_panel*>(shown.panel.get());
		if (!pipeline) continue;
		pipeline->update();
		follow_live_pipeline(id, *shown.data);
	}
	if (m_waiting_count.empty()) return;
	const auto now = std::chrono::steady_clock::now();
	for (auto it = m_waiting_count.begin(); it != m_waiting_count.end();) {
		const document_id id = it->first;
		const std::optional<res::tag> asset = m_asset_ports.asset_of ? m_asset_ports.asset_of(id) : std::nullopt;
		const std::optional<usage_answer> users = asset && m_usages ? m_usages(*asset) : std::nullopt;
		if (!users) {
			// Nothing to count any more: the call says why (or writes), as a press without a count does.
			it = m_waiting_count.erase(it);
			run_save_to_asset(id);
			continue;
		}
		const bool late = now - it->second >= k_usages_wait;
		if (!users->ready && !late) {
			++it;
			continue;
		}
		it = m_waiting_count.erase(it);
		confirm_save_to_asset(id, *asset, *users, users->ready);
	}
}

void edt::data_document_host::confirm_save_to_asset(document_id id, const res::tag& asset, const usage_answer& users,
	bool counted)
{
	std::optional<std::string> question;
	if (!counted) {
		question = std::format(
			"Save the edit into '{}'? Its users could not be counted: it may change other files.\n\n{}",
			asset.view(), k_save_to_asset_note);
	} else {
		question = save_to_asset_question(asset.view(), users.count, users.first_files);
	}
	if (!question) {
		run_save_to_asset(id);
		return;
	}
	const std::uint64_t serial = serial_of(id);
	const dialog_service::dialog_id asked = m_context.dialogs().choose("Save to asset", std::move(*question),
		{ "Save to asset", "Cancel" },
		[this, id, serial, alive = std::weak_ptr<int>(m_alive)](std::optional<std::size_t> answer) {
			if (!alive.lock() || !answered(id, serial) || answer != std::size_t{ 0 }) return;
			run_save_to_asset(id);
		});
	m_asset_questions[id] = asset_question{ serial, asked };
}

bool edt::data_document_host::asks(document_id id)
{
	const auto open = m_asset_questions.find(id);
	if (open == m_asset_questions.end()) return false;
	if (m_context.dialogs().is_pending(open->second.dialog)) return true;
	m_asset_questions.erase(open);
	return false;
}

std::uint64_t edt::data_document_host::serial_of(document_id id) const
{
	const auto found = m_windows.find(id);
	return found != m_windows.end() ? found->second.serial : 0;
}

bool edt::data_document_host::answered(document_id id, std::uint64_t serial)
{
	const auto open = m_asset_questions.find(id);
	if (open != m_asset_questions.end() && open->second.serial == serial) m_asset_questions.erase(open);
	return serial != 0 && serial_of(id) == serial;
}

void edt::data_document_host::run_save_to_asset(document_id id)
{
	if (!m_windows.contains(id)) return;
	const std::optional<std::string> refused = m_asset_ports.save_to_asset(id);
	if (refused) {
		show_error(id, *refused);
		return;
	}
	if (const auto found = m_windows.find(id); found != m_windows.end()) found->second.panel->set_error({});
}

namespace
{
	// "<folder>/<name>_variant" of the value's first parent file, as the Save as path dialog takes it.
	std::string new_material_path_of(const std::vector<res::tag>& parents)
	{
		std::string_view path = parents.empty() ? std::string_view{} : parents.front().view();
		constexpr std::string_view scheme = "res://";
		if (!path.starts_with(scheme)) return "material_variant";
		path.remove_prefix(scheme.size());
		const std::size_t slash = path.rfind('/');
		const std::string_view folder = slash == std::string_view::npos ? std::string_view{} : path.substr(0, slash);
		std::string_view name = slash == std::string_view::npos ? path : path.substr(slash + 1);
		for (const std::string_view suffix : { std::string_view{ ".mat.desc" }, std::string_view{ ".desc" } }) {
			if (name.ends_with(suffix)) {
				name.remove_suffix(suffix.size());
				break;
			}
		}
		std::string out{ folder };
		if (!out.empty()) out += '/';
		out += name.empty() ? std::string_view{ "material" } : name;
		out += "_variant";
		return out;
	}
}

void edt::data_document_host::request_save_as_new(document_id id)
{
	const auto found = m_windows.find(id);
	if (found == m_windows.end() || !m_asset_ports.save_as_new || asks(id)) return;
	const std::uint64_t serial = found->second.serial;
	const dialog_service::dialog_id asked = m_context.dialogs().save_as(
		new_material_path_of(found->second.data->parents()),
		[this, id, serial, alive = std::weak_ptr<int>(m_alive)](const std::string& answer) {
			if (!alive.lock() || !answered(id, serial)) return;
			std::string_view path = answer;
			if (path.starts_with("res://")) path.remove_prefix(6);
			const std::size_t slash = path.rfind('/');
			const std::string folder{ slash == std::string_view::npos ? std::string_view{} : path.substr(0, slash) };
			const std::string name{ slash == std::string_view::npos ? path : path.substr(slash + 1) };
			// Asked before the call: the orphan's window is replaced by the new file's, an instance's stays.
			const bool orphan = m_context.documents().link_kind_of(id) == link_kind::orphan;
			res::tag created;
			if (const std::optional<std::string> refused = m_asset_ports.save_as_new(id, folder, name, created)) {
				show_error(id, *refused);
				return;
			}
			if (const auto window = m_windows.find(id); window != m_windows.end()) window->second.panel->set_error({});
			if (!orphan) return;
			open(created, false);
			discard_orphan(id);
		});
	m_asset_questions[id] = asset_question{ serial, asked };
}

void edt::data_document_host::show_error(document_id id, const std::string& text)
{
	egLOG_WARN("editor", "{}", text);
	if (const auto found = m_windows.find(id); found != m_windows.end()) found->second.panel->set_error(text);
}

bool edt::data_document_host::in_conflict(document_id id) const
{
	const auto found = m_windows.find(id);
	return found != m_windows.end() && found->second.data->changed_on_disk();
}

void edt::data_document_host::request_save(document_id id)
{
	const auto found = m_windows.find(id);
	// A second Ctrl+S while the question of the first is open asks nothing more.
	if (found == m_windows.end() || m_save_questions.contains(id)) return;
	if (const std::string orphan = orphan_note(m_context.documents().orphan_reason_of(id)); !orphan.empty()) {
		show_error(id, orphan);
		return;
	}
	const save_result saved = found->second.data->save();
	if (saved.saved) {
		found->second.panel->set_error({});
		return;
	}
	const auto answered = [this, id](bool) { m_save_questions.erase(id); };
	if (found->second.data->changed_on_disk()) {
		m_save_questions.insert(id);
		ask_conflict(id, answered);
		return;
	}
	if (found->second.data->needs_version_confirmation()) {
		m_save_questions.insert(id);
		ask_version(id, false, answered);
		return;
	}
	show_error(id, saved.error);
}

void edt::data_document_host::ask_version(document_id id, bool over, std::function<void(bool saved)> done)
{
	const auto found = m_windows.find(id);
	if (found == m_windows.end()) {
		if (done) done(false);
		return;
	}
	const data_document& data = *found->second.data;
	const bool root_outdated = data.file_version() < data.current_version();
	const std::string target = root_outdated ? std::format("version {}", data.current_version()) : std::string{ "the current versions" };
	m_context.dialogs().choose(std::format("Save as {}", target),
		root_outdated
			? std::format("'{}' is of version {}; saving writes {}. An older editor or branch may not read the new file.",
				data.title(), data.file_version(), target)
			: std::format("'{}' holds objects of older versions; saving writes {}. An older editor or branch may not read the new file.",
				data.title(), target),
		{ std::format("Save {}", target), "Cancel" },
		[this, id, over, done = std::move(done), alive = std::weak_ptr<int>(m_alive)](std::optional<std::size_t> choice) {
			if (!alive.lock()) return;
			bool saved = false;
			if (choice && *choice == 0) {
				const auto window = m_windows.find(id);
				if (window != m_windows.end()) {
					data_document& target_document = *window->second.data;
					target_document.confirm_version_write();
					const save_result result = over ? target_document.save_over() : target_document.save();
					if (result.saved) {
						window->second.panel->set_error({});
						saved = true;
					} else if (in_conflict(id)) {
						ask_conflict(id, done);
						return;
					} else {
						show_error(id, result.error);
					}
				}
			}
			if (done) done(saved);
		});
}

void edt::data_document_host::ask_conflict(document_id id, std::function<void(bool resolved)> done)
{
	const auto found = m_windows.find(id);
	if (found == m_windows.end()) {
		if (done) done(false);
		return;
	}
	m_context.dialogs().choose("File changed on disk",
		std::format("'{}' was changed on disk since you opened it.\n\nReload reads the file again and drops your unsaved changes. "
			"Overwrite replaces the file with your version.", found->second.data->title()),
		{ "Reload (drop my changes)", "Overwrite the file", "Cancel" },
		[this, id, done = std::move(done), alive = std::weak_ptr<int>(m_alive)](std::optional<std::size_t> choice) {
			if (!alive.lock()) return;
			if (choice && *choice == 1) {
				overwrite_now(id, done);
				return;
			}
			const bool resolved = choice && *choice == 0 && reload_now(id);
			if (done) done(resolved);
		});
}

bool edt::data_document_host::reload_now(document_id id)
{
	const auto found = m_windows.find(id);
	if (found == m_windows.end()) return false;
	if (m_context.documents().link_kind_of(id) == link_kind::instance && m_instance_revert) {
		if (const std::optional<std::string> refused = m_instance_revert(id)) {
			show_error(id, *refused);
			return false;
		}
		found->second.panel->set_error({});
		return true;
	}
	if (const open_result reloaded = found->second.data->reload(); !reloaded.opened) {
		show_error(id, reloaded.error);
		return false;
	}
	found->second.panel->set_error({});
	return true;
}

void edt::data_document_host::overwrite_now(document_id id, std::function<void(bool resolved)> done)
{
	const auto found = m_windows.find(id);
	if (found == m_windows.end()) {
		if (done) done(false);
		return;
	}
	if (const save_result saved = found->second.data->save_over(); !saved.saved) {
		if (found->second.data->needs_version_confirmation()) {
			// The answer to that question settles `done`.
			ask_version(id, true, std::move(done));
			return;
		}
		show_error(id, saved.error);
		if (done) done(false);
		return;
	}
	found->second.panel->set_error({});
	if (done) done(true);
}

void edt::data_document_host::request_reload(document_id id)
{
	const auto found = m_windows.find(id);
	if (found == m_windows.end()) return;
	if (!found->second.data->is_dirty()) {
		reload_now(id);
		return;
	}
	const bool embedded = found->second.data->embedded();
	m_context.dialogs().choose(embedded ? "Reload from the level" : "Reload from disk",
		embedded
			? std::format("Drop your unsaved changes to '{}' and read the value from the level again?", found->second.data->title())
			: std::format("Drop your unsaved changes to '{}' and read the file again?", found->second.data->title()),
		{ "Reload (drop my changes)", "Cancel" },
		[this, id, alive = std::weak_ptr<int>(m_alive)](std::optional<std::size_t> choice) {
			if (alive.lock() && choice && *choice == 0) reload_now(id);
		});
}

bool edt::data_document_host::press_default_of_active()
{
	const document* active = m_context.documents().active();
	if (!active) return false;
	const auto found = m_windows.find(active->id());
	if (found == m_windows.end() || !found->second.panel->is_shown()) return false;
	const toolbar_state state = found->second.panel->toolbar();
	const toolbar_button* pressed = default_button(state);
	if (pressed && pressed->enabled) {
		found->second.panel->press(pressed->id);
		return true;
	}
	// The window of a link takes Ctrl+S even when it cannot save: the level is not what the person is editing there.
	if (m_context.documents().link_kind_of(active->id()) == link_kind::asset) return false;
	const orphan_reason reason = m_context.documents().orphan_reason_of(active->id());
	found->second.panel->set_error(pressed ? pressed->hint : orphan_note(reason));
	return true;
}

void edt::data_document_host::request_overwrite(document_id id)
{
	const auto found = m_windows.find(id);
	if (found == m_windows.end()) return;
	m_context.dialogs().choose("Overwrite the file",
		std::format("Replace the file '{}' on disk with your version? What was written there is lost.", found->second.data->title()),
		{ "Overwrite", "Cancel" },
		[this, id, alive = std::weak_ptr<int>(m_alive)](std::optional<std::size_t> choice) {
			if (alive.lock() && choice && *choice == 0) overwrite_now(id, {});
		});
}

void edt::data_document_host::close(document_id id)
{
	m_save_questions.erase(id);
	m_discarding.erase(id);
	const auto found = m_windows.find(id);
	const res::tag source = found != m_windows.end() ? found->second.data->source() : res::tag{};
	m_windows.erase(id);
	m_asset_questions.erase(id);
	m_waiting_count.erase(id);
	m_context.documents().close(id);
	// The window is gone before the manager says so: the documents below it read its file again here.
	if (!source.view().empty()) refresh_children_of({ source });
}

std::vector<edt::document_id> edt::data_document_host::dirty() const
{
	std::vector<document_id> out;
	for (const auto& [id, shown] : m_windows) {
		if (const document* open = m_context.documents().find(id); open && open->is_dirty()) out.push_back(id);
	}
	// The ids grow in the order the windows were opened: what is saved first does not depend on the hash table.
	std::ranges::sort(out);
	return out;
}

void edt::data_document_host::resolve_unsaved(document_id id, std::function<void(bool resolved)> resolved)
{
	const auto found = m_windows.find(id);
	if (found == m_windows.end()) {
		if (resolved) resolved(false);
		return;
	}
	if (in_conflict(id)) {
		ask_conflict(id, std::move(resolved));
		return;
	}
	if (found->second.data->needs_version_confirmation()) {
		ask_version(id, false, std::move(resolved));
		return;
	}
	if (resolved) resolved(false);
}

bool edt::data_document_host::save_all()
{
	for (const document_id id : dirty()) {
		document* open = m_context.documents().find(id);
		if (!open) continue;
		if (const save_result saved = open->save(); !saved.saved) {
			if (in_conflict(id)) {
				ask_conflict(id, {});
				return false;
			}
			if (const auto window = m_windows.find(id); window != m_windows.end() && window->second.data->needs_version_confirmation()) {
				ask_version(id, false, {});
				return false;
			}
			egLOG_WARN("editor", "{}", saved.error);
			m_context.dialogs().message(message_level::error, std::format("'{}' was not saved and stays open:\n{}", open->title(), saved.error));
			return false;
		}
	}
	return true;
}
