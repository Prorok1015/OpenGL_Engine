#pragma once
#include "edt_light_change.h"
#include <snk/gui/gui_theme.h>
#include <entt/entity/entity.hpp>
#include <entt/fwd.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace edt
{
	struct light_frame
	{
		entt::registry& world;
		entt::entity primary;
		// False while the document may not change: the lights are shown, nothing is dragged.
		bool editable;
		glm::mat4 view;
		glm::mat4 projection;
		glm::vec2 image_position;
		glm::vec2 image_size;
		const gui::theme_semantic_colors& colors;
	};

	// The lights of the Scene view: an icon on each, the outline and the handles of the selected one. A drag changes the
	// live component and is written once, on release; Esc, a lock, another selection or another world take it back.
	class viewport_lights
	{
	public:
		using write_change = std::function<bool(const light_change&)>;

		// The path of the node whose icon was clicked. `write` may rebuild the world: nothing of it is read afterwards.
		std::optional<std::vector<std::uint64_t>> draw(const light_frame& frame, const write_change& write,
			const std::function<void()>& on_grab);
		bool active() const { return m_handle != handle::none; }
		void cancel(entt::registry* world);

	private:
		enum class handle { none, range, inner, outer };

		struct values
		{
			float range = 0.f;
			float inner = 0.f;
			float outer = 0.f;
		};

		bool drag(const light_frame& frame, const write_change& write);

		handle m_handle = handle::none;
		entt::entity m_entity = entt::null;
		std::uint64_t m_world = 0;
		values m_start{};
		glm::vec3 m_side{ 1.f, 0.f, 0.f };
	};
}
