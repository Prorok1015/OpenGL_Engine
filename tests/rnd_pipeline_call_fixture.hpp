#pragma once
// Null-backend driver call sequence recorder for EPIC-85 (#1620): captures the frame-by-frame render pass sequence,
// pass names, target attachments, load/clear ops, render_area, fixed-function pipeline states, bound shader programs, draw
// calls and the set of textures bound during each pass, while ignoring the relative order of set-calls (uniform buffer updates,
// light uploads, bind group bindings).

#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include "rnd_null_driver.h"
#include "rnd_null_objects.h"
#include <snk/driver_null/rnd_null_swapchain.h>
#include <snk/driver_validation/rnd_validation_driver.h>
#include <snk/driver/rnd_bind_group.h>
#include <snk/driver/rnd_driver_interface.h>
#include <snk/driver/rnd_swapchain_interface.h>
#include <snk/driver/rnd_texture_backend.h>
#include <snk/render/rnd_material_desc.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/rnd_render_system.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_primitives.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iterator>
#include <fstream>
#include <format>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace test_util
{
	struct recorded_color_attachment
	{
		res::tag target;
		rnd::driver::texture_format format = rnd::driver::backbuffer_color_format;
		glm::ivec2 size{ 0 };
		rnd::driver::load_op load = rnd::driver::load_op::load;
		glm::vec4 clear_color{ 0.f };

		bool operator==(const recorded_color_attachment&) const = default;
	};

	struct recorded_depth_attachment
	{
		res::tag target;
		rnd::driver::texture_format format = rnd::driver::backbuffer_depth_format;
		glm::ivec2 size{ 0 };
		rnd::driver::load_op load = rnd::driver::load_op::load;
		float clear_depth = 1.f;

		bool operator==(const recorded_depth_attachment&) const = default;
	};

	struct recorded_shader_program
	{
		std::string vertex_title;
		std::string fragment_title;
		std::string geometry_title;
		// Preprocessor #define lines before the first #line directive, sorted without stage-specific macros.
		std::vector<std::string> defines;

		bool operator==(const recorded_shader_program&) const = default;
	};

	struct recorded_pipeline_state
	{
		rnd::driver::RENDER_MODE topology = rnd::driver::RENDER_MODE::TRIANGLE;
		rnd::driver::polygon_mode polygon = rnd::driver::polygon_mode::FILL;
		rnd::driver::depth_state depth;
		rnd::driver::face_culling_state cull;
		std::vector<rnd::driver::blend_state> blend;
		std::vector<std::optional<rnd::driver::texture_format>> color_formats;
		std::optional<rnd::driver::texture_format> depth_format;
		bool scissor_test = false;
		recorded_shader_program shader;

		bool operator==(const recorded_pipeline_state&) const = default;
	};

	struct recorded_geometry
	{
		std::uint32_t stride = 0;
		std::vector<rnd::driver::SHADER_DATA_TYPE> attributes;
		std::size_t vertex_bytes = 0;
		std::size_t index_bytes = 0;
		// What a small vertex array (a fullscreen quad) held at the draw; empty for a mesh. Not in the golden.
		std::vector<std::byte> small_vertices;

		bool operator==(const recorded_geometry&) const = default;
	};

	struct recorded_draw
	{
		glm::ivec4 viewport{ 0 };
		// Of a pipeline with scissor_test only.
		std::optional<glm::ivec4> scissor;
		recorded_pipeline_state pipeline;
		recorded_geometry geometry;
		unsigned int index_count = 0;
		unsigned int base_vertex = 0;
		unsigned int base_index = 0;

		bool operator==(const recorded_draw&) const = default;
	};

	struct recorded_pass
	{
		std::string name;
		bool backbuffer = false;
		glm::ivec4 render_area{ 0 };
		std::vector<recorded_color_attachment> colors;
		std::optional<recorded_depth_attachment> depth;
		std::vector<recorded_pipeline_state> bound_pipelines;
		std::vector<recorded_draw> draws;
		// Textures of the bind groups set during the pass, sorted and unique: the order of set-calls is not recorded.
		std::vector<std::string> bound_textures;
		// Of the light buffer when the pass begins. Not in the golden.
		int directional_lights = 0;
		int point_lights = 0;
		bool ended = false;

		bool operator==(const recorded_pass&) const = default;
	};

	struct recorded_mipmaps
	{
		rnd::driver::texture_handle texture;
		std::size_t passes_before = 0;

		bool operator==(const recorded_mipmaps&) const = default;
	};

	struct recorded_frame
	{
		std::vector<recorded_pass> passes;
		std::vector<recorded_mipmaps> mipmaps;

		bool operator==(const recorded_frame&) const = default;
	};

	namespace detail
	{
		inline recorded_shader_program extract_shader_program(const rnd::driver::shader_ref& ref)
		{
			recorded_shader_program out;
			const auto* sh = dynamic_cast<const rnd::driver::null::shader*>(ref.object);
			if (!sh) {
				return out;
			}
			for (const rnd::driver::shader_header& hdr : sh->headers()) {
				switch (hdr.type) {
				case rnd::driver::shader_header::shader_type::VERTEX:
					out.vertex_title = hdr.title;
					break;
				case rnd::driver::shader_header::shader_type::FRAGMENT:
					out.fragment_title = hdr.title;
					break;
				case rnd::driver::shader_header::shader_type::GEOMETRY:
					out.geometry_title = hdr.title;
					break;
				}

				// The injected defines are a block that `#line 1 <n>` opens and the next #line closes (#1425).
				bool in_define_block = false;
				std::size_t pos = 0;
				while (pos < hdr.body.size()) {
					const std::size_t nl = hdr.body.find('\n', pos);
					std::string_view line(hdr.body.data() + pos,
						nl == std::string::npos ? hdr.body.size() - pos : nl - pos);
					if (!line.empty() && line.back() == '\r') {
						line.remove_suffix(1);
					}
					pos = nl == std::string::npos ? hdr.body.size() : nl + 1;
					if (line.starts_with("#line ")) {
						if (in_define_block) {
							break;
						}
						in_define_block = true;
						continue;
					}
					constexpr std::string_view prefix = "#define ";
					if (line.starts_with(prefix)) {
						const std::string_view rest = line.substr(prefix.size());
						if (rest.starts_with("SNK_STAGE_") || rest.starts_with("MAX_LIGHT_COUNT")) {
							continue;
						}
						out.defines.emplace_back(rest);
					}
				}
			}
			std::ranges::sort(out.defines);
			const auto dup = std::ranges::unique(out.defines);
			out.defines.erase(dup.begin(), dup.end());
			return out;
		}

		inline recorded_geometry extract_geometry(const rnd::driver::vertex_array_interface* va)
		{
			recorded_geometry out;
			const auto* null_va = dynamic_cast<const rnd::driver::null::vertex_array*>(va);
			if (!null_va) {
				return out;
			}
			for (const auto& vb : null_va->vertex_buffers()) {
				if (!vb) {
					continue;
				}
				const auto& layout = vb->get_layout();
				out.stride += layout.get_stride();
				for (const auto& elem : layout) {
					out.attributes.push_back(elem.Type);
				}
				if (const auto* null_vb = dynamic_cast<const rnd::driver::null::buffer*>(vb.get())) {
					out.vertex_bytes += null_vb->size();
					if (null_vb->size() <= 128) {
						out.small_vertices.insert(out.small_vertices.end(), null_vb->bytes().begin(), null_vb->bytes().end());
					}
				}
			}
			if (const auto* null_ib = dynamic_cast<const rnd::driver::null::buffer*>(null_va->index_buffer().get())) {
				out.index_bytes = null_ib->size();
			}
			return out;
		}
	}

	// Decorator around rnd::driver::null::driver that records pass/pipeline/draw calls while forwarding all work.
	class call_recording_driver final : public rnd::driver::driver_interface, public rnd::driver::texture_object_access
	{
	public:
		using tag_resolver = std::function<res::tag(rnd::driver::texture_handle)>;

		explicit call_recording_driver(std::unique_ptr<rnd::driver::null::driver> inner)
			: m_inner(std::move(inner))
		{
		}

		void set_recording(bool enabled) { m_recording = enabled; }
		bool is_recording() const { return m_recording; }

		// Timer queries of a GPU on which a millisecond passes between two timestamps; none by default, as in the null driver.
		void set_timer_queries(bool on) { m_timer_queries = on; }
		std::size_t timer_queries_made() const { return m_timestamps.size(); }
		std::size_t timestamps_taken() const { return m_timestamps_taken; }

		bool supports_timer_queries() const override { return m_timer_queries; }
		uint32_t create_timer_query() override
		{
			m_timestamps.push_back(0);
			return static_cast<uint32_t>(m_timestamps.size() - 1);
		}
		void timestamp_query(uint32_t id) override { m_timestamps.at(id) = ++m_timestamps_taken * 1'000'000u; }
		bool is_query_ready(uint32_t id) const override { return m_timestamps.at(id) != 0; }
		uint64_t get_query_result_ns(uint32_t id) const override { return m_timestamps.at(id); }

		void set_tag_resolver(tag_resolver resolver) { m_resolve_tag = std::move(resolver); }

		// How strongly the sky is mirrored, at every write of the lights since clear_frames.
		const std::vector<float>& sky_reflections() const { return m_sky_reflections; }

		void clear_frames()
		{
			m_sky_reflections.clear();
			m_frames.clear();
			m_bound_state.reset();
		}

		const std::vector<recorded_frame>& frames() const { return m_frames; }
		rnd::driver::null::driver& inner() { return *m_inner; }
		const rnd::driver::null::driver& inner() const { return *m_inner; }

		void begin_frame() override
		{
			m_bound_state.reset();
			if (m_recording) {
				m_frames.emplace_back();
			}
			m_inner->begin_frame();
		}

		void begin_render_pass(const rnd::driver::render_pass_desc& desc) override
		{
			m_bound_state.reset();
			m_scissor.reset();
			if (m_recording) {
				if (m_frames.empty()) {
					m_frames.emplace_back();
				}
				recorded_pass pass;
				pass.name = desc.debug_name ? desc.debug_name : "";
				pass.backbuffer = desc.backbuffer;
				pass.render_area = desc.render_area;
				pass.directional_lights = m_directional_lights;
				pass.point_lights = m_point_lights;
				if (desc.backbuffer) {
					recorded_color_attachment color;
					color.format = rnd::driver::backbuffer_color_format;
					if (!desc.colors.empty()) {
						color.load = desc.colors[0].load;
						color.clear_color = desc.colors[0].clear_color;
					}
					pass.colors.push_back(std::move(color));

					recorded_depth_attachment depth;
					depth.format = rnd::driver::backbuffer_depth_format;
					if (desc.depth_stencil) {
						depth.load = desc.depth_stencil->load;
						depth.clear_depth = desc.depth_stencil->clear_depth;
					}
					pass.depth = std::move(depth);
				} else {
					for (const rnd::driver::attachment_desc& att : desc.colors) {
						recorded_color_attachment color;
						if (m_resolve_tag && att.texture) {
							color.target = m_resolve_tag(att.texture);
						}
						if (m_inner->is_alive(att.texture)) {
							const auto& hdr = m_inner->info(att.texture);
							color.format = hdr.data.format;
							color.size = { static_cast<int>(hdr.data.extent.width), static_cast<int>(hdr.data.extent.height) };
						}
						color.load = att.load;
						color.clear_color = att.clear_color;
						pass.colors.push_back(std::move(color));
					}
					if (desc.depth_stencil) {
						recorded_depth_attachment depth;
						const auto& att = *desc.depth_stencil;
						if (m_resolve_tag && att.texture) {
							depth.target = m_resolve_tag(att.texture);
						}
						if (m_inner->is_alive(att.texture)) {
							const auto& hdr = m_inner->info(att.texture);
							depth.format = hdr.data.format;
							depth.size = { static_cast<int>(hdr.data.extent.width), static_cast<int>(hdr.data.extent.height) };
						}
						depth.load = att.load;
						depth.clear_depth = att.clear_depth;
						pass.depth = std::move(depth);
					}
				}
				m_frames.back().passes.push_back(std::move(pass));
			}
			m_inner->begin_render_pass(desc);
		}

		void end_render_pass() override
		{
			m_bound_state.reset();
			if (m_recording && !m_frames.empty() && !m_frames.back().passes.empty()) {
				m_frames.back().passes.back().ended = true;
			}
			m_inner->end_render_pass();
		}

		void set_viewport(glm::ivec4 rect) override
		{
			m_viewport = rect;
			m_inner->set_viewport(rect);
		}

		void set_scissor(glm::ivec4 rect) override
		{
			m_scissor = rect;
			m_inner->set_scissor(rect);
		}

		void set_line_size(float size) override { m_inner->set_line_size(size); }

		void draw_indices(const std::unique_ptr<rnd::driver::vertex_array_interface>& vertices, unsigned int count, unsigned int offset = 0) override
		{
			record_draw(vertices.get(), count, 0u, offset);
			m_inner->draw_indices(vertices, count, offset);
			take_drawn_of(*m_inner);
		}

		void draw_indices(const rnd::driver::vertex_array_interface* va, unsigned int count, unsigned int base_vertex, unsigned int base_index) override
		{
			record_draw(va, count, base_vertex, base_index);
			m_inner->draw_indices(va, count, base_vertex, base_index);
			take_drawn_of(*m_inner);
		}

		std::unique_ptr<rnd::driver::shader_interface> create_shader(const std::vector<rnd::driver::shader_header>& headers,
			rnd::driver::shader_build_log* log = nullptr) override
		{
			return m_inner->create_shader(headers, log);
		}

		std::unique_ptr<rnd::driver::vertex_array_interface> create_vertex_array() override { return m_inner->create_vertex_array(); }
		std::unique_ptr<rnd::driver::buffer_interface> create_buffer() override { return m_inner->create_buffer(); }

		const rnd::driver::binding_table& bindings() const override { return m_inner->bindings(); }
		std::size_t uniform_offset_alignment() const override { return m_inner->uniform_offset_alignment(); }
		std::size_t storage_offset_alignment() const override { return m_inner->storage_offset_alignment(); }

		rnd::driver::buffer_handle create_buffer(const rnd::driver::buffer_desc& desc) override { return m_inner->create_buffer(desc); }
		void destroy_buffer(rnd::driver::buffer_handle buffer) override { m_inner->destroy_buffer(buffer); }
		void update_buffer(rnd::driver::buffer_handle buffer, std::size_t offset, std::span<const std::byte> data) override
		{
			if (offset == 0 && data.size() == sizeof(rnd::lights_params)) {
				std::memcpy(&m_directional_lights, data.data() + offsetof(rnd::lights_params, dir_light_count), sizeof(int));
				std::memcpy(&m_point_lights, data.data() + offsetof(rnd::lights_params, point_light_count), sizeof(int));
				glm::vec4 first_sky{ 0.f };
				std::memcpy(&first_sky, data.data() + offsetof(rnd::lights_params, sky), sizeof(first_sky));
				m_sky_reflections.push_back(first_sky.w);
			}
			m_inner->update_buffer(buffer, offset, data);
		}

		rnd::driver::bind_group_layout_handle create_bind_group_layout(const rnd::driver::bind_group_layout_desc& desc) override
		{
			return m_inner->create_bind_group_layout(desc);
		}

		rnd::driver::bind_group_handle create_bind_group(const rnd::driver::bind_group_desc& desc,
			rnd::driver::lifetime life = rnd::driver::lifetime::persistent) override
		{
			return m_inner->create_bind_group(desc, life);
		}

		void destroy_bind_group(rnd::driver::bind_group_handle group) override { m_inner->destroy_bind_group(group); }

		void set_bind_group(std::uint32_t set, rnd::driver::bind_group_handle group,
			std::span<const std::uint32_t> dynamic_offsets = {}) override
		{
			record_bound_textures(group);
			m_inner->set_bind_group(set, group, dynamic_offsets);
		}

		rnd::driver::pipeline_handle create_pipeline(const rnd::driver::pipeline_desc& desc) override { return m_inner->create_pipeline(desc); }
		void destroy_pipelines_of(const rnd::driver::shader_ref& shader) override { m_inner->destroy_pipelines_of(shader); }

		void bind_pipeline(rnd::driver::pipeline_handle pipeline) override
		{
			const rnd::driver::pipeline_desc& info = m_inner->pipeline_info(pipeline);
			recorded_pipeline_state state;
			state.topology = info.topology;
			state.polygon = info.polygon;
			state.depth = info.depth;
			state.cull = info.cull;
			state.blend.assign(info.blend.begin(), info.blend.end());
			state.color_formats.assign(info.color_formats.begin(), info.color_formats.end());
			state.depth_format = info.depth_format;
			state.scissor_test = info.scissor_test;
			state.shader = detail::extract_shader_program(info.shader);
			m_bound_state = state;
			if (m_recording && !m_frames.empty() && !m_frames.back().passes.empty()) {
				m_frames.back().passes.back().bound_pipelines.push_back(std::move(state));
			}
			m_inner->bind_pipeline(pipeline);
		}

		const rnd::driver::pipeline_desc& pipeline_info(rnd::driver::pipeline_handle pipeline) const override
		{
			return m_inner->pipeline_info(pipeline);
		}

		void invalidate_state_cache() override { m_inner->invalidate_state_cache(); }
		std::vector<std::byte> read_texture(rnd::driver::texture_handle texture, glm::ivec4 rect) override
		{
			return m_inner->read_texture(texture, rect);
		}

		rnd::driver::texture_handle create_texture(const rnd::driver::texture_header& header) override { return m_inner->create_texture(header); }
		void destroy(rnd::driver::texture_handle texture) override { m_inner->destroy(texture); }
		void update_texture(rnd::driver::texture_handle texture, const void* data, const rnd::driver::texture_region& region) override
		{
			m_inner->update_texture(texture, data, region);
		}

		void generate_mipmaps(rnd::driver::texture_handle texture) override
		{
			if (m_recording) {
				if (m_frames.empty()) m_frames.emplace_back();
				m_frames.back().mipmaps.push_back({ texture, m_frames.back().passes.size() });
			}
			m_inner->generate_mipmaps(texture);
		}

		std::uint64_t native_texture_name(rnd::driver::texture_handle texture) const override { return m_inner->native_texture_name(texture); }
		rnd::driver::texture_interface* texture_object(rnd::driver::texture_handle texture) const override { return m_inner->texture_object(texture); }
		const rnd::driver::texture_header& info(rnd::driver::texture_handle texture) const override { return m_inner->info(texture); }
		bool is_alive(rnd::driver::texture_handle texture) const override { return m_inner->is_alive(texture); }

	private:
		void record_bound_textures(rnd::driver::bind_group_handle group)
		{
			if (!m_recording || m_frames.empty() || m_frames.back().passes.empty() || m_frames.back().passes.back().ended) {
				return;
			}
			const rnd::driver::bind_group_desc* desc = m_inner->group_info(group);
			if (!desc) {
				return;
			}
			std::vector<std::string>& bound = m_frames.back().passes.back().bound_textures;
			for (const rnd::driver::binding_res& entry : desc->entries) {
				if (entry.type != rnd::driver::binding_type::texture || !entry.texture) {
					continue;
				}
				std::string key;
				if (m_resolve_tag) {
					if (const res::tag tag = m_resolve_tag(entry.texture); tag.is_valid()) {
						key = std::string{ tag.view() };
					}
				}
				// Not a texture-manager texture: its format and size, since a handle number would not survive a change of creation order.
				if (key.empty() && m_inner->is_alive(entry.texture)) {
					const auto& hdr = m_inner->info(entry.texture);
					key = std::format("<format={} size={}x{}>", static_cast<long long>(hdr.data.format), hdr.data.extent.width, hdr.data.extent.height);
				}
				if (key.empty()) {
					key = "<dead>";
				}
				const auto pos = std::ranges::lower_bound(bound, key);
				if (pos == bound.end() || *pos != key) {
					bound.insert(pos, std::move(key));
				}
			}
		}

		void record_draw(const rnd::driver::vertex_array_interface* va, unsigned int count, unsigned int base_vertex, unsigned int base_index)
		{
			if (!m_recording || m_frames.empty() || m_frames.back().passes.empty()) {
				return;
			}
			recorded_draw draw;
			draw.viewport = m_viewport;
			if (m_bound_state) {
				draw.pipeline = *m_bound_state;
				if (m_bound_state->scissor_test) {
					draw.scissor = m_scissor;
				}
			}
			draw.geometry = detail::extract_geometry(va);
			draw.index_count = count;
			draw.base_vertex = base_vertex;
			draw.base_index = base_index;
			m_frames.back().passes.back().draws.push_back(std::move(draw));
		}

		std::unique_ptr<rnd::driver::null::driver> m_inner;
		bool m_recording = false;
		bool m_timer_queries = false;
		std::vector<std::uint64_t> m_timestamps;
		std::uint64_t m_timestamps_taken = 0;
		tag_resolver m_resolve_tag;
		int m_directional_lights = 0;
		int m_point_lights = 0;
		std::vector<float> m_sky_reflections;
		glm::ivec4 m_viewport{ 0 };
		std::optional<glm::ivec4> m_scissor;
		std::optional<recorded_pipeline_state> m_bound_state;
		std::vector<recorded_frame> m_frames;
	};

	class call_recording_swapchain final : public rnd::driver::swapchain_interface
	{
	public:
		explicit call_recording_swapchain(call_recording_driver** out_driver)
			: m_out_driver(out_driver)
		{
		}

		std::unique_ptr<rnd::driver::driver_interface> create_driver() override
		{
			auto inner = std::unique_ptr<rnd::driver::null::driver>(
				static_cast<rnd::driver::null::driver*>(m_null_swapchain.create_driver().release()));
			auto rec = std::make_unique<call_recording_driver>(std::move(inner));
			if (m_out_driver) {
				*m_out_driver = rec.get();
			}
			return rec;
		}

		void present() override { m_null_swapchain.present(); }
		void set_vsync(bool enabled) override { m_null_swapchain.set_vsync(enabled); }

	private:
		rnd::driver::null::swapchain m_null_swapchain;
		call_recording_driver** m_out_driver = nullptr;
	};

	namespace detail
	{
		struct recorder_holder
		{
			call_recording_driver* recorder = nullptr;
		};
	}

	// Builds worlds by hand for a frame on the null backend: cameras, meshes with their materials, a sky, skeleton lines.
	struct render_scene_fixture : public null_engine_fixture
	{
		using null_engine_fixture::null_engine_fixture;

		scn::world_context& add_world(std::string_view name)
		{
			return storage.require<scn::context_manager>().create_context("level", name, scn::context_kind::level);
		}

		static scn::camera_component& add_camera(scn::world_context& world, int layer, glm::ivec4 viewport,
			const res::tag& color_target = {}, scn::camera_clear clear = scn::camera_clear::all)
		{
			auto& reg = world.state();
			const entt::entity e = reg.create();
			reg.emplace<scn::local_transform>(e);
			reg.emplace<scn::world_transform>(e);
			auto& cam = reg.emplace<scn::camera_component>(e);
			cam.layer = layer;
			cam.clear = clear;
			cam.m_viewport = scn::viewport{ viewport };
			if (color_target.is_valid()) {
				cam.color_targets.push_back(color_target);
			}
			return cam;
		}

		res::res_handle<scn::material_desc> make_material(std::string_view name, scn::pass_queue queue, std::string_view shader_path)
		{
			auto& rs = storage.require<res::resource_system>();
			const res::tag tag{ res::tag::memory, std::string{ "fixture_materials/" } + std::string{ name } + ".desc" };
			scn::material_desc mat;
			mat.queue = queue;
			mat.shader = rs.require<rnd::shader_desc>(res::tag::make(shader_path));
			rs.pin_resource(tag, std::move(mat));
			return rs.require<scn::material_desc>(tag);
		}

		static entt::entity add_mesh(scn::world_context& world, std::string_view name, const res::tag& geom_tag,
			std::size_t vx_count, std::size_t ind_count, res::res_handle<scn::material_desc> material,
			const glm::vec3& pos = { 0.f, 0.f, -5.f }, std::size_t vx_begin = 0, std::size_t ind_begin = 0)
		{
			auto& reg = world.state();
			const entt::entity e = reg.create();
			glm::mat4 tr{ 1.0f };
			tr[3] = glm::vec4(pos, 1.0f);
			reg.emplace<scn::name_component>(e, scn::name_component{ std::string{ name } });
			reg.emplace<scn::local_transform>(e, scn::local_transform{ tr });
			reg.emplace<scn::world_transform>(e, scn::world_transform{ tr });
			reg.emplace<scn::renderable>(e);
			reg.emplace<scn::geometry_component>(e, scn::geometry_component{ geom_tag });
			reg.emplace<scn::mesh_component>(e, scn::mesh_component{
				scn::mesh_view{ vx_begin, vx_begin + vx_count, ind_begin, ind_begin + ind_count } });
			reg.emplace<scn::material_desc_component>(e, scn::material_desc_component{ std::move(material), true });
			return e;
		}

		entt::entity add_skybox(scn::world_context& world)
		{
			auto& rs = storage.require<res::resource_system>();
			auto& reg = world.state();
			const entt::entity e = reg.create();
			reg.emplace<scn::local_transform>(e);
			reg.emplace<scn::world_transform>(e);
			reg.emplace<scn::renderable>(e);
			reg.emplace<scn::sky_component>(e);
			reg.emplace<scn::material_desc_component>(e,
				scn::material_desc_component{ rs.require<scn::material_desc>(res::tag::make("skybox/sky_material.desc")), true });
			return e;
		}

		static void add_skeleton_debug_line(scn::world_context& world, const glm::vec3& from, const glm::vec3& to)
		{
			auto& reg = world.state();
			const entt::entity skel = reg.create();
			scn::skeleton_component skel_comp;
			skel_comp.bone_count = 1;
			skel_comp.show_skeleton = true;
			reg.emplace<scn::skeleton_component>(skel, skel_comp);

			const entt::entity root = reg.create();
			glm::mat4 root_tr{ 1.0f };
			root_tr[3] = glm::vec4(from, 1.0f);
			reg.emplace<scn::local_transform>(root, scn::local_transform{ root_tr });
			reg.emplace<scn::world_transform>(root, scn::world_transform{ root_tr });

			const entt::entity bone = reg.create();
			glm::mat4 bone_tr{ 1.0f };
			bone_tr[3] = glm::vec4(to, 1.0f);
			reg.emplace<scn::local_transform>(bone, scn::local_transform{ bone_tr });
			reg.emplace<scn::world_transform>(bone, scn::world_transform{ bone_tr });
			reg.emplace<scn::parent_component>(bone, scn::parent_component{ root });
			reg.emplace<scn::bone_component>(bone, scn::bone_component{ glm::mat4{ 1.0f }, 0 });
		}
	};

	// Engine frame fixture with RHI validation enabled and call_recording_driver capturing every pass, pipeline and draw.
	struct pipeline_call_fixture : private detail::recorder_holder, public render_scene_fixture
	{
		explicit pipeline_call_fixture(const std::function<void(res::resource_system&)>& before_render = {})
			: render_scene_fixture(true, before_render, [this]() -> std::unique_ptr<rnd::driver::swapchain_interface> {
				return std::make_unique<call_recording_swapchain>(&this->recorder);
			})
		{
			BOOST_REQUIRE(recorder != nullptr);
			recorder->set_tag_resolver([this](rnd::driver::texture_handle inner_handle) -> res::tag {
				auto* vd = validating_driver();
				if (!vd) {
					return {};
				}
				const auto& textures = storage.require<rnd::render_system>().get_texture_manager();
				const std::size_t filled = textures.stats().filled;
				for (const rnd::texture_memory_entry& entry : textures.largest(filled + 8)) {
					const rnd::texture_id id = textures.id_of(entry.tag);
					const rnd::driver::texture_handle outer = textures.binding(id).handle;
					if (outer && vd->inner_handle(outer) == inner_handle) {
						return entry.tag;
					}
				}
				return {};
			});
		}

		call_recording_driver& call_recorder() { return *recorder; }
		const call_recording_driver& call_recorder() const { return *recorder; }

		rnd::driver::null::driver& null_driver() { return recorder->inner(); }

		// Runs `warmup` frames without recording (so async geometry/material/skybox loads settle), then records 1 frame.
		recorded_frame capture_frame(int warmup = 2)
		{
			recorder->set_recording(false);
			recorder->clear_frames();
			test_util::pump(tasks);
			if (warmup > 0) {
				BOOST_REQUIRE_EQUAL(run_frames(warmup), warmup);
			}
			recorder->clear_frames();
			recorder->set_recording(true);
			BOOST_REQUIRE_EQUAL(run_frames(1), 1);
			recorder->set_recording(false);
			BOOST_REQUIRE_EQUAL(validating_driver()->state().total(), 0u);
			BOOST_REQUIRE_EQUAL(recorder->frames().size(), 1u);
			return recorder->frames().front();
		}
	};

	// The pipeline target ("depth", "accum", "reveal") a texture of rnd::target_pool was made for, from its tag
	// "memory://__pool_<n>_<target>"; empty for any other tag.
	inline std::string_view logical_target(std::string_view tag)
	{
		constexpr std::string_view prefix = "memory://__pool_";
		if (!tag.starts_with(prefix)) {
			return {};
		}
		const std::size_t name = tag.find('_', prefix.size());
		return name == std::string_view::npos ? std::string_view{} : tag.substr(name + 1);
	}

	// How a golden names the textures of one frame: a temporary target as `<depth#0>`, `<depth#1>`, numbered in the order the
	// frame uses them, so the golden shows which passes share a target and not where the renderer keeps it (#1621).
	class golden_names
	{
	public:
		std::string of(std::string_view tag)
		{
			const std::string_view target = logical_target(tag);
			if (target.empty()) {
				return std::string{ tag };
			}
			std::vector<std::string>& used = m_used[std::string{ target }];
			auto found = std::ranges::find(used, tag);
			if (found == used.end()) {
				used.emplace_back(tag);
				found = used.end() - 1;
			}
			return std::format("<{}#{}>", target, found - used.begin());
		}

	private:
		std::map<std::string, std::vector<std::string>, std::less<>> m_used;
	};

	// The golden of a recorded frame (#1620): one stable line per pass, its bound textures, pipeline and draw (not the pass's
	// debug name: the golden compares the frame, not its labels); enums as their numbers, floats
	// in their shortest round-trip form. The new pipeline path must record the same text (EPIC-85 section 7).
	inline std::string to_text(const recorded_frame& frame)
	{
		std::string out;
		golden_names names;
		const auto n = [](auto value) { return static_cast<long long>(value); };
		const auto program = [&](const recorded_shader_program& shader) {
			std::string text = std::format("vs='{}' fs='{}' gs='{}' defines=[", shader.vertex_title, shader.fragment_title, shader.geometry_title);
			for (const std::string& define : shader.defines) text += define + ";";
			return text + "]";
		};
		const auto pipeline = [&](const recorded_pipeline_state& state) {
			std::string text = std::format("topology={} polygon={} depth={}/{}/{} cull={}/{} blend=[", n(state.topology), n(state.polygon),
				state.depth.enabled, state.depth.write_mask, n(state.depth.test_func), state.cull.enabled, n(state.cull.cull_mode));
			for (const rnd::driver::blend_state& blend : state.blend) {
				text += std::format("{}:{}:{}:{};", blend.enabled, n(blend.src_factor), n(blend.dst_factor), n(blend.blend_eq));
			}
			text += "] colors=[";
			for (const auto& format : state.color_formats) text += format ? std::format("{};", n(*format)) : std::string{ "-;" };
			text += std::format("] depth_format={} ", state.depth_format ? std::to_string(n(*state.depth_format)) : std::string{ "-" });
			// Only when on, so the goldens without it stay as they are.
			if (state.scissor_test) text += "scissor_test ";
			return text + program(state.shader);
		};
		for (std::size_t index = 0; index < frame.passes.size(); ++index) {
			const recorded_pass& pass = frame.passes[index];
			out += std::format("pass {} backbuffer={} area={},{},{},{} ended={}\n", index, pass.backbuffer, pass.render_area.x,
				pass.render_area.y, pass.render_area.z, pass.render_area.w, pass.ended);
			out += "  textures [";
			std::vector<std::string> textures;
			for (const std::string& texture : pass.bound_textures) textures.push_back(names.of(texture));
			std::ranges::sort(textures);
			for (const std::string& texture : textures) out += "'" + texture + "';";
			out += "]\n";
			for (const recorded_color_attachment& color : pass.colors) {
				out += std::format("  color '{}' format={} size={}x{} load={} clear={},{},{},{}\n", names.of(color.target.view()), n(color.format),
					color.size.x, color.size.y, n(color.load), color.clear_color.x, color.clear_color.y, color.clear_color.z, color.clear_color.w);
			}
			if (pass.depth) {
				out += std::format("  depth '{}' format={} size={}x{} load={} clear={}\n", names.of(pass.depth->target.view()), n(pass.depth->format),
					pass.depth->size.x, pass.depth->size.y, n(pass.depth->load), pass.depth->clear_depth);
			}
			for (const recorded_pipeline_state& bound : pass.bound_pipelines) {
				out += "  bind " + pipeline(bound) + "\n";
			}
			for (const recorded_draw& draw : pass.draws) {
				std::string attributes;
				for (const auto attribute : draw.geometry.attributes) attributes += std::format("{};", n(attribute));
				out += std::format("  draw viewport={},{},{},{} count={} base_vertex={} base_index={} geometry={}/[{}]/{}/{} {}\n",
					draw.viewport.x, draw.viewport.y, draw.viewport.z, draw.viewport.w, draw.index_count, draw.base_vertex, draw.base_index,
					draw.geometry.stride, attributes, draw.geometry.vertex_bytes, draw.geometry.index_bytes, pipeline(draw.pipeline));
				if (draw.scissor) {
					const glm::ivec4& rect = *draw.scissor;
					out += std::format("    scissor={},{},{},{}\n", rect.x, rect.y, rect.z, rect.w);
				}
			}
		}
		return out;
	}

	// Compares `frame` with tests/data/pipeline_golden/<name>.txt. A golden that is missing or differs is written to
	// generated_pipeline_golden/ next to the test binary: the Linux Clang job of CI uploads that folder as an artifact, and
	// its files go into tests/data/pipeline_golden unchanged (only step 2 of EPIC-85 may change one, in a commit of its own).
	inline void check_golden(const recorded_frame& frame, const std::string& name)
	{
		namespace fs = std::filesystem;
		const std::string found = to_text(frame);
		const fs::path committed = fs::path(SNK_REPO_ROOT_DIR) / "tests" / "data" / "pipeline_golden" / (name + ".txt");
		std::ifstream in(committed, std::ios::binary);
		const bool present = in.is_open();
		std::string expected{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
		std::erase(expected, '\r');
		if (present && expected == found) {
			return;
		}
		const fs::path generated = fs::path("generated_pipeline_golden") / (name + ".txt");
		fs::create_directories(generated.parent_path());
		std::ofstream(generated, std::ios::binary) << found;
		BOOST_ERROR("tests/data/pipeline_golden/" + name + ".txt: " + (present ? "the frame differs" : "no golden")
			+ " (the recorded frame is in the generated_pipeline_golden artifact)\n" + found);
	}
}
