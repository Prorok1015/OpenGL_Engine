#pragma once
#include "edt_viewport_picker.h"
#include <entt/entity/entity.hpp>
#include <entt/fwd.hpp>
#include <glm/glm.hpp>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

// The UI elements of a world in the Scene view (#1768): they are drawn over their ui_rect on the plane of
// scn::ui_element_matrix, not where their world_transform stands.
namespace edt
{
	struct picked_element
	{
		picked_node node;
		// Along the ray through the pixel, as scn::ray_hit::distance.
		float distance = 0.f;
		// It draws something; else it is a container, which gives way to anything that does, a mesh included.
		bool drawn = false;
	};

	struct box_elements
	{
		std::vector<picked_node> drawn;
		std::vector<picked_node> containers;
	};

	// Where `line` meets the plane of the layout, in UI units (y down); nullopt when it runs along it or away from it.
	std::optional<glm::vec2> ui_point_of(const glm::vec3& origin, const glm::vec3& direction, float* distance = nullptr);

	// The element under the pixel: of those that draw something (ui_image, text) the last in tree order, else the last of the
	// others, so that an empty container over a picture does not take the click. Cut by ui_clip_rect, hidden ones skipped.
	std::optional<picked_element> pick_ui_element(entt::registry& world, const pick_point& point);
	// The elements whose shown part touches the box.
	box_elements pick_ui_elements_in_box(entt::registry& world, const pick_box& box);

	// The shown part of an element's rect in the world, clockwise from its top-left corner; nullopt without a rect or when a clip
	// leaves nothing.
	std::optional<std::array<glm::vec3, 4>> ui_element_outline(const entt::registry& world, entt::entity element);

	// Why the gizmo cannot move `element`; empty when it can.
	std::string ui_move_blocker(const entt::registry& world, entt::entity element);

	struct moved_element
	{
		std::vector<std::uint64_t> path;
		glm::vec2 offset_min{ 0.f };
		glm::vec2 offset_max{ 0.f };
	};

	// The first of `selected` the gizmo can stand on and move; null when none.
	entt::entity ui_gizmo_element(const entt::registry& world, std::span<const entt::entity> selected);

	// A drag of the translate gizmo over several elements: it moves their ui_anchor offsets by one delta in UI units. One that
	// cannot be moved is left alone, as one below another that moves.
	class ui_move
	{
	public:
		void begin(const entt::registry& world, std::span<const entt::entity> selected);
		void update(entt::registry& world, glm::vec2 delta);
		// Puts the offsets of begin() back.
		void cancel(entt::registry& world);
		// What to write to the file; empty when nothing moved.
		std::vector<moved_element> changes(const entt::registry& world) const;
		bool active() const { return !m_elements.empty(); }

	private:
		struct element
		{
			entt::entity entity = entt::null;
			glm::vec2 offset_min{ 0.f };
			glm::vec2 offset_max{ 0.f };
		};
		std::vector<element> m_elements;
	};

	// `primary` when it is valid, then the entities of the desc nodes `ids` name (ids of the shown world's file).
	std::vector<entt::entity> ui_selection(const entt::registry& world, std::span<const std::uint64_t> ids, entt::entity primary);
}
