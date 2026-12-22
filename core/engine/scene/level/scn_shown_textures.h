#pragma once
#include "scn_view_rows.h"
#include <snk/render/texture/rnd_texture_id.h>
#include <snk/model_codec/res_tag.h>
#include <entt/entity/entity.hpp>
#include <glm/glm.hpp>
#include <memory_resource>
#include <vector>

namespace rnd
{
	class shader_object_params;
	class texture_manager;
}

namespace scn { class context_manager; }

namespace scn::detail
{
	// What the mesh of a world_display{object} shows this frame.
	struct shown_texture
	{
		const world_context* world = nullptr;
		entt::entity entity = entt::null;
		rnd::texture_id texture;
		glm::vec4 uv_rect{ 0.f, 0.f, 1.f, 1.f };
		// The target of the shown camera; null when nothing is shown. Points into its component.
		const res::tag* target = nullptr;
	};

	// The displays of the extracted worlds, on the frame allocator; why one shows nothing, or the wrong thing, goes to `rows`.
	// `reads`: what the shader programs read of a draw's own texture; null leaves that unchecked.
	std::pmr::vector<shown_texture> collect_shown_textures(context_manager& contexts, rnd::texture_manager& textures,
		const rnd::shader_object_params* reads, std::vector<view_row>& rows);

	const shown_texture* find_shown(const std::pmr::vector<shown_texture>& shown, const world_context& world, entt::entity entity);

	// A slot that never gets a texture: whoever draws with it gets the manager's placeholder.
	rnd::texture_id empty_slot(rnd::texture_manager& textures);
}
