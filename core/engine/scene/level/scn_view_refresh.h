#pragma once
#include "scn_shown_textures.h"
#include "scn_texture_views.h"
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
	// Which of the views that are drawn on request (camera_refresh::on_request, EPIC-85 section 3.1, #1626) this frame draws, kept
	// between frames by the extractor. A view that is not drawn gives no packet, and its target keeps the last picture. Such a
	// view only compares numbers: it walks no entity and takes nothing from the heap.
	class view_refresh
	{
	public:
		// Once a frame, before the packets. `views` and `shown`: the ones of this frame; `font_changes`: text_services::font_changes.
		void begin_frame(const std::pmr::vector<texture_view>& views, const std::pmr::vector<shown_texture>& shown,
			std::uint64_t font_changes, rnd::frame_context& context);
		// Whether the camera keeps its last picture this frame.
		bool is_idle(const world_context& world, entt::entity camera) const;
		// The packet of the camera is built: what it draws with is watched from now on. Nothing for a camera of every frame.
		// `has_text`: its world has texts.
		void remember(const world_context& world, entt::entity camera, const rnd::render_packet_t& packet, bool has_text,
			rnd::frame_context& context);

	private:
		// All a view takes from its own camera.
		struct camera_state
		{
			glm::mat4 world{ 1.0f };
			glm::mat4 projection{ 1.0f };
			glm::ivec4 viewport{ 0 };
			res::tag target;
			res::tag pipeline;
			std::uint32_t cull_mask = 0;
			int layer = 0;
			std::uint8_t clear = 0;
			bool wireframe = false;

			bool operator==(const camera_state&) const = default;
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
			const world_context* world = nullptr;
			std::uint32_t world_id = 0;
			entt::entity entity = entt::null;
			camera_state camera;
			std::uint32_t target_generation = 0;
			std::uint64_t pipeline = 0;
			std::uint64_t shader_files = 0;
			std::uint64_t font_changes = 0;
			bool has_text = false;
			std::vector<used_material> materials;
			std::vector<used_texture> textures;
			std::vector<used_geometry> geometries;
			// In the last begin_frame.
			bool drawn = false;
			bool seen = false;
		};

		struct candidate;

		view_state* find(const world_context& world, entt::entity camera);
		static camera_state state_of(const texture_view& view);
		static bool target_changed(view_state& state, const rnd::frame_context& context);
		static bool content_changed(view_state& state, rnd::frame_context& context);

		std::vector<view_state> m_views;
	};
}
