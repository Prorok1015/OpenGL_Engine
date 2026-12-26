#pragma once
#include <string>
#include <vector>
#include <memory>
#include <glm/glm.hpp>
#include <unordered_map>
#include <snk/driver/rnd_bind_group.h>
#include <snk/driver/rnd_pipeline.h>
#include <snk/driver/rnd_render_mode.h>
#include <snk/driver/rnd_render_pass.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace rnd::driver
{
	struct texture_header;
	class shader_interface;
	class texture_interface;
	class swapchain_interface;
	class vertex_array_interface;
	class buffer_interface;

	// A code pass of a module is given the driver (rnd::pass_instance::execute, #1627): raised with any
	// change of its bases or virtual functions (check_vtable_pins.py).
	inline constexpr std::uint32_t driver_interface_abi_revision = 3;

	// A box of a texture to write to: texels {x, y, z} .. +{width, height, depth} of one mip level, layer and cube face.
	struct texture_region
	{
		std::uint32_t x = 0;
		std::uint32_t y = 0;
		std::uint32_t z = 0;
		std::uint32_t width = 1;
		std::uint32_t height = 1;
		std::uint32_t depth = 1;
		std::uint32_t level = 0;
		std::uint32_t layer = 0;
		std::uint32_t face = 0;
	};

	struct shader_header
	{
		enum class shader_type { VERTEX, FRAGMENT, GEOMETRY };
		std::string title;
		std::string body;
		shader_type type;
	};

	// What the compiler and the linker said about a program that did not build, as the backend prints it.
	struct shader_stage_log
	{
		// The index of the stage in the headers given to create_shader.
		std::size_t stage = 0;
		std::string text;
	};

	struct shader_build_log
	{
		// One entry per stage that did not compile.
		std::vector<shader_stage_log> stages;
		// The link log; empty when a stage did not compile (the program is not linked then).
		std::string link;

		bool empty() const noexcept { return stages.empty() && link.empty(); }
	};

	struct draw_totals
	{
		std::uint64_t draws = 0;
		// Of the draws with a triangle topology.
		std::uint64_t triangles = 0;
	};

	class driver_interface
	{
	public:
		virtual ~driver_interface() {}

		// A pass binds its attachments, applies the load ops and ends with end_render_pass. Passes do not nest.
		virtual void begin_render_pass(const render_pass_desc& desc) = 0;
		virtual void end_render_pass() = 0;

		virtual void set_viewport(glm::ivec4 rect) = 0;
		// Clips the draws of pipelines with scissor_test to {left, bottom, width, height}: pixels of the target, the
		// origin at its bottom left, as set_viewport has it. Nothing is flipped here: who has rectangles from the top
		// down converts them. An empty rectangle draws nothing. Inside a render pass and until it ends: a pass
		// starts without a rectangle, and a draw of such a pipeline needs one.
		virtual void set_scissor(glm::ivec4 rect) = 0;
		virtual void set_line_size(float size) = 0;
		// Draws go through the bound pipeline: its program, fixed-function state and topology.
		virtual void draw_indices(const std::unique_ptr<vertex_array_interface>& vertices, unsigned int count, unsigned int offset = 0) = 0;
		virtual void draw_indices(const vertex_array_interface* va, unsigned int count, unsigned int base_vertex, unsigned int base_index) = 0;


		// Null when the program does not build; `log`, when given, then receives why (left as it is on success).
		virtual std::unique_ptr<shader_interface> create_shader(const std::vector<shader_header>& headers, shader_build_log* log = nullptr) = 0;
		virtual std::unique_ptr<vertex_array_interface> create_vertex_array() = 0;
		virtual std::unique_ptr<buffer_interface> create_buffer() = 0;

		// A frame is what lies between two begin_frame calls: per_frame buffers rotate to their next copy and
		// the transient bind groups of the frame before are gone. The renderer calls it once, before its passes.
		virtual void begin_frame() = 0;

		// The binding numbers the backend gives (set, slot, type). The shader preprocessor and the validation use it.
		virtual const binding_table& bindings() const = 0;
		// Alignment the API demands of the offset of a uniform buffer range: dynamic offsets and the stride of
		// per-draw data have to be multiples of it.
		virtual std::size_t uniform_offset_alignment() const = 0;
		// The same for the offset of a storage buffer range. Every `offset` of a bind group entry is a multiple of
		// the alignment of its buffer type.
		virtual std::size_t storage_offset_alignment() const = 0;

		// GPU buffers by handle (uniform and storage buffers; vertex and index data still go through create_buffer()).
		virtual buffer_handle create_buffer(const buffer_desc& desc) = 0;
		virtual void destroy_buffer(buffer_handle buffer) = 0;
		// Writes `data` at `offset`. A per_frame buffer takes the write into the copy of the current frame.
		virtual void update_buffer(buffer_handle buffer, std::size_t offset, std::span<const std::byte> data) = 0;

		// The same entries always give the same layout handle.
		virtual bind_group_layout_handle create_bind_group_layout(const bind_group_layout_desc& desc) = 0;
		// A persistent group lives until destroy_bind_group; a transient one until the next begin_frame, and is
		// not destroyed by the caller. Buffers and textures a group names must outlive its use.
		virtual bind_group_handle create_bind_group(const bind_group_desc& desc, lifetime life = lifetime::persistent) = 0;
		virtual void destroy_bind_group(bind_group_handle group) = 0;
		// Makes `group` the one the draws that follow see at `set`, inside a render pass. `dynamic_offsets` has
		// one entry per dynamic binding of the group's layout, each a multiple of uniform_offset_alignment().
		// Bindings do not survive the render pass.
		virtual void set_bind_group(std::uint32_t set, bind_group_handle group, std::span<const std::uint32_t> dynamic_offsets = {}) = 0;

		// The same description always gives the same handle. The pipeline is immutable and lives until the driver is
		// gone or destroy_pipelines_of drops it.
		virtual pipeline_handle create_pipeline(const pipeline_desc& desc) = 0;
		// Drops every pipeline made for `shader`; their handles name nothing afterwards. Call it before the shader
		// is deleted, outside a render pass: a pipeline keeps the address of its shader, which a later one may be given.
		virtual void destroy_pipelines_of(const shader_ref& shader) = 0;
		// Makes the pipeline current for the draws that follow, inside a render pass whose formats it declares.
		// The state of a previous pipeline is not inherited: everything a draw depends on is in the pipeline.
		virtual void bind_pipeline(pipeline_handle pipeline) = 0;
		// The description a pipeline was created from; an empty one for a handle that names no pipeline.
		virtual const pipeline_desc& pipeline_info(pipeline_handle pipeline) const = 0;
		// Forget what the driver believes the API state is, after foreign code (ImGui) touched it.
		virtual void invalidate_state_cache() = 0;

		// Copies `rect` = {x, y, width, height} of mip 0 of a 2D color texture to the CPU as RGBA8, row after row
		// starting with the texture's row 0 (the bottom row in GL's orientation), 4 bytes a pixel. Waits for the GPU
		// to finish the writes to the texture. Empty when the texture cannot be read back (can_read_back) or `rect`
		// is not inside it (read_rect_inside).
		virtual std::vector<std::byte> read_texture(texture_handle texture, glm::ivec4 rect) = 0;

		// Textures belong to the driver and are named by texture_handle (render passes, bind groups, read_texture).
		// The driver frees every texture that is still alive when it is destroyed.
		virtual texture_handle create_texture(const texture_header& header) = 0;
		// The handle goes stale at once; the GPU object may be freed later (a backend defers it while the GPU can
		// still use it, GL frees at once). A stale or null handle is reported by the validation layer, ignored otherwise.
		virtual void destroy(texture_handle texture) = 0;
		// Writes `data` (texels in the format of the texture, row after row) into `region`. A handle that names no
		// live texture is reported by the validation layer and ignored.
		virtual void update_texture(texture_handle texture, const void* data, const texture_region& region) = 0;
		// Fills the levels below level 0 of the texture from level 0, between render passes; nothing to do for a texture of one
		// level. A handle that names no live texture is reported by the validation layer and ignored.
		virtual void generate_mipmaps(texture_handle texture) = 0;
		// The name the backend's API calls the texture by (the GL texture name), for code that talks to that API
		// itself: the ImGui renderer. 0 for a handle that names no live texture. The name is not an identity: it is
		// only good while the texture lives.
		virtual std::uint64_t native_texture_name(texture_handle texture) const = 0;
		// The description of a texture; an empty one for a handle that names no live texture.
		virtual const texture_header& info(texture_handle texture) const = 0;
		// Whether the handle names a live texture of this driver.
		virtual bool is_alive(texture_handle texture) const = 0;

		// GPU timer queries for profiling
		virtual bool supports_timer_queries() const { return false; }
		virtual uint32_t create_timer_query() { return 0; }
		virtual void destroy_timer_query(uint32_t /*id*/) {}
		virtual void timestamp_query(uint32_t /*id*/) {}
		virtual bool is_query_ready(uint32_t /*id*/) const { return false; }
		virtual uint64_t get_query_result_ns(uint32_t /*id*/) const { return 0; }

		// What was drawn since the driver was made, by any caller. Not virtual: each backend counts its draws with count_draw_of.
		const draw_totals& drawn() const noexcept { return m_drawn; }

	protected:
		void count_draw_of(RENDER_MODE topology, unsigned int indices) noexcept
		{
			++m_drawn.draws;
			if (topology == RENDER_MODE::TRIANGLE) {
				m_drawn.triangles += indices / 3;
			} else if (topology == RENDER_MODE::TRIANGLE_STRIP && indices > 2) {
				m_drawn.triangles += indices - 2;
			}
		}
		// For a driver that wraps another one.
		void take_drawn_of(const driver_interface& inner) noexcept { m_drawn = inner.m_drawn; }

	private:
		draw_totals m_drawn;
	};

	// Fills the formats of `desc` with the ones `pass` renders to.
	inline void set_target_formats(const driver_interface& drv, pipeline_desc& desc, const render_pass_desc& pass)
	{
		desc.color_formats.clear();
		desc.depth_format.reset();
		if (pass.backbuffer) {
			desc.color_formats.push_back(backbuffer_color_format);
			desc.depth_format = backbuffer_depth_format;
			return;
		}
		for (const attachment_desc& color : pass.colors) {
			desc.color_formats.push_back(drv.is_alive(color.texture) ? std::optional<texture_format>{ drv.info(color.texture).data.format } : std::nullopt);
		}
		if (pass.depth_stencil && drv.is_alive(pass.depth_stencil->texture)) {
			desc.depth_format = drv.info(pass.depth_stencil->texture).data.format;
		}
	}
}