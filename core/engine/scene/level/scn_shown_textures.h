#pragma once
#include "scn_texture_views.h"
#include "scn_view_rows.h"
#include <snk/render/texture/rnd_texture_id.h>
#include <snk/model_codec/res_tag.h>
#include <entt/entity/entity.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <memory>
#include <memory_resource>
#include <string>
#include <vector>

namespace rnd
{
	class shader_object_params;
	class texture_manager;
	class shader_desc;
}

namespace scn
{
	class context_manager;
	class context_set;
	struct material_desc_component;
	struct world_display;
}

namespace scn::detail
{
	// What a world_display shows this frame.
	struct shown_texture
	{
		const context_set* set = nullptr;
		const world_context* world = nullptr;
		entt::entity entity = entt::null;
		// The component.
		const world_display* display = nullptr;
		rnd::texture_id texture;
		glm::vec4 uv_rect{ 0.f, 0.f, 1.f, 1.f };
		// The target of the shown camera, its world's own one (own_targets); null when nothing is shown.
		const res::tag* target = nullptr;
	};

	// rnd::per_draw_texture_problem of the displays' materials, kept between frames: it puts a shader's defines together, and
	// logs where they conflict. By the defines, which are all it reads of a material: an edit in place gives other ones.
	class display_shader_problems
	{
	public:
		// Empty when the shader reads the texture, and while it is not known.
		const std::string& of(const material_desc_component& material, const rnd::shader_object_params& reads);

	private:
		struct known
		{
			std::weak_ptr<const rnd::shader_desc> shader;
			std::vector<std::string> defines;
			std::string problem;
		};
		std::vector<known> m_known;
		std::uint64_t m_generation = 0;
	};

	// The displays of the extracted worlds, in the order of the worlds and in each by the index of the entity, on the frame allocator; why one shows nothing, or the wrong thing, goes to `rows`.
	// `views`: a camera that is left out of the frame is not shown, and has a row of its own. `reads`: what the shader programs
	// read of a draw's own texture; null leaves that unchecked.
	std::pmr::vector<shown_texture> collect_shown_textures(context_manager& contexts, rnd::texture_manager& textures,
		const own_targets& targets, const std::pmr::vector<texture_view>& views, const rnd::shader_object_params* reads, display_shader_problems& shaders,
		std::vector<view_row>& rows);

	// What the mesh of the entity shows; null for one without a display{object}.
	const shown_texture* find_shown(const std::pmr::vector<shown_texture>& shown, const world_context& world, entt::entity entity);

	// A slot that never gets a texture: whoever draws with it gets the manager's placeholder.
	rnd::texture_id empty_slot(rnd::texture_manager& textures);
}
