#pragma once
#include <snk/common/snk_api.h>
#include <snk/driver/rnd_driver_interface.h>
#include <snk/driver/rnd_texture_owner.h>
#include <snk/render/rnd_bindings.h>
#include <snk/render/shader/rnd_material_params.h>
#include <snk/render/shader/rnd_shader_config_cache.h>
#include <snk/render/texture/rnd_texture_id.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ds { class memory_rows; }

namespace rnd
{
	// What draws read from set 2 (material): the MaterialParams block, the maps and the part of each map to read (MaterialUv),
	// in one bind group per compiled material.
	//
	// A group is built the first time a material with its contents is drawn: the params bytes go into a buffer
	// once, the textures the material resolved (a placeholder for a map it does not have, or one that is still
	// loading) into the group. Nothing is written after that. The cache key is the contents (the params bytes,
	// the uv rects and the three texture slots, each as (texture_id, generation of the slot), placeholders included),
	// compared in full: materials that are equal share one buffer and group however many entities have them,
	// and a compiled_material rebuilt with the same contents allocates nothing. A change of params, or a slot
	// whose texture changed (it finished loading, was reloaded, a render target was resized: the generation of the
	// slot moved) is a different key and so a new group. Groups not used for `grace_frames` frames are destroyed.
	//
	// This is the part of the material instance (#125) that lives on the GPU.
	class SNK_API material_groups
	{
	public:
		// How long an unused group is kept: a viewport that renders every few frames, or a mesh at the edge of
		// the frustum, does not make the groups again for every draw.
		static constexpr std::uint64_t grace_frames = 8;

		// `textures` says what a texture_id is bound to now; it must outlive the groups.
		material_groups(driver::driver_interface& drv, const texture_resolver& textures);
		~material_groups();
		material_groups(const material_groups&) = delete;
		material_groups& operator=(const material_groups&) = delete;

		// Call once per frame, before the passes: drops the groups that were not used for grace_frames frames.
		void begin_frame();

		// Binds set 2 for `material`, inside a render pass.
		void bind(const compiled_material& material);
		// The same with `sampler0` in place of the material's texture there (per_draw_params::texture). Draws that take the
		// same one share a group. `bound`: what the slot of `sampler0` binds now, the texture or the caller's placeholder.
		void bind(const compiled_material& material, texture_id sampler0, const texture_binding& bound);

		// Whether the binds that follow are of a linear view (#2042): the colours of the material, its textures' too, are decoded.
		void set_linear(bool linear) noexcept { m_linear = linear; }
		bool linear() const noexcept { return m_linear; }

		// Persistent groups made so far; grows only with contents that were not cached.
		std::size_t groups_created() const { return m_groups_created; }
		// Distinct contents that have a group now.
		std::size_t cached() const { return m_entries.size(); }
		const driver::bind_group_layout_handle& layout() const { return m_layout; }
		void report_memory(ds::memory_rows& rows) const;

	private:
		struct content_key
		{
			// The MaterialParams bytes as the shader declares them (#1461): a multiple of 16, at least 16.
			std::vector<std::byte> block;
			// (texture_id index << 32) | slot generation; 0 for the placeholder of the material.
			std::array<std::uint64_t, bindings::material_texture_count> textures{};
			std::array<glm::vec4, bindings::material_texture_count> uv_rects{};
			// The slots read as sRGB colours.
			std::uint32_t decoded_slots = 0;

			bool operator==(const content_key&) const = default;
		};

		struct content_hash
		{
			std::size_t operator()(const content_key& key) const noexcept;
		};

		struct entry
		{
			driver::buffer_handle params;
			// Null when the group has m_whole_uv.
			driver::buffer_handle uv;
			driver::bind_group_handle group;
			std::uint64_t last_used = 0;
		};

		// A texture of the draw in place of sampler 0.
		struct draw_texture
		{
			texture_id id;
			texture_binding bound;
		};

		void bind(const compiled_material& material, const draw_texture* sampler0);
		entry& acquire(const compiled_material& material, const draw_texture* sampler0);
		driver::buffer_handle make_uv_buffer(const material_uv& uv);
		using texture_set = std::array<driver::texture_handle, bindings::material_texture_count>;
		// The textures the group binds (placeholders for the missing ones); the key they and the params make goes to m_key.
		void make_key(const compiled_material& material, const draw_texture* sampler0, texture_set& textures);
		const std::vector<std::byte>& linear_params_of(const compiled_material& material);
		void destroy(entry& e);

		driver::driver_interface& m_drv;
		const texture_resolver& m_textures;
		driver::bind_group_layout_handle m_layout;
		std::array<driver::texture_owner, bindings::material_texture_count> m_placeholders;
		// The MaterialUv of every material that reads its maps whole.
		driver::buffer_handle m_whole_uv;
		std::unordered_map<content_key, entry, content_hash> m_entries;
		// Reused by every bind: a key of its own would take the heap once per draw.
		content_key m_key;
		bool m_linear = false;
		bool m_told_unknown_colors = false;
		// The material files and slots whose texture was said to hold no sRGB colours.
		std::set<std::pair<std::string, std::uint32_t>> m_told_undecodable;
		std::uint64_t m_frame = 0;
		std::size_t m_groups_created = 0;
	};
}
