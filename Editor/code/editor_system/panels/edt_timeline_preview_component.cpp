#include "edt_timeline_preview_component.h"
#include "edt_inspector_panel.h"
#include "edt_scene_commands.h"
#include "edt_scene_document.h"
#include <snk/command/cmd_types.h>
#include <snk/common/logger/engine_log.h>
#include <snk/desc/desc_node_id.h>
#include <snk/editor/edt_editor_context.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/editor/edt_selection_service.h>
#include <snk/scene/scn_timeline_player.h>
#include <snk/scene/scn_timeline_player_desc.h>
#include <boost/json.hpp>
#include <imgui.h>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace
{
	constexpr std::string_view k_prefab_type = "prefab_desc";
}

edt::timeline_preview_component::timeline_preview_component(ports from)
	: m_ports(std::move(from))
{
	m_section_id = m_ports.inspector.add_component_section([this](const std::string& type, const scn::prefab_desc::prefab_comp_node&,
		const gui::theme_semantic_colors&) {
		if (type == scn::timeline_player_desc::__type) {
			draw(true);
		} else if (type == k_prefab_type) {
			draw(false);
		}
	});
}

edt::timeline_preview_component::~timeline_preview_component()
{
	m_ports.inspector.remove_component_section(m_section_id);
}

void edt::timeline_preview_component::draw(bool without_player)
{
	if (m_ports.inspector_on_prefab && m_ports.inspector_on_prefab()) return;
	const selection& selected = m_ports.context.selection().current();
	if (selected.empty() || selected.document != m_ports.state.id() || !selected.target.empty()) return;

	const live_player found = find_live_player(m_ports.services, selected.world, selected.path);
	const scn::timeline_player* player = found.player;
	if (!player && !without_player) return;
	bool on = player && player->preview;
	const bool locked = m_ports.state.edits_locked();
	ImGui::BeginDisabled(locked || !player || (!on && !found.runs_timeline));
	if (ImGui::Checkbox("Preview", &on)) {
		boost::json::array path;
		for (const std::uint64_t id : selected.path) path.emplace_back(desc::format_node_id(id));
		const boost::json::object args{ { "ref", boost::json::object{ { "context", selected.world }, { "path", std::move(path) } } }, { "on", on } };
		const cmd::result outcome = m_ports.context.actions().invoke("timeline.preview", args);
		if (!outcome.ok) egLOG_WARN("editor/timeline", "timeline.preview: {}", outcome.error);
	}
	ImGui::EndDisabled();
	if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
		ImGui::SetTooltip("%s", locked ? "Preview works in Edit only"
			: !player ? "The player is not in the live world yet"
			: !found.runs_timeline ? "The world does not run scn::timeline: add it to the world's systems"
			: "Plays the clip in the editor from its start; nothing of it is saved, and an edit of the level ends it");
	}
}
