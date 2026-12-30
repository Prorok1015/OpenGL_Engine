#include "edt_game_view_panel.h"
#include <snk/gui/gui_platform_backend.h>
#include <chrono>
#include "edt_ui_metrics.h"
#include <snk/render/rnd_render_system.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/gui/gui_system.h>
#include <snk/gui/gui_theme.h>
#include <snk/gui/gui_ui_font.h>
#include <snk/scene/scn_camera_component.hpp>
#include <imgui.h>
#include <format>
#include <string>
#include <utility>

namespace
{
	double monotonic_seconds()
	{
		return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
	}
}

namespace edt
{
	game_view_panel::game_view_panel(rnd::render_system& rnd, gui::gui_system& gui)
		: panel_base("game_view", "Game view")
		, m_rnd(rnd)
		, m_gui(gui)
	{
		m_flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
		m_open = false;
	}

	void game_view_panel::apply_viewports_to_all(const res::tag& target, glm::ivec2 size, entt::entity picked)
	{
		// Only the picked camera draws in its own world; the other worlds' cameras on the same target composite on top.
		entt::registry* own = m_get_registry ? m_get_registry() : nullptr;
		if (m_for_each_registry) {
			m_for_each_registry([&](entt::registry& reg) {
				game_view::apply_target_viewports(reg, target, size, &reg == own ? picked : entt::null);
			});
		} else if (own) {
			game_view::apply_target_viewports(*own, target, size, picked);
		}
	}

	void game_view_panel::on_hidden()
	{
		m_target.reset();
		if (m_offscreen.awake(monotonic_seconds()) && draw_offscreen()) return;
		m_offscreen.stop();
		m_target_offscreen = false;
		apply_viewports_to_all({}, {});
	}

	bool game_view_panel::draw_offscreen()
	{
		const char* why = nullptr;
		entt::registry* reg = pick_registry(why);
		m_offscreen_impossible = reg == nullptr;
		if (!reg) return false;
		const entt::entity picked = m_selection.selected();
		m_target = reg->get<scn::camera_component>(picked).color_targets[0];
		m_target_offscreen = true;
		apply_viewports_to_all(*m_target, game_view::offscreen_picture::k_size, picked);
		m_picture_size = game_view::offscreen_picture::k_size;
		m_offscreen.frame_drawn();
		return true;
	}

	std::optional<res::tag> game_view_panel::capture_target(double now)
	{
		if (m_target && !m_target_offscreen) return m_target;
		m_offscreen.wake(now);
		return m_offscreen.drawn() ? m_target : std::nullopt;
	}

	entt::registry* game_view_panel::pick_registry(const char*& why)
	{
		if (m_notice && !(m_notice_text = m_notice()).empty()) {
			apply_viewports_to_all({}, {});
			why = m_notice_text.c_str();
			return nullptr;
		}
		entt::registry* reg = m_get_registry ? m_get_registry() : nullptr;
		if (!reg) {
			apply_viewports_to_all({}, {});
			m_selection.refresh(nullptr, {}, {});
			why = "(no active world)";
			return nullptr;
		}
		const std::string world = m_get_world_name ? m_get_world_name() : std::string{};
		m_selection.refresh(reg, game_view::collect_cameras(*reg), world);
		if (m_selection.cameras().empty()) {
			apply_viewports_to_all({}, {});
			why = "(no game camera in this world)";
			return nullptr;
		}
		return reg;
	}

	bool game_view_panel::draw_picked_camera(entt::registry& reg, glm::vec2 avail)
	{
		const entt::entity picked = m_selection.selected();
		const ImVec2 fb_scale = ImGui::GetIO().DisplayFramebufferScale;
		const auto& cam = reg.get<scn::camera_component>(picked);
		apply_viewports_to_all(cam.color_targets[0], edt::to_framebuffer_size(avail, { fb_scale.x, fb_scale.y }), picked);

		auto& textures = m_rnd.get_texture_manager();
		const auto texture = textures.binding(textures.id_of(cam.color_targets[0])).handle;
		if (!texture || cam.m_viewport.size.x <= 0 || cam.m_viewport.size.y <= 0) {
			ImGui::TextDisabled("(waiting for the camera to render)");
			return false;
		}

		m_target = cam.color_targets[0];
		m_picture_size = cam.m_viewport.size;
		const glm::vec2 fit = game_view::fit_letterbox(avail, glm::vec2(cam.m_viewport.size));
		const ImVec2 origin = ImGui::GetCursorPos();
		const ImVec2 area = ImGui::GetCursorScreenPos();
		ImGui::SetCursorPos({ origin.x + (avail.x - fit.x) * 0.5f, origin.y + (avail.y - fit.y) * 0.5f });
		ImTextureID tex_id = m_gui.get_backend_interface()->to_imgui(texture);
		// UV (0,1)->(1,0) flips Y for OpenGL convention
		ImGui::Image(tex_id, { fit.x, fit.y }, ImVec2(0, 1), ImVec2(1, 0));
		// The bars around the picture too, and the wheel; not the title, the camera picker or the sound button above.
		const ImVec2 area_end{ area.x + avail.x, area.y + avail.y };
		if ((ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(area, area_end)
				&& (gui::clicked_mouse_button() || ImGui::GetIO().MouseWheel != 0.f))
			|| (ImGui::IsWindowFocused() && gui::pressed_key())) {
			m_person_acted = true;
		}
		return true;
	}

	float game_view_panel::draw_overlay(float top, const std::string& text, const ImVec4& color)
	{
		if (text.empty()) return top;
		const ImVec2 pad{ edt::em(8.f), edt::em(4.f) };
		const ImVec2 at{ ImGui::GetWindowPos().x + pad.x, top };
		const ImVec2 size = ImGui::CalcTextSize(text.c_str());
		const ImVec2 end{ at.x + size.x + pad.x * 2.f, at.y + size.y + pad.y * 2.f };
		ImDrawList* draw = ImGui::GetWindowDrawList();
		draw->AddRectFilled(at, end, ImGui::GetColorU32(colors().backdrop));
		draw->AddText(ImVec2(at.x + pad.x, at.y + pad.y), ImGui::GetColorU32(color), text.c_str());
		return end.y + pad.y;
	}

	void game_view_panel::draw_sound_button()
	{
		if (!m_sound.is_muted || !m_sound.set_muted) return;
		const bool muted = m_sound.is_muted();
		const char* icon = muted ? gui::icon::sound_off : gui::icon::sound_on;
		const char* text = muted ? "Sound off" : "Sound on";
		ImGui::SameLine();
		if (muted) ImGui::PushStyleColor(ImGuiCol_Text, colors().warning);
		const std::string label = std::format("{}###game_sound", gui::ui_font_has_icons() ? icon : text);
		if (ImGui::Button(label.c_str())) m_sound.set_muted(!muted);
		if (muted) ImGui::PopStyleColor();
		if (ImGui::IsItemHovered()) {
			ImGui::SetTooltip("%s", muted ? "The game plays without sound. Click to hear it." : "Click to play the game without sound.");
		}
	}

	void game_view_panel::on_render()
	{
		m_target.reset();
		m_target_offscreen = false;
		m_offscreen.stop();
		if (const std::string banner = m_banner ? m_banner() : std::string{}; !banner.empty()) {
			ImGui::PushStyleColor(ImGuiCol_Text, colors().warning);
			ImGui::TextWrapped("%s", banner.c_str());
			ImGui::PopStyleColor();
		}
		const char* why = nullptr;
		entt::registry* reg = pick_registry(why);
		m_offscreen_impossible = reg == nullptr;
		if (!reg) {
			ImGui::TextDisabled("%s", why);
			return;
		}

		const int current = m_selection.selected_index();
		ImGui::SetNextItemWidth(em(220.f));
		if (ImGui::BeginCombo("Camera", m_selection.cameras()[static_cast<std::size_t>(current)].name.c_str())) {
			for (int i = 0; i < static_cast<int>(m_selection.cameras().size()); ++i) {
				// Node names are not unique ("Camera" is common).
				ImGui::PushID(i);
				if (ImGui::Selectable(m_selection.cameras()[static_cast<std::size_t>(i)].name.c_str(), i == current)) {
					m_selection.select(i);
				}
				ImGui::PopID();
			}
			ImGui::EndCombo();
		}
		draw_sound_button();
		ImGui::Separator();

		const ImVec2 avail = ImGui::GetContentRegionAvail();
		if (!draw_picked_camera(*reg, { avail.x, avail.y })) return;
		if (m_input_target) bind_item_game_view(m_router, m_input_target());
		// Over the picture: a line above it would move it from under an agent's pointer.
		draw_overlay(ImGui::GetItemRectMin().y + edt::em(4.f), m_note ? m_note() : std::string{}, colors().agent);
	}

	void game_view_panel::render_fullscreen()
	{
		m_target_offscreen = false;
		m_offscreen.stop();
		const ImGuiViewport* viewport = ImGui::GetMainViewport();
		// The work area: a main menu bar (the debug layer's) stays over the game otherwise.
		ImGui::SetNextWindowPos(viewport->WorkPos);
		ImGui::SetNextWindowSize(viewport->WorkSize);
		ImGui::SetNextWindowViewport(viewport->ID);
		const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoMove
			| ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus
			| ImGuiWindowFlags_NoScrollWithMouse;

		ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.f);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.f, 0.f));
		// The letterbox bars of a game are black, not the editor's window colour.
		ImGui::PushStyleColor(ImGuiCol_WindowBg, colors().backdrop);
		const bool shown = ImGui::Begin("##game_mode_view", nullptr, flags);
		ImGui::PopStyleColor();
		ImGui::PopStyleVar(3);
		m_input_rect.reset();
		m_image_rect.reset();
		if (shown) {
			m_target.reset();
			const char* why = nullptr;
			entt::registry* reg = pick_registry(why);
			m_offscreen_impossible = reg == nullptr;
			if (reg) {
				const ImVec2 avail = ImGui::GetContentRegionAvail();
				if (draw_picked_camera(*reg, { avail.x, avail.y })) {
					const ImVec2 min = ImGui::GetItemRectMin();
					const ImVec2 max = ImGui::GetItemRectMax();
					m_image_rect = glm::vec4{ min.x, min.y, max.x - min.x, max.y - min.y };
				}
			} else {
				ImGui::TextDisabled("%s", why);
			}
			float top = viewport->WorkPos.y + edt::em(4.f);
			top = draw_overlay(top, m_banner ? m_banner() : std::string{}, colors().warning);
			draw_overlay(top, m_note ? m_note() : std::string{}, colors().agent);
			m_input_rect = glm::vec4{ viewport->WorkPos.x, viewport->WorkPos.y, viewport->WorkSize.x, viewport->WorkSize.y };
		} else {
			on_hidden();
		}
		ImGui::End();
	}

	void game_view_panel::bind_fullscreen_input()
	{
		// Bindings are cleared every frame; the whole window is the game's, hovered or not.
		const std::optional<glm::vec4> rect = std::exchange(m_input_rect, std::nullopt);
		if (!rect || !m_router || !m_input_target) return;
		const auto target = m_input_target();
		const bool bound = bind_game_window_input(m_router, target, { rect->x, rect->y }, { rect->z, rect->w },
			m_input_blocked && m_input_blocked());
		// Over the image the binding of the view wins: what the game shows by screen displays takes input there.
		if (bound && m_image_rect) {
			const ImVec2 fb_scale = ImGui::GetIO().DisplayFramebufferScale;
			m_router->bind_game_view(*target, make_input_area({ m_image_rect->x, m_image_rect->y },
				{ m_image_rect->z, m_image_rect->w }, { fb_scale.x, fb_scale.y }));
		}
	}
}
