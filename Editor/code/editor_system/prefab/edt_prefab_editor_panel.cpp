#include <algorithm>
#include "edt_prefab_editor_panel.h"
#include "edt_prefab_document.h"
#include "edt_prefab_close.h"
#include "edt_override_edit.h"
#include "edt_ui_metrics.h"
#include <snk/render/rnd_render_system.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/gui/gui_system.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/model_codec/res_tag.h>
#include <snk/gui/gui_theme.h>
#include <cfloat>
#include <format>
#include <imgui.h>
#include <entt/entt.hpp>

namespace edt
{
	static const res::tag s_prefab_cam_tag = res::tag{ prefab_document::RT_COLOR };

	prefab_editor_panel::prefab_editor_panel(rnd::render_system& rnd, gui::gui_system& gui)
		: panel_base("prefab_editor", "Prefab Editor")
		, m_rnd(rnd)
		, m_gui(gui)
	{
		m_flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
		m_open = false; // hidden by default until a prefab is opened
	}

	void prefab_editor_panel::on_hidden()
	{
		// Collapsed or behind another tab the window is still open: only a closed one lets the document go.
		// Once per hide: the close may leave another prefab in the window, which must not be closed by the same hide.
		if (!is_open() && m_ctx && m_on_close && !m_hide_reported) {
			m_hide_reported = true;
			m_on_close();
		}
	}

	void prefab_editor_panel::on_before_begin()
	{
		m_hide_reported = false;
		// The unapplied-edits mark is in the window's title; ### keeps its ImGui id while the text changes.
		m_title = (m_ctx && m_ctx->is_open() ? "Prefab: " + m_ctx->display_title() : std::string{ "Prefab Editor" }) + "###prefab_editor";
		ImGui::SetNextWindowSize(ImVec2(em(900.f), em(650.f)), ImGuiCond_FirstUseEver);
		ImGui::SetNextWindowSizeConstraints(ImVec2(em(480.f), em(320.f)), ImVec2(FLT_MAX, FLT_MAX));
	}

	void prefab_editor_panel::on_render()
	{
		if (!m_ctx || !m_ctx->is_open()) {
			m_shape_menu.reset();
			m_pending_shape.reset();
		}
		render_loading_banner();
		if (!m_ctx || !m_ctx->is_open()) {
			if (m_loadings.empty()) {
				ImGui::TextDisabled("(no prefab open)");
				// If context was closed externally, close the panel
				if (m_open && m_ctx && !m_ctx->is_open()) {
					m_open = false;
				}
			}
			return;
		}

		render_toolbar();

		// Close callback in toolbar may have nulled the context
		if (!m_ctx || !m_ctx->is_open()) return;

		render_tree();
		ImGui::SameLine();
		render_viewport();
	}

	void prefab_editor_panel::render_tree()
	{
		if (ImGui::BeginChild("##prefab_tree", ImVec2(em(200.f), 0.f), ImGuiChildFlags_Borders)) {
			if (const scn::prefab_desc* working = m_ctx->working()) {
				std::vector<std::uint64_t> path;
				render_tree_node(working->get_root(), path);
			}
		}
		ImGui::EndChild();
		m_shape_menu.draw_dialog(colors(), [this](const shape_request& request) { m_pending_shape = request; });
		if (m_pending_shape) {
			const shape_request request = std::move(*m_pending_shape);
			m_pending_shape.reset();
			if (m_on_add_shape) m_on_add_shape(request);
		}
	}

	void prefab_editor_panel::render_tree_node(const scn::prefab_desc::prefab_node& node, std::vector<std::uint64_t>& path)
	{
		ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth;
		if (node.children.empty()) flags |= ImGuiTreeNodeFlags_Leaf;
		const bool instance = m_view_cache && override_edit::referenced_prefab(node);
		// Opened by a click only: each open instance composes its children again after every edit of the prefab.
		if (instance) flags &= ~(ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_DefaultOpen);
		if (m_has_selection && m_selected_target.empty() && m_selected_path == path) flags |= ImGuiTreeNodeFlags_Selected;
		const std::string label = (node.name.empty() ? std::string{ "(unnamed)" } : node.name) + "##" + std::to_string(node.node_id);
		const bool open = ImGui::TreeNodeEx(label.c_str(), flags);
		if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) {
			select_node(path);
		}
		if (!m_ctx->edits_locked() && ImGui::BeginPopupContextItem()) {
			m_shape_menu.draw_menu(path, [this](const shape_request& request) { m_pending_shape = request; });
			ImGui::EndPopup();
		}
		if (open) {
			for (const auto& child : node.children) {
				path.push_back(child.node_id);
				render_tree_node(child, path);
				path.pop_back();
			}
			if (instance) {
				std::vector<std::uint64_t> target;
				render_instance_children(node, path, target);
			}
			ImGui::TreePop();
		}
	}

	void prefab_editor_panel::render_instance_children(const scn::prefab_desc::prefab_node& owner, const std::vector<std::uint64_t>& owner_path,
		std::vector<std::uint64_t>& target)
	{
		constexpr std::size_t max_listed_depth = 16; // a prefab that instantiates itself must not unfold forever
		if (!m_view_cache || target.size() >= max_listed_depth) return;
		// Held for the loop: a click below hands the node to the Inspector, which may drop the cache's entries.
		const auto kids = m_view_cache->children(owner, target);
		for (const auto& kid : *kids) {
			const auto& child = kid.node;
			// The owner's own children are drawn by render_tree_node already.
			if (target.empty() && std::ranges::any_of(owner.children, [&](const auto& own) { return own.node_id == child.node_id; })) continue;

			target.push_back(child.node_id);
			ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
			if (!kid.has_children) flags |= ImGuiTreeNodeFlags_Leaf;
			if (m_has_selection && m_selected_path == owner_path && m_selected_target == target) flags |= ImGuiTreeNodeFlags_Selected;
			ImGui::PushStyleColor(ImGuiCol_Text, colors().text_secondary);
			const std::string label = std::format("{}###instance_{:x}", child.name.empty() ? std::string{ "(unnamed)" } : child.name, child.node_id);
			const bool open = ImGui::TreeNodeEx(label.c_str(), flags);
			ImGui::PopStyleColor();
			if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) {
				select_instance_node(owner_path, target, child);
			}
			if (open) {
				render_instance_children(owner, owner_path, target);
				ImGui::TreePop();
			}
			target.pop_back();
		}
	}

	void prefab_editor_panel::render_toolbar()
	{
		const prefab_toolbar_state state = toolbar_state_of(*m_ctx);
		ImGui::BeginDisabled(!state.apply_enabled);
		if (ImGui::Button("Apply") && m_on_apply) {
			m_on_apply();
		}
		ImGui::EndDisabled();
		if (!state.apply_hint.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
			ImGui::SetTooltip("%s", state.apply_hint.c_str());
		}
		ImGui::SameLine();
		ImGui::BeginDisabled(!state.revert_enabled);
		if (ImGui::Button("Revert") && m_on_revert) {
			m_on_revert();
		}
		ImGui::EndDisabled();

		ImGui::SameLine();
		ImGui::TextDisabled("|");
		ImGui::SameLine();

		if (ImGui::Button("Close")) {
			if (m_on_close) {
				m_on_close();
			}
		}

		render_disk_banner();
		ImGui::Separator();
	}

	void prefab_editor_panel::render_disk_banner()
	{
		if (!m_ctx || !m_ctx->changed_on_disk()) {
			m_banner_later = false;
			return;
		}
		if (m_banner_later) {
			// Later keeps a compact line, so the way out stays one click away.
			ImGui::TextColored(colors().warning, "Changed on disk");
			ImGui::SameLine();
			if (ImGui::SmallButton("Reload")) {
				m_error = m_ctx->reload();
			}
			ImGui::SameLine();
			if (ImGui::SmallButton("Overwrite")) {
				if (const save_result saved = m_ctx->overwrite(); !saved.saved) {
					m_error = saved.error;
				} else {
					m_error.clear();
				}
			}
			if (!m_error.empty()) {
				ImGui::TextWrapped("%s", m_error.c_str());
			}
			return;
		}
		ImGui::TextColored(colors().warning,
			"The file changed on disk. Reload drops your edits, Overwrite replaces the file with them.");
		if (ImGui::Button("Reload")) {
			m_error = m_ctx->reload();
		}
		ImGui::SameLine();
		if (ImGui::Button("Overwrite")) {
			if (const save_result saved = m_ctx->overwrite(); !saved.saved) {
				m_error = saved.error;
			} else {
				m_error.clear();
			}
		}
		ImGui::SameLine();
		if (ImGui::Button("Later")) {
			m_banner_later = true;
			m_error.clear();
		}
		if (!m_error.empty()) {
			ImGui::TextWrapped("%s", m_error.c_str());
		}
	}

	void prefab_editor_panel::render_viewport()
	{
		ImVec2 size = ImGui::GetContentRegionAvail();
		if (size.x <= 0 || size.y <= 0) return;

		update_camera_viewport(size.x, size.y);

		auto& textures = m_rnd.get_texture_manager();
		if (const auto texture = textures.binding(textures.id_of(s_prefab_cam_tag)).handle) {
			auto* backend = m_gui.get_backend_interface();
			ImTextureID tex_id = backend->to_imgui(texture);
			const ImVec2 image_pos = ImGui::GetCursorScreenPos();
			// UV (0,1)->(1,0) flips Y for OpenGL convention
			ImGui::Image(tex_id, size, ImVec2(0, 1), ImVec2(1, 0));
			// Give the preview drag an active item so ImGui does not also move the floating window.
			ImGui::SetCursorScreenPos(image_pos);
			ImGui::InvisibleButton("##prefab_preview_input", size);

			// The preview context gets input only while its image is hovered
			bind_item_input(m_router, inp::input_target{
				.set = m_ctx->set_name(),
				.context = std::string{ prefab_document::context_name() } });
		} else {
			ImGui::TextDisabled("(waiting for render target...)");
		}
	}

	void prefab_editor_panel::render_loading_banner()
	{
		if (m_loadings.empty()) return;
		// A Cancel runs the callback, which sets the list again: the rows are drawn from a copy.
		const std::vector<loading_item> items = m_loadings;
		// Many loads scroll in a region of a capped height instead of squeezing the tree and the viewport.
		const float rows_height = static_cast<float>(items.size()) * ImGui::GetFrameHeightWithSpacing();
		if (ImGui::BeginChild("##prefab_loadings", ImVec2(0.f, std::min(rows_height, em(104.f))), ImGuiChildFlags_None)) {
			for (const loading_item& item : items) {
				ImGui::PushID(static_cast<int>(item.id));
				ImGui::PushStyleColor(ImGuiCol_Text, colors().text_secondary);
				ImGui::TextUnformatted(item.text.c_str());
				ImGui::PopStyleColor();
				ImGui::SameLine();
				if (m_on_cancel_loading && ImGui::SmallButton("Cancel")) m_on_cancel_loading(item.id);
				ImGui::PopID();
			}
		}
		ImGui::EndChild();
		ImGui::Separator();
	}

	void prefab_editor_panel::park_camera(prefab_document* ctx)
	{
		entt::registry* reg = ctx && ctx->is_open() ? ctx->get_registry() : nullptr;
		if (!reg) return;
		for (auto ent : reg->view<scn::camera_component>()) {
			auto& cam = reg->get<scn::camera_component>(ent);
			if (!cam.color_targets.empty() && cam.color_targets[0] == s_prefab_cam_tag) cam.m_viewport.size = glm::ivec2{ 0 };
		}
	}

	void prefab_editor_panel::update_camera_viewport(float width, float height)
	{
		entt::registry* reg = m_ctx ? m_ctx->get_registry() : nullptr;
		if (!reg) return;

		for (auto ent : reg->view<scn::camera_component>()) {
			auto& cam = reg->get<scn::camera_component>(ent);
			if (cam.color_targets.empty() || cam.color_targets[0] != s_prefab_cam_tag) continue;
			const ImVec2 fb_scale = ImGui::GetIO().DisplayFramebufferScale;
			cam.m_viewport.size = edt::to_framebuffer_size({ width, height }, { fb_scale.x, fb_scale.y });
			break;
		}
	}
}
