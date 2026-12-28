#include "edt_data_document_panel.h"
#include <snk/gui/gui_theme.h>
#include "edt_data_document.h"
#include "edt_data_document_view.h"
#include "edt_document_toolbar.h"
#include "edt_schema_inspector.h"
#include "edt_ui_metrics.h"
#include <snk/common/logger/engine_log.h>
#include <snk/desc/desc_system.h>
#include <snk/editor/edt_editor_services.h>
#include <boost/json/serialize.hpp>
#include <imgui.h>

edt::data_document_panel::data_document_panel(data_document& document, editor_services& services, document_id id, bool quiet)
	: panel_base(data_document_panel_id(id), data_document_window_title(document, id))
	, m_document(document)
	, m_services(services)
	, m_id(id)
{
	if (quiet) m_flags |= ImGuiWindowFlags_NoFocusOnAppearing;
}

void edt::data_document_panel::refresh_title()
{
	if (!m_link_title || !m_title_revision) return;
	const std::uint64_t revision = m_title_revision();
	if (m_title_made && revision == m_title_made_at) return;
	m_title_made = true;
	m_title_made_at = revision;
	m_title = data_document_window_title(m_link_title(), m_document.type(), m_id);
}

void edt::data_document_panel::on_before_begin()
{
	refresh_title();
	const auto [width, height] = first_size();
	const ImVec2 screen = ImGui::GetMainViewport()->WorkSize;
	ImGui::SetNextWindowSize(ImVec2(std::min(em(width), screen.x * 0.9f), std::min(em(height), screen.y * 0.9f)), ImGuiCond_FirstUseEver);
	if (m_focus) {
		ImGui::SetNextWindowFocus();
		m_focus = false;
	}
}

void edt::data_document_panel::on_hidden()
{
	m_shown = false;
	m_document.commit_pending();
	// Collapsed or behind another tab the window is still open: only a closed one asks for its document to go. The editor
	// opens the window again when it keeps the document (unsaved changes), so this is not asked every frame.
	if (!is_open() && m_on_close) {
		m_on_close();
	}
}

const std::optional<std::string>& edt::data_document_panel::reason_of(
	const std::function<std::optional<std::string>()>& source, cached_reason& cache, bool fresh)
{
	const auto now = std::chrono::steady_clock::now();
	if (fresh || !cache.valid || now - cache.at >= k_reason_period) {
		cache.value = source ? source() : std::nullopt;
		cache.at = now;
		cache.valid = true;
	}
	return cache.value;
}

edt::toolbar_state edt::data_document_panel::toolbar(bool fresh) const
{
	std::optional<std::string> blocker = m_write_blocker ? m_write_blocker() : std::nullopt;
	if (!m_document.read_only_reason().empty()) blocker = m_document.read_only_reason();
	std::optional<std::string> locked;
	if (m_edits_locked && m_edits_locked()) locked = "Play is running: stop it first";
	toolbar_inputs inputs = data_document_toolbar_inputs(status_of(m_document), std::move(blocker), std::move(locked));
	inputs.context = link_context();
	if (inputs.context == toolbar_context::instance && m_parent_write_blocker) {
		inputs.parent_write_blocker = m_parent_write_blocker();
	}
	inputs.offers_save_to_asset = static_cast<bool>(m_asset_actions.save_to_asset);
	inputs.offers_save_as_new = static_cast<bool>(m_asset_actions.save_as_new);
	if (inputs.context == toolbar_context::instance && inputs.offers_save_to_asset) {
		inputs.asset_write_blocker = reason_of(m_asset_actions.save_to_asset_blocker, m_to_asset_reason, fresh);
		if (m_asset_actions.usages) inputs.usages = m_asset_actions.usages();
	}
	if (inputs.context != toolbar_context::asset && inputs.offers_save_as_new) {
		inputs.new_file_blocker = reason_of(m_asset_actions.save_as_new_blocker, m_as_new_reason, fresh);
	}
	return toolbar_state_of(inputs);
}

edt::toolbar_context edt::data_document_panel::link_context() const
{
	return m_link_context ? m_link_context() : toolbar_context::asset;
}

void edt::data_document_panel::press(toolbar_button_id id)
{
	// A drag still held is one record of its own, before the save or the reload.
	m_document.commit_pending();
	// Only a button the toolbar shows and has on: a press queued before it went off (Play started, the link became
	// an orphan) does nothing but say why.
	const toolbar_state state = toolbar(true);
	const toolbar_button* button = find_button(state, id);
	if (!button || !button->enabled) {
		if (button) m_error = button->hint;
		return;
	}
	// The buttons are the link's own: an orphan has no Save nor Revert, an instance no Save of a file.
	if (id == toolbar_button_id::discard) {
		if (m_on_discard) m_on_discard();
		return;
	}
	if (id == toolbar_button_id::save_to_asset) {
		m_asset_actions.save_to_asset();
		return;
	}
	if (id == toolbar_button_id::save_as_new) {
		m_asset_actions.save_as_new();
		return;
	}
	if (id == toolbar_button_id::save || id == toolbar_button_id::save_to_instance) {
		if (m_on_save) {
			m_on_save();
			return;
		}
		const save_result saved = m_document.save();
		m_error = saved.saved ? std::string{} : saved.error;
		if (!saved.saved) egLOG_WARN("editor", "{}", saved.error);
	} else if (id == toolbar_button_id::revert) {
		if (m_on_revert) {
			m_on_revert();
			return;
		}
		const open_result reloaded = m_document.reload();
		m_error = reloaded.opened ? std::string{} : reloaded.error;
	}
}

void edt::data_document_panel::on_render()
{
	m_shown = true;
	if (m_header) m_header(colors());
	const data_document_status status = status_of(m_document, m_has_project_migration && m_has_project_migration());
	ImGui::TextDisabled("%s", status.path.c_str());
	if (!status.parents.empty()) {
		ImGui::TextDisabled("inherits: %s", status.parents.c_str());
	}
	if (!status.unsaved_parents.empty()) {
		ImGui::TextColored(colors().info, "inherited from unsaved %s", status.unsaved_parents.c_str());
		if (ImGui::IsItemHovered()) {
			ImGui::SetTooltip("The values come from the unsaved edits of an open window; what is saved here is "
				"kept against the file on disk.");
		}
	}
	if (const std::string orphan = m_orphan_note ? m_orphan_note() : std::string{}; !orphan.empty()) {
		ImGui::TextColored(colors().warning, "%s", orphan.c_str());
	}
	if (!m_document.read_only_reason().empty()) {
		ImGui::TextColored(colors().info, "%s", m_document.read_only_reason().c_str());
	}
	if (!status.chain_problem.empty()) {
		ImGui::TextColored(colors().warning, "A parent could not be read, the last good values are shown: %s",
			status.chain_problem.c_str());
	}
	if (!status.history_problem.empty()) {
		ImGui::TextColored(colors().warning, "%s", status.history_problem.c_str());
	}
	if (!status.imported_from.empty()) {
		ImGui::TextColored(colors().warning, "Imported with %s: a re-import overwrites this file.", status.imported_from.c_str());
	}
	if (status.record_changed) {
		ImGui::TextColored(colors().warning, status.dirty ? "The level changed this value since it was read: your edits cannot be saved."
			: "The level changed this value since it was read.");
		if (m_on_reload) {
			ImGui::SameLine();
			if (ImGui::SmallButton("Reload##record")) m_on_reload();
		}
	}
	if (status.migrated) {
		ImGui::TextColored(colors().warning, "%s", status.migration_note.c_str());
		if (!status.migration_details.empty() && ImGui::IsItemHovered()) {
			ImGui::SetTooltip("%s", status.migration_details.c_str());
		}
	}
	if (!status.changed_on_disk) {
		m_dismissed = false;
	} else if (!m_dismissed || m_dismissed_serial != m_document.disk_change_serial()) {
		ImGui::TextColored(colors().warning, "The file changed on disk since it was opened.");
		if (m_on_reload && m_on_overwrite) {
			ImGui::SameLine();
			if (ImGui::SmallButton("Reload##record")) m_on_reload();
			ImGui::SameLine();
			if (ImGui::SmallButton("Overwrite")) m_on_overwrite();
			ImGui::SameLine();
			if (ImGui::SmallButton("Later")) {
				m_dismissed = true;
				m_dismissed_serial = m_document.disk_change_serial();
			}
		}
	}

	if (const std::optional<toolbar_button_id> pressed = draw_document_toolbar(toolbar(), colors())) press(*pressed);
	if (status.dirty) {
		ImGui::SameLine();
		ImGui::TextDisabled("unsaved changes");
	}
	if (!m_error.empty()) {
		ImGui::TextColored(colors().error, "%s", m_error.c_str());
	}
	ImGui::Separator();
	draw_before_fields();
	draw_body();
	// One record for what a drag or a typed value did, taken once the widget is let go.
	if (!ImGui::IsAnyItemActive()) {
		m_document.commit_pending();
	}
}

void edt::data_document_panel::draw_body()
{
	if (ImGui::BeginChild("##fields", ImVec2(0.f, 0.f), ImGuiChildFlags_None)) {
		const desc::type_schema* schema = m_document.schema();
		const desc::desc_system* descs = m_services.descs();
		if (!schema || !descs) {
			ImGui::TextDisabled("The type of this document is not registered any more.");
		} else {
			// Keys typed or refused for the content shown before are of no use to the content shown now; the window's own
			// edits move the generation too, and are taken in below.
			if (m_document.generation() != m_state_generation) {
				m_map_state.forget_typed();
				m_state_generation = m_document.generation();
			}
			schema_ui::context context{ descs->schemas(),
				[this](const std::string& label, boost::json::value& value) { return draw_custom_field(label, value); },
				{} };
			context.map_state = &m_map_state;
			context.assets = m_asset_source ? m_asset_source() : nullptr;
			context.colors = &colors();
			context.named_hint = [this](std::string_view name) { return value_hint(name); };
			bool revealed = false;
			if (!m_reveal.empty()) {
				context.reveal = m_reveal;
				context.revealed = &revealed;
				context.scroll = &m_scroll_to_reveal;
			}
			ImGui::BeginDisabled(!m_document.read_only_reason().empty());
			m_document.edit_marked([&](boost::json::value& shown, const schema_ui::field_origin& origin) {
				context.origin = &origin;
				return schema_ui::draw_fields(*schema, shown, context);
			});
			ImGui::EndDisabled();
			draw_after_fields();
			m_scroll_to_reveal = false;
			// An edit of this frame: the problem the outline showed is being worked on.
			if (m_document.generation() != m_state_generation) m_reveal.clear();
			m_state_generation = m_document.generation();
		}
	}
	ImGui::EndChild();
}

bool edt::data_document_panel::draw_custom_field(const std::string& label, boost::json::value& value)
{
	ImGui::TextDisabled("%s: %s", label.c_str(), boost::json::serialize(value).c_str());
	return false;
}
