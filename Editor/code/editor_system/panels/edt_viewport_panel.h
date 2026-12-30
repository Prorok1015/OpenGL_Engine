#pragma once
#include <snk/editor/edt_panel_base.h>
#include <snk/ecs/ecs_entity.h>
#include <snk/model_codec/res_tag.h>

#include "edt_input_binding.h"
#include "edt_transform_gizmo.hpp"
#include "edt_ui_elements.h"
#include "edt_viewport_click.h"
#include "edt_viewport_lights.h"
#include "edt_viewport_ui_drag.h"
#include <glm/glm.hpp>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <cstdint>
#include <vector>
#include <string>
#include <utility>

namespace rnd { class render_system; }
namespace gui { class gui_system; }
namespace edt { class ui_probe; }
namespace scn { struct skeleton_component; }

namespace edt
{
	class agent_camera;
	class level_disk_banner;
	class preview_language;

	class viewport_panel : public panel_base
	{
	public:
		viewport_panel(rnd::render_system& rnd, gui::gui_system& gui);


		void set_registry_getter(std::function<entt::registry*()> getter);
		// The agent's camera (#1513): the toolbar offers it as a view next to the person's. Not owned; null: no such view.
		void set_agent_camera(agent_camera* camera) { m_agent_camera = camera; }
		// The language the project is shown in, chosen in the toolbar while it has languages. Not owned; null: no list.
		void set_preview_language(preview_language* preview) { m_preview = preview; }
		// Reports the toolbar buttons (headless smoke, editor/ui_probe); null: nothing.
		void set_ui_probe(std::shared_ptr<ui_probe> probe) { m_ui_probe = std::move(probe); }
		void set_selected_entity(ecs::entity ent) { m_selection.set(ent); }
		// What names the selected entity again when the registry on show is another one (a world rebuilt without a
		// selection event: a hot reload, a module swap): editor_system gives it selection_service::entity.
		void set_selected_resolver(std::function<ecs::entity()> find) { m_selection.set_resolver(std::move(find)); }
		// The worlds were rebuilt (play_session_options::forget_runtime_entities): the ring held an id of the old one.
		void forget_runtime_entities() { m_rotate.reset(); }

		// The viewport feeds the context `target` names (the active world of the level) while hovered.
		// Whether the person used the Scene view since the last call (#2252: it takes the game back from an agent).
		bool take_person_acted() { return std::exchange(m_person_acted, false); }
		void set_input_router(inp::input_router* router, input_target_getter target) {
			m_router = router;
			m_input_target = std::move(target);
		}

		// Called when a file is dropped onto the viewport from the Asset Browser.
		// Argument: absolute filesystem path of the dropped asset.
		void set_on_asset_dropped(std::function<void(const std::string&, const std::optional<pick_point>&)> cb) { m_on_asset_dropped = std::move(cb); }
		// The middle of the editor camera's image as last drawn; nothing before the first frame with that camera.
		const std::optional<pick_point>& view_point() const { return m_view_point; }
		// Once a drawn frame, after the transform pass, with the world on show and the editor camera.
		void set_on_world_drawn(std::function<void(entt::registry&, const pick_point&)> cb) { m_on_world_drawn = std::move(cb); }

		// A drag of a UI element's gizmo, to be written to the file as one edit (#1768).
		void set_on_ui_moved(std::function<bool(std::span<const moved_element>)> cb) { m_on_ui_moved = std::move(cb); }
		// A drag of a light's handle, to be written to the file as one edit (#2043).
		void set_on_light_changed(viewport_lights::write_change cb) { m_on_light_changed = std::move(cb); }
		// The ids of the selected nodes (several in a multi-selection), for the outlines and the drag of UI elements.
		void set_selected_nodes(std::function<std::vector<std::uint64_t>()> nodes) { m_selected_nodes = std::move(nodes); }
		void set_on_transform_committed(std::function<void(std::span<const uint64_t>, glm::vec3, glm::vec3, glm::vec3)> cb) { m_on_transform_committed = std::move(cb); }
		// A click on the image: the path of the node under it, or nullopt for empty space. Not called in Play.
		// A click or a box on the image (#1327): the nodes under it and what to do with the selection (Shift adds, Ctrl removes).
		void set_on_pick(std::function<void(const viewport_pick&)> cb) { m_on_pick = std::move(cb); }
		// True while the document must not change (Play): no gizmo, no asset drop, a hint instead.
		void set_edits_locked(std::function<bool()> locked) { m_edits_locked = std::move(locked); }
		// The banner "The level file changed on disk." drawn over the scene while it is visible (#1188); null: none.
		void set_disk_banner(level_disk_banner* banner) { m_disk_banner = banner; }

		// The texture the editor camera renders to; the "scene" view of viewport.capture.
		static const res::tag& render_target_tag();

		// Game mode (#294): every frame the panel is not drawn, the editor camera gets a zero viewport, which the render
		// data extractor skips, so it renders nothing. resume_camera() gives it back the size it had.
		void suspend_camera();
		void resume_camera();

		glm::vec2 get_viewport_pos() const { return m_image_pos; }
		glm::vec2 get_viewport_size() const { return m_viewport_size; }
		bool is_focused() const { return m_focused; }
		// A rotate ring of the gizmo is being dragged (translate and scale handles are active ImGui items).
		bool is_dragging_gizmo() const { return m_rotate.ring >= 0 || m_ui_drag.active() || m_lights.active(); }

		// Wireframe view of the editor camera. A state of this viewport, not of the level: it is not saved.
		bool wireframe() const { return m_wireframe; }
		void set_wireframe(bool on) { m_wireframe = on; }

	protected:
		void on_render() override;
		void on_hidden() override;

	private:
		void draw_box_selection();
		void run_click(entt::registry& reg, bool takes_input, bool usable, bool locked, const glm::mat4& cam_view, const glm::mat4& cam_proj);
		void render_toolbar();
		void render_language_preview();
		void render_disk_banner();
		void render_fps_overlay();
		void render_orientation_gizmo(entt::registry& reg);
		void render_transform_gizmo(entt::registry& reg, const glm::mat4& view, const glm::mat4& proj);
		// The outlines of the selected UI elements and, when the primary one is an element, its translate gizmo in place of the
		// node's: a layout applies no rotation and no scale.
		void render_ui_selection(entt::registry& reg, const glm::mat4& view, const glm::mat4& proj, bool editable);
		void render_ui_gizmo(entt::registry& reg, std::span<const entt::entity> selected, const glm::mat4& view, const glm::mat4& proj);
		void step_ui_drag(entt::registry* reg, const glm::mat4& view, const glm::mat4& proj, bool locked);
		std::optional<glm::vec2> ui_point_under_mouse(const glm::mat4& view, const glm::mat4& proj) const;
		bool is_ui_element_selected() const;
		scn::skeleton_component* find_skeleton_for_selected(entt::registry& reg);


		rnd::render_system& m_rnd;
		gui::gui_system&    m_gui;

		std::function<entt::registry*()> m_get_registry;
		std::shared_ptr<ui_probe> m_ui_probe;
		std::function<bool()> m_edits_locked;
		level_disk_banner* m_disk_banner = nullptr;
		inp::input_router* m_router = nullptr;
		bool m_person_acted = false;
		input_target_getter m_input_target;
		viewport_selection m_selection;
		glm::vec2 m_image_pos = {};      // screen pos of the scene image (after toolbar)
		glm::vec2 m_viewport_size = {800.f, 600.f};
		bool m_focused = false;
		bool m_wireframe = false;
		std::optional<glm::ivec2> m_suspended_size;
		agent_camera* m_agent_camera = nullptr;
		bool m_show_agent = false;
		preview_language* m_preview = nullptr;
		int            m_gizmo_op     = 0;            // 0=translate, 1=rotate, 2=scale
		rotate_gizmo_state m_rotate;                  // gizmo rotate ring state
		float m_fps = 0.f;
		float m_fps_timer = 0.f;
		int m_frame_count = 0;
		viewport_ui_drag m_ui_drag;
		std::function<bool(std::span<const moved_element>)> m_on_ui_moved;
		std::function<std::vector<std::uint64_t>()> m_selected_nodes;
		std::optional<viewport_click> m_click;
		std::function<void(const viewport_pick&)> m_on_pick;
		viewport_lights m_lights;
		viewport_lights::write_change m_on_light_changed;
		std::function<void(const std::string&, const std::optional<pick_point>&)> m_on_asset_dropped;
		std::function<void(entt::registry&, const pick_point&)> m_on_world_drawn;
		std::optional<pick_point> m_view_point;
		std::function<void(std::span<const uint64_t>, glm::vec3, glm::vec3, glm::vec3)> m_on_transform_committed;
	};
}
