#include "edt_node_patch.h"
#include "edt_input_target.h"
#include <snk/input/inp_input_router.h>
#include <snk/gui/gui_platform_backend.h>
#include "edt_viewport_panel.h"
#include <snk/config/cfg_variables.h>
#include <snk/render/rnd_render_system.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/gui/gui_system.h>
#include <snk/gui/gui_theme.h>
#include <snk/gui/gui_ui_font.h>
#include <snk/model_codec/res_tag.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_model.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/common/eng_transform_3d.hpp>
#include <snk/input/inp_events.hpp>
#include "edt_guizmo.hpp"
#include "edt_level_disk_banner.h"
#include "edt_agent_camera.h"
#include "../controller/edt_preview_language.h"
#include <snk/scene/scn_localization.h>
#include "edt_editor_camera.h"
#include "edt_ui_probe_imgui.h"
#include "edt_ui_metrics.h"
#include "edt_viewport_picker.h"
#include <imgui.h>
#include <algorithm>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace edt
{
	static const res::tag s_editor_cam_tag = res::tag(res::tag::memory, "__editor_camera_rt");
	static const res::tag s_agent_cam_tag = res::tag(res::tag::memory, "__agent_camera_rt");

	viewport_panel::viewport_panel(rnd::render_system& rnd, gui::gui_system& gui)
		: panel_base("viewport", "Viewport")
		, m_rnd(rnd)
		, m_gui(gui)
	{
		m_flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
	}



	const res::tag& viewport_panel::render_target_tag()
	{
		return s_editor_cam_tag;
	}

	namespace
	{
		const std::string k_debug_draw = "debug/draw";

		bool debug_draw_on()
		{
			const cfg::variable_base* drawn = cfg::find_variable(k_debug_draw);
			return drawn && drawn->text() == "true";
		}
	}

	void viewport_panel::on_hidden()
	{
		m_ui_drag.cancel(m_get_registry ? m_get_registry() : nullptr);
		m_lights.cancel(m_get_registry ? m_get_registry() : nullptr);
		const ui_probe::scoped_pass probe_pass(m_ui_probe.get(), {"viewport_toolbar"});
		if (m_click) m_click->cancel();
		if (entt::registry* reg = m_get_registry ? m_get_registry() : nullptr)
			set_editor_camera_input(*reg, false);
	}

	void viewport_panel::suspend_camera()
	{
		entt::registry* reg = m_get_registry ? m_get_registry() : nullptr;
		if (!reg) return;
		set_editor_camera_input(*reg, false);
		for (auto ent : reg->view<scn::camera_component>()) {
			auto& cam = reg->get<scn::camera_component>(ent);
			if (cam.color_targets.empty() || cam.color_targets[0] != s_editor_cam_tag) continue;
			if (cam.m_viewport.size != glm::ivec2{ 0 }) m_suspended_size = cam.m_viewport.size;
			cam.m_viewport.size = glm::ivec2{ 0 };
		}
	}

	void viewport_panel::resume_camera()
	{
		const std::optional<glm::ivec2> size = std::exchange(m_suspended_size, std::nullopt);
		entt::registry* reg = m_get_registry ? m_get_registry() : nullptr;
		if (!reg || !size) return;
		// A visible panel sizes it again in its next on_render anyway; this covers a closed or hidden one.
		for (auto ent : reg->view<scn::camera_component>()) {
			auto& cam = reg->get<scn::camera_component>(ent);
			if (cam.color_targets.empty() || cam.color_targets[0] != s_editor_cam_tag) continue;
			if (cam.m_viewport.size == glm::ivec2{ 0 }) cam.m_viewport.size = *size;
		}
	}

	void viewport_panel::render_disk_banner()
	{
		if (!m_disk_banner || !m_disk_banner->visible()) return;
		const std::string_view text = level_disk_banner::k_text;
		ImGui::TextColored(colors().warning, "%.*s", static_cast<int>(text.size()), text.data());
		// The actions are queued: the level is rebuilt after the frame, never under the registry this panel draws.
		const std::optional<std::string> blocked = m_disk_banner->blocked_reason();
		const auto explain = [&blocked] {
			if (blocked && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", blocked->c_str());
		};
		ImGui::SameLine();
		ImGui::BeginDisabled(blocked.has_value());
		if (ImGui::SmallButton("Reload##level_disk")) m_disk_banner->reload();
		explain();
		ImGui::EndDisabled();
		ImGui::SameLine();
		if (ImGui::SmallButton("Keep mine##level_disk")) m_disk_banner->keep_mine();
		ImGui::SameLine();
		ImGui::BeginDisabled(blocked.has_value());
		if (ImGui::SmallButton("Overwrite##level_disk")) m_disk_banner->overwrite();
		explain();
		ImGui::EndDisabled();
		if (const std::string& error = m_disk_banner->error(); !error.empty()) {
			ImGui::TextColored(colors().error, "%s", error.c_str());
		}
	}

	void viewport_panel::set_registry_getter(std::function<entt::registry*()> getter)
	{
		m_get_registry = std::move(getter);
	}

	void viewport_panel::on_render()
	{
		const ui_probe::scoped_pass probe_pass(m_ui_probe.get(), {"viewport_toolbar"});
		entt::registry* reg = m_get_registry ? m_get_registry() : nullptr;
		// A registry that is not the one seen last time (the world was rebuilt): the selected entity is taken again and a
		// drag of the rotate ring that was in progress ends.
		const bool world_replaced = m_selection.refresh(reg);
		if (world_replaced) m_rotate.reset();
		const bool play_locked = m_edits_locked && m_edits_locked();
		const bool agent_view = m_show_agent && m_agent_camera != nullptr;
		// The agent's camera is only looked through: nothing is picked, dragged or dropped on it.
		const bool locked = play_locked || agent_view;

		render_toolbar();
		if (play_locked) {
			ImGui::SameLine();
			ImGui::TextDisabled("Playing: stop Play to edit");
		}
		if (agent_view) {
			ImGui::SameLine();
			ImGui::TextColored(colors().agent, "Agent camera (view only)");
		}
		render_disk_banner();

		// Capture the exact image start position (after toolbar) for gizmo projection
		ImVec2 image_pos = ImGui::GetCursorScreenPos();
		ImVec2 size      = ImGui::GetContentRegionAvail();

		m_image_pos  = {image_pos.x, image_pos.y};
		m_viewport_size = {size.x, size.y};
		m_focused = ImGui::IsWindowFocused();

		// Update camera viewport so the renderer creates a correctly-sized render target
		glm::mat4 cam_view(1.f), cam_proj(1.f);
		bool have_camera = false;
		const ImVec2 fb_scale = ImGui::GetIO().DisplayFramebufferScale;
		if (reg && size.x > 0 && size.y > 0) {
			const glm::ivec2 pixels = edt::to_framebuffer_size({ size.x, size.y }, { fb_scale.x, fb_scale.y });
			// Only the camera that is shown renders into the panel; the person's camera rests while the agent's is looked through.
			if (agent_view) m_agent_camera->request_view(pixels);
			for (auto ent : reg->view<scn::camera_component>()) {
				auto& cam = reg->get<scn::camera_component>(ent);
				if (cam.color_targets.empty()) continue;
				if (agent_view && cam.color_targets[0] == s_editor_cam_tag) {
					cam.m_viewport.size = glm::ivec2{ 0 };
					continue;
				}
				if (cam.color_targets[0] != (agent_view ? s_agent_cam_tag : s_editor_cam_tag)) continue;
				if (!agent_view) cam.m_viewport.size = pixels;
				cam.wireframe = m_wireframe;

				if (reg->all_of<scn::local_transform>(ent))
					cam_view = glm::inverse(reg->get<scn::local_transform>(ent).local);
				float aspect = size.x / size.y;
				cam_proj = glm::perspective(glm::radians(cam.fov), aspect, cam.near_distance, cam.far_distance);
				have_camera = true;
				break;
			}
		}
		if (have_camera && !agent_view) {
			m_view_point = pick_point{ cam_view, cam_proj, { size.x * 0.5f, size.y * 0.5f }, { size.x, size.y } };
		}

		// Display the editor camera render target texture
		auto& textures = m_rnd.get_texture_manager();
		if (const auto texture = textures.binding(textures.id_of(agent_view ? s_agent_cam_tag : s_editor_cam_tag)).handle) {
			auto* backend = m_gui.get_backend_interface();
			ImTextureID tex_id = backend->to_imgui(texture);
			// UV (0,1)→(1,0) flips Y for OpenGL convention
			ImGui::Image(tex_id, size, ImVec2(0, 1), ImVec2(1, 0));

			// Drop target: accept asset paths dragged from the Asset Browser
			if (!locked && ImGui::BeginDragDropTarget()) {
				if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ASSET_PATH")) {
					std::string path(static_cast<const char*>(payload->Data),
					                 static_cast<size_t>(payload->DataSize) - 1);
					std::optional<pick_point> under_mouse;
					if (have_camera && !agent_view) {
						const ImVec2 mouse = ImGui::GetIO().MousePos;
						under_mouse = pick_point{ cam_view, cam_proj, { mouse.x - m_image_pos.x, mouse.y - m_image_pos.y }, m_viewport_size };
					}
					if (m_on_asset_dropped)
						m_on_asset_dropped(path, under_mouse);
				}
				ImGui::EndDragDropTarget();
			}
		} else {
			ImGui::TextDisabled("(no render target — load a level first)");
		}

		const view_item view = capture_view_item();

		// Interactive transform gizmo (drawn on top of scene image)
		step_ui_drag(reg, cam_view, cam_proj, locked);
		// The UI commit may have reloaded the world.
		reg = m_get_registry ? m_get_registry() : nullptr;
		if (reg)
			render_ui_selection(*reg, cam_view, cam_proj, !locked);
		// Before the transform gizmo, so that a handle of a light wins over the rings around it.
		// The marks of the lights are service drawing: they go with the Debug draw button.
		if (!debug_draw_on())
			m_lights.cancel(reg);
		else if (reg && have_camera) {
			const auto clicked = m_lights.draw({ *reg, m_selection.get(), !locked, cam_view, cam_proj, m_image_pos, m_viewport_size, colors() },
				m_on_light_changed, [reg] { end_timeline_previews(*reg); });
			if (clicked && !locked && m_on_pick) {
				const ImGuiIO& io = ImGui::GetIO();
				m_on_pick({ { *clicked }, io.KeyCtrl ? pick_op::remove : io.KeyShift ? pick_op::add : pick_op::replace });
			}
			// The pick and the commit may have reloaded the world.
			reg = m_get_registry ? m_get_registry() : nullptr;
		}
		if (!locked && reg && m_selection.get() != entt::null && reg->valid(m_selection.get()) && !is_ui_element_selected())
			render_transform_gizmo(*reg, cam_view, cam_proj);

		// Re-fetch: on_transform_committed inside the gizmo may have triggered
		// reload_world(), which destroys the old scn::world_context and its registry.
		entt::registry* const shown_reg = reg;
		reg = m_get_registry ? m_get_registry() : nullptr;
		const bool same_world = !world_replaced && reg == shown_reg;

		// Input (and the camera focus derived from it) reaches the world only while the image is hovered and no gizmo handle
		// is in the way; the editor camera reads it only then (the Game view shares the world and must not move it, #545).
		std::optional<inp::input_target> target;
		if (m_input_target && !agent_view)
			target = m_input_target();
		const bool takes_input = bind_view_input(m_router, target, view, is_dragging_gizmo());
		if (reg)
			run_click(*reg, takes_input && !locked, have_camera && same_world, locked, cam_view, cam_proj);
		else if (m_click)
			m_click->cancel();
		draw_box_selection();
		reg = m_get_registry ? m_get_registry() : nullptr;
		// While an agent drives the game the person's camera stays put; the person using the view takes the game back.
		const bool agent_drives = m_router && m_router->driven(k_play_set);
		// Kept between an agent's calls too; who drives the game judges it.
		if (takes_input && (gui::clicked_mouse_button() || ImGui::GetIO().MouseWheel != 0.f)) m_person_acted = true;
		if (reg)
			set_editor_camera_input(*reg, editor_camera_takes_input(takes_input, agent_view, agent_drives, !m_click || m_click->camera_input()));

		// Its axes are the person's camera's: not shown while the agent's camera is looked through.
		if (reg && !agent_view)
			render_orientation_gizmo(*reg);
		render_fps_overlay();
		// Last: what is called may rebuild the world the frame was drawn from.
		if (have_camera && !agent_view && m_on_world_drawn && m_get_registry) {
			if (entt::registry* drawn = m_get_registry()) m_on_world_drawn(*drawn, *m_view_point);
		}
	}

	void viewport_panel::run_click(entt::registry& reg, bool takes_input, bool usable, bool locked, const glm::mat4& cam_view, const glm::mat4& cam_proj)
	{
		if (!m_click)
			m_click.emplace(dpi_px(4.f));
		m_click->set_drag_threshold(dpi_px(4.f));
		const ImGuiIO& io = ImGui::GetIO();
		const ImVec2 mouse = io.MousePos;
		const glm::vec2 pixel{ mouse.x - m_image_pos.x, mouse.y - m_image_pos.y };
		if (!usable) {
			m_click->cancel();
			return;
		}
		const mesh::gesture_result result = m_click->update({
			.takes_input = takes_input,
			.locked = locked,
			.pressed = ImGui::IsMouseClicked(ImGuiMouseButton_Left),
			.down = ImGui::IsMouseDown(ImGuiMouseButton_Left),
			.released = ImGui::IsMouseReleased(ImGuiMouseButton_Left),
			.interrupted = !m_focused,
			.pixel = pixel,
			.modifiers = { io.KeyShift, io.KeyCtrl, io.KeyAlt },
		});
		if (!m_on_pick)
			return;
		viewport_pick pick;
		pick.op = pick_op_of(result.op);
		if (result.kind == mesh::gesture_end::click) {
			if (const auto picked = pick_node(reg, { cam_view, cam_proj, result.point, m_viewport_size }))
				pick.paths.push_back(picked->path);
		} else if (result.kind == mesh::gesture_end::box) {
			pick.box = true;
			const pick_box box{ cam_view, cam_proj, result.rect.min, result.rect.max, m_viewport_size };
			const auto nodes = pick_nodes_in_box(reg, box);
			// No box at all (a drag that came back to where it began, nothing of the image inside it): nothing is selected or cleared.
			if (!nodes)
				return;
			for (const picked_node& node : *nodes)
				pick.paths.push_back(node.path);
		} else {
			return;
		}
		m_on_pick(pick);
	}

	void viewport_panel::draw_box_selection()
	{
		if (!m_click || !m_click->gesture().dragging_box())
			return;
		const mesh::pixel_rect box = m_click->gesture().box();
		const ImVec2 origin(m_image_pos.x, m_image_pos.y);
		ImDrawList* draw = ImGui::GetWindowDrawList();
		draw->PushClipRect(origin, ImVec2(origin.x + m_viewport_size.x, origin.y + m_viewport_size.y), true);
		const ImVec2 low(origin.x + box.min.x, origin.y + box.min.y);
		const ImVec2 high(origin.x + box.max.x, origin.y + box.max.y);
		ImVec4 fill = colors().info;
		fill.w *= 0.15f;
		draw->AddRectFilled(low, high, ImGui::ColorConvertFloat4ToU32(fill));
		draw->AddRect(low, high, ImGui::ColorConvertFloat4ToU32(colors().info), 0.f, 0, std::max(1.f, dpi_px(1.f)));
		draw->PopClipRect();
	}

	void viewport_panel::render_toolbar()
	{
		// Highlight the active gizmo operation button
		const char* labels[] = {"T", "R", "S"};
		const char* icons[] = {gui::icon::move, gui::icon::rotate, gui::icon::scale};
		const bool with_icons = gui::ui_font_has_icons();
		const bool ui_element = is_ui_element_selected();
		for (int i = 0; i < 3; ++i) {
			bool active = ui_element ? i == 0 : m_gizmo_op == i;
			// A UI layout applies no rotation and no scale.
			const bool unavailable = ui_element && i != 0;
			ImGui::BeginDisabled(unavailable);
			if (active)
				ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
			// The same ID with or without the icon; the probe keeps the letter as the name.
			const std::string button = std::format("{}###{}", with_icons ? icons[i] : labels[i], labels[i]);
			if (ImGui::Button(button.c_str()))
				m_gizmo_op = i;
			probe_last_item(m_ui_probe.get(), "viewport_toolbar", labels[i]);
			if (active)
				ImGui::PopStyleColor();
			ImGui::EndDisabled();
			if (unavailable && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
				ImGui::SetTooltip("A UI element is placed by its anchor: it cannot be rotated or scaled");
			ImGui::SameLine();
		}

		ImGui::TextDisabled("|");
		ImGui::SameLine();
		{
			const bool active = m_wireframe;
			if (active)
				ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
			if (ImGui::Button("Wireframe"))
				m_wireframe = !m_wireframe;
			probe_last_item(m_ui_probe.get(), "viewport_toolbar", "Wireframe");
			if (active)
				ImGui::PopStyleColor();
		}
		ImGui::SameLine();
		{
			const bool active = debug_draw_on();
			if (active)
				ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
			if (ImGui::Button("Debug draw"))
				cfg::set_variable(k_debug_draw, active ? "false" : "true");
			probe_last_item(m_ui_probe.get(), "viewport_toolbar", "Debug draw");
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("What the game's code draws with scn::debug_draw, in every view, and the marks of the lights in this one");
			if (active)
				ImGui::PopStyleColor();
		}

		// Show Skeleton toggle — find skeleton_component on selected entity or its ancestors
		if (auto* reg = m_get_registry ? m_get_registry() : nullptr) {
			scn::skeleton_component* skel = find_skeleton_for_selected(*reg);
			if (skel) {
				ImGui::SameLine();
				ImGui::TextDisabled("|");
				ImGui::SameLine();
				bool active = skel->show_skeleton;
				if (active)
					ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
				if (ImGui::Button("Bones"))
					skel->show_skeleton = !skel->show_skeleton;
				probe_last_item(m_ui_probe.get(), "viewport_toolbar", "Bones");
				if (active)
					ImGui::PopStyleColor();
			}
		}

		if (m_agent_camera) {
			ImGui::SameLine();
			ImGui::TextDisabled("|");
			ImGui::SameLine();
			ImGui::SetNextItemWidth(em(130.f));
			const char* views[] = { "Scene camera", "Agent camera" };
			int current = m_show_agent ? 1 : 0;
			if (ImGui::Combo("##viewport_camera", &current, views, 2)) m_show_agent = current == 1;
			probe_last_item(m_ui_probe.get(), "viewport_toolbar", "Camera view");
			// What the agent just did with its camera (one short line, already redacted), so a moving view is never a surprise.
			if (const std::string activity = m_agent_camera->activity(agent_camera::now_seconds()); !activity.empty()) {
				ImGui::SameLine();
				ImGui::TextColored(colors().agent, "Agent %s", activity.c_str());
			}
		}

		render_language_preview();

		ImGui::SameLine();
		ImGui::TextDisabled("| FPS: %.1f", m_fps);
		ImGui::Separator();
	}

	void viewport_panel::render_language_preview()
	{
		loc::localization* localization = m_preview ? m_preview->service() : nullptr;
		if (!localization || localization->languages().empty()) return;

		ImGui::SameLine();
		ImGui::TextDisabled("|");
		ImGui::SameLine();
		ImGui::SetNextItemWidth(em(190.f));
		const std::string& chosen = m_preview->chosen();
		const bool previewing = !chosen.empty() && !localization->preview_suspended();
		const std::string shown = std::format("Preview language: {}", localization->language());
		if (ImGui::BeginCombo("##viewport_language", shown.c_str())) {
			const auto offer = [&](const std::string& label, std::string_view code) {
				if (ImGui::Selectable(label.c_str(), chosen == code)) m_preview->choose(code);
			};
			offer("As the project", "");
			for (const loc::language_info& info : localization->languages()) {
				offer(std::format("{}###{}", info.name, info.code), info.code);
			}
			offer("qps (pseudo-locale)", loc::k_pseudo_language);
			ImGui::EndCombo();
		}
		probe_last_item(m_ui_probe.get(), "viewport_toolbar", "Language preview");
		if (ImGui::IsItemHovered() && !chosen.empty() && !previewing) {
			ImGui::SetTooltip("The game chose a language: the preview is off until Stop");
		}
	}

	scn::skeleton_component* viewport_panel::find_skeleton_for_selected(entt::registry& reg)
	{
		if (m_selection.get() == entt::null || !reg.valid(m_selection.get())) return nullptr;

		// Check selected entity itself
		if (auto* skel = reg.try_get<scn::skeleton_component>(m_selection.get()))
			return skel;

		// Walk up ancestors
		entt::entity current = m_selection.get();
		while (auto* pc = reg.try_get<scn::parent_component>(current)) {
			current = pc->parent;
			if (auto* skel = reg.try_get<scn::skeleton_component>(current))
				return skel;
		}

		return nullptr;
	}

	void viewport_panel::render_orientation_gizmo(entt::registry& reg)
	{
		// Find the editor camera to extract view/proj matrices
		glm::mat4 view(1.f);
		glm::mat4 proj(1.f);
		bool found_camera = false;

		for (auto ent : reg.view<scn::camera_component>()) {
			const auto& cam = reg.get<scn::camera_component>(ent);
			if (cam.color_targets.empty() || cam.color_targets[0] != s_editor_cam_tag) continue;
			if (cam.m_viewport.size.x < 1 || cam.m_viewport.size.y < 1)
				continue;
			if (reg.all_of<scn::local_transform>(ent)) {
				const auto& lt = reg.get<scn::local_transform>(ent);
				view = glm::inverse(lt.local);
			}
			float aspect = static_cast<float>(cam.m_viewport.size.x) /
			               static_cast<float>(cam.m_viewport.size.y);
			proj = glm::perspective(glm::radians(cam.fov), aspect,
			                        cam.near_distance, cam.far_distance);
			found_camera = true;
			break;
		}

		if (!found_camera)
			return;

		// Draw orientation cube gizmo in the bottom-right corner of the scene image
		const float gizmo_size = em(80.f);
		float x = m_image_pos.x + m_viewport_size.x - gizmo_size - em(8.f);
		float y = m_image_pos.y + m_viewport_size.y - gizmo_size - em(8.f);

		edt::imgui::set_view_area(x, y, gizmo_size);
		edt::imgui::set_draw_list(ImGui::GetWindowDrawList());
		edt::imgui::draw_gizmo(view, proj);
	}

	void viewport_panel::render_transform_gizmo(entt::registry& reg, const glm::mat4& view, const glm::mat4& proj)
	{
		bool committed = false;
		edt::draw_transform_gizmo(
			reg, m_selection.get(),
			view, proj,
			m_image_pos.x, m_image_pos.y,
			m_viewport_size.x, m_viewport_size.y,
			m_gizmo_op, m_rotate, &committed, [&reg] { end_timeline_previews(reg); });

		if (committed && m_on_transform_committed && reg.valid(m_selection.get())) {
			// Copied: the callback may reload the world and with it the component this path lives in.
			std::vector<uint64_t> path;
			if (const auto* id = reg.try_get<scn::node_id_component>(m_selection.get()))
				path = id->path;

			if (!path.empty() && reg.all_of<scn::local_transform>(m_selection.get())) {
				const auto& lt = reg.get<scn::local_transform>(m_selection.get());
				eng::transform3d tr{ lt.local };
				m_on_transform_committed(path, tr.get_pos(), tr.get_angles_degrees(), tr.get_scale());
				// The callback may trigger reload_world() — `reg` is dangling from here on.
				return;
			}
		}
	}

	bool viewport_panel::is_ui_element_selected() const
	{
		entt::registry* reg = m_get_registry ? m_get_registry() : nullptr;
		const ecs::entity selected = m_selection.get();
		return reg && selected != entt::null && reg->valid(selected) && reg->all_of<scn::ui_anchor>(selected);
	}

	std::optional<glm::vec2> viewport_panel::ui_point_under_mouse(const glm::mat4& view, const glm::mat4& proj) const
	{
		if (!ImGui::IsMousePosValid())
			return std::nullopt;
		const ImVec2 mouse = ImGui::GetIO().MousePos;
		const scn::ray line = scn::ray_from_screen(view, proj, { mouse.x - m_image_pos.x, mouse.y - m_image_pos.y }, m_viewport_size);
		return ui_point_of(line.origin, line.direction);
	}

	void viewport_panel::step_ui_drag(entt::registry* reg, const glm::mat4& view, const glm::mat4& proj, bool locked)
	{
		if (!m_ui_drag.active())
			return;
		// The write may trigger reload_world(): `reg` is dangling from here on.
		m_ui_drag.update({ reg, m_selection.get(), locked, ImGui::IsMouseDown(ImGuiMouseButton_Left),
			ImGui::IsKeyPressed(ImGuiKey_Escape), ui_point_under_mouse(view, proj) },
			[this](std::span<const moved_element> moved) { return m_on_ui_moved && m_on_ui_moved(moved); });
	}

	void viewport_panel::render_ui_selection(entt::registry& reg, const glm::mat4& view, const glm::mat4& proj, bool editable)
	{
		if (reg.view<scn::ui_rect>().empty() || m_selection.get() == entt::null)
			return;
		const std::vector<std::uint64_t> ids = m_selected_nodes ? m_selected_nodes() : std::vector<std::uint64_t>{};
		const std::vector<entt::entity> selected = ui_selection(reg, ids, m_selection.get());

		ImDrawList* draw = ImGui::GetWindowDrawList();
		const ImVec2 origin(m_image_pos.x, m_image_pos.y);
		draw->PushClipRect(origin, ImVec2(origin.x + m_viewport_size.x, origin.y + m_viewport_size.y), true);
		const ImU32 color = ImGui::ColorConvertFloat4ToU32(colors().info);
		for (const entt::entity element : selected) {
			const auto corners = ui_element_outline(reg, element);
			if (!corners)
				continue;
			ImVec2 at[4];
			bool in_front = true;
			for (int i = 0; i < 4; ++i)
				in_front = world_to_screen((*corners)[i], proj * view, origin.x, origin.y, m_viewport_size.x, m_viewport_size.y, at[i]) && in_front;
			if (in_front)
				draw->AddQuad(at[0], at[1], at[2], at[3], color, std::max(1.f, dpi_px(1.f)));
		}
		draw->PopClipRect();

		if (editable && is_ui_element_selected())
			render_ui_gizmo(reg, selected, view, proj);
	}

	void viewport_panel::render_ui_gizmo(entt::registry& reg, std::span<const entt::entity> selected, const glm::mat4& view, const glm::mat4& proj)
	{
		const ecs::entity primary = m_selection.get();
		// A primary that cannot be moved gives the gizmo to one that can.
		const entt::entity movable = ui_gizmo_element(reg, selected);
		const auto* rect = reg.try_get<scn::ui_rect>(movable != entt::null ? movable : entt::entity{ primary });
		if (!rect)
			return;
		const glm::mat4 space = scn::ui_element_matrix(*rect);
		const glm::vec2 size = rect->max - rect->min;
		const glm::vec3 center{ space * glm::vec4{ size.x * 0.5f, -size.y * 0.5f, 0.f, 1.f } };
		// Long enough to have a direction on the screen however far the camera is.
		constexpr float k_axis_units = 100.f;
		const glm::mat4 view_projection = proj * view;
		ImVec2 origin, along_x, along_y;
		const auto project = [&](const glm::vec3& point, ImVec2& out) {
			return world_to_screen(point, view_projection, m_image_pos.x, m_image_pos.y, m_viewport_size.x, m_viewport_size.y, out);
		};
		if (!project(center, origin)
			|| !project(center + glm::vec3{ space * glm::vec4{ k_axis_units, 0.f, 0.f, 0.f } }, along_x)
			|| !project(center + glm::vec3{ space * glm::vec4{ 0.f, -k_axis_units, 0.f, 0.f } }, along_y))
			return;

		ImDrawList* draw = ImGui::GetWindowDrawList();
		const float handle = GIZMO_HANDLE_R;
		if (movable == entt::null) {
			const std::string blocker = ui_move_blocker(reg, primary);
			ImGui::SetCursorScreenPos({ origin.x - handle, origin.y - handle });
			ImGui::InvisibleButton("##ui_fixed", { handle * 2.f, handle * 2.f });
			draw->AddRectFilled({ origin.x - handle, origin.y - handle }, { origin.x + handle, origin.y + handle },
				ImGui::GetColorU32(ImGuiCol_TextDisabled));
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("Cannot be moved: %s", blocker.c_str());
			return;
		}

		const auto handle_of = [&](ui_drag_axis axis, ImVec2 at, ImU32 color) {
			ImGui::SetCursorScreenPos({ at.x - handle, at.y - handle });
			ImGui::PushID(400 + static_cast<int>(axis));
			ImGui::InvisibleButton("##ui_move", { handle * 2.f, handle * 2.f });
			const bool activated = ImGui::IsItemActivated();
			const bool hovered = ImGui::IsItemHovered();
			ImGui::PopID();

			const bool dragged = m_ui_drag.active() && m_ui_drag.axis() == axis;
			const ImU32 shown = hovered || dragged ? GIZMO_HOVER : color;
			if (axis == ui_drag_axis::both) {
				draw->AddRectFilled({ at.x - handle, at.y - handle }, { at.x + handle, at.y + handle }, shown);
			} else {
				draw->AddLine(origin, at, shown, GIZMO_LINE_W);
				draw->AddCircleFilled(at, handle, shown);
			}

			if (activated) {
				// The offsets the drag starts with are the authored ones.
				end_timeline_previews(reg);
				if (const auto start = ui_point_under_mouse(view, proj))
					m_ui_drag.begin(reg, selected, primary, axis, *start);
			}
		};
		const auto tip = [&origin](ImVec2 along) {
			const axis_screen_info axis = compute_axis(origin, along, GIZMO_ARROW_PX);
			return axis.valid ? axis.tip : origin;
		};
		handle_of(ui_drag_axis::x, tip(along_x), GIZMO_X);
		handle_of(ui_drag_axis::y, tip(along_y), GIZMO_Y);
		handle_of(ui_drag_axis::both, origin, GIZMO_Z);
	}

	void viewport_panel::render_fps_overlay()
	{
		float dt = ImGui::GetIO().DeltaTime;
		m_frame_count++;
		m_fps_timer += dt;
		if (m_fps_timer >= 1.f) {
			m_fps = static_cast<float>(m_frame_count) / m_fps_timer;
			m_frame_count = 0;
			m_fps_timer = 0.f;
		}
	}
}
