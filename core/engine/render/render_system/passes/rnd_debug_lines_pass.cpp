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
			if (!m_shader) return;

			rnd::driver::render_pass_desc pass;
			if (!view.attachments(pass)) return;
			drv.begin_render_pass(pass);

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
			drv.set_viewport(view.render_area());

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

			const std::size_t vb_size = vertices.size() * sizeof(debug_vertex_t);
			const std::size_t ib_size = indices.size() * sizeof(std::uint32_t);
			if (vb_size > m_vb_capacity) {
				m_vb_capacity = vb_size * 2;
				m_vertex_buffer->reserve(m_vb_capacity);
			}
			m_vertex_buffer->set_data(vertices.data(), vb_size, rnd::driver::BUFFER_BINDING::DYNAMIC);
			if (ib_size > m_ib_capacity) {
				m_ib_capacity = ib_size * 2;
				m_index_buffer->reserve(m_ib_capacity);
			}
			m_index_buffer->set_data(indices.data(), ib_size, rnd::driver::BUFFER_BINDING::DYNAMIC);

			const auto tested = static_cast<unsigned int>(debug.depth_tested.size() * 2);
			const auto over = static_cast<unsigned int>(debug.lines.size() * 2);
			rnd::driver::pipeline_desc tested_state = state;
			tested_state.depth = { true, false, rnd::driver::depth_state::func::LEQUAL };
			draw(context, drv, tested_state, tested, 0);
			draw(context, drv, state, over, tested);
			drv.end_render_pass();
		}

	private:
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
