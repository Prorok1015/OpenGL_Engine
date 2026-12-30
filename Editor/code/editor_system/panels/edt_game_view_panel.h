#pragma once
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <snk/model_codec/res_tag.h>
#include <entt/fwd.hpp>
#include <snk/editor/edt_panel_base.h>
#include "edt_game_view_logic.h"
#include "edt_input_binding.h"

namespace rnd { class render_system; }
namespace gui { class gui_system; }
struct ImVec4;

namespace edt
{
	// Shows what a game camera sees. Only the picked camera renders; no gizmos or overlays.
	class game_view_panel : public panel_base
	{
	public:
		game_view_panel(rnd::render_system& rnd, gui::gui_system& gui);

		using registry_visitor = std::function<void(entt::registry&)>;

		void set_registry_getter(std::function<entt::registry*()> getter) { m_get_registry = std::move(getter); }
		// The name of the world the registry belongs to: another name is another world (the pick starts over), the same
		// name with another registry is the world rebuilt (the pick follows its camera's node). Unset: one unnamed world.
		void set_world_name_getter(std::function<std::string()> getter) { m_get_world_name = std::move(getter); }
		// Shown instead of the picture while not empty ("Reloading... (3 resources)"); its cameras stay switched off.
		void set_notice(std::function<std::string()> notice) { m_notice = std::move(notice); }
		// Shown above the picture while not empty ("Paused by the game: ...").
		void set_banner(std::function<std::string()> banner) { m_banner = std::move(banner); }
		// Shown over the picture while not empty, in the panel and in game mode ("An agent is playing the game").
		void set_note(std::function<std::string()> note) { m_note = std::move(note); }
		// The "no sound" button beside the camera (#1976). Unset: none.
		struct sound_button
		{
			std::function<bool()> is_muted;
			std::function<void(bool muted)> set_muted;
		};
		void set_sound_button(sound_button button) { m_sound = std::move(button); }
		// The worlds were rebuilt (play_session_options::forget_runtime_entities).
		void forget_runtime_entities() { m_selection.forget(); }
		// Visits every world's registry: the overlay worlds of a set draw into the picked camera's texture, and the
		// game cameras of everything else must be switched off.
		void set_all_registries(std::function<void(const registry_visitor&)> for_each) { m_for_each_registry = std::move(for_each); }

		// The image feeds the context `target` names (a play context; none in Edit mode) while hovered.
		void set_input_router(inp::input_router* router, input_target_getter target) {
			m_router = router;
			m_input_target = std::move(target);
		}

		// The render target of the picked camera while the panel shows it; none when it is hidden or has none.
		// The "game" view of viewport.capture.
		const std::optional<res::tag>& render_target() const { return m_target; }
		// The "game" view of viewport.capture: what the panel shows, or, with it closed or hidden, a picture drawn for the
		// capture (nullopt until it is there: ask again).
		std::optional<res::tag> capture_target(double now);
		// The size of the game's picture behind capture_target; the last one drawn.
		glm::ivec2 picture_size() const { return m_picture_size; }
		// Whether the person clicked or typed into the game's picture since the last call (#2252: it ends an agent's input).
		bool take_person_acted() { return std::exchange(m_person_acted, false); }
		// After capture_target gave nothing: whether a picture is on the way (false without a world or camera to draw).
		bool capture_coming(double now) const { return m_offscreen.coming(now) && !m_offscreen_impossible; }

		// Game mode (#294): instead of the panel, one undecorated window over the whole main viewport with only the
		// letterboxed image of the picked camera, and the whole window feeds the play context with input. The panel's
		// own open state is left alone; the render target stays the "game" view of viewport.capture.
		void render_fullscreen();
		// After the frame's implicit callbacks (editor_layer), which may open a popup or a dialog: binds the window
		// render_fullscreen() drew to the play context unless one is open now.
		void bind_fullscreen_input();
		// An editor dialog or question is shown over the full-window view: the game gets no input then. Null: never.
		void set_input_blocked(std::function<bool()> blocked) { m_input_blocked = std::move(blocked); }

	protected:
		void on_render() override;
		// Closed, collapsed or in a hidden tab: stop rendering the picked camera.
		void on_hidden() override;

	private:
		// Gives the picked camera its viewport and m_target without a panel; false without a world or camera.
		bool draw_offscreen();

		std::optional<res::tag> m_target;
		game_view::offscreen_picture m_offscreen;
		// m_target is the offscreen picture, not what the panel shows.
		bool m_target_offscreen = false;
		glm::ivec2 m_picture_size{ 0 };
		bool m_person_acted = false;
		bool m_offscreen_impossible = false;
		rnd::render_system& m_rnd;
		gui::gui_system&    m_gui;
		// Gives the game cameras that draw into `target` (in the registry of any world) `size`, switches the others off.
		void apply_viewports_to_all(const res::tag& target, glm::ivec2 size, entt::entity picked = entt::null);
		// The active world's registry once its cameras are refreshed; null (every game camera off) when there is no
		// world or no camera in it, with `why` the text to show.
		entt::registry* pick_registry(const char*& why);
		// Sizes the picked camera of `reg` to `avail` (window units) and draws its image letterboxed into `avail` at the
		// cursor; true when the image was drawn.
		bool draw_picked_camera(entt::registry& reg, glm::vec2 avail);
		void draw_sound_button();
		// A line on a backdrop over the picture at `top` (screen units); where the next one goes.
		float draw_overlay(float top, const std::string& text, const ImVec4& color);

		std::function<entt::registry*()> m_get_registry;
		std::function<std::string()> m_get_world_name;
		std::function<std::string()> m_notice;
		std::string m_notice_text;
		std::function<std::string()> m_banner;
		std::function<std::string()> m_note;
		sound_button m_sound;
		std::function<void(const registry_visitor&)> m_for_each_registry;
		game_view::selection m_selection;
		inp::input_router* m_router = nullptr;
		input_target_getter m_input_target;
		std::function<bool()> m_input_blocked;
		// The viewport rect (pos, size) render_fullscreen() drew this frame, for bind_fullscreen_input().
		std::optional<glm::vec4> m_input_rect;
		std::optional<glm::vec4> m_image_rect;
	};
}
