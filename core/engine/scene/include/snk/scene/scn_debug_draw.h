#pragma once
#include <snk/common/snk_api.h>
#include <snk/scene/scn_spatial.h>
#include <entt/entity/fwd.hpp>
#include <glm/glm.hpp>
#include <span>
#include <string_view>

// Lines, shapes and labels a system draws over the views of its world to see what the game does (#566). Nothing is saved and nothing is
// to be removed: an item goes by itself. Every camera of the world shows them, the editor's too.
//
// A game built for the player has none of it (snk_add_game_host(... SHIPPING) builds its module with SNK_DEBUG_DRAW=0): the calls
// do nothing and take nothing. Leave the macro to the build: one value for the whole module.
//
// Main thread only, though the registry is const: a call from a task or a thread is refused with an error. An item with a NaN or
// infinite coordinate is dropped, and so is what is over the limit of the world (cfg debug/draw_max_lines, one warning a world).
#ifndef SNK_DEBUG_DRAW
#define SNK_DEBUG_DRAW 1
#endif

namespace scn::debug_draw
{
	struct style
	{
		glm::vec4 color{ 1.f, 1.f, 0.f, 1.f };
		// 0: until the next frame of the game, so a system draws it every frame; an item of a fixed_update system stays until the
		// next fixed step. The last picture stays in Pause. More: that long by the world's time;
		// drawn in Pause, where that time stands, only for a frame of the pause.
		float seconds = 0.f;
		// Hidden by what is in front of it; else over everything. In a view without a depth (ui.pipeline.desc) nothing hides it.
		bool depth_test = false;
	};

#if SNK_DEBUG_DRAW
	// Whether something drawn now is shown (cfg debug/draw): to leave out what is dear to prepare.
	SNK_API bool enabled(const entt::registry& world);

	SNK_API void line(const entt::registry& world, const glm::vec3& from, const glm::vec3& to, const style& look = {});
	SNK_API void arrow(const entt::registry& world, const glm::vec3& from, const glm::vec3& to, const style& look = {});
	SNK_API void path(const entt::registry& world, std::span<const glm::vec3> points, const style& look = {});
	SNK_API void shape(const entt::registry& world, const scn::shape& volume, const style& look = {});
	// `cells.x` by `cells.y` cells from `corner`; `cell_x` and `cell_y` are the sides of one.
	SNK_API void grid(const entt::registry& world, const glm::vec3& corner, const glm::vec3& cell_x, const glm::vec3& cell_y,
		const glm::ivec2& cells, const style& look = {});
	// UTF-8 above the point, facing every view and of one size in its pixels; "\n" starts a line. The bytes past the 256th are cut,
	// and so are the texts past the 256th of the world. Nothing in a build without FreeType.
	SNK_API void text(const entt::registry& world, const glm::vec3& at, std::string_view utf8, const style& look = {});
#else
	// A namespace of their own: under one name the linker could take the engine's functions, which are in the same executable.
	inline namespace off
	{
		constexpr bool enabled(const entt::registry&) { return false; }
		inline void line(const entt::registry&, const glm::vec3&, const glm::vec3&, const style& = {}) {}
		inline void arrow(const entt::registry&, const glm::vec3&, const glm::vec3&, const style& = {}) {}
		inline void path(const entt::registry&, std::span<const glm::vec3>, const style& = {}) {}
		inline void shape(const entt::registry&, const scn::shape&, const style& = {}) {}
		inline void grid(const entt::registry&, const glm::vec3&, const glm::vec3&, const glm::vec3&, const glm::ivec2&, const style& = {}) {}
		inline void text(const entt::registry&, const glm::vec3&, std::string_view, const style& = {}) {}
	}
#endif
}
