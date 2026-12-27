#include "edt_particle_preview_component.h"
#include "edt_inspector_panel.h"
#include "edt_particle_preview.h"
#include "edt_scene_document.h"
#include "edt_ui_probe_imgui.h"
#include <snk/editor/edt_editor_services.h>
#include <snk/editor/edt_selection_service.h>
#include <snk/gui/gui_theme.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/scn_particles.h>
#include <entt/entt.hpp>
#include <imgui.h>
#include <string>
#include <utility>

edt::particle_preview_component::particle_preview_component(ports from)
	: m_ports(std::move(from))
{
	m_section_id = m_ports.inspector.add_component_section([this](const std::string& type, const scn::prefab_desc::prefab_comp_node&,
		const gui::theme_semantic_colors& colors) {
		// An effect added from the menu is an instance: its emitter comes from the prefab its "ref" names.
		if (type == scn::particle_emitter_desc::__type || type == "prefab_desc") draw(colors);
	});
}

edt::particle_preview_component::~particle_preview_component()
{
	m_ports.inspector.remove_component_section(m_section_id);
}

edt::particle_preview_component::live edt::particle_preview_component::selected_node() const
{
	const selection& selected = m_ports.selection.current();
	scn::context_set* level = m_ports.services.level_set();
	if (!level || selected.empty() || selected.document != m_ports.state.id() || selected.path.empty()
		|| !level->has(selected.world)) {
		return {};
	}
	entt::registry& world = level->get(selected.world).state();
	const entt::entity entity = scn::node_index::get(world).find(selected.path);
	if (entity == entt::null || !world.valid(entity)) return {};
	return { &world, entity };
}

void edt::particle_preview_component::tick()
{
	scn::context_set* level = m_ports.services.level_set();
	if (!level) return;
	const live node = m_ports.state.edits_locked() ? live{} : selected_node();
	level->for_each([&](scn::world_context& context) {
		entt::registry& world = context.state();
		preview_particles(world, node.registry == &world ? node.entity : entt::entity{ entt::null });
	});
}

void edt::particle_preview_component::draw(const gui::theme_semantic_colors& colors)
{
	if (m_ports.inspector_on_prefab && m_ports.inspector_on_prefab()) return;
	const live node = selected_node();
	if (!node.registry || !node.registry->all_of<scn::particle_emitter>(node.entity)) return;
	auto* runtime = node.registry->try_get<scn::particle_runtime>(node.entity);
	const bool locked = m_ports.state.edits_locked();
	ImGui::BeginDisabled(locked || !runtime);
	if (ImGui::Button("Restart")) scn::restart_particles(*node.registry, node.entity);
	probe_last_item(m_ports.probe.get(), "particles", "Restart");
	ImGui::SameLine();
	if (ImGui::Button(runtime && runtime->paused ? "Play" : "Pause") && runtime) runtime->paused = !runtime->paused;
	probe_last_item(m_ports.probe.get(), "particles", "Pause");
	ImGui::EndDisabled();
	if (!runtime) return;
	ImGui::TextDisabled("Alive: %zu", runtime->emitter.living().size());
	if (runtime->emitter.refused() > 0) {
		ImGui::PushStyleColor(ImGuiCol_Text, colors.warning);
		ImGui::Text("Not born because of a limit: %zu", runtime->emitter.refused());
		ImGui::PopStyleColor();
	}
}
