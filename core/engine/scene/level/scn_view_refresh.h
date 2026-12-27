#pragma once
#include "scn_shown_textures.h"
#include "scn_texture_views.h"
#include <snk/common/ds/ds_fixed_vector.hpp>
#include <snk/render/texture/rnd_texture_id.h>
#include <snk/model_codec/res_tag.h>
#include <entt/entity/entity.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <memory>
#include <memory_resource>
#include <vector>

namespace rnd
{
	struct frame_context;
	struct render_packet_t;
}

namespace scn::detail
{
	// In a registry's ctx: tells registries apart. A world that is loaded again may have the id, the address and the entities of
	// the one before.
	struct view_registry_token
	{
		std::shared_ptr<const void> id = std::make_shared<char>();
	};

	// Which of the views that are drawn on request (camera_refresh::on_request, EPIC-85 section 3.1, #1626) this frame draws, kept
	// between frames by the extractor. A view that is not drawn gives no packet, and its target keeps the last picture. Such a
	// view only compares numbers: it walks no entity and takes nothing from the heap.
	class view_refresh
	{
	public:
		// Once a frame, before the packets; a context without view_content draws every view. `views` and `shown`: the ones of this frame; `font_changes`: text_services::font_changes.
		void begin_frame(const std::pmr::vector<texture_view>& views, const std::pmr::vector<shown_texture>& shown,
			const own_targets& targets, std::uint64_t font_changes, rnd::frame_context& context);
		// Whether the camera keeps its last picture this frame.
		bool is_idle(const world_context& world, entt::entity camera) const;
		// The packet of the camera is built: what it draws with is watched from now on. Nothing for a camera of every frame.
		// `has_text`: its world has texts. `lights_left_out`: it sees more lights than light it.
		void remember(const world_context& world, entt::entity camera, const rnd::render_packet_t& packet, bool has_text,
			bool lights_left_out, rnd::frame_context& context);
		// Whether the picture an idle camera keeps was drawn with lights left out.
		bool keeps_lights_left_out(const world_context& world, entt::entity camera) const;

	private:
		// All a view takes from its own camera but the tags, which are compared where they are: a copy may take from the heap.
		struct camera_values
		{
			glm::mat4 world{ 1.0f };
			glm::mat4 projection{ 1.0f };
			glm::ivec4 viewport{ 0 };
			std::uint32_t cull_mask = 0;
			int layer = 0;
			std::uint8_t clear = 0;
			bool wireframe = false;
			bool linear_output = false;

			bool operator==(const camera_values&) const = default;
		};

		struct camera_state
		{
			camera_values values;
			// Where it draws (own_targets), not what its component says.
			ds::fixed_vector<res::tag, 4> color_targets;
			res::tag depth_target;
			res::tag tp_accum_target;
			res::tag tp_reveal_target;
			res::tag pipeline;

			const res::tag& target() const { return color_targets[0]; }
		};

		// What a world_display of the view's world showed when the view was drawn.
		struct shown_binding
		{
			entt::entity entity = entt::null;
			rnd::texture_id texture;
			glm::vec4 uv_rect{ 0.0f };
		};

		struct used_material
		{
			std::shared_ptr<const void> desc;
			bool skinned = false;
			std::uint64_t serial = 0;
			std::uint64_t content = 0;
		};

		struct used_texture
		{
			rnd::texture_id id;
			std::uint32_t generation = 0;
		};

		struct used_geometry
		{
			res::tag tag;
			std::uint64_t version = 0;
		};

		struct view_state
		{
			// view_registry_token::id of its world.
			std::shared_ptr<const void> registry;
			entt::entity entity = entt::null;
			camera_state camera;
			std::uint32_t target_generation = 0;
			std::uint64_t pipeline = 0;
			std::uint64_t shader_files = 0;
			std::uint64_t font_changes = 0;
			bool has_text = false;
			bool lights_left_out = false;
			// It was drawn with debug lines: once more after they are gone.
			bool had_debug_draw = false;
			std::vector<used_material> materials;
			std::vector<used_texture> textures;
			std::vector<used_geometry> geometries;
			std::vector<shown_binding> shown;
			// In the last begin_frame.
			bool drawn = false;
			bool seen = false;
		};

		struct candidate;

		view_state* find(const world_context& world, entt::entity camera);
		// Takes what the camera is now into `state`; whether anything of it changed.
		static bool update_camera(camera_state& state, const texture_view& view, const own_targets& targets);
		static bool displays_changed(const view_state& state, const world_context& world, const std::pmr::vector<shown_texture>& shown);
		static bool target_changed(view_state& state, const rnd::frame_context& context);
		static bool content_changed(view_state& state, rnd::frame_context& context);

		std::vector<view_state> m_views;
	};
}
