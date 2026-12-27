#include "edt_timeline_preview_component.h"
#include "edt_inspector_panel.h"
#include "edt_scene_commands.h"
#include "edt_scene_document.h"
#include "edt_preview_clip.h"
#include "edt_scene_ref.h"
#include <snk/command/cmd_types.h>
#include <snk/common/logger/engine_log.h>
#include <snk/desc/desc_node_id.h>
#include <snk/editor/edt_editor_context.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/editor/edt_selection_service.h>
#include <snk/scene/scn_animation_collection_desc.h>
#include <snk/scene/scn_timeline_player.h>
#include <snk/scene/scn_timeline_player_desc.h>
#include <boost/json.hpp>
#include <imgui.h>
#include <algorithm>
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
		} else if (type == k_prefab_type && !has_component(scn::timeline_player_desc::__type)) {
			draw(false);
		} else if (type == scn::animation_collection_desc::__type && !has_component(scn::timeline_player_desc::__type)
			&& !has_component(k_prefab_type)) {
			draw(true);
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

	m_choice.level_is(m_ports.state.editor_tag.view());
	live_player found = find_live_player(m_ports.services, selected.world, selected.path);
	const scn::timeline_player* player = found.player;
	if (!player && !without_player) return;
	const std::vector<model_clip> clips = player ? model_clips(*found.registry, found.entity) : std::vector<model_clip>{};
	const res::tag own = clips.empty() ? res::tag{} : own_clip_of(*found.registry, found.entity, *player);
	const model_clip* chosen = m_choice.chosen(selected.world, selected.path, clips, own);
	bool on = player && player->preview;
	const bool locked = m_ports.state.edits_locked();
	ImGui::BeginDisabled(locked || !player || (!on && !found.runs_timeline));
	if (ImGui::Checkbox("Preview", &on)) {
		invoke_preview(timeline_preview_args(selected.world, selected.path, on, chosen ? chosen->file : res::tag{}));
		// The command patches the world: the player read before it may be another or gone.
		found = find_live_player(m_ports.services, selected.world, selected.path);
		player = found.player;
	}
	ImGui::EndDisabled();
	if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
		ImGui::SetTooltip("%s", locked ? "Preview works in Edit only"
			: !player ? "The player is not in the live world yet"
			: !found.runs_timeline ? "The world does not run scn::timeline: add it to the world's systems"
			: "Plays the clip in the editor from its start; nothing of it is saved, and an edit of the level ends it");
	}
	if (clips.empty() || !player) return;

	const model_clip* listed = listed_clip(clips, chosen, player->preview ? player->clip : res::tag{}, own);
	// A clip of the player's own that is none of the model's (a copy) is named by its file.
	const std::string shown{ listed ? clip_label(*listed) : own.is_valid() ? own.relative() : std::string_view{} };
	ImGui::BeginDisabled(locked);
	if (ImGui::BeginCombo("Clip", shown.c_str())) {
		for (std::size_t i = 0; i < clips.size(); ++i) {
			const model_clip& clip = clips[i];
			const bool playable = clip.file.is_valid();
			ImGui::PushID(static_cast<int>(i));
			if (ImGui::Selectable(std::string{ clip_label(clip) }.c_str(), &clip == listed, playable ? ImGuiSelectableFlags_None : ImGuiSelectableFlags_Disabled)) {
				m_choice.choose(selected.world, selected.path, clip.name, own);
				if (player->preview) invoke_preview(timeline_preview_args(selected.world, selected.path, true, clip.file));
			}
			if (!playable && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
				ImGui::SetTooltip("No .anim.desc: the clip does not play. Migrate the project or import the model again");
			}
			ImGui::PopID();
		}
		ImGui::EndCombo();
	}
	ImGui::EndDisabled();
}

bool edt::timeline_preview_component::has_component(std::string_view wanted) const
{
	const selection& selected = m_ports.context.selection().current();
	if (selected.empty() || selected.document != m_ports.state.id() || !selected.target.empty()) return false;
	const boost::json::object args = timeline_preview_args(selected.world, selected.path, false, {});
	scene_ref::location<const scn::prefab_desc::prefab_node> at;
	cmd::result error;
	if (!scene_ref::locate(std::as_const(m_ports.state), args.at("ref"), at, error) || !at.owner || !at.target.empty()) return false;
	return std::ranges::any_of(at.owner->components, [wanted](const auto& component) {
		const scn::prefab_desc::prefab_comp_node& node = component.second;
		const std::string_view type = node.type_name.empty() && node.parent_desc.is_valid() && node.parent_desc.is_ready()
			? node.parent_desc->get_type() : std::string_view{ node.type_name };
		return type == wanted;
	});
}

void edt::timeline_preview_component::invoke_preview(const boost::json::object& args)
{
	const cmd::result outcome = m_ports.context.actions().invoke("timeline.preview", args);
	if (!outcome.ok) egLOG_WARN("editor/timeline", "timeline.preview: {}", outcome.error);
}
