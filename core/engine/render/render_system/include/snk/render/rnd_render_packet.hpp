#pragma once
#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <optional>
#include <span>
#include <type_traits>
#include <utility>
#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#include <snk/render/shader/rnd_scene_shader_desc.h>
#include <snk/render/shader/rnd_shader_config_cache.h>
#include <snk/render/rnd_bindings.h>
#include <snk/render/rnd_light_data.hpp>
#include <snk/common/engine_assert.h>
#include <snk/common/mem_allocator.h>
#include <snk/common/ds/ds_fixed_vector.hpp>
#include <snk/model_codec/res_tag.h>

namespace rnd {
	// What a camera clears in its target before its first pass draws: the colour and the depth, only the depth
	// (an overlay over what a lower priority left in the colour) or nothing.
	enum class clear_mode : uint8_t { all, depth, none };

	inline constexpr bool clears_color(clear_mode mode) noexcept { return mode == clear_mode::all; }
	inline constexpr bool clears_depth(clear_mode mode) noexcept { return mode != clear_mode::none; }

	struct camera_render_data_t {
		glm::ivec4 viewport; // {left, top, width, height}
		glm::mat4 view_matrix;
		glm::mat4 projection_matrix;
		glm::vec3 view_position = glm::vec3{0.0f};

		ds::fixed_vector<res::tag, 4> color_targets;   // [0] = main color, [1+] = MRT
		res::tag depth_target;                          // depth RT
		res::tag tp_accum_target;                       // WBOIT accumulation
		res::tag tp_reveal_target;                      // WBOIT revealage/weight
		// Packets are rendered in ascending priority; the passes run over all packets of one priority before
		// the next priority starts (render_system::render_frame). The extractor writes the camera's layer.
		int render_priority = 0;
		clear_mode clear = clear_mode::all;
		// Debug view of this camera only: the scene passes (z-prepass, opaque, transparent) draw lines instead of
		// filled triangles. The sky, the composition and the debug lines stay filled.
		bool wireframe = false;
		// The `time` of the camera's world as the shaders see it (rnd::shader_time); every scene pass writes it.
		float time = 0.0f;
		// The res:// pipeline desc that draws this camera (scn::camera_pipeline); empty: the project's default.
		res::tag pipeline;
		// Layers the camera draws, bit i is layer i. An extractor applies it (visible_layers): the packet has only what it leaves.
		std::uint32_t cull_mask = ~std::uint32_t{ 0 };
	};

	// draw_call_t::layers of a draw on `layers` for a camera with `cull_mask`; none: the camera does not draw it. A mask of all
	// the layers cuts nothing, a draw on no layer included.
	inline std::optional<uint32_t> visible_layers(uint32_t layers, uint32_t cull_mask)
	{
		const uint32_t visible = layers & cull_mask;
		if (visible == 0 && cull_mask != ~uint32_t{ 0 }) return std::nullopt;
		return visible;
	}

	// Where a camera's main color goes: straight to the window's default framebuffer, or into a texture.
	enum class render_target_kind : uint8_t { backbuffer, texture };

	struct camera_target {
		render_target_kind kind = render_target_kind::backbuffer;
		res::tag texture; // valid only for kind == texture
	};

	// A camera without a (valid) color target draws to the backbuffer; the editor redirects such
	// cameras to textures so it can show them in its viewport.
	inline bool targets_backbuffer(const ds::fixed_vector<res::tag, 4>& color_targets)
	{
		return color_targets.empty() || !color_targets[0].is_valid();
	}

	inline camera_target select_camera_target(const camera_render_data_t& cam)
	{
		if (!targets_backbuffer(cam.color_targets))
			return { render_target_kind::texture, cam.color_targets[0] };
		return { render_target_kind::backbuffer, {} };
	}

	// The viewport a camera renders with: its own if it has one, else (backbuffer cameras only)
	// the whole backbuffer. nullopt when there is nothing to render into.
	inline std::optional<glm::ivec4> effective_camera_viewport(
		const glm::ivec4& own_viewport, bool targets_the_backbuffer, const glm::ivec2& backbuffer_size)
	{
		if (own_viewport.z >= 1 && own_viewport.w >= 1)
			return own_viewport;
		if (targets_the_backbuffer && backbuffer_size.x >= 1 && backbuffer_size.y >= 1)
			return glm::ivec4{ 0, 0, backbuffer_size.x, backbuffer_size.y };
		return std::nullopt;
	}

	// Resolve helpers - fallback to legacy static tags when camera doesn't specify
	inline res::tag resolve_color_target(const camera_render_data_t& cam, std::size_t index = 0)
	{
		if (index < cam.color_targets.size() && cam.color_targets[index].is_valid())
			return cam.color_targets[index];
		static const res::tag fallback = res::tag(res::tag::memory, "__color_scene_rt");
		return fallback;
	}

	inline res::tag resolve_depth_target(const camera_render_data_t& cam)
	{
		if (cam.depth_target.is_valid()) return cam.depth_target;
		static const res::tag fallback = res::tag(res::tag::memory, "__z_prepass_rt");
		return fallback;
	}

	inline res::tag resolve_tp_accum_target(const camera_render_data_t& cam)
	{
		if (cam.tp_accum_target.is_valid()) return cam.tp_accum_target;
		static const res::tag fallback = res::tag(res::tag::memory, "__color_rt_transparent_rt");
		return fallback;
	}

	inline res::tag resolve_tp_reveal_target(const camera_render_data_t& cam)
	{
		if (cam.tp_reveal_target.is_valid()) return cam.tp_reveal_target;
		static const res::tag fallback = res::tag(res::tag::memory, "__waight_rt_transparent_rt");
		return fallback;
	};

	// The same targets without a copy, for the frame: the tag is the camera's own or a static, so it lives as long as
	// `cam`. New names, since a return type is not in the symbol a module built against an older header shares.
	inline const res::tag& depth_target_of(const camera_render_data_t& cam)
	{
		static const res::tag fallback = resolve_depth_target(camera_render_data_t{});
		return cam.depth_target.is_valid() ? cam.depth_target : fallback;
	}

	inline const res::tag& tp_accum_target_of(const camera_render_data_t& cam)
	{
		static const res::tag fallback = resolve_tp_accum_target(camera_render_data_t{});
		return cam.tp_accum_target.is_valid() ? cam.tp_accum_target : fallback;
	}

	inline const res::tag& tp_reveal_target_of(const camera_render_data_t& cam)
	{
		static const res::tag fallback = resolve_tp_reveal_target(camera_render_data_t{});
		return cam.tp_reveal_target.is_valid() ? cam.tp_reveal_target : fallback;
	}

	// The bone matrices of the skeletons a packet's draws use, copied out of the ECS during extract. A skeleton
	// shared by several draws is copied once. Frame temporary: the vectors use the frame allocator.
	struct bone_palette_t {
		std::pmr::vector<glm::mat4> matrices{ds::frame_allocator()};
		// Skeletons copied so far: the address of the source palette and where its copy starts in `matrices`.
		std::pmr::vector<std::pair<const void*, uint32_t>> copies{ds::frame_allocator()};

		// Call before add() with upper bounds of the matrices and of the skeletons that will be added.
		void reserve(std::size_t matrix_count, std::size_t skeleton_count) {
			matrices.reserve(matrix_count);
			copies.reserve(skeleton_count);
		}

		// The index of the first matrix of `palette` in `matrices`, copying it on its first use.
		uint32_t add(const void* source, std::span<const glm::mat4> palette) {
			for (const auto& [copied, first] : copies) {
				if (copied == source) {
					return first;
				}
			}
			const uint32_t first = static_cast<uint32_t>(matrices.size());
			matrices.insert(matrices.end(), palette.begin(), palette.end());
			copies.emplace_back(source, first);
			return first;
		}
	};

	// An index into one of the packet's frame tables (geometries, skins, materials). Plain data, so a draw call
	// stays trivially copyable; the table that resolves it belongs to the packet and lives for the frame.
	template<class Table>
	struct draw_ref {
		static constexpr uint32_t none = ~0u;

		uint32_t index = none;

		constexpr bool is_valid() const noexcept { return index != none; }
		constexpr auto operator<=>(const draw_ref&) const noexcept = default;
	};

	using geometry_id = draw_ref<struct geometry_table>;
	// A draw whose range is in the frame's vertex stream (stream_vertex), not in a geometry of the packet's table.
	inline constexpr geometry_id frame_stream_geometry{ geometry_id::none - 1 };
	using skin_id = draw_ref<struct skin_table>;
	// The material parameters a draw's object sets for itself (#1473): an index into the packet's object_params.
	using object_params_id = draw_ref<struct object_params_table>;
	// What one draw sets for itself beyond its material (per_draw_params): an index into the packet's per_draw.
	using per_draw_id = draw_ref<struct per_draw_table>;
	// Names a material instance: an index into the renderer's material_instance_cache, valid for the frame
	// the draw was extracted in.
	using material_instance_id = draw_ref<struct material_table>;

	// What one draw sets for itself without a material of its own (EPIC-85 section 3.3).
	struct per_draw_params
	{
		// In place of the texture of the material's sampler 0; no texture: the material's.
		texture_id texture;
		// 1: `clip_rect` holds, 0: the draw is not clipped.
		uint32_t clipped = 0;
		// {left, bottom, width, height} in pixels, the origin at the bottom left, in the coordinates of the camera's viewport
		// (clip_rect_from_top_left makes one). A pass that draws the view elsewhere in its target moves it with the view.
		glm::ivec4 clip_rect{ 0 };
		// The part of the texture of sampler 0 to read. With `texture` set it holds as it is; without, a whole_uv_rect leaves
		// the material's own rect, so a block of only a tint or a clip rect does not lose the material's place in an atlas.
		glm::vec4 uv_rect = whole_uv_rect;
		glm::vec4 tint{ 1.0f };
		// The borders of a nine-slice, {left, top, right, bottom}: as fractions of the element and of the uv_rect.
		glm::vec4 slice{ 0.0f };
		glm::vec4 slice_uv{ 0.0f };
	};
	static_assert(std::is_trivially_copyable_v<per_draw_params> && std::is_standard_layout_v<per_draw_params>);

	// The clip_rect of `rect`, {left, top, width, height} in pixels of the view counted from its top left corner, as UI lays
	// out. The one place that turns the axis over.
	inline glm::ivec4 clip_rect_from_top_left(const glm::ivec4& rect, const glm::ivec4& viewport)
	{
		return { viewport.x + rect.x, viewport.y + viewport.w - rect.y - rect.w, rect.z, rect.w };
	}

	// A vertex of the frame's vertex stream (text, UI quads), in the space of the draw's transform.
	struct stream_vertex
	{
		glm::vec3 position{ 0.0f };
		glm::vec2 uv{ 0.0f };
		// RGBA8, premultiplied, red in the lowest byte (SHADER_DATA_TYPE::VEC4_U8_NORM).
		uint32_t color = 0xffffffffu;
	};
	static_assert(sizeof(stream_vertex) == 24, "the vertex layout of the stream is 24 bytes: vec3, vec2, four bytes");
	static_assert(std::is_trivially_copyable_v<stream_vertex> && std::is_standard_layout_v<stream_vertex>);

	// What a draw is sorted within: the list it lives in.
	enum class draw_pass : uint8_t { opaque = 0, transparent = 1 };

	// Sort key layout, high bits first.
	//   opaque:      pass(2) | pipeline(20) | material(22) | depth(20), nearest first: fewer state changes, early-z.
	//   transparent: pass(2) | depth(20)    | pipeline(20) | material(22), farthest first: the blend order.
	// `depth` is the view-space distance along the camera axis, quantized from the top bits of the float (distances
	// are not negative, so the bit pattern grows with the value).
	inline constexpr uint32_t sort_key_depth_bits = 20;
	inline constexpr uint32_t sort_key_pipeline_bits = 20;
	inline constexpr uint32_t sort_key_material_bits = 22;

	inline uint32_t quantize_view_depth(float view_depth)
	{
		const float distance = view_depth > 0.0f ? view_depth : 0.0f; // also catches NaN
		return std::bit_cast<uint32_t>(distance) >> (31 - sort_key_depth_bits);
	}

	inline uint64_t make_sort_key(draw_pass pass, uint32_t pipeline, uint32_t material, float view_depth)
	{
		ASSERT_MSG(pipeline < (1u << sort_key_pipeline_bits), "pipeline {} does not fit the sort key", pipeline);
		ASSERT_MSG(material < (1u << sort_key_material_bits), "material {} does not fit the sort key", material);
		constexpr uint64_t depth_mask = (uint64_t{1} << sort_key_depth_bits) - 1;
		constexpr uint64_t pipeline_mask = (uint64_t{1} << sort_key_pipeline_bits) - 1;
		constexpr uint64_t material_mask = (uint64_t{1} << sort_key_material_bits) - 1;
		const uint64_t pass_bits = static_cast<uint64_t>(pass) << 62;
		const uint64_t depth = quantize_view_depth(view_depth) & depth_mask;
		const uint64_t pipe = pipeline & pipeline_mask;
		const uint64_t mat = material & material_mask;
		if (pass == draw_pass::transparent) {
			const uint64_t far_first = depth_mask - depth;
			return pass_bits | (far_first << 42) | (pipe << sort_key_material_bits) | mat;
		}
		return pass_bits | (pipe << 42) | (mat << sort_key_depth_bits) | depth;
	}

	// The quantized view depth a sort key was made with.
	inline uint32_t depth_of_sort_key(uint64_t key)
	{
		constexpr uint64_t depth_mask = (uint64_t{1} << sort_key_depth_bits) - 1;
		const bool transparent = (key >> 62) == static_cast<uint64_t>(draw_pass::transparent);
		return static_cast<uint32_t>(transparent ? depth_mask - ((key >> 42) & depth_mask) : key & depth_mask);
	}

	// draw_call_t::hierarchy_order: every node has this many places in a row, so what one node draws has an order of its own
	// (a mesh, a panel over it, then its text), whatever the materials. Draws of one place keep the packet's order.
	namespace hierarchy_place
	{
		inline constexpr uint32_t mesh = 0;
		inline constexpr uint32_t image = 1;
		inline constexpr uint32_t text = 2;
		// The rest is spare.
		inline constexpr uint32_t per_node = 4;
		// Of an entity outside the node tree, and while no pass sorts by the hierarchy: after the whole tree.
		inline constexpr uint32_t after_tree = ~uint32_t{ 0 };
	}

	// `variant` is the pipeline at extraction time: it orders the draws (sort_key) and nothing else. Passes take the
	// program from the instance (render_context::material), which may be compiled again after the draw was made.
	// POD: no tags, strings or pointers. Geometry and skin are ids into the tables of the packet that holds the
	// draw; the material is an id into the material_instance_cache.
	struct draw_call_t {
		uint64_t     sort_key      = 0;
		geometry_id  geometry;
		variant_id   variant;
		material_instance_id material;
		uint32_t     indices_count = 0;
		uint32_t     vx_begin      = 0;
		uint32_t     ind_begin     = 0;
		glm::mat4    transform     = glm::mat4{1.0f};

		// Skinned draws: the skin whose weights the shader reads, and where the skeleton's matrices start in the
		// packet's bone palette and how many there are.
		skin_id  skin;
		uint32_t bone_offset = 0;
		uint32_t bone_count  = 0;

		// Appended (#1473): a module's pass that reads draws sees every field before it where it was.
		object_params_id params;

		// Appended (#1623). What sort `hierarchy` orders by: the place of the draw's node in the walk of its world, times
		// hierarchy_place::per_node, plus the place of the draw in the node (hierarchy_place).
		uint32_t hierarchy_order = hierarchy_place::after_tree;
		// The entity's scn::spatial_layers that the camera draws (visible_layers): a pass draws the layers its
		// filter names. Layer 0 by default.
		uint32_t layers = 1u;
		per_draw_id per_draw;
	};
	static_assert(std::is_trivially_copyable_v<draw_call_t>, "a draw call is copied and sorted as plain data");
	static_assert(std::is_standard_layout_v<draw_call_t>);
	static_assert(std::is_trivially_destructible_v<draw_call_t>);

	// Orders draws by sort_key. Draws with equal keys keep their extraction order.
	inline void sort_draws(std::span<draw_call_t> draws)
	{
		std::stable_sort(draws.begin(), draws.end(),
			[](const draw_call_t& a, const draw_call_t& b) { return a.sort_key < b.sort_key; });
	}

	struct debug_line_t {
		glm::vec3 start;
		glm::vec3 end;
		glm::vec4 color = glm::vec4{1.0f, 1.0f, 0.0f, 1.0f};
	};

	// A letter of a debug label: a rectangle in pixels of the view beside the point it marks.
	struct debug_glyph_t {
		glm::vec3 at{0.0f};
		// {left, top, width, height} from the point, y down.
		glm::vec4 rect_px{0.0f};
		// {u0, v0, u1, v1} in the page.
		glm::vec4 uv_rect{0.0f};
		glm::vec4 color{1.0f};
		texture_id page;
		bool depth_test = false;
	};

	struct debug_draw_data_t {
		// Over everything.
		std::pmr::vector<debug_line_t> lines{ds::frame_allocator()};
		// Hidden by what is in front of them.
		std::pmr::vector<debug_line_t> depth_tested{ds::frame_allocator()};
		std::pmr::vector<debug_glyph_t> glyphs{ds::frame_allocator()};

		bool empty() const { return lines.empty() && depth_tested.empty() && glyphs.empty(); }
	};

	struct skybox_draw_t {
		variant_id variant;
		material_instance_id material;
		std::optional<glm::mat4> world;
	};

	// A picture laid over a view: what a `composite` pass with the source `overlays` draws (#1625).
	struct view_overlay
	{
		texture_id texture;
		// A higher one lies over a lower one; equal ones keep their order.
		std::int32_t z = 0;
		// {left, top, width, height} in pixels of the view, from its top left corner.
		glm::ivec4 rect_px{ 0 };
		// The part of the texture shown, as per_draw_params::uv_rect.
		glm::vec4 uv_rect = whole_uv_rect;
	};
	static_assert(std::is_trivially_copyable_v<view_overlay> && std::is_standard_layout_v<view_overlay>);

	// The light's matrices a shadow map is drawn with.
	struct shadow_view_t
	{
		glm::mat4 view{ 1.0f };
		glm::mat4 projection{ 1.0f };
		// Taken off the depth of what is lit before it is compared, in world units.
		float bias = 0.0f;
		// Which of the directional lights the map is of.
		std::uint32_t light = 0;

		// The projection for a map of `side` texels, moved so that the world's origin falls on a whole texel: the edges of
		// shadows do not crawl as the camera moves. Whoever draws the map and whoever reads it take the same.
		glm::mat4 projection_on(std::uint32_t side) const
		{
			glm::mat4 out = projection;
			if (side == 0) return out;
			const glm::vec4 origin = projection * view * glm::vec4{ 0.0f, 0.0f, 0.0f, 1.0f };
			const float half = 0.5f * static_cast<float>(side);
			const glm::vec2 texels = glm::vec2{ origin } * half;
			const glm::vec2 off = (glm::round(texels) - texels) / half;
			out[3][0] += off.x;
			out[3][1] += off.y;
			return out;
		}
	};

	struct render_packet_t {
		camera_render_data_t     camera;
		scene_lights_t           lights;
		std::pmr::vector<draw_call_t> opaque_draws{ds::frame_allocator()};
		std::pmr::vector<draw_call_t> transparent_draws{ds::frame_allocator()};
		std::optional<skybox_draw_t> skybox_material;
		debug_draw_data_t debug_draws;
		bone_palette_t bones;

		// Where the packet's elements start in the frame's object ring and bone buffer. Set by frame_upload_pass,
		// which puts the opaque draws first and the transparent ones after them.
		uint32_t object_base = 0;
		uint32_t bone_base = 0;

		// What the draws' ids mean in this packet. Frame temporary like the draws. (Materials are not here: their
		// ids name instances of the material_instance_cache.)
		std::pmr::vector<res::tag> geometries{ds::frame_allocator()};
		std::pmr::vector<res::tag> skins{ds::frame_allocator()};

		// The geometry of a draw of the packet's table. A frame_stream_geometry draw has none: ask for it first.
		const res::tag& geometry_of(const draw_call_t& draw) const
		{
			ASSERT_MSG(draw.geometry.index < geometries.size(), "geometry {} of a draw is not one of the packet's {}",
				draw.geometry.index, geometries.size());
			return draw.geometry.index < geometries.size() ? geometries[draw.geometry.index] : res::tag::null;
		}
		// The skin tag of a skinned draw; the null tag for a draw without one.
		const res::tag& skin_of(const draw_call_t& draw) const { return draw.skin.is_valid() ? skins[draw.skin.index] : res::tag::null; }

		uint32_t opaque_object(std::size_t draw) const { return object_base + static_cast<uint32_t>(draw); }
		uint32_t transparent_object(std::size_t draw) const { return object_base + static_cast<uint32_t>(opaque_draws.size() + draw); }

		// Appended (#1473): the material parameters of the draws that set some (draw_call_t::params).
		std::pmr::vector<rnd::object_params> params{ds::frame_allocator()};
		// What the draw's object sets of its material parameters; null for a draw without.
		const rnd::object_params* params_of(const draw_call_t& draw) const { return draw.params.is_valid() ? &params[draw.params.index] : nullptr; }

		// Appended (#1623): what the draws that set something of their own set (draw_call_t::per_draw).
		std::pmr::vector<per_draw_params> per_draw{ds::frame_allocator()};
		// Null for a draw without.
		const per_draw_params* per_draw_of(const draw_call_t& draw) const
		{
			return draw.per_draw.is_valid() ? &per_draw[draw.per_draw.index] : nullptr;
		}

		// Appended (#1625).
		std::pmr::vector<view_overlay> overlays{ds::frame_allocator()};
		// A camera of the host's own (scn::tool_camera), not of the game.
		bool editor_camera = false;
		// The window's camera of the lowest layer: what is laid out on the screen is laid out by its viewport.
		bool main_view = false;
		// It draws into the window in the game, into a texture here (scn::window_camera).
		bool window_camera = false;

		// Appended (#2038): set while a light of the world casts shadows; the draws of what casts them, seen by the camera
		// or not. Their objects follow the transparent ones.
		std::optional<shadow_view_t> shadow;
		std::pmr::vector<draw_call_t> shadow_draws{ds::frame_allocator()};
		uint32_t shadow_object(std::size_t draw) const
		{
			return object_base + static_cast<uint32_t>(opaque_draws.size() + transparent_draws.size() + draw);
		}

		// Appended (#2040): the draws of pass_filter_queue::additive; their objects follow the shadow ones.
		std::pmr::vector<draw_call_t> additive_draws{ds::frame_allocator()};
		uint32_t additive_object(std::size_t draw) const
		{
			return object_base + static_cast<uint32_t>(opaque_draws.size() + transparent_draws.size() + shadow_draws.size() + draw);
		}

		// Appended (#2042), set by the renderer: the pass being drawn reads linear colours.
		bool linear_color = false;
		// A linear view some of whose passes draw objects into the finished picture: their elements lie in the ring a second time,
		// with the colours of the screen. Where those of the other kind of pass start; object_base is of the pass being drawn.
		bool has_display_objects = false;
		uint32_t other_object_base = 0;
		// The picture of a linear view is read by linear views alone: `view.color` takes linear light, RGBA16F, and what
		// encodes copies (scn::detail::mark_linear_outputs).
		bool linear_output = false;
	};

	// Whether the packet is a layer of the window's picture, wherever the host has it drawn.
	inline bool is_window_view(const render_packet_t& packet)
	{
		return !packet.editor_camera && (packet.window_camera || targets_backbuffer(packet.camera.color_targets));
	}

	// In place, as sort_packets_by_priority.
	inline void sort_overlays_by_z(std::span<view_overlay> overlays)
	{
		for (auto it = overlays.begin(); it != overlays.end(); ++it) {
			const auto place = std::upper_bound(overlays.begin(), it, it->z,
				[](std::int32_t z, const view_overlay& overlay) { return z < overlay.z; });
			if (place != it) {
				std::rotate(place, it, it + 1);
			}
		}
	}

	// Puts the packets in render order: ascending render_priority, packets of one priority in the order they were
	// extracted in (stable). An insertion in place: std::stable_sort takes a buffer from the heap, and a frame has few cameras.
	inline void sort_packets_by_priority(std::span<render_packet_t> packets)
	{
		for (auto it = packets.begin(); it != packets.end(); ++it) {
			const auto place = std::upper_bound(packets.begin(), it, it->camera.render_priority,
				[](int priority, const render_packet_t& packet) { return priority < packet.camera.render_priority; });
			if (place != it) {
				std::rotate(place, it, it + 1);
			}
		}
	}

	// Calls visit(group) for each run of packets with one render_priority, lowest first. `packets` must be sorted
	// (sort_packets_by_priority).
	template<class Visit>
	void for_each_priority_group(std::span<render_packet_t> packets, Visit&& visit)
	{
		std::size_t first = 0;
		while (first < packets.size()) {
			const int priority = packets[first].camera.render_priority;
			std::size_t last = first + 1;
			while (last < packets.size() && packets[last].camera.render_priority == priority) {
				++last;
			}
			visit(packets.subspan(first, last - first));
			first = last;
		}
	}
}
