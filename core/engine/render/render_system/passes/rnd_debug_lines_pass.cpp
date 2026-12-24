#include "rnd_pipeline_primitives.h"
#include <snk/render/rnd_pass_desc.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/rnd_render_context.h>
#include <snk/driver/rnd_buffer_interface.h>
#include <snk/driver/rnd_buffer_layout.h>
#include <snk/driver/rnd_shader_interface.h>
#include <snk/driver/rnd_vertex_array_interface.h>
#include "rnd_pass_pipelines.h"
#include <snk/common/eng_profiler.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/mem_allocator.h>
#include <snk/desc/desc_system.h>
#include <snk/resource/res_system.h>

#include <boost/json.hpp>

#include <cstdint>
#include <memory_resource>
#include <vector>

namespace
{
	struct debug_vertex_t
	{
		glm::vec3 position;
		glm::vec4 color;
	};

	struct debug_text_vertex_t
	{
		glm::vec3 position;
		glm::vec2 uv;
		glm::vec4 color;
	};

	constexpr std::uint32_t k_page_slot = 0;

	rnd::shader_config::shader_program_data debug_text_program(const res::resource_system& resources)
	{
		return rnd::shader_config::shader_program_data::build()
			.set_vertex_shader(resources.engine_file("shaders/debug_text.vert"))
			.set_fragment_shader(resources.engine_file("shaders/debug_text.frag"));
	}

	void write(rnd::driver::buffer_interface& buffer, std::size_t& capacity, const void* data, std::size_t bytes)
	{
		if (bytes > capacity) {
			capacity = bytes * 2;
			buffer.reserve(capacity);
		}
		buffer.set_data(data, bytes, rnd::driver::BUFFER_BINDING::DYNAMIC);
	}

	// The code pass of the debug lines (EPIC-85 section 4): its geometry is the view's own list, not a draw queue.
	rnd::shader_config::shader_program_data debug_line_program(const res::resource_system& resources)
	{
		return rnd::shader_config::shader_program_data::build()
			.set_vertex_shader(resources.engine_file("shaders/debug_line.vert"))
			.set_fragment_shader(resources.engine_file("shaders/debug_line.frag"));
	}

	class debug_lines_pass final : public rnd::pass_instance
	{
	public:
		debug_lines_pass(const rnd::pass_desc& desc, res::resource_system& resources) : m_resources(resources)
		{
			m_state.depth.enabled = false;
			m_state.depth.write_mask = false;
			if (desc.state && desc.state->depth) m_state.depth = desc.state->depth->to_driver();
			m_state.topology = rnd::driver::RENDER_MODE::LINE;
		}

		void execute(rnd::view_context& view, rnd::driver::driver_interface& drv) override
		{
			PROFILE_SCOPE("Pass.Debug");
			const rnd::render_packet_t& packet = view.packet();
			const rnd::debug_draw_data_t& debug = packet.debug_draws;
			if (debug.empty()) return;

			ensure_resources(drv);

			rnd::driver::render_pass_desc pass;
			if (!view.attachments(pass)) return;
			drv.begin_render_pass(pass);
			drv.set_viewport(view.render_area());
			if (m_shader) draw_lines(view, drv, pass);
			draw_texts(view, drv, pass);
			drv.end_render_pass();
		}

	private:
		void draw_lines(rnd::view_context& view, rnd::driver::driver_interface& drv, const rnd::driver::render_pass_desc& pass)
		{
			const rnd::render_packet_t& packet = view.packet();
			const rnd::debug_draw_data_t& debug = packet.debug_draws;
			if (debug.lines.empty() && debug.depth_tested.empty()) return;

			rnd::render_context& context = view.renderer();
			rnd::driver::pipeline_desc state = m_state;
			rnd::driver::set_target_formats(drv, state, pass);
			state.set_layouts = context.layouts().frame_only();

			rnd::global_params params;
			params.view = packet.camera.view_matrix;
			params.projection = packet.camera.projection_matrix;
			params.view_position = glm::vec4(packet.camera.view_position, 1.0f);
			params.time = packet.camera.time;
			context.write_view(params);
			context.bind_frame();

			std::pmr::vector<debug_vertex_t> vertices(ds::frame_allocator());
			vertices.reserve((debug.depth_tested.size() + debug.lines.size()) * 2);
			std::pmr::vector<std::uint32_t> indices(ds::frame_allocator());
			indices.reserve(vertices.capacity());
			for (const auto* lines : { &debug.depth_tested, &debug.lines }) {
				for (const rnd::debug_line_t& line : *lines) {
					const auto base = static_cast<std::uint32_t>(vertices.size());
					vertices.push_back({ line.start, line.color });
					vertices.push_back({ line.end, line.color });
					indices.push_back(base);
					indices.push_back(base + 1);
				}
			}

			write(*m_vertex_buffer, m_vb_capacity, vertices.data(), vertices.size() * sizeof(debug_vertex_t));
			write(*m_index_buffer, m_ib_capacity, indices.data(), indices.size() * sizeof(std::uint32_t));

			const auto tested = static_cast<unsigned int>(debug.depth_tested.size() * 2);
			const auto over = static_cast<unsigned int>(debug.lines.size() * 2);
			rnd::driver::pipeline_desc tested_state = state;
			tested_state.depth = { true, false, rnd::driver::depth_state::func::LEQUAL };
			draw(context, drv, tested_state, tested, 0);
			draw(context, drv, state, over, tested);
		}

		// The point of a label is projected here, so its letters have one size in pixels in every view.
		void draw_texts(rnd::view_context& view, rnd::driver::driver_interface& drv, const rnd::driver::render_pass_desc& pass)
		{
			const rnd::render_packet_t& packet = view.packet();
			const std::pmr::vector<rnd::debug_glyph_t>& glyphs = packet.debug_draws.glyphs;
			if (glyphs.empty()) return;
			ensure_text_resources(drv);

			struct batch
			{
				rnd::texture_id page;
				bool depth_test = false;
				unsigned int first = 0;
				unsigned int count = 0;
			};
			std::pmr::vector<batch> batches(ds::frame_allocator());
			batches.reserve(glyphs.size());
			std::pmr::vector<debug_text_vertex_t> vertices(ds::frame_allocator());
			vertices.reserve(glyphs.size() * 4);
			std::pmr::vector<std::uint32_t> indices(ds::frame_allocator());
			indices.reserve(glyphs.size() * 6);
			const glm::mat4 clip_from_world = packet.camera.projection_matrix * packet.camera.view_matrix;
			const glm::ivec4 area = view.render_area();
			const glm::vec2 size{ static_cast<float>(area.z), static_cast<float>(area.w) };
			for (const bool depth_test : { true, false }) {
				for (const rnd::debug_glyph_t& glyph : glyphs) {
					if (glyph.depth_test != depth_test) continue;
					const glm::vec4 clip = clip_from_world * glm::vec4{ glyph.at, 1.0f };
					if (clip.w <= 0.0f) continue;
					const glm::vec3 ndc = glm::vec3{ clip } / clip.w;
					// Whole pixels: the letters of a label stay sharp and keep their places while it moves.
					const glm::vec2 anchor = glm::round((glm::vec2{ ndc } * 0.5f + 0.5f) * size);
					const auto corner = [&](float x, float y) {
						const glm::vec2 pixel = anchor + glm::vec2{ x, -y };
						return glm::vec3{ pixel / size * 2.0f - 1.0f, ndc.z };
					};
					const glm::vec4& rect = glyph.rect_px;
					const glm::vec4& uv = glyph.uv_rect;
					const auto base = static_cast<std::uint32_t>(vertices.size());
					vertices.push_back({ corner(rect.x, rect.y + rect.w), { uv.x, uv.y + uv.w }, glyph.color });
					vertices.push_back({ corner(rect.x + rect.z, rect.y + rect.w), { uv.x + uv.z, uv.y + uv.w }, glyph.color });
					vertices.push_back({ corner(rect.x + rect.z, rect.y), { uv.x + uv.z, uv.y }, glyph.color });
					vertices.push_back({ corner(rect.x, rect.y), { uv.x, uv.y }, glyph.color });
					if (batches.empty() || batches.back().page != glyph.page || batches.back().depth_test != depth_test) {
						batches.push_back({ glyph.page, depth_test, static_cast<unsigned int>(indices.size()), 0 });
					}
					indices.insert(indices.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
					batches.back().count += 6;
				}
			}
			if (batches.empty()) return;
			write(*m_text_vertices, m_text_vb_capacity, vertices.data(), vertices.size() * sizeof(debug_text_vertex_t));
			write(*m_text_indices, m_text_ib_capacity, indices.data(), indices.size() * sizeof(std::uint32_t));

			rnd::render_context& context = view.renderer();
			if (!m_text_variant.is_valid()) {
				rnd::shader_config config;
				config.cdata.program = debug_text_program(m_resources);
				m_text_variant = context.variants().intern(config.cdata);
			}
			rnd::driver::pipeline_desc state;
			state.depth = { false, false, rnd::driver::depth_state::func::LEQUAL };
			rnd::pass_blend_desc premultiplied;
			premultiplied.src = rnd::pass_blend_factor::one;
			premultiplied.dst = rnd::pass_blend_factor::one_minus_src_alpha;
			state.blend.push_back(premultiplied.to_driver());
			rnd::driver::set_target_formats(drv, state, pass);
			state.set_layouts = context.layouts().composite();
			state.set_layouts[rnd::driver::pass_set] = m_text_layout;
			rnd::driver::pipeline_desc tested_state = state;
			tested_state.depth.enabled = true;
			rnd::pass_pipelines over(drv, context, state);
			rnd::pass_pipelines tested(drv, context, tested_state);
			rnd::driver::bind_group_desc group;
			group.layout = m_text_layout;
			group.entries.push_back({ rnd::driver::binding_type::texture, k_page_slot, {}, 0, 0, {} });
			for (const batch& each : batches) {
				const rnd::driver::texture_handle page = context.texture(each.page);
				if (!page || !(each.depth_test ? tested : over).bind(m_text_variant)) continue;
				group.entries[0].texture = page;
				drv.set_bind_group(rnd::driver::pass_set, drv.create_bind_group(group, rnd::driver::lifetime::transient));
				drv.draw_indices(m_text_quads.get(), each.count, 0, each.first);
			}
		}

		void ensure_text_resources(rnd::driver::driver_interface& drv)
		{
			if (m_text_quads) return;
			m_text_quads = drv.create_vertex_array();
			m_text_vertices = drv.create_buffer();
			m_text_vertices->set_layout({
				{rnd::driver::SHADER_DATA_TYPE::VEC3_F, "aPos"},
				{rnd::driver::SHADER_DATA_TYPE::VEC2_F, "aUv"},
				{rnd::driver::SHADER_DATA_TYPE::VEC4_F, "aColor"},
			});
			m_text_indices = drv.create_buffer();
			m_text_quads->add_vertex_buffer(m_text_vertices);
			m_text_quads->set_index_buffer(m_text_indices);
			rnd::driver::bind_group_layout_desc layout;
			layout.entries.push_back({ rnd::driver::binding_type::texture, k_page_slot, rnd::driver::shader_stage::fragment, false });
			m_text_layout = drv.create_bind_group_layout(layout);
		}

		void draw(rnd::render_context& context, rnd::driver::driver_interface& drv, const rnd::driver::pipeline_desc& state,
			unsigned int count, unsigned int first)
		{
			if (count == 0) return;
			rnd::pass_pipelines pipelines(drv, context, state);
			if (!pipelines.bind(m_shader.get())) return;
			drv.set_line_size(1.0f);
			drv.draw_indices(m_vao.get(), count, 0, first);
		}

		void ensure_resources(rnd::driver::driver_interface& drv)
		{
			if (m_vao) return;
			m_vao = drv.create_vertex_array();
			m_vertex_buffer = drv.create_buffer();
			m_vertex_buffer->set_layout({
				{rnd::driver::SHADER_DATA_TYPE::VEC3_F, "aPos"},
				{rnd::driver::SHADER_DATA_TYPE::VEC4_F, "aColor"},
			});
			m_index_buffer = drv.create_buffer();
			m_vao->add_vertex_buffer(m_vertex_buffer);
			m_vao->set_index_buffer(m_index_buffer);

			rnd::shader_config config;
			config.cdata.program = debug_line_program(m_resources);
			const auto source = config.load(m_resources, drv.bindings());
			if (source.ok()) {
				m_shader = drv.create_shader(source.headers);
			}
			if (!m_shader) {
				// Said once: the VAO is made, so this is not tried again and the lines stay undrawn.
				egLOG_ERROR("render", "debug_lines: the debug line program ({}, {}) did not load or build: no debug lines are drawn",
					config.cdata.program.get_vertex_shader().view(), config.cdata.program.get_fragment_shader().view());
			}
		}

		res::resource_system& m_resources;
		rnd::driver::pipeline_desc m_state;

		std::unique_ptr<rnd::driver::vertex_array_interface> m_vao;
		std::shared_ptr<rnd::driver::buffer_interface> m_vertex_buffer;
		std::shared_ptr<rnd::driver::buffer_interface> m_index_buffer;
		std::unique_ptr<rnd::driver::shader_interface> m_shader;
		std::size_t m_vb_capacity = 0;
		std::size_t m_ib_capacity = 0;

		std::unique_ptr<rnd::driver::vertex_array_interface> m_text_quads;
		std::shared_ptr<rnd::driver::buffer_interface> m_text_vertices;
		std::shared_ptr<rnd::driver::buffer_interface> m_text_indices;
		rnd::driver::bind_group_layout_handle m_text_layout;
		rnd::variant_id m_text_variant;
		std::size_t m_text_vb_capacity = 0;
		std::size_t m_text_ib_capacity = 0;
	};

	class debug_lines_pass_type final : public rnd::pipeline_pass_type
	{
	public:
		debug_lines_pass_type(desc::desc_system& descs, res::resource_system& resources) : m_descs(descs), m_resources(resources) {}

		std::string_view name() const override { return "debug_lines"; }
		std::string_view params_schema() const override { return {}; }

		void validate(const boost::json::object& pass, std::vector<std::string>& problems) const override
		{
			const rnd::pass_desc desc = read(pass);
			if (desc.shader) {
				problems.push_back("a debug_lines pass draws with its own shader and names none");
			}
			rnd::check_shader_files(m_resources, debug_line_program(m_resources), "its program", problems);
			rnd::check_shader_files(m_resources, debug_text_program(m_resources), "its text program", problems);
		}

		std::unique_ptr<rnd::pass_instance> create(const boost::json::object& pass) const override
		{
			return std::make_unique<debug_lines_pass>(read(pass), m_resources);
		}

	private:
		rnd::pass_desc read(const boost::json::object& pass) const
		{
			rnd::pass_desc desc;
			desc.deserialize(m_descs, pass);
			return desc;
		}

		desc::desc_system& m_descs;
		res::resource_system& m_resources;
	};
}

std::shared_ptr<rnd::pipeline_pass_type> rnd::make_debug_lines_pass_type(desc::desc_system& descs, res::resource_system& resources)
{
	return std::make_shared<debug_lines_pass_type>(descs, resources);
}
