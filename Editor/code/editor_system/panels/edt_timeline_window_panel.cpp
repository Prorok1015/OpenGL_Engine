#include "edt_timeline_window_panel.h"
#include "edt_data_document.h"
#include "edt_settings.h"
#include "edt_ui_metrics.h"
#include <snk/editor/edt_editor_services.h>
#include <snk/gui/gui_theme.h>
#include <boost/json.hpp>
#include <glm/gtc/quaternion.hpp>
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <format>

namespace json = boost::json;

namespace
{
	constexpr std::string_view k_settings_file = "timeline.json";
	constexpr float k_hit_radius_em = 0.45f;

	struct snap_choice
	{
		const char* label;
		float step;
	};
	constexpr std::array<snap_choice, 4> k_snaps{ { { "off", 0.0f }, { "1/24 s", 1.0f / 24.0f }, { "1/30 s", 1.0f / 30.0f }, { "1/60 s", 1.0f / 60.0f } } };

	float tick_step(float pixels_per_second, float min_pixels)
	{
		float step = 0.01f;
		for (const float factor : { 2.0f, 2.5f, 2.0f, 2.0f, 2.5f, 2.0f, 2.0f, 2.5f, 2.0f, 2.0f, 2.5f, 2.0f }) {
			if (step * pixels_per_second >= min_pixels) break;
			step *= factor;
		}
		return step;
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
	, m_editor(services)
{
	load_snap();
}

void edt::timeline_window_panel::load_snap()
{
	res::resource_system* resources = m_editor.resources();
	if (!resources) return;
	const std::optional<std::string> text = read_setting(*resources, k_settings_file);
	if (!text) return;
	boost::system::error_code error;
	const json::value held = json::parse(*text, error);
	if (error || !held.is_object()) return;
	if (const json::value* snap = held.get_object().if_contains("snap"); snap && snap->is_number()) {
		m_model.set_snap(static_cast<float>(snap->to_number<double>()));
	}
}

void edt::timeline_window_panel::store_snap() const
{
	if (res::resource_system* resources = m_editor.writable_resources()) {
		write_setting(*resources, k_settings_file, json::serialize(json::object{ { "snap", m_model.snap() } }));
	}
}

void edt::timeline_window_panel::refresh_model()
{
	if (m_read && m_read_generation == m_timeline.generation()) return;
	m_read = true;
	m_read_generation = m_timeline.generation();
	const json::value shown = m_timeline.shown();
	if (const json::object* timeline = shown.if_object()) m_model.refresh(*timeline);
}

std::string edt::timeline_window_panel::read_only_note() const
{
	if (!m_timeline.read_only_reason().empty()) return m_timeline.read_only_reason();
	if (m_timeline.own().contains("__parent")) {
		return "This clip inherits its tracks from a parent: an edited list would copy the whole list, so it is shown read-only.";
	}
	return {};
}

template<typename Operation>
bool edt::timeline_window_panel::apply(Operation&& operation)
{
	timeline_edit::result result;
	m_timeline.edit([&](json::value& shown) {
		json::object* timeline = shown.if_object();
		if (!timeline) return false;
		result = operation(*timeline);
		return static_cast<bool>(result);
	});
	m_refusal = result.error;
	refresh_model();
	return static_cast<bool>(result);
}

bool edt::timeline_window_panel::put_tracks(const json::object& timeline)
{
	const bool changed = m_timeline.edit([&timeline](json::value& shown) {
		const json::value* tracks = timeline.if_contains("tracks");
		if (!shown.is_object() || !tracks) return false;
		shown.get_object()["tracks"] = *tracks;
		return true;
	});
	refresh_model();
	return changed;
}

void edt::timeline_window_panel::draw_body()
{
	refresh_model();
	const std::string note = read_only_note();
	const bool read_only = !note.empty();
	// The document's own reason is above the toolbar already.
	if (read_only && m_timeline.read_only_reason().empty()) ImGui::TextColored(colors().info, "%s", note.c_str());
	draw_clip_header(read_only);
	if (const std::optional<scn::timeline_problem>& problem = m_model.problem()) {
		ImGui::TextColored(colors().error, "%s: %s", problem->pointer.c_str(), problem->reason.c_str());
		if (problem->track < m_model.clip().tracks.size()) {
			ImGui::SameLine();
			if (ImGui::SmallButton("Show##problem")) {
				m_model.expand_group_of(problem->track);
				m_model.select_track(problem->track);
			}
		}
	}
	if (!m_refusal.empty()) ImGui::TextColored(colors().warning, "%s", m_refusal.c_str());

	const float available = ImGui::GetContentRegionAvail().x;
	const bool side = available >= em(46.0f);
	const float panel_width = side ? em(18.0f) : 0.0f;
	const float panel_height = side ? 0.0f : ImGui::GetFrameHeightWithSpacing() * 6.0f;
	const ImVec2 size{ side ? available - panel_width - ImGui::GetStyle().ItemSpacing.x : 0.0f, side ? 0.0f : -panel_height };
	if (ImGui::BeginChild("##timeline", size, ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoScrollbar)) {
		const float names_width = std::min(em(14.0f), ImGui::GetContentRegionAvail().x * 0.45f);
		const float width = std::max(1.0f, ImGui::GetContentRegionAvail().x - names_width);
		if (m_fit) {
			m_model.fit(width - em(1.0f));
			m_fit = false;
		}
		draw_ruler(names_width, width);
		draw_rows(names_width, read_only);
	}
	ImGui::EndChild();
	handle_keys(read_only);
	if (side) ImGui::SameLine();
	if (ImGui::BeginChild("##key", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders)) draw_key_panel(read_only);
	ImGui::EndChild();
}

void edt::timeline_window_panel::draw_clip_header(bool read_only)
{
	ImGui::Text("Time %.3f", m_model.cursor());
	ImGui::SameLine();
	ImGui::BeginDisabled(read_only);
	float duration = m_model.clip().duration;
	ImGui::SetNextItemWidth(em(7.0f));
	if (ImGui::DragFloat("Duration", &duration, 0.01f, 0.01f, 0.0f, "%.3f")) {
		apply([duration](json::object& timeline) { return timeline_edit::set_duration(timeline, duration); });
	}
	ImGui::SameLine();
	constexpr std::array<const char*, 3> wraps{ "once", "loop", "ping_pong" };
	int wrap = static_cast<int>(m_model.clip().wrap);
	ImGui::SetNextItemWidth(em(7.0f));
	if (ImGui::Combo("Wrap", &wrap, wraps.data(), static_cast<int>(wraps.size()))) {
		apply([wrap](json::object& timeline) { return timeline_edit::set_wrap(timeline, static_cast<scn::timeline_wrap>(wrap)); });
	}
	ImGui::EndDisabled();
	ImGui::SameLine();
	const auto current = std::ranges::find_if(k_snaps, [this](const snap_choice& c) { return std::abs(c.step - m_model.snap()) < 1e-5f; });
	ImGui::SetNextItemWidth(em(7.0f));
	if (ImGui::BeginCombo("Snap", current != k_snaps.end() ? current->label : "custom")) {
		for (const snap_choice& choice : k_snaps) {
			if (ImGui::Selectable(choice.label, current != k_snaps.end() && current->step == choice.step)) {
				m_model.set_snap(choice.step);
				store_snap();
			}
		}
		ImGui::EndCombo();
	}
}

void edt::timeline_window_panel::draw_ruler(float names_width, float width)
{
	const ImVec2 origin = ImGui::GetCursorScreenPos();
	const float height = ImGui::GetFrameHeight();
	m_lanes_left = origin.x + names_width;
	m_lanes_width = width;
	m_ruler_y = origin.y + height * 0.5f;
	ImGui::SetCursorScreenPos({ m_lanes_left, origin.y });
	ImGui::InvisibleButton("##ruler", { width, height });
	if (ImGui::IsItemActive()) {
		const float time = m_model.time_at(ImGui::GetIO().MousePos.x - m_lanes_left);
		m_model.set_cursor(ImGui::GetIO().KeyShift ? time : m_model.snapped(time));
	}
	ImDrawList& list = *ImGui::GetWindowDrawList();
	list.PushClipRect({ m_lanes_left, origin.y }, { m_lanes_left + width, origin.y + height }, true);
	const float step = tick_step(m_model.pixels_per_second(), em(4.0f));
	const int last = static_cast<int>(m_model.time_at(width) / step) + 1;
	for (int i = static_cast<int>(m_model.scroll() / step); i <= last; ++i) {
		const float time = static_cast<float>(i) * step;
		const float x = m_lanes_left + m_model.x_of(time);
		list.AddLine({ x, origin.y + height * 0.6f }, { x, origin.y + height }, ImGui::GetColorU32(ImGuiCol_TextDisabled));
		const std::string label = std::format("{:.2f}", time);
		list.AddText({ x + dpi_px(2.0f), origin.y }, ImGui::GetColorU32(ImGuiCol_TextDisabled), label.c_str());
	}
	const float cursor = m_lanes_left + m_model.x_of(m_model.cursor());
	list.AddTriangleFilled({ cursor - em(0.35f), origin.y }, { cursor + em(0.35f), origin.y }, { cursor, origin.y + height * 0.5f },
		ImGui::ColorConvertFloat4ToU32(colors().info));
	list.PopClipRect();
}

void edt::timeline_window_panel::draw_rows(float names_width, bool read_only)
{
	m_lanes.clear();
	m_marks.clear();
	if (ImGui::BeginChild("##rows", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollWithMouse)) {
		const scn::timeline_desc& clip = m_model.clip();
		const float row = ImGui::GetFrameHeight();
		const float radius = em(0.35f);
		const ImVec2 origin = ImGui::GetCursorScreenPos();
		ImDrawList& list = *ImGui::GetWindowDrawList();
		float y = origin.y;
		const auto name = [&](const std::string& text, float indent) {
			list.PushClipRect({ origin.x, y }, { m_lanes_left - dpi_px(4.0f), y + row }, true);
			list.AddText({ origin.x + indent, y + ImGui::GetStyle().FramePadding.y }, ImGui::GetColorU32(ImGuiCol_Text), text.c_str());
			list.PopClipRect();
		};
		const auto mark = [&](float time, ImU32 colour, bool selected) {
			const ImVec2 at{ m_lanes_left + m_model.x_of(time), y + row * 0.5f };
			if (at.x >= m_lanes_left - radius && at.x <= m_lanes_left + m_lanes_width + radius) diamond(list, at, radius, colour, selected);
			return point{ at.x, at.y };
		};
		for (const timeline_window_model::group& group : m_model.groups()) {
			const bool expanded = m_model.is_expanded(group.label);
			ImGui::SetCursorScreenPos({ origin.x, y });
			ImGui::PushID(group.label.c_str());
			if (ImGui::InvisibleButton("##group", { names_width, row })) m_model.toggle_expanded(group.label);
			ImGui::PopID();
			name(std::format("{} {} ({})", expanded ? "v" : ">", group.label, group.tracks.size()), 0.0f);
			if (!expanded) {
				list.PushClipRect({ m_lanes_left, y }, { m_lanes_left + m_lanes_width, y + row }, true);
				for (const std::size_t track : group.tracks) {
					for (const float time : clip.tracks[track].times) mark(time, ImGui::GetColorU32(ImGuiCol_TextDisabled), false);
				}
				list.PopClipRect();
			}
			y += row;
			if (!expanded) continue;
			for (const std::size_t track : group.tracks) {
				const scn::timeline_track& held = clip.tracks[track];
				if (m_model.selected_track() == track) {
					list.AddRectFilled({ origin.x, y }, { m_lanes_left + m_lanes_width, y + row }, ImGui::GetColorU32(ImGuiCol_Header, 0.4f));
				}
				name(held.component + held.path, em(1.0f));
				m_lanes.push_back({ track, y + row * 0.5f });
				list.PushClipRect({ m_lanes_left, y }, { m_lanes_left + m_lanes_width, y + row }, true);
				for (std::size_t key = 0; key < held.times.size(); ++key) {
					const bool selected = m_model.is_selected({ track, key });
					const ImU32 colour = selected ? ImGui::ColorConvertFloat4ToU32(colors().info) : ImGui::GetColorU32(ImGuiCol_Text);
					m_marks.push_back({ { track, key }, mark(held.times[key], colour, selected) });
				}
				list.PopClipRect();
				y += row;
			}
		}
		if (clip.tracks.empty()) {
			list.AddText({ m_lanes_left + em(1.0f), y }, ImGui::GetColorU32(ImGuiCol_TextDisabled), "No tracks yet.");
		}
		if (!clip.events.empty()) {
			name("Events", 0.0f);
			list.PushClipRect({ m_lanes_left, y }, { m_lanes_left + m_lanes_width, y + row }, true);
			for (const scn::timeline_marker& event : clip.events) {
				const float x = m_lanes_left + m_model.x_of(event.time);
				list.AddRectFilled({ x - dpi_px(2.0f), y + row * 0.2f }, { x + dpi_px(2.0f), y + row * 0.8f }, ImGui::ColorConvertFloat4ToU32(colors().warning));
			}
			list.PopClipRect();
			y += row;
		}
		const float bottom = std::max(y, origin.y + ImGui::GetContentRegionAvail().y);
		const float cursor = m_lanes_left + m_model.x_of(m_model.cursor());
		if (cursor >= m_lanes_left) list.AddLine({ cursor, origin.y }, { cursor, bottom }, ImGui::ColorConvertFloat4ToU32(colors().info));
		ImGui::SetCursorScreenPos({ m_lanes_left, origin.y });
		ImGui::InvisibleButton("##canvas", { m_lanes_width, std::max(row, bottom - origin.y) },
			ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
		handle_canvas(read_only);
		if (m_box_from) {
			list.AddRect({ m_box_from->x, m_box_from->y }, ImGui::GetIO().MousePos, ImGui::ColorConvertFloat4ToU32(colors().info));
		}
	}
	ImGui::EndChild();
}

const edt::timeline_window_panel::key_mark* edt::timeline_window_panel::mark_at(point at) const
{
	const key_mark* found = nullptr;
	float nearest = em(k_hit_radius_em);
	for (const key_mark& mark : m_marks) {
		if (std::abs(mark.at.y - at.y) > em(0.8f)) continue;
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
		} else if (wheel != 0.0f && io.KeyShift) {
			m_model.pan(-wheel * em(4.0f));
		} else if (wheel != 0.0f) {
			ImGui::SetScrollY(ImGui::GetScrollY() - wheel * ImGui::GetFrameHeight() * 3.0f);
		}
	}
	if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f)) {
		m_model.pan(-io.MouseDelta.x);
		return;
	}

	if (ImGui::IsItemActivated() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
		m_refusal.clear();
		const key_mark* hit = mark_at(mouse);
		if (hit) {
			const key_id key = hit->key;
			if (io.KeyCtrl) m_model.toggle(key);
			else if (io.KeyShift) m_model.select_range(key);
			else if (!m_model.is_selected(key)) m_model.select(key);
			else m_model.select_track(key.first);
			if (!read_only && m_model.is_selected(key)) {
				m_drag = key_drag{ m_timeline.shown().as_object(), mouse.x, m_model.clip().tracks[key.first].times[key.second], false };
			}
		} else if (const lane* under = lane_at(mouse.y); under && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && !read_only) {
			const float time = m_model.snapped(m_model.time_at(mouse.x - m_lanes_left));
			const std::size_t track = under->track;
			std::size_t made = 0;
			const float at = std::clamp(time, 0.0f, m_model.clip().duration);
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
			m_box_from = mouse;
		}
	}

	// Before the release below: with keyboard navigation Escape also lets go of the widget.
	if (m_drag && ImGui::IsKeyPressed(ImGuiKey_Escape)) end_drag(true);
	if (m_drag && ImGui::IsItemActive() && (m_drag->moved || std::abs(mouse.x - m_drag->start_x) > io.MouseDragThreshold)) {
		m_drag->moved = true;
		float shift = (mouse.x - m_drag->start_x) / m_model.pixels_per_second();
		if (!io.KeyShift) shift = m_model.snapped(m_drag->grabbed_time + shift) - m_drag->grabbed_time;
		// Moved from where the drag began, so a stop met on the way is not carried along.
		json::object moved = m_drag->before;
		if (const timeline_edit::result result = m_model.move_selected(moved, shift); result) put_tracks(moved);
		else m_refusal = result.error;
	}

	if (!ImGui::IsItemActive()) {
		if (m_box_from) {
			const auto [left, right] = std::minmax(m_box_from->x, mouse.x);
			const auto [top, bottom] = std::minmax(m_box_from->y, mouse.y);
			for (const key_mark& mark : m_marks) {
				if (mark.at.x >= left && mark.at.x <= right && mark.at.y >= top && mark.at.y <= bottom) m_model.select_also(mark.key);
			}
			m_box_from.reset();
		}
		end_drag(false);
	}
}

void edt::timeline_window_panel::end_drag(bool cancel)
{
	if (!m_drag) return;
	if (cancel) {
		if (m_drag->moved) put_tracks(m_drag->before);
		m_drag_cancelled = true;
	}
	m_drag.reset();
}

void edt::timeline_window_panel::delete_selected()
{
	if (m_model.selection().empty()) return;
	if (apply([this](json::object& timeline) { return m_model.remove_selected(timeline); })) m_model.clear_selection();
}

void edt::timeline_window_panel::handle_keys(bool read_only)
{
	const ImGuiIO& io = ImGui::GetIO();
	if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) || io.WantTextInput) return;
	const auto pressed = [](ImGuiKey key) { return ImGui::IsKeyPressed(key); };
	if (m_drag) return;
	if (pressed(ImGuiKey_Escape) && !m_drag_cancelled) m_model.clear_selection();
	m_drag_cancelled = false;
	if (!read_only && pressed(ImGuiKey_Delete)) delete_selected();
	for (const auto& [key, direction] : { std::pair{ ImGuiKey_LeftArrow, -1 }, std::pair{ ImGuiKey_RightArrow, 1 } }) {
		if (!pressed(key)) continue;
		if (io.KeyCtrl) m_model.jump_to_key(direction);
		else m_model.step_cursor(direction);
	}
	if (pressed(ImGuiKey_Home)) m_model.set_cursor(0.0f);
	if (pressed(ImGuiKey_End)) m_model.set_cursor(m_model.clip().duration);
	if (pressed(ImGuiKey_F) && !io.KeyCtrl) m_fit = true;
	if (io.KeyCtrl && pressed(ImGuiKey_A)) m_model.select_all();
}

void edt::timeline_window_panel::draw_key_panel(bool read_only)
{
	const scn::timeline_desc& clip = m_model.clip();
	const auto& selection = m_model.selection();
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
		if (ImGui::DragFloat("Time", &time, 0.005f, 0.0f, clip.duration, "%.3f")) {
			apply([key, time](json::object& timeline) { return timeline_edit::move_key(timeline, key.first, key.second, time); });
		}
		draw_value(key);
		if (key.second + 1 < m_model.clip().tracks[key.first].times.size()) {
			const scn::timeline_interp interp = scn::interp_of(m_model.clip().tracks[key.first], key.second);
			constexpr std::array<const char*, 8> names{ "step", "linear", "slerp", "ease_in", "ease_out", "ease_in_out", "bezier", "unsupported" };
			ImGui::TextDisabled("Interp: %s", names[static_cast<std::size_t>(interp.kind)]);
		}
	}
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
		std::array<char, 512> text{};
		const std::string current = held.type == type::enum_ ? held.enums[key.second] : std::string{ held.tags[key.second].view() };
		current.copy(text.data(), text.size() - 1);
		if (ImGui::InputText("Value", text.data(), text.size(), ImGuiInputTextFlags_EnterReturnsTrue)) set(json::value(text.data()));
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
