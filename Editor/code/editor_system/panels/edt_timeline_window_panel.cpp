#include "edt_timeline_window_panel.h"
#include "edt_data_document.h"
#include "edt_imported_clip.h"
#include "edt_ui_metrics.h"
#include <snk/desc/desc_float_text.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/gui/gui_theme.h>
#include <snk/scene/scn_timeline_sample.h>
#include <boost/json.hpp>
#include <glm/gtc/quaternion.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <misc/cpp/imgui_stdlib.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>

namespace json = boost::json;

namespace
{
	constexpr float k_hit_radius_px = 6.0f;
	// Left of time 0, so that its key is drawn whole.
	constexpr float k_lane_pad_px = 8.0f;
	// Right of the end after a fit: room for its key and its ruler label.
	constexpr float k_end_room_px = 44.0f;
	constexpr float k_min_tracks_px = 110.0f;
	// A version makes the player bind again: during a drag at most this often.
	constexpr double k_drag_publish_period = 1.0 / 15.0;

	float tick_step(float pixels_per_second, float min_pixels)
	{
		float step = 0.01f;
		for (const float factor : { 2.0f, 2.5f, 2.0f, 2.0f, 2.5f, 2.0f, 2.0f, 2.5f, 2.0f, 2.0f, 2.5f, 2.0f }) {
			if (step * pixels_per_second >= min_pixels) break;
			step *= factor;
		}
		return step;
	}

	// Past the end of the clip nothing plays: shaded, with a line at the end.
	void shade_past_end(ImDrawList& list, float end, float left, float right, float top, float bottom)
	{
		if (end >= right) return;
		list.AddRectFilled({ std::max(end, left), top }, { right, bottom }, ImGui::GetColorU32(ImGuiCol_ModalWindowDimBg));
		if (end >= left) list.AddLine({ end, top }, { end, bottom }, ImGui::GetColorU32(ImGuiCol_Separator), edt::dpi_px(2.0f));
	}

	// The first x of CSS ease-in-out: what a new bezier starts as.
	constexpr float k_new_bezier_x = 0.42f;
	constexpr float k_bezier_low = -0.5f;
	constexpr float k_bezier_high = 1.5f;

	std::vector<std::string_view> interps_of(scn::timeline_value_type type)
	{
		if (scn::is_stepped(type)) return { "step" };
		const std::string_view straight = type == scn::timeline_value_type::quat ? "slerp" : "linear";
		return { "step", straight, "ease_in", "ease_out", "ease_in_out", "bezier" };
	}

	std::string_view interp_name(scn::timeline_interp_kind kind)
	{
		constexpr std::array<std::string_view, 8> names{ "step", "linear", "slerp", "ease_in", "ease_out", "ease_in_out", "bezier", "unsupported" };
		return names[static_cast<std::size_t>(kind)];
	}

	json::value bezier_json(const std::array<float, 4>& points)
	{
		json::array out;
		for (const float point : points) out.push_back(desc::float_json_number(point));
		return json::object{ { "bezier", std::move(out) } };
	}

	std::string target_label(const std::vector<std::string>& target, const std::optional<std::string>& name)
	{
		if (name && !name->empty()) return *name;
		if (target.empty()) return "this object";
		const std::string& id = target.back();
		return "node " + (id.size() > 3 ? id.substr(0, 1) + "..." + id.substr(id.size() - 2) : id);
	}

	// Stays on the line of the item before when `width` more fits there.
	void same_line_if_fits(float width)
	{
		const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
		if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <= right) ImGui::SameLine();
	}

	void diamond(ImDrawList& list, ImVec2 at, float radius, ImU32 fill, bool outline)
	{
		list.AddQuadFilled({ at.x, at.y - radius }, { at.x + radius, at.y }, { at.x, at.y + radius }, { at.x - radius, at.y }, fill);
		if (outline) {
			list.AddQuad({ at.x, at.y - radius }, { at.x + radius, at.y }, { at.x, at.y + radius }, { at.x - radius, at.y },
				ImGui::GetColorU32(ImGuiCol_Text), edt::dpi_px(1.5f));
		}
	}
}

edt::timeline_window_panel::timeline_window_panel(data_document& document, editor_services& services, document_id id, bool quiet)
	: data_document_panel(document, services, id, quiet)
	, m_timeline(document)
{
	// Space and the arrows are the window's: keyboard navigation would press the focused widget with them.
	m_flags |= ImGuiWindowFlags_NoNavInputs;
}

void edt::timeline_window_panel::refresh_model(bool own_edit)
{
	if (m_read && m_read_generation == m_timeline.generation()) return;
	// Data that does not parse stays with its event: found again by what it was.
	std::optional<std::pair<float, std::string>> typed_for;
	// An undo, a reload or an agent's edit: an index may name another key now.
	if (m_read && !own_edit) {
		if (m_event_text && !m_event_text->data_error.empty() && m_event_text->event < m_model.clip().events.size()) {
			const scn::timeline_marker& event = m_model.clip().events[m_event_text->event];
			typed_for = std::pair{ event.time, event.name };
		}
		m_model.forget_indices();
	}
	m_read = true;
	m_read_generation = m_timeline.generation();
	// After the window's own edit of a file without a parent `own` is what is shown, and needs no composing.
	if (own_edit && !m_timeline.own().contains("__parent")) {
		m_model.refresh(m_timeline.own());
	} else if (const json::value shown = m_timeline.shown(); shown.is_object()) {
		m_model.refresh(shown.get_object());
	}
	if (!typed_for) return;
	for (std::size_t i = 0; i < m_model.clip().events.size(); ++i) {
		const scn::timeline_marker& event = m_model.clip().events[i];
		if (event.time != typed_for->first || event.name != typed_for->second) continue;
		m_model.select_event(i);
		m_event_text->event = i;
		break;
	}
}

bool edt::timeline_window_panel::drag_is_stale() const
{
	return m_drag && (m_timeline.generation() != m_drag->generation || !read_only_note().empty());
}

void edt::timeline_window_panel::on_hidden()
{
	commit_event_text();
	m_bezier_drag.reset();
	m_drag.reset();
	m_box_from.reset();
	// Behind another tab the preview goes on; a closed window ends it.
	if (!is_open() && m_preview.preview) m_preview.preview->stop(id());
	data_document_panel::on_hidden();
}

std::string edt::timeline_window_panel::read_only_note() const
{
	if (!m_timeline.read_only_reason().empty()) return m_timeline.read_only_reason();
	if (m_timeline.imported_from().is_valid()) return imported_clip_reason(m_timeline.imported_from());
	if (!m_model.readable()) return "The tracks of this file cannot be read, so nothing here edits it.";
	if (!(m_model.clip().duration > 0.0f)) return "The duration of this clip is not above zero: \"Open as data\" to fix it.";
	if (m_timeline.own().contains("__parent")) {
		return "This clip inherits its tracks from a parent: an edited list would copy the whole list, so it is shown read-only.";
	}
	return {};
}

template<typename Operation>
bool edt::timeline_window_panel::apply(Operation&& operation)
{
	refresh_model();
	timeline_edit::result result;
	m_timeline.edit([&](json::value& shown) {
		json::object* timeline = shown.if_object();
		if (!timeline) return false;
		result = operation(*timeline);
		return static_cast<bool>(result);
	});
	refuse(result.error);
	refresh_model(true);
	return static_cast<bool>(result);
}

bool edt::timeline_window_panel::put_list(json::object timeline, std::string_view list)
{
	json::value* items = timeline.if_contains(list);
	const bool changed = items && items->is_array() && m_timeline.set_own_list(list, std::move(items->get_array()));
	refresh_model(true);
	return changed;
}

void edt::timeline_window_panel::draw_body()
{
	refresh_model();
	if (m_snap.get) m_model.set_snap(m_snap.get());
	// Not while an edge is held, nor in the frame it is let go in: what was dragged is stored only when the edge is drawn.
	if (m_sizes_port.get && !ImGui::IsMouseDown(ImGuiMouseButton_Left) && !ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
		m_sizes = m_sizes_port.get();
	}
	filter_tracks();
	if (drag_is_stale()) m_drag.reset();
	// Also when the graph is not drawn any more: the selection went with an edit from outside.
	if (m_bezier_drag && (m_bezier_drag->generation != m_timeline.generation() || !ImGui::IsMouseDown(ImGuiMouseButton_Left))) {
		m_bezier_drag.reset();
	}
	const std::string note = read_only_note();
	const bool read_only = !note.empty();
	// The document's own reason is above the toolbar already.
	if (read_only && m_timeline.read_only_reason().empty()) ImGui::TextColored(colors().info, "%s", note.c_str());
	if (m_timeline.imported_from().is_valid() && m_make_copy && ImGui::Button("Make my own copy")) refuse(m_make_copy());
	draw_clip_header(read_only);
	draw_add_track(read_only);
	draw_preview_bar();
	draw_names_hint();
	if (const std::optional<scn::timeline_problem>& problem = m_model.problem()) {
		ImGui::TextColored(colors().error, "%s: %s", problem->pointer.c_str(), problem->reason.c_str());
		if (problem->track < m_model.clip().tracks.size()) {
			ImGui::SameLine();
			if (ImGui::SmallButton("Show##problem")) {
				m_search.clear();
				m_model.expand_group_of(problem->track);
				m_model.select_track(problem->track);
			}
		}
	}
	if (!m_refusal.empty()) ImGui::TextColored(colors().warning, "%s", m_refusal.c_str());
	draw_extend_and_paste();

	const float available = ImGui::GetContentRegionAvail().x;
	const float available_height = ImGui::GetContentRegionAvail().y;
	const float gap = ImGui::GetStyle().ItemSpacing.y;
	const bool side = available >= em(600.0f);
	const float panel_width = side ? std::min(em(m_sizes.panel_width), available * 0.6f) : 0.0f;
	// The ruler and a few rows stay, however high the panel was dragged in a larger window.
	const float least_height = em(k_timeline_min_panel_height);
	const float panel_height = side ? 0.0f
		: std::clamp(em(m_sizes.panel_height), least_height, std::max(least_height, available_height - em(k_min_tracks_px)));
	const ImVec2 size{ side ? available - panel_width - ImGui::GetStyle().ItemSpacing.x : 0.0f, side ? 0.0f : -(panel_height + gap) };
	if (ImGui::BeginChild("##timeline", size, ImGuiChildFlags_Borders,
			ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoNavInputs)) {
		const float names_width = std::min(em(m_sizes.names_width), ImGui::GetContentRegionAvail().x * 0.7f);
		const float width = std::max(1.0f, ImGui::GetContentRegionAvail().x - names_width);
		const float lanes = width - em(k_lane_pad_px);
		if (m_fit) m_view_moved = false;
		if (m_fit || (!m_view_moved && lanes != m_fitted_width)) {
			m_model.fit(lanes - em(k_end_room_px));
			m_fitted_width = lanes;
			m_fit = false;
		}
		draw_ruler(names_width, width);
		draw_rows(names_width, read_only);
	}
	ImGui::EndChild();
	handle_keys(read_only);
	follow_preview();
	if (side) {
		ImGui::SameLine(0.0f, 0.0f);
		m_panel_edge = draw_edge("##panel_edge", ImGui::GetStyle().ItemSpacing.x, ImGui::GetItemRectSize().y, true,
			{ m_sizes.panel_width, panel_width, -1.0f, k_timeline_min_panel_width, k_timeline_max_column_width });
		ImGui::SameLine(0.0f, 0.0f);
	} else {
		const float below = ImGui::GetCursorPosY();
		ImGui::SetCursorPosY(below - gap);
		m_panel_edge = draw_edge("##panel_edge", ImGui::GetContentRegionAvail().x, gap, false,
			{ m_sizes.panel_height, panel_height, -1.0f, k_timeline_min_panel_height, k_timeline_max_panel_height });
		ImGui::SetCursorPosY(below);
	}
	if (ImGui::BeginChild("##key", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoNavInputs)) {
		draw_key_panel(read_only);
		m_key_panel_hidden = ImGui::GetScrollMaxY();
	}
	ImGui::EndChild();
}

void edt::timeline_window_panel::draw_clip_header(bool read_only)
{
	ImGui::AlignTextToFramePadding();
	ImGui::Text("Time %.3f", m_model.cursor());
	ImGui::SameLine();
	ImGui::BeginDisabled(read_only);
	float duration = m_model.clip().duration;
	ImGui::SetNextItemWidth(em(90.0f));
	// A clip that is longer already is not cut short by a small edit.
	if (ImGui::DragFloat("Duration", &duration, 0.01f, 0.01f, std::max(3600.0f, duration), "%.3f", ImGuiSliderFlags_AlwaysClamp)) {
		apply([duration](json::object& timeline) { return timeline_edit::set_duration(timeline, duration); });
	}
	ImGui::SameLine();
	constexpr std::array<const char*, 3> wraps{ "once", "loop", "ping_pong" };
	int wrap = static_cast<int>(m_model.clip().wrap);
	ImGui::SetNextItemWidth(em(90.0f));
	if (ImGui::Combo("Wrap", &wrap, wraps.data(), static_cast<int>(wraps.size()))) {
		apply([wrap](json::object& timeline) { return timeline_edit::set_wrap(timeline, static_cast<scn::timeline_wrap>(wrap)); });
	}
	ImGui::EndDisabled();
	ImGui::SameLine();
	const char* current = timeline_snap_label(m_model.snap());
	ImGui::SetNextItemWidth(em(90.0f));
	if (ImGui::BeginCombo("Snap", current)) {
		for (const timeline_snap_choice& choice : k_timeline_snaps) {
			if (ImGui::Selectable(choice.label, choice.step == m_model.snap())) {
				m_model.set_snap(choice.step);
				if (m_snap.set) refuse(m_snap.set(choice.step));
			}
		}
		ImGui::EndCombo();
	}
}

bool edt::timeline_window_panel::add_track(const timeline_target_node& node, const timeline_target_field& field)
{
	if (const std::string note = read_only_note(); !note.empty()) {
		refuse(note);
		return false;
	}
	std::size_t made = 0;
	const float at = m_model.cursor();
	const bool added = apply([&](json::object& timeline) {
		const timeline_edit::result result = timeline_edit::add_track(timeline, { node.target, field.component, field.path }, field.type, at, field.value);
		made = result.index;
		return result;
	});
	if (added) {
		m_search.clear();
		m_model.expand_group_of(made);
		m_model.clear_selection();
		m_model.select_track(made);
		m_reveal_track = made;
	}
	return added;
}

bool edt::timeline_window_panel::add_track_of(const std::vector<std::uint64_t>& path, const std::string& component, const std::string& pointer)
{
	const timeline_offer offer = m_preview.targets ? m_preview.targets(m_model.clip()) : timeline_offer{};
	const auto node = std::ranges::find(offer.nodes, path, &timeline_target_node::path);
	if (node != offer.nodes.end()) {
		for (const timeline_target_field& field : node->fields) {
			if (field.component != component || field.path != pointer) continue;
			if (!field.refused.empty()) {
				refuse(field.refused);
				return false;
			}
			return add_track(*node, field);
		}
	}
	refuse(offer.refused.empty() ? "the field is gone" : offer.refused);
	return false;
}

bool edt::timeline_window_panel::draw_animate_item(const std::vector<std::uint64_t>& path, std::string_view component, std::string_view pointer)
{
	refresh_model();
	if (ImGui::IsWindowAppearing() || m_animate_generation != m_timeline.generation() + 1) {
		m_animate_offer = m_preview.targets ? m_preview.targets(m_model.clip()) : timeline_offer{};
		m_animate_generation = m_timeline.generation() + 1;
	}
	std::string refused = read_only_note();
	const auto node = std::ranges::find(m_animate_offer.nodes, path, &timeline_target_node::path);
	const timeline_target_field* field = nullptr;
	if (node != m_animate_offer.nodes.end()) {
		const auto found = std::ranges::find_if(node->fields, [&](const timeline_target_field& held) {
			return is_component_shown_as(held.component, component) && held.path == pointer;
		});
		if (found != node->fields.end()) field = &*found;
	}
	if (refused.empty()) {
		if (!m_animate_offer.refused.empty()) refused = m_animate_offer.refused;
		else if (node == m_animate_offer.nodes.end()) refused = "the node is not under the object this clip animates";
		else if (!field) refused = "a timeline cannot animate this field";
		else refused = field->refused;
	}
	const bool added = ImGui::MenuItem(m_timeline.title().c_str(), nullptr, false, refused.empty())
		&& add_track_of(path, field->component, field->path);
	if (!refused.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", refused.c_str());
	return added;
}

void edt::timeline_window_panel::draw_add_track(bool read_only)
{
	if (!m_preview.targets) return;
	same_line_if_fits(ImGui::CalcTextSize("+ Track").x + ImGui::GetStyle().FramePadding.x * 2.0f);
	ImGui::BeginDisabled(read_only);
	if (ImGui::Button("+ Track")) {
		m_offer = m_preview.targets(m_model.clip());
		ImGui::OpenPopup("##add_track");
	}
	ImGui::EndDisabled();
	if (!ImGui::BeginPopup("##add_track")) return;
	if (!m_offer.refused.empty()) ImGui::TextDisabled("%s", m_offer.refused.c_str());
	// The first node is the root: the rest hang under it.
	if (!m_offer.nodes.empty()) draw_target_node(0);
	ImGui::EndPopup();
}

void edt::timeline_window_panel::draw_target_node(std::size_t at)
{
	const timeline_target_node& node = m_offer.nodes[at];
	ImGui::PushID(static_cast<int>(at));
	if (ImGui::BeginMenu(node.name.c_str())) {
		// The fields come grouped by component.
		for (std::size_t first = 0; first < node.fields.size();) {
			std::size_t end = first;
			while (end < node.fields.size() && node.fields[end].component == node.fields[first].component) ++end;
			if (ImGui::BeginMenu(node.fields[first].component.c_str())) {
				for (std::size_t i = first; i < end; ++i) {
					const timeline_target_field& field = node.fields[i];
					ImGui::PushID(static_cast<int>(i));
					if (ImGui::MenuItem(field.label.c_str(), nullptr, false, field.refused.empty())) {
						add_track_of(node.path, field.component, field.path);
					}
					if (!field.refused.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
						ImGui::SetTooltip("%s", field.refused.c_str());
					}
					ImGui::PopID();
				}
				ImGui::EndMenu();
			}
			first = end;
		}
		for (std::size_t child = at + 1; child < m_offer.nodes.size(); ++child) {
			const std::vector<std::uint64_t>& path = m_offer.nodes[child].path;
			if (path.size() == node.path.size() + 1 && std::equal(node.path.begin(), node.path.end(), path.begin())) {
				draw_target_node(child);
			}
		}
		ImGui::EndMenu();
	}
	ImGui::PopID();
}

void edt::timeline_window_panel::draw_preview_bar()
{
	if (!m_preview.preview) return;
	timeline_node_preview& preview = *m_preview.preview;
	const timeline_node_preview::status shown = preview.status_of(id());
	bool on = shown.active;
	const std::optional<timeline_node_preview::target> selected = m_preview.selected ? m_preview.selected() : std::nullopt;
	const char* why_off = on ? nullptr : !m_model.readable() ? "the clip cannot be read" : !selected ? "select an object" : nullptr;
	same_line_if_fits(ImGui::GetFrameHeight() + ImGui::CalcTextSize("Preview select an object").x + em(20.0f));
	ImGui::BeginDisabled(why_off != nullptr);
	if (ImGui::Checkbox("Preview", &on)) {
		if (!on) {
			preview.stop(id());
		} else if (selected && m_preview.bytes) {
			const std::vector<std::byte> bytes = m_preview.bytes();
			refuse(preview.start(id(), *selected, bytes, m_model.cursor()));
			m_published_generation = m_timeline.generation();
			m_shown_time = m_model.cursor();
		}
	}
	ImGui::EndDisabled();
	if (why_off) {
		ImGui::SameLine();
		ImGui::TextDisabled("%s", why_off);
	}
	if (shown.active) {
		ImGui::SameLine();
		ImGui::TextDisabled("on %s", shown.node_name.c_str());
		ImGui::SameLine();
		if (ImGui::Button(shown.playing ? "Pause" : "Play")) preview.set_playing(id(), !shown.playing);
		ImGui::SameLine();
		if (ImGui::Button("To start")) m_model.set_cursor(0.0f);
		if (shown.unbound > 0) ImGui::TextColored(colors().warning, "%zu track(s) find nothing on the node; the others play.", shown.unbound);
	}
	if (!shown.reason.empty()) ImGui::TextColored(colors().warning, "%s", shown.reason.c_str());
}

void edt::timeline_window_panel::draw_names_hint()
{
	if (!m_preview.node_name || m_preview.node_name({})) return;
	const auto below = [](const scn::timeline_track& track) { return !track.target.empty(); };
	if (std::ranges::any_of(m_model.clip().tracks, below)) ImGui::TextDisabled("Select the object to see the names of its nodes.");
}

void edt::timeline_window_panel::follow_preview()
{
	if (!m_preview.preview) return;
	timeline_node_preview& preview = *m_preview.preview;
	const timeline_node_preview::status shown = preview.status_of(id());
	if (!shown.active) return;
	// A version held back stays due, so the last one arrives, after the release at the latest.
	// A large clip is costly to publish: during a drag at most a tenth of the time goes to it.
	const bool due = !ImGui::IsAnyItemActive()
		|| ImGui::GetTime() - m_published_at >= std::max(k_drag_publish_period, 10.0 * m_publish_cost);
	if (due && m_published_generation != m_timeline.generation() && m_preview.bytes) {
		m_published_at = ImGui::GetTime();
		m_published_generation = m_timeline.generation();
		const auto started = std::chrono::steady_clock::now();
		preview.publish(id(), m_preview.bytes());
		m_publish_cost = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
	}
	if (m_model.cursor() != m_shown_time) {
		// The person moved the cursor: that moment is held.
		preview.seek(id(), m_model.cursor());
		m_shown_time = m_model.cursor();
	} else if (shown.playing) {
		m_model.set_cursor(shown.time);
		m_shown_time = m_model.cursor();
	}
}

void edt::timeline_window_panel::filter_tracks()
{
	std::vector<bool> hidden;
	if (!m_search.empty()) {
		const auto lower = [](std::string text) {
			for (char& c : text) {
				if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
			}
			return text;
		};
		const std::string wanted = lower(m_search);
		hidden.reserve(m_model.clip().tracks.size());
		for (const scn::timeline_track& track : m_model.clip().tracks) {
			const std::optional<std::string> found = m_preview.node_name ? m_preview.node_name(track.target) : std::nullopt;
			const std::string text = target_label(track.target, found) + " " + track.component + track.path;
			hidden.push_back(lower(text).find(wanted) == std::string::npos);
		}
	}
	m_model.set_hidden(std::move(hidden));
}

std::optional<edt::timeline_window_panel::point> edt::timeline_window_panel::draw_edge(const char* id, float width, float height,
	bool across, const edge_size& size)
{
	const ImVec2 at = ImGui::GetCursorScreenPos();
	const ImVec2 button{ std::max(width, across ? dpi_px(4.0f) : 1.0f), std::max(height, across ? 1.0f : dpi_px(4.0f)) };
	ImGui::InvisibleButton(id, button);
	if (ImGui::IsItemHovered() || ImGui::IsItemActive()) {
		ImGui::SetMouseCursor(across ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeNS);
	}
	const float moved = across ? ImGui::GetIO().MouseDelta.x : ImGui::GetIO().MouseDelta.y;
	if (ImGui::IsItemActive() && moved != 0.0f) {
		// From what is shown: a small window may show less than what is stored.
		size.stored = std::clamp(std::min(size.stored, size.shown / em(1.0f)) + size.sign * moved / em(1.0f), size.least, size.most);
	}
	if (ImGui::IsItemDeactivated() && m_sizes_port.set) refuse(m_sizes_port.set(m_sizes));
	return across ? point{ at.x + button.x * 0.5f, at.y + std::min(height, ImGui::GetFrameHeight()) * 0.5f }
		: point{ at.x + button.x * 0.5f, at.y + button.y * 0.5f };
}

void edt::timeline_window_panel::draw_ruler(float names_width, float width)
{
	const ImVec2 origin = ImGui::GetCursorScreenPos();
	const float height = ImGui::GetFrameHeight();
	const float pad = em(k_lane_pad_px);
	m_lanes_left = origin.x + names_width + pad;
	m_lanes_width = width - pad;
	m_ruler_y = origin.y + height * 0.5f;
	ImGui::SetNextItemWidth(std::max(1.0f, names_width - em(8.0f)));
	ImGui::InputTextWithHint("##search", "Find node or field", &m_search);
	ImGui::SetCursorScreenPos({ m_lanes_left, origin.y });
	ImGui::InvisibleButton("##ruler", { m_lanes_width, height });
	if (ImGui::IsItemActive()) {
		const float time = m_model.time_at(ImGui::GetIO().MousePos.x - m_lanes_left);
		m_model.set_cursor(ImGui::GetIO().KeyShift ? time : m_model.snapped(time));
	}
	ImDrawList& list = *ImGui::GetWindowDrawList();
	list.PushClipRect({ m_lanes_left - pad, origin.y }, { m_lanes_left + m_lanes_width, origin.y + height }, true);
	shade_past_end(list, m_lanes_left + m_model.x_of(m_model.length()), m_lanes_left - pad, m_lanes_left + m_lanes_width, origin.y, origin.y + height);
	const float step = tick_step(m_model.pixels_per_second(), em(52.0f));
	const int last = static_cast<int>(m_model.time_at(m_lanes_width) / step) + 1;
	for (int i = static_cast<int>(m_model.scroll() / step); i <= last; ++i) {
		const float time = static_cast<float>(i) * step;
		const float x = m_lanes_left + m_model.x_of(time);
		list.AddLine({ x, origin.y + height * 0.6f }, { x, origin.y + height }, ImGui::GetColorU32(ImGuiCol_TextDisabled));
		const std::string label = std::format("{:.2f}", time);
		// Clear of the cursor's handle, which is wider than the tick.
		list.AddText({ x + em(6.0f), origin.y }, ImGui::GetColorU32(ImGuiCol_TextDisabled), label.c_str());
	}
	const float cursor = m_lanes_left + m_model.x_of(m_model.cursor());
	list.AddTriangleFilled({ cursor - em(5.0f), origin.y }, { cursor + em(5.0f), origin.y }, { cursor, origin.y + height * 0.5f },
		ImGui::ColorConvertFloat4ToU32(colors().info));
	list.PopClipRect();
}

void edt::timeline_window_panel::draw_rows(float names_width, bool read_only)
{
	m_lanes.clear();
	m_marks.clear();
	m_event_marks.clear();
	m_rows.clear();
	if (ImGui::BeginChild("##rows", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None,
			ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoNavInputs)) {
		const scn::timeline_desc& clip = m_model.clip();
		const float row = ImGui::GetFrameHeight();
		const float radius = em(5.0f);
		const ImVec2 origin = ImGui::GetCursorScreenPos();
		ImDrawList& list = *ImGui::GetWindowDrawList();
		const float top = list.GetClipRectMin().y;
		const float bottom_edge = list.GetClipRectMax().y;
		const float from = m_model.time_at(-radius);
		const float to = m_model.time_at(m_lanes_width + radius);
		float y = origin.y;
		m_content_top = origin.y;
		m_rows_top = top;
		m_rows_bottom = bottom_edge;
		m_lanes_right = std::min(m_lanes_left + m_lanes_width, list.GetClipRectMax().x);
		const float pad = em(k_lane_pad_px);
		const float lanes_from = m_lanes_left - pad;
		shade_past_end(list, m_lanes_left + m_model.x_of(m_model.length()), lanes_from, m_lanes_left + m_lanes_width, top, bottom_edge);
		const float edge = em(4.0f);
		const auto on_screen = [&] { return y + row > top && y < bottom_edge; };
		const auto name = [&](const std::string& text, float indent) {
			list.PushClipRect({ origin.x, y }, { lanes_from - dpi_px(4.0f), y + row }, true);
			list.AddText({ origin.x + indent, y + ImGui::GetStyle().FramePadding.y }, ImGui::GetColorU32(ImGuiCol_Text), text.c_str());
			list.PopClipRect();
		};
		// The keys of `track` inside the view, as indices; every key of a track whose times may be out of order.
		const auto visible = [&](std::size_t track) {
			const std::vector<float>& times = clip.tracks[track].times;
			if (!m_model.usable(track)) return std::pair{ std::size_t{ 0 }, times.size() };
			const auto first = std::ranges::lower_bound(times, from);
			const auto last = std::upper_bound(first, times.end(), to);
			return std::pair{ static_cast<std::size_t>(first - times.begin()), static_cast<std::size_t>(last - times.begin()) };
		};
		const auto mark = [&](float time, ImU32 colour, bool selected) {
			const ImVec2 at{ m_lanes_left + m_model.x_of(time), y + row * 0.5f };
			diamond(list, at, selected ? radius * 1.4f : radius, colour, selected);
			return point{ at.x, at.y };
		};
		for (const timeline_window_model::group& group : m_model.groups()) {
			const auto shown_count = static_cast<std::size_t>(std::ranges::count_if(group.tracks,
				[this](std::size_t track) { return !m_model.is_hidden(track); }));
			if (shown_count == 0) continue;
			const bool expanded = !m_search.empty() || m_model.is_expanded(group.label);
			if (on_screen()) {
				ImGui::SetCursorScreenPos({ origin.x, y });
				ImGui::PushID(group.label.c_str());
				if (ImGui::InvisibleButton("##group", { names_width - edge, row })) m_model.toggle_expanded(group.label);
				ImGui::PopID();
				const float arrow = ImGui::GetFontSize() * 0.7f;
				ImGui::RenderArrow(&list, { origin.x, y + (row - arrow) * 0.5f }, ImGui::GetColorU32(ImGuiCol_Text),
					expanded ? ImGuiDir_Down : ImGuiDir_Right, 0.7f);
				const std::vector<std::string>& target = clip.tracks[group.tracks.front()].target;
				const std::optional<std::string> found = m_preview.node_name ? m_preview.node_name(target) : std::nullopt;
				name(std::format("{} ({})", target_label(target, found), shown_count), em(13.0f));
				if (!expanded) {
					list.PushClipRect({ lanes_from, y }, { m_lanes_left + m_lanes_width, y + row }, true);
					// One mark a column of pixels: a node may have hundreds of tracks keyed at the same times.
					m_columns.assign(static_cast<std::size_t>(m_lanes_width + 2.0f * radius) + 1, false);
					for (const std::size_t track : group.tracks) {
						if (m_model.is_hidden(track)) continue;
						const auto [first, last] = visible(track);
						for (std::size_t key = first; key < last; ++key) {
							const float column = m_model.x_of(clip.tracks[track].times[key]) + radius;
							if (column < 0.0f || static_cast<std::size_t>(column) >= m_columns.size() || m_columns[static_cast<std::size_t>(column)]) continue;
							m_columns[static_cast<std::size_t>(column)] = true;
							mark(clip.tracks[track].times[key], ImGui::GetColorU32(ImGuiCol_TextDisabled), false);
						}
					}
					list.PopClipRect();
				}
			}
			y += row;
			if (!expanded) continue;
			for (const std::size_t track : group.tracks) {
				if (m_model.is_hidden(track)) continue;
				m_rows.push_back({ track, y - origin.y + row * 0.5f });
				if (m_reveal_track == track) {
					ImGui::SetScrollFromPosY(y + row * 0.5f - ImGui::GetWindowPos().y, 0.5f);
					m_reveal_track.reset();
				}
				if (!on_screen()) {
					y += row;
					continue;
				}
				const scn::timeline_track& held = clip.tracks[track];
				if (m_model.selected_track() == track) {
					list.AddRectFilled({ origin.x, y }, { m_lanes_left + m_lanes_width, y + row }, ImGui::GetColorU32(ImGuiCol_Header, 0.4f));
				}
				name(held.component + held.path, em(26.0f));
				const float middle = y + row * 0.5f;
				const bool shown = middle >= top && middle <= bottom_edge;
				if (shown) m_lanes.push_back({ track, middle });
				list.PushClipRect({ lanes_from, y }, { m_lanes_left + m_lanes_width, y + row }, true);
				const auto [first, last] = visible(track);
				for (std::size_t key = first; key < last; ++key) {
					const bool selected = m_model.is_selected({ track, key });
					const ImU32 colour = selected ? ImGui::ColorConvertFloat4ToU32(colors().info) : ImGui::GetColorU32(ImGuiCol_Text);
					const point at = mark(held.times[key], colour, selected);
					// A key that cannot be seen is not picked, by a click or by a box.
					if (shown && at.x >= m_lanes_left && at.x <= m_lanes_right) m_marks.push_back({ { track, key }, at });
				}
				list.PopClipRect();
				y += row;
			}
		}
		if (clip.tracks.empty()) {
			list.AddText({ m_lanes_left + em(13.0f), y }, ImGui::GetColorU32(ImGuiCol_TextDisabled), "No tracks yet.");
		}
		name("Events", 0.0f);
		m_events_y = y + row * 0.5f;
		list.PushClipRect({ lanes_from, y }, { m_lanes_left + m_lanes_width, y + row }, true);
		for (std::size_t i = 0; i < clip.events.size(); ++i) {
			const float x = m_lanes_left + m_model.x_of(clip.events[i].time);
			const bool selected = m_model.selected_event() == i;
			const ImVec2 from{ x - dpi_px(selected ? 4.0f : 2.0f), y + row * 0.2f };
			const ImVec2 to{ x + dpi_px(selected ? 4.0f : 2.0f), y + row * 0.8f };
			list.AddRectFilled(from, to, ImGui::ColorConvertFloat4ToU32(colors().warning));
			if (selected) list.AddRect(from, to, ImGui::GetColorU32(ImGuiCol_Text), 0.0f, 0, dpi_px(1.5f));
			if (x >= m_lanes_left && x <= m_lanes_right) m_event_marks.push_back({ i, { x, m_events_y } });
		}
		list.PopClipRect();
		y += row;
		// The items end with the content or one window below its top, so a list that got shorter scrolls back.
		const float bottom = std::max(y, origin.y + ImGui::GetWindowHeight());
		const float cursor = m_lanes_left + m_model.x_of(m_model.cursor());
		if (cursor >= lanes_from) {
			list.AddLine({ cursor, origin.y }, { cursor, std::max(y, bottom_edge) }, ImGui::ColorConvertFloat4ToU32(colors().info));
		}
		ImGui::SetCursorScreenPos({ origin.x + names_width - edge, origin.y });
		m_names_edge = draw_edge("##names_edge", edge, bottom - origin.y, true,
			{ m_sizes.names_width, names_width, 1.0f, k_timeline_min_names_width, k_timeline_max_column_width });
		ImGui::SetCursorScreenPos({ lanes_from, origin.y });
		ImGui::InvisibleButton("##canvas", { m_lanes_width + pad, std::max(row, bottom - origin.y) },
			ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
		handle_canvas(read_only);
		if (m_box_from) {
			list.AddRect({ m_lanes_left + m_model.x_of(m_box_from->time), origin.y + m_box_from->y }, { ImGui::GetIO().MousePos.x, box_y(ImGui::GetIO().MousePos.y) },
				ImGui::ColorConvertFloat4ToU32(colors().info));
		}
	}
	ImGui::EndChild();
}

const edt::timeline_window_panel::key_mark* edt::timeline_window_panel::mark_at(point at) const
{
	const key_mark* found = nullptr;
	float nearest = em(k_hit_radius_px);
	for (const key_mark& mark : m_marks) {
		if (std::abs(mark.at.y - at.y) > em(10.0f)) continue;
		if (const float distance = std::abs(mark.at.x - at.x); distance <= nearest) {
			found = &mark;
			nearest = distance;
		}
	}
	return found;
}

const edt::timeline_window_panel::lane* edt::timeline_window_panel::lane_at(float y) const
{
	const auto found = std::ranges::find_if(m_lanes, [y](const lane& l) { return std::abs(l.y - y) <= ImGui::GetFrameHeight() * 0.5f; });
	return found == m_lanes.end() ? nullptr : &*found;
}

void edt::timeline_window_panel::handle_canvas(bool read_only)
{
	const ImGuiIO& io = ImGui::GetIO();
	const point mouse{ io.MousePos.x, io.MousePos.y };
	if (ImGui::IsItemHovered()) {
		const float wheel = io.MouseWheel != 0.0f ? io.MouseWheel : io.MouseWheelH;
		if (wheel != 0.0f && io.KeyCtrl) {
			m_model.zoom(std::pow(1.2f, wheel), mouse.x - m_lanes_left);
			m_view_moved = true;
		} else if (wheel != 0.0f && io.KeyShift) {
			m_model.pan(-wheel * em(52.0f));
			m_view_moved = true;
		} else if (wheel != 0.0f) {
			ImGui::SetScrollY(ImGui::GetScrollY() - wheel * ImGui::GetFrameHeight() * 3.0f);
		}
	}
	if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f)) {
		m_model.pan(-io.MouseDelta.x);
		m_view_moved = true;
		return;
	}

	if (ImGui::IsItemActivated() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
		refuse({});
		// What was typed or dragged before is a record of its own, written before the selection moves.
		commit_event_text();
		m_timeline.commit_pending();
		const bool on_events = std::abs(mouse.y - m_events_y) <= ImGui::GetFrameHeight() * 0.5f;
		const key_mark* hit = on_events ? nullptr : mark_at(mouse);
		if (on_events) {
			handle_events_lane(read_only, mouse);
		} else if (hit) {
			const key_id key = hit->key;
			const bool was_one_of_several = !io.KeyCtrl && !io.KeyShift && m_model.is_selected(key) && m_model.selection().size() > 1;
			if (io.KeyCtrl) m_model.toggle(key);
			else if (io.KeyShift) m_model.select_range(key);
			else if (!m_model.is_selected(key)) m_model.select(key);
			else m_model.select_track(key.first);
			if (!read_only && m_model.is_selected(key)) {
				m_drag = key_drag{ m_timeline.shown().as_object(), mouse.x, m_model.clip().tracks[key.first].times[key.second], false,
					m_timeline.generation() };
				if (was_one_of_several) m_drag->only = key;
			}
		} else if (const lane* under = lane_at(mouse.y); under && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && !read_only) {
			const float time = m_model.snapped(m_model.time_at(mouse.x - m_lanes_left));
			const std::size_t track = under->track;
			std::size_t made = 0;
			const float at = std::clamp(time, 0.0f, m_model.length());
			if (apply([&](json::object& timeline) {
					const timeline_edit::result result = m_model.add_key(timeline, track, at);
					made = result.index;
					return result;
				})) {
				m_model.select({ track, made });
			}
		} else {
			if (under) m_model.select_track(under->track);
			if (!io.KeyCtrl) m_model.clear_selection();
			m_box_from = box_corner{ m_model.time_at(mouse.x - m_lanes_left), mouse.y - m_content_top };
		}
	}

	// Before the release below: with keyboard navigation Escape also lets go of the widget.
	if (m_drag && ImGui::IsKeyPressed(ImGuiKey_Escape)) end_drag(true);
	if (m_drag && ImGui::IsItemActive() && (m_drag->moved || std::abs(mouse.x - m_drag->start_x) > io.MouseDragThreshold)) {
		m_drag->moved = true;
		float shift = (mouse.x - m_drag->start_x) / m_model.pixels_per_second();
		if (!io.KeyShift) shift = m_model.snapped(m_drag->grabbed_time + shift) - m_drag->grabbed_time;
		if (m_drag->shift != shift && !drag_is_stale()) {
			m_drag->shift = shift;
			// Moved from where the drag began, so a stop met on the way is not carried along.
			json::object moved = m_drag->before;
			const timeline_edit::result result = m_drag->event
				? m_model.move_event(moved, *m_drag->event, m_drag->grabbed_time + shift) : m_model.move_selected(moved, shift);
			if (result) {
				put_list(std::move(moved), m_drag->event ? "events" : "tracks");
				m_drag->generation = m_timeline.generation();
			} else {
				refuse(result.error);
			}
		}
	}

	if (!ImGui::IsItemActive()) {
		if (m_box_from) {
			select_in_box(mouse);
			m_box_from.reset();
		}
		if (m_drag && !m_drag->moved && m_drag->only) m_model.select(*m_drag->only);
		end_drag(false);
	}
}

float edt::timeline_window_panel::box_y(float mouse_y) const
{
	return std::clamp(mouse_y, m_rows_top, std::max(m_rows_top, m_rows_bottom));
}

// The rows the box went over, scrolled out or not; in time only what the view shows.
void edt::timeline_window_panel::select_in_box(point mouse)
{
	const float here = m_model.time_at(mouse.x - m_lanes_left);
	const float from = std::min(m_box_from->time, here);
	const float to = std::max(m_box_from->time, here);
	const float there = box_y(mouse.y) - m_content_top;
	const float top = std::min(m_box_from->y, there);
	const float bottom = std::max(m_box_from->y, there);
	const float first = std::max(from, m_model.time_at(0.0f));
	const float last = std::min(to, m_model.time_at(m_lanes_right - m_lanes_left));
	for (const lane& row : m_rows) {
		if (row.y < top || row.y > bottom) continue;
		const std::vector<float>& times = m_model.clip().tracks[row.track].times;
		for (std::size_t key = 0; key < times.size(); ++key) {
			if (times[key] >= first && times[key] <= last) m_model.select_also({ row.track, key });
		}
	}
}

void edt::timeline_window_panel::end_drag(bool cancel)
{
	if (!m_drag) return;
	if (cancel) {
		if (m_drag->moved && !drag_is_stale()) put_list(m_drag->before, m_drag->event ? "events" : "tracks");
		m_drag_cancelled = true;
	}
	m_drag.reset();
}

void edt::timeline_window_panel::delete_selected()
{
	commit_event_text();
	if (const std::optional<std::size_t> event = m_model.selected_event()) {
		if (apply([event](json::object& timeline) { return timeline_edit::remove_event(timeline, *event); })) m_model.clear_selection();
		return;
	}
	if (m_model.selection().empty()) return;
	if (apply([this](json::object& timeline) { return m_model.remove_selected(timeline); })) m_model.clear_selection();
}

void edt::timeline_window_panel::handle_keys(bool read_only)
{
	const ImGuiIO& io = ImGui::GetIO();
	if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) || io.WantTextInput) return;
	const auto pressed = [](ImGuiKey key) { return ImGui::IsKeyPressed(key); };
	if (m_bezier_drag && pressed(ImGuiKey_Escape)) {
		cancel_bezier_drag();
		return;
	}
	if (m_drag) return;
	if (pressed(ImGuiKey_Escape) && !m_drag_cancelled) m_model.clear_selection();
	m_drag_cancelled = false;
	if (pressed(ImGuiKey_Delete) || pressed(ImGuiKey_Escape) || (io.KeyCtrl && (pressed(ImGuiKey_A) || pressed(ImGuiKey_X) || pressed(ImGuiKey_V)))) {
		commit_event_text();
	}
	if (!read_only && pressed(ImGuiKey_Delete)) delete_selected();
	if (io.KeyCtrl && pressed(ImGuiKey_C)) copy_keys();
	if (!read_only && io.KeyCtrl && pressed(ImGuiKey_X)) cut_keys();
	if (!read_only && io.KeyCtrl && pressed(ImGuiKey_V)) paste_keys();
	for (const auto& [key, direction] : { std::pair{ ImGuiKey_LeftArrow, -1 }, std::pair{ ImGuiKey_RightArrow, 1 } }) {
		if (!pressed(key)) continue;
		if (io.KeyCtrl) m_model.jump_to_key(direction);
		else m_model.step_cursor(direction);
	}
	if (pressed(ImGuiKey_Home)) m_model.set_cursor(0.0f);
	if (pressed(ImGuiKey_End)) m_model.set_cursor(m_model.length());
	if (ImGui::IsKeyPressed(ImGuiKey_Space, false) && m_preview.preview) {
		const timeline_node_preview::status shown = m_preview.preview->status_of(id());
		if (shown.active) m_preview.preview->set_playing(id(), !shown.playing);
	}
	if (pressed(ImGuiKey_F) && !io.KeyCtrl) m_fit = true;
	if (io.KeyCtrl && pressed(ImGuiKey_A)) m_model.select_all();
}

void edt::timeline_window_panel::draw_key_panel(bool read_only)
{
	const scn::timeline_desc& clip = m_model.clip();
	const auto& selection = m_model.selection();
	m_bezier_handles = {};
	m_event_fields = {};
	if (!m_model.selected_event()) {
		commit_event_text();
		m_event_text.reset();
	}
	if (m_model.selected_event()) {
		draw_event_panel(read_only);
		return;
	}
	if (selection.empty()) {
		if (const std::optional<std::size_t> track = m_model.selected_track()) {
			const scn::timeline_track& held = clip.tracks[*track];
			ImGui::TextWrapped("%s%s", held.component.c_str(), held.path.c_str());
			ImGui::Text("%zu keys", held.times.size());
		} else {
			ImGui::TextDisabled("No key selected.");
		}
		if (!read_only && !clip.tracks.empty()) ImGui::TextDisabled("Double-click a track to add a key.");
		return;
	}
	ImGui::BeginDisabled(read_only);
	if (selection.size() > 1) {
		float first = clip.duration;
		float last = 0.0f;
		for (const key_id& key : selection) {
			const float time = clip.tracks[key.first].times[key.second];
			first = std::min(first, time);
			last = std::max(last, time);
		}
		ImGui::Text("%zu keys", selection.size());
		ImGui::Text("%.3f - %.3f s", first, last);
	} else {
		const key_id key = *selection.begin();
		const scn::timeline_track& held = clip.tracks[key.first];
		ImGui::TextWrapped("%s%s", held.component.c_str(), held.path.c_str());
		float time = held.times[key.second];
		if (ImGui::DragFloat("Time", &time, 0.005f, 0.0f, m_model.length(), "%.3f")) {
			apply([key, time](json::object& timeline) { return timeline_edit::move_key(timeline, key.first, key.second, time); });
		}
		if (!m_model.usable(key.first)) {
			ImGui::TextDisabled("The track has a problem: its values are not shown.");
		} else {
			draw_value(key);
		}
	}
	draw_interp();
	if (ImGui::Button(selection.size() > 1 ? "Delete keys" : "Delete key")) delete_selected();
	ImGui::EndDisabled();
}

void edt::timeline_window_panel::draw_value(key_id key)
{
	using type = scn::timeline_value_type;
	const scn::timeline_track& held = m_model.clip().tracks[key.first];
	const float time = held.times[key.second];
	const std::size_t stride = scn::stride_of(held.type);
	const auto set = [this, key, time](const json::value& value) {
		apply([&](json::object& timeline) { return timeline_edit::set_key(timeline, key.first, time, value); });
	};
	if (held.type == type::enum_ || held.type == type::tag) {
		std::string text = held.type == type::enum_ ? held.enums[key.second] : std::string{ held.tags[key.second].view() };
		if (ImGui::InputText("Value", &text, ImGuiInputTextFlags_EnterReturnsTrue)) set(json::value(std::string_view{ text }));
		return;
	}
	std::array<float, 4> value{};
	std::copy_n(held.values.begin() + static_cast<std::ptrdiff_t>(key.second * stride), stride, value.begin());
	const auto list = [&value, stride] {
		json::array out;
		for (std::size_t i = 0; i < stride; ++i) out.emplace_back(value[i]);
		return json::value(std::move(out));
	};
	switch (held.type) {
	case type::float_:
		if (ImGui::DragFloat("Value", value.data(), 0.01f)) set(json::value(value[0]));
		break;
	case type::bool_: {
		bool on = value[0] != 0.0f;
		if (ImGui::Checkbox("Value", &on)) set(json::value(on));
		break;
	}
	case type::vec2:
		if (ImGui::DragFloat2("Value", value.data(), 0.01f)) set(list());
		break;
	case type::vec3:
		if (ImGui::DragFloat3("Value", value.data(), 0.01f)) set(list());
		break;
	case type::vec4:
		if (ImGui::DragFloat4("Value", value.data(), 0.01f)) set(list());
		break;
	case type::color:
		if (ImGui::ColorEdit4("Value", value.data(), ImGuiColorEditFlags_Float)) set(list());
		break;
	case type::quat: {
		// Angles kept while they are dragged: read back from the quaternion they would jump between equal sets.
		if (!m_euler_edited) {
			const glm::vec3 angles = glm::degrees(glm::eulerAngles(glm::normalize(glm::quat(value[0], value[1], value[2], value[3]))));
			m_euler = { angles.x, angles.y, angles.z };
		}
		const bool changed = ImGui::DragFloat3("Rotation", m_euler.data(), 0.5f);
		m_euler_edited = ImGui::IsItemActive();
		if (changed) {
			const glm::quat turned(glm::radians(glm::vec3(m_euler[0], m_euler[1], m_euler[2])));
			value = { turned.w, turned.x, turned.y, turned.z };
			set(list());
		}
		break;
	}
	case type::enum_:
	case type::tag:
		break;
	}
}

std::optional<edt::timeline_window_panel::point> edt::timeline_window_panel::key_position(key_id key) const
{
	const auto found = std::ranges::find(m_marks, key, &key_mark::key);
	return found == m_marks.end() ? std::nullopt : std::optional{ found->at };
}

std::optional<edt::timeline_window_panel::point> edt::timeline_window_panel::lane_position(std::size_t track, float time) const
{
	const auto found = std::ranges::find(m_lanes, track, &lane::track);
	if (found == m_lanes.end()) return std::nullopt;
	return point{ m_lanes_left + m_model.x_of(time), found->y };
}

std::optional<edt::timeline_window_panel::point> edt::timeline_window_panel::ruler_position(float time) const
{
	if (m_lanes_width <= 0.0f) return std::nullopt;
	return point{ m_lanes_left + m_model.x_of(time), m_ruler_y };
}

std::optional<edt::timeline_window_panel::point> edt::timeline_window_panel::event_position(std::size_t event) const
{
	const auto found = std::ranges::find(m_event_marks, event, &std::pair<std::size_t, point>::first);
	return found == m_event_marks.end() ? std::nullopt : std::optional{ found->second };
}

std::optional<edt::timeline_window_panel::point> edt::timeline_window_panel::events_lane_position(float time) const
{
	if (m_events_y == 0.0f) return std::nullopt;
	return point{ m_lanes_left + m_model.x_of(time), m_events_y };
}

std::optional<edt::timeline_window_panel::point> edt::timeline_window_panel::event_field_position(std::size_t field) const
{
	return field < m_event_fields.size() ? m_event_fields[field] : std::nullopt;
}

std::string edt::timeline_window_panel::event_data_text() const
{
	return m_event_text ? m_event_text->data : std::string{};
}

std::optional<edt::timeline_window_panel::point> edt::timeline_window_panel::bezier_handle_position(std::size_t handle) const
{
	return handle < m_bezier_handles.size() ? m_bezier_handles[handle] : std::nullopt;
}

void edt::timeline_window_panel::handle_events_lane(bool read_only, point mouse)
{
	const auto hit = std::ranges::find_if(m_event_marks, [&](const std::pair<std::size_t, point>& mark) {
		return std::abs(mark.second.x - mouse.x) <= em(k_hit_radius_px);
	});
	if (hit != m_event_marks.end()) {
		const std::size_t event = hit->first;
		m_model.select_event(event);
		if (!read_only) {
			m_drag = key_drag{ m_timeline.shown().as_object(), mouse.x, m_model.clip().events[event].time, false, m_timeline.generation() };
			m_drag->event = event;
		}
		return;
	}
	m_model.clear_selection();
	if (read_only || !ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) return;
	const float time = std::clamp(m_model.snapped(m_model.time_at(mouse.x - m_lanes_left)), 0.0f, m_model.length());
	std::size_t made = 0;
	if (apply([&](json::object& timeline) {
			const timeline_edit::result result = timeline_edit::add_event(timeline, time, "event", json::value());
			made = result.index;
			return result;
		})) {
		m_model.select_event(made);
	}
}

namespace
{
	// The "data" of the event as the document shows it; null: none.
	json::value event_data(const json::value& document, std::size_t event)
	{
		const json::value* events = document.is_object() ? document.get_object().if_contains("events") : nullptr;
		if (!events || !events->is_array() || event >= events->get_array().size()) return {};
		const json::object* item = events->get_array()[event].if_object();
		const json::value* data = item ? item->if_contains("data") : nullptr;
		return data ? *data : json::value();
	}
}

void edt::timeline_window_panel::commit_event_text()
{
	if (!m_event_text || (!m_event_text->name_typed && !m_event_text->data_typed)) return;
	event_text& text = *m_event_text;
	const bool same_document = text.generation == m_timeline.generation() && read_only_note().empty()
		&& text.event < m_model.clip().events.size();
	if (!same_document) {
		m_event_text.reset();
		return;
	}
	const scn::timeline_marker& held = m_model.clip().events[text.event];
	const float time = held.time;
	const std::string name = text.name_typed ? text.name : held.name;
	json::value data = event_data(m_timeline.shown(), text.event);
	if (text.data_typed) {
		boost::system::error_code error;
		json::value typed = text.data.empty() ? json::value() : json::parse(text.data, error);
		text.data_error = error ? "not JSON: " + error.message() : std::string{};
		if (!error) data = std::move(typed);
	}
	text.name_typed = false;
	text.data_typed = false;
	// Nothing to write (data that does not parse keeps the old one): no record of undo.
	if (name == held.name && data == event_data(m_timeline.shown(), text.event)) return;
	const std::size_t event = text.event;
	apply([&](json::object& timeline) { return timeline_edit::set_event(timeline, event, time, name, data); });
	if (m_event_text) m_event_text->generation = m_timeline.generation();
}

void edt::timeline_window_panel::draw_event_panel(bool read_only)
{
	const std::size_t event = *m_model.selected_event();
	if (m_event_text && m_event_text->event != event) commit_event_text();
	const bool another = !m_event_text || m_event_text->event != event;
	if (another) m_event_text = event_text{ event };
	if (another || m_event_text->generation != m_timeline.generation()) {
		m_event_text->generation = m_timeline.generation();
		m_event_text->name = m_model.clip().events[event].name;
		m_event_text->name_typed = false;
		// Text that is not written stays as typed.
		if (m_event_text->data_error.empty()) {
			const json::value data = event_data(m_timeline.shown(), event);
			m_event_text->data = data.is_null() ? std::string{} : json::serialize(data);
			m_event_text->data_typed = false;
		}
	}

	ImGui::BeginDisabled(read_only);
	ImGui::TextUnformatted("Event");
	// An id per event: what ImGui keeps of a field left active goes to no other event's text.
	ImGui::PushID(static_cast<int>(event));
	float time = m_model.clip().events[event].time;
	if (ImGui::DragFloat("Time", &time, 0.005f, 0.0f, m_model.length(), "%.3f", ImGuiSliderFlags_AlwaysClamp)) {
		commit_event_text();
		const std::string name = m_model.clip().events[event].name;
		const json::value data = event_data(m_timeline.shown(), event);
		apply([&](json::object& timeline) { return timeline_edit::set_event(timeline, event, time, name, data); });
	}
	if (m_event_text && ImGui::InputText("Name", &m_event_text->name)) m_event_text->name_typed = true;
	const auto note_field = [this](std::size_t field) {
		const ImVec2 min = ImGui::GetItemRectMin();
		m_event_fields[field] = point{ min.x + em(10.0f), min.y + ImGui::GetFrameHeight() * 0.5f };
	};
	note_field(0);
	if (ImGui::IsItemDeactivatedAfterEdit()) commit_event_text();
	if (m_event_text && ImGui::InputTextMultiline("Data", &m_event_text->data, ImVec2(0.0f, ImGui::GetTextLineHeight() * 4.0f))) {
		m_event_text->data_typed = true;
	}
	note_field(1);
	if (ImGui::IsItemDeactivatedAfterEdit()) commit_event_text();
	ImGui::PopID();
	if (m_event_text && !m_event_text->data_error.empty()) ImGui::TextColored(colors().error, "%s", m_event_text->data_error.c_str());
	if (ImGui::Button("Delete event")) delete_selected();
	ImGui::EndDisabled();
	ImGui::TextDisabled("A preview sends no events.");
}

void edt::timeline_window_panel::draw_interp()
{
	std::vector<timeline_edit::key_ref> segments;
	for (const key_id& key : m_model.selection()) {
		if (m_model.usable(key.first) && key.second + 1 < m_model.clip().tracks[key.first].times.size()) segments.push_back({ key.first, key.second });
	}
	if (segments.empty()) {
		ImGui::TextDisabled("Interp: a track's last key has none.");
		return;
	}
	const auto of = [this](const timeline_edit::key_ref& segment) {
		return scn::interp_of(m_model.clip().tracks[segment.track], segment.key);
	};
	const scn::timeline_interp first = of(segments.front());
	const bool same = std::ranges::all_of(segments, [&](const timeline_edit::key_ref& segment) { return of(segment) == first; });
	std::uint32_t types = 0;
	for (const timeline_edit::key_ref& segment : segments) types |= 1u << static_cast<std::uint32_t>(m_model.clip().tracks[segment.track].type);
	std::vector<std::string_view> allowed = interps_of(m_model.clip().tracks[segments.front().track].type);
	for (std::uint32_t type = 0; type < 32; ++type) {
		if ((types & (1u << type)) == 0) continue;
		const std::vector<std::string_view> own = interps_of(static_cast<scn::timeline_value_type>(type));
		std::erase_if(allowed, [&](std::string_view name) { return std::ranges::find(own, name) == own.end(); });
	}
	const std::string current = same ? std::string{ interp_name(first.kind) } : std::string{ "mixed" };
	if (ImGui::BeginCombo("Interp", current.c_str())) {
		for (const std::string_view name : allowed) {
			if (ImGui::Selectable(std::string{ name }.c_str(), same && interp_name(first.kind) == name)) {
				const json::value chosen = name != "bezier" ? json::value(name)
					: bezier_json(same && first.kind == scn::timeline_interp_kind::bezier ? first.bezier : std::array{ k_new_bezier_x, 0.0f, 1.0f - k_new_bezier_x, 1.0f });
				apply([&](json::object& timeline) { return timeline_edit::set_interps(timeline, segments, chosen); });
			}
		}
		ImGui::EndCombo();
	}
	if (same && first.kind == scn::timeline_interp_kind::bezier) draw_bezier(first, segments);
}

void edt::timeline_window_panel::draw_bezier(const scn::timeline_interp& interp, const std::vector<timeline_edit::key_ref>& segments)
{
	const auto write = [&](const std::array<float, 4>& points) {
		apply([&](json::object& timeline) { return timeline_edit::set_interps(timeline, segments, bezier_json(points)); });
	};
	const float side = std::min(em(140.0f), ImGui::GetContentRegionAvail().x);
	const ImVec2 origin = ImGui::GetCursorScreenPos();
	const auto at = [&](float x, float y) {
		return ImVec2{ origin.x + x * side, origin.y + (k_bezier_high - y) / (k_bezier_high - k_bezier_low) * side };
	};
	ImDrawList& list = *ImGui::GetWindowDrawList();
	list.AddRectFilled(origin, { origin.x + side, origin.y + side }, ImGui::GetColorU32(ImGuiCol_FrameBg));
	list.AddLine(at(0.0f, 0.0f), at(1.0f, 0.0f), ImGui::GetColorU32(ImGuiCol_Separator));
	list.AddLine(at(0.0f, 1.0f), at(1.0f, 1.0f), ImGui::GetColorU32(ImGuiCol_Separator));
	ImVec2 from = at(0.0f, 0.0f);
	constexpr int k_steps = 32;
	for (int i = 1; i <= k_steps; ++i) {
		const float u = static_cast<float>(i) / k_steps;
		const ImVec2 to = at(u, std::clamp(scn::ease(interp, u), k_bezier_low, k_bezier_high));
		list.AddLine(from, to, ImGui::ColorConvertFloat4ToU32(colors().info), dpi_px(2.0f));
		from = to;
	}
	const float radius = em(5.0f);
	for (std::size_t handle = 0; handle < 2; ++handle) {
		const ImVec2 centre = at(interp.bezier[handle * 2], std::clamp(interp.bezier[handle * 2 + 1], k_bezier_low, k_bezier_high));
		m_bezier_handles[handle] = point{ centre.x, centre.y };
		list.AddLine(handle == 0 ? at(0.0f, 0.0f) : at(1.0f, 1.0f), centre, ImGui::GetColorU32(ImGuiCol_TextDisabled));
		list.AddCircleFilled(centre, radius, ImGui::GetColorU32(ImGuiCol_Text));
		ImGui::SetCursorScreenPos({ centre.x - radius, centre.y - radius });
		ImGui::PushID(static_cast<int>(handle));
		ImGui::InvisibleButton("##handle", { radius * 2.0f, radius * 2.0f });
		ImGui::PopID();
		if (ImGui::IsItemActivated()) {
			// What was edited before is a record of its own.
			m_timeline.commit_pending();
			m_bezier_drag = bezier_drag{ interp.bezier, segments, handle, m_timeline.generation() };
		}
		const bool dragged = m_bezier_drag && m_bezier_drag->handle == handle;
		if (dragged && ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f)) {
			const ImVec2 mouse = ImGui::GetIO().MousePos;
			std::array<float, 4> points = interp.bezier;
			points[handle * 2] = std::clamp((mouse.x - origin.x) / side, 0.0f, 1.0f);
			points[handle * 2 + 1] = std::clamp(k_bezier_high - (mouse.y - origin.y) / side * (k_bezier_high - k_bezier_low), k_bezier_low, k_bezier_high);
			if (points != interp.bezier) {
				write(points);
				m_bezier_drag->generation = m_timeline.generation();
			}
		}
	}
	ImGui::SetCursorScreenPos(origin);
	ImGui::Dummy({ side, side });
	std::array<float, 4> points = interp.bezier;
	if (ImGui::DragFloat4("x1 y1 x2 y2", points.data(), 0.01f, 0.0f, 0.0f, "%.2f")) {
		points[0] = std::clamp(points[0], 0.0f, 1.0f);
		points[2] = std::clamp(points[2], 0.0f, 1.0f);
		write(points);
	}
}

void edt::timeline_window_panel::cancel_bezier_drag()
{
	const bezier_drag cancelled = *m_bezier_drag;
	m_bezier_drag.reset();
	m_drag_cancelled = true;
	if (cancelled.generation != m_timeline.generation()) return;
	apply([&](json::object& timeline) { return timeline_edit::set_interps(timeline, cancelled.segments, bezier_json(cancelled.before)); });
}

void edt::timeline_window_panel::refuse(std::string why)
{
	m_refusal = std::move(why);
	m_refused_paste.reset();
}

void edt::timeline_window_panel::copy_keys()
{
	if (timeline_clipboard copied = m_model.copy_selected(); !copied.keys.empty()) *m_clipboard = std::move(copied);
}

void edt::timeline_window_panel::cut_keys()
{
	timeline_clipboard copied = m_model.copy_selected();
	if (copied.keys.empty()) return;
	if (apply([this](json::object& timeline) { return m_model.remove_selected(timeline); })) {
		*m_clipboard = std::move(copied);
		m_model.clear_selection();
	}
}

void edt::timeline_window_panel::paste_keys()
{
	m_refused_paste.reset();
	const timeline_window_model::paste_plan plan = m_model.plan_paste(*m_clipboard, m_model.cursor());
	if (!plan.refused.empty()) {
		std::string why = plan.refused;
		if (plan.missing && m_preview.node_name && !plan.missing->first.empty()) {
			const std::vector<std::string>& target = plan.missing->first;
			why = std::format("the clip has no track {}: {}", target_label(target, m_preview.node_name(target)), plan.missing->second);
		}
		refuse(std::move(why));
		if (plan.needs_duration) m_refused_paste = refused_paste{ m_model.cursor(), *plan.needs_duration };
		return;
	}
	if (apply([&](json::object& timeline) { return timeline_edit::paste_keys(timeline, plan.keys); })) m_model.select_pasted(plan.keys);
}

void edt::timeline_window_panel::draw_extend_and_paste()
{
	if (!m_refused_paste || m_refusal.empty() || !read_only_note().empty()) return;
	const refused_paste refused = *m_refused_paste;
	if (!ImGui::Button(std::format("Extend clip to {:.3f} s and paste", refused.duration).c_str())) return;
	std::vector<timeline_edit::pasted_key> pasted;
	const bool done = apply([&](json::object& timeline) {
		json::object longer = timeline;
		if (const timeline_edit::result result = timeline_edit::set_duration(longer, refused.duration); !result) return result;
		// The plan of the longer clip: the model still holds the short one.
		timeline_window_model planner = m_model;
		planner.refresh(longer);
		const timeline_window_model::paste_plan plan = planner.plan_paste(*m_clipboard, refused.time);
		if (!plan.refused.empty()) return timeline_edit::result{ plan.refused, {} };
		const timeline_edit::result result = timeline_edit::paste_keys(longer, plan.keys);
		if (result) {
			timeline = std::move(longer);
			pasted = plan.keys;
		}
		return result;
	});
	if (done) {
		m_model.select_pasted(pasted);
	}
}
