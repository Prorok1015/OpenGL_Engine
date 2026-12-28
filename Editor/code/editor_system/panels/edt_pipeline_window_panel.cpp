#include "edt_pipeline_window_panel.h"
#include "edt_data_document.h"
#include "edt_pipeline_links.h"
#include "edt_ui_metrics.h"
#include <snk/desc/desc_system.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/gui/gui_theme.h>
#include <snk/render/rnd_pipeline_desc.h>
#include <snk/resource/res_system.h>
#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>
#include <algorithm>
#include <format>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace json = boost::json;
namespace links_edit = edt::pipeline_links;

namespace
{
	constexpr std::size_t k_picker_rows = 200;
	constexpr std::string_view k_pass_extension = "pass.desc";

	// The pointer of a problem is under the link at `index`.
	bool under_link(const std::string& pointer, std::size_t index)
	{
		const std::string prefix = std::format("/passes/{}", index);
		return pointer == prefix || pointer.starts_with(prefix + "/");
	}

	bool under_any_link(const std::string& pointer)
	{
		return pointer.starts_with("/passes/");
	}

	struct view_flag_labels
	{
		std::string_view flag;
		const char* any;
		const char* no;
		const char* yes;
	};

	constexpr view_flag_labels k_view_flags[] = {
		{ "target_is_texture", "every view", "screen views", "texture views" },
		{ "editor_camera", "every camera", "cameras of the game", "cameras of the editor" },
		{ "has_overlays", "with overlays or not", "views without overlays", "views with overlays" },
		{ "main_view", "main view or not", "all but the main view", "the main view" },
		{ "linear_output", "any picture", "views with a finished picture", "monitors that give light" },
	};
	static_assert(std::size(k_view_flags) == std::size(rnd::k_view_conditions));

	const char* label_of(const view_flag_labels& labels, std::optional<bool> value)
	{
		if (!value) return labels.any;
		return *value ? labels.yes : labels.no;
	}
}

edt::pipeline_window_panel::pipeline_window_panel(data_document& document, editor_services& services, document_id id, bool quiet)
	: data_document_panel(document, services, id, quiet)
	, m_document(document)
	, m_services(services)
{
}

edt::pipeline_window_panel::~pipeline_window_panel()
{
	// By the cached file: the document may be closed before the last reference to this window goes.
	if (m_sink && m_published_any) m_sink(m_published_file, {});
}

void edt::pipeline_window_panel::forget_name_edit()
{
	m_name_index = ~std::size_t{ 0 };
	m_name_text.clear();
	m_name_refused.clear();
}

std::vector<edt::problem> edt::pipeline_window_panel::rows() const
{
	std::vector<problem> out;
	for (const rnd::pipeline_problem& item : m_check.problems) {
		problem row;
		row.severity = problem_severity::error;
		row.file = std::string(m_document.source().view());
		row.code = item.code;
		row.message = item.json_pointer.empty() ? item.message : std::format("{}: {}", item.json_pointer, item.message);
		out.push_back(std::move(row));
	}
	return out;
}

void edt::pipeline_window_panel::update(std::chrono::steady_clock::time_point now)
{
	refresh_check(now);
}

void edt::pipeline_window_panel::refresh_check(std::chrono::steady_clock::time_point now)
{
	constexpr auto k_pending_wait = std::chrono::milliseconds(250);
	constexpr auto k_recheck_wait = std::chrono::seconds(1);
	const bool moved = m_checked_generation != m_document.generation();
	if (!moved && now - m_checked_at < (m_check.pending ? k_pending_wait : k_recheck_wait)) return;
	res::resource_system* resources = m_services.resources();
	desc::desc_system* descs = m_services.descs();
	if (!resources || !descs) return;
	// An edit from elsewhere (undo, a reload) may have moved the links under what was being typed.
	if (moved) forget_name_edit();
	m_checked_generation = m_document.generation();
	m_checked_at = now;
	const json::value shown = m_document.shown();
	m_check = shown.is_object() ? m_checker.check(*resources, *descs, m_document.source(), shown.as_object(), m_types) : pipeline_check{};
	if (!m_sink) return;
	std::vector<problem> fresh = rows();
	if (fresh.size() == m_published.size() && std::equal(fresh.begin(), fresh.end(), m_published.begin(), [](const problem& a, const problem& b) {
			return a.file == b.file && a.code == b.code && a.message == b.message;
		})) {
		return;
	}
	m_published = fresh;
	m_published_any = !fresh.empty();
	m_published_file = m_document.source();
	m_sink(m_published_file, std::move(fresh));
}

void edt::pipeline_window_panel::draw_before_fields()
{
	refresh_check(std::chrono::steady_clock::now());
}

bool edt::pipeline_window_panel::draw_custom_field(const std::string& label, json::value& value)
{
	if (label != "passes") return data_document_panel::draw_custom_field(label, value);
	if (!value.is_array() && !value.is_null()) {
		ImGui::TextColored(colors().error, "passes is not a list: fix it in the file");
		return false;
	}
	// An absent list is written only when a link is added.
	json::array none;
	json::array& links = value.is_array() ? value.as_array() : none;
	bool changed = false;
	ImGui::TextUnformatted("passes");
	ImGui::SameLine();
	ImGui::TextDisabled("%zu", links.size());
	for (std::size_t i = 0; i < links.size(); ++i) {
		ImGui::PushID(static_cast<int>(i));
		const bool one = draw_link(links, i);
		ImGui::PopID();
		changed = changed || one;
		if (one) break;
	}
	if (ImGui::Button("Add pass...")) {
		m_pick_index = links.size();
		m_pick_generation = m_document.generation();
		m_open_picker = true;
	}
	// Outside the links' ids: the popup is asked for by the id it is drawn under.
	if (std::exchange(m_open_picker, false)) ImGui::OpenPopup("##pipeline_pass_picker");
	changed = draw_pass_picker(links) || changed;
	if (changed) forget_name_edit();
	if (changed && value.is_null()) value = std::move(none);
	return changed;
}

bool edt::pipeline_window_panel::draw_link(json::array& links, std::size_t index)
{
	if (!links[index].is_object()) {
		ImGui::TextDisabled("passes/%zu is not an object", index);
		return false;
	}
	bool changed = false;
	const json::object& link = links[index].as_object();
	if (link.contains("repeat")) {
		draw_group(link, index);
		return false;
	}
	const json::value* name_value = link.if_contains("name");
	const std::string name = name_value && name_value->is_string() ? std::string(name_value->as_string()) : std::string{};

	std::string text = m_name_index == index ? m_name_text : name;
	ImGui::SetNextItemWidth(em(180.f));
	if (ImGui::InputText("##name", &text)) {
		m_name_index = index;
		m_name_text = text;
		m_name_refused.clear();
	}
	if (ImGui::IsItemDeactivatedAfterEdit() && m_name_index == index) {
		const std::string problem = links_edit::name_problem(links, index, m_name_text);
		if (problem.empty()) {
			changed = links_edit::rename(links, index, m_name_text);
			m_name_index = ~std::size_t{ 0 };
		} else {
			m_name_refused = problem;
		}
	}
	if (m_name_index == index && !m_name_refused.empty()) {
		ImGui::SameLine();
		ImGui::TextColored(colors().error, "%s", m_name_refused.c_str());
	}

	ImGui::SameLine();
	bool enabled = links_edit::enabled(link);
	if (ImGui::Checkbox("enabled", &enabled)) changed = links_edit::set_enabled(links, index, enabled) || changed;
	ImGui::SameLine();
	ImGui::SetNextItemWidth(em(120.f));
	const auto conditions = std::ranges::count_if(k_view_flags, [&](const view_flag_labels& labels) {
		return links_edit::view_flag(link, labels.flag).has_value();
	});
	const auto asked = std::ranges::find_if(k_view_flags, [&](const view_flag_labels& labels) {
		return links_edit::view_flag(link, labels.flag).has_value();
	});
	const std::string summary = conditions == 0 ? std::string("every view")
		: conditions == 1 ? std::string(label_of(*asked, links_edit::view_flag(link, asked->flag)))
		: std::format("{} conditions", conditions);
	if (ImGui::BeginCombo("##when", summary.c_str(), ImGuiComboFlags_HeightLargest)) {
		for (const view_flag_labels& labels : k_view_flags) {
			ImGui::SeparatorText(std::string(labels.flag).c_str());
			const std::optional<bool> condition = links_edit::view_flag(link, labels.flag);
			for (const std::optional<bool> option : { std::optional<bool>{}, std::optional<bool>{ false }, std::optional<bool>{ true } }) {
				if (ImGui::Selectable(label_of(labels, option), option == condition)) {
					changed = links_edit::set_view_flag(links, index, labels.flag, option) || changed;
				}
			}
		}
		ImGui::EndCombo();
	}
	if (ImGui::IsItemHovered()) ImGui::SetTooltip("The views the pass runs in: when.view.");

	ImGui::SameLine();
	ImGui::BeginDisabled(index == 0);
	if (ImGui::ArrowButton("##up", ImGuiDir_Up)) changed = links_edit::move(links, index, -1) || changed;
	ImGui::EndDisabled();
	ImGui::SameLine();
	ImGui::BeginDisabled(index + 1 >= links.size());
	if (ImGui::ArrowButton("##down", ImGuiDir_Down)) changed = links_edit::move(links, index, 1) || changed;
	ImGui::EndDisabled();
	ImGui::SameLine();
	if (ImGui::SmallButton("Remove")) changed = links_edit::remove(links, index) || changed;
	if (changed) return true;

	const json::value* parent = link.if_contains("__parent");
	ImGui::TextDisabled("from");
	ImGui::SameLine();
	ImGui::TextUnformatted(parent && parent->is_string() ? std::string(parent->as_string()).c_str() : "(no pass: described here)");
	ImGui::SameLine();
	if (ImGui::SmallButton("Change...")) {
		m_pick_index = index;
		m_pick_generation = m_document.generation();
		m_open_picker = true;
	}
	if (index < m_check.merged.size() && !m_check.merged[index].empty()) {
		ImGui::TextDisabled("= %s", m_check.merged[index].c_str());
	}
	for (const rnd::pipeline_problem& item : m_check.problems) {
		if (under_link(item.json_pointer, index)) {
			ImGui::TextColored(colors().error, "%s: %s", item.json_pointer.c_str(), item.message.c_str());
		}
	}
	ImGui::Separator();
	return false;
}

void edt::pipeline_window_panel::draw_group(const json::object& group, std::size_t index) const
{
	ImGui::TextDisabled("%s", index < m_check.merged.size() && !m_check.merged[index].empty()
		? m_check.merged[index].c_str() : "repeat group");
	if (const json::value* passes = group.if_contains("passes"); passes && passes->is_array()) {
		for (const json::value& pass : passes->get_array()) {
			const json::value* name = pass.is_object() ? pass.get_object().if_contains("name") : nullptr;
			if (name && name->is_string()) ImGui::BulletText("%s", name->get_string().c_str());
		}
	}
	ImGui::TextDisabled("A repeat group is edited in the file.");
	for (const rnd::pipeline_problem& item : m_check.problems) {
		if (under_link(item.json_pointer, index)) {
			ImGui::TextColored(colors().error, "%s: %s", item.json_pointer.c_str(), item.message.c_str());
		}
	}
	ImGui::Separator();
}

bool edt::pipeline_window_panel::draw_pass_picker(json::array& links)
{
	const picker::catalog* catalog = asset_catalog();
	if (!ImGui::BeginPopup("##pipeline_pass_picker")) return false;
	bool changed = false;
	// The links moved under the pick (an undo, a reload): the index it was made for is not the same link.
	if (m_pick_generation != m_document.generation()) {
		ImGui::CloseCurrentPopup();
		ImGui::EndPopup();
		return false;
	}
	if (ImGui::IsWindowAppearing()) {
		m_query.clear();
		ImGui::SetKeyboardFocusHere();
	}
	if (!catalog) {
		ImGui::TextDisabled("No project is open: there are no pass files to pick.");
		ImGui::EndPopup();
		return false;
	}
	ImGui::SetNextItemWidth(em(360.f));
	ImGui::InputTextWithHint("##query", "search", &m_query);
	const picker::filter wanted{ .kind = desc::field_kind::res_tag, .ref_type = {}, .extensions = std::string(k_pass_extension) };
	const picker::candidates_page& page = picker::cached_candidates(m_page, *catalog, wanted, m_query, k_picker_rows);
	ImGui::TextDisabled("%zu passes", page.total);
	if (ImGui::BeginChild("##passes", ImVec2(em(420.f), em(260.f)))) {
		for (std::size_t i = 0; i < page.items.size(); ++i) {
			const asset_record& record = *page.items[i].record;
			const std::string row = std::format("{}   {}", record.path.relative(), page.items[i].layer_label);
			ImGui::PushID(static_cast<int>(i));
			const std::string parent(record.path.view());
			const std::string refused = links_edit::parent_problem(parent);
			ImGui::BeginDisabled(!refused.empty());
			const bool picked = ImGui::Selectable(row.c_str());
			ImGui::EndDisabled();
			if (!refused.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", refused.c_str());
			if (picked) {
				if (m_pick_index >= links.size()) {
					const desc::desc_system* descs = m_services.descs();
					changed = links_edit::add(links, parent, descs ? descs->current_version("pass_desc") : rnd::k_pass_desc_version);
				} else {
					changed = links_edit::set_parent(links, m_pick_index, parent);
				}
				ImGui::CloseCurrentPopup();
			}
			ImGui::PopID();
		}
	}
	ImGui::EndChild();
	ImGui::EndPopup();
	return changed;
}

void edt::pipeline_window_panel::draw_after_fields()
{
	ImGui::Spacing();
	ImGui::SeparatorText("Check");
	if (m_check.pending) ImGui::TextDisabled("A pass is still loading...");
	std::size_t shown = 0;
	for (const rnd::pipeline_problem& item : m_check.problems) {
		if (under_any_link(item.json_pointer)) continue;
		ImGui::TextColored(colors().error, "%s%s%s", item.json_pointer.c_str(), item.json_pointer.empty() ? "" : ": ", item.message.c_str());
		++shown;
	}
	if (!m_check.pending && m_check.problems.empty()) {
		ImGui::TextColored(colors().text_secondary, "The pipeline compiles: no problems.");
	} else if (shown == 0 && !m_check.problems.empty()) {
		ImGui::TextDisabled("%zu problems, under the passes above.", m_check.problems.size());
	}
}
