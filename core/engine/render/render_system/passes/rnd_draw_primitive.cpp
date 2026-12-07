#include "rnd_pipeline_primitives.h"
#include <snk/render/rnd_pass_desc.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/rnd_render_context.h>
#include <snk/driver/rnd_buffer_interface.h>
#include <snk/driver/rnd_buffer_layout.h>
#include <snk/driver/rnd_vertex_array_interface.h>
#include "rnd_pass_pipelines.h"
#include <snk/common/eng_profiler.h>
#include <snk/desc/desc_system.h>
#include <snk/resource/res_system.h>
#include "rnd_gpu_profiler.h"

#include <boost/json.hpp>

#include <format>
#include <optional>
#include <span>
#include <utility>

namespace
{
	struct sky_vertex
	{
		glm::vec3 position;
		glm::vec3 normal;
		glm::vec2 uv;
	};

	const sky_vertex k_cube_vertices[8] = {
		{{-1.f, -1.f, -1.f}, {0.f, 0.f, 0.f}, {0.f, 0.f}},
		{{-1.f,  1.f, -1.f}, {0.f, 0.f, 0.f}, {0.f, 1.f}},
		{{ 1.f,  1.f, -1.f}, {0.f, 0.f, 0.f}, {1.f, 1.f}},
		{{ 1.f, -1.f, -1.f}, {0.f, 0.f, 0.f}, {1.f, 0.f}},
		{{-1.f, -1.f,  1.f}, {0.f, 0.f, 0.f}, {0.f, 0.f}},
		{{ 1.f, -1.f,  1.f}, {0.f, 0.f, 0.f}, {1.f, 0.f}},
		{{ 1.f,  1.f,  1.f}, {0.f, 0.f, 0.f}, {1.f, 1.f}},
		{{-1.f,  1.f,  1.f}, {0.f, 0.f, 0.f}, {0.f, 1.f}}
	};

	const unsigned int k_cube_indices[36] = {
		0, 1, 3,  3, 1, 2,
		4, 5, 7,  7, 5, 6,
		0, 4, 1,  1, 4, 7,
		2, 6, 3,  3, 6, 5,
		1, 7, 2,  2, 7, 6,
		0, 3, 4,  4, 3, 5
	};

	rnd::global_params view_params(const rnd::camera_render_data_t& camera)
	{
		rnd::global_params params;
		params.view = camera.view_matrix;
		params.projection = camera.projection_matrix;
		params.view_position = glm::vec4(camera.view_position, 1.0f);
		params.time = camera.time;
		return params;
	}

	class draw_pass final : public rnd::pass_instance
	{
	public:
		draw_pass(const rnd::pass_desc& desc, std::optional<rnd::shader_config::shader_program_data> mode_program)
			: m_mode_program(std::move(mode_program))
		{
			if (desc.filter) {
				m_queue = desc.filter->queue.value_or(m_queue);
			}
			m_from_material = !desc.shader || desc.shader->source.value_or(rnd::pass_shader_source::material) == rnd::pass_shader_source::material;
			m_skip_empty = desc.when_empty.value_or(rnd::pass_when_empty::run) == rnd::pass_when_empty::skip;
			if (desc.state) {
				if (desc.state->depth) m_state.depth = desc.state->depth->to_driver();
				if (desc.state->blend) {
					for (const rnd::pass_blend_desc& blend : *desc.state->blend) m_state.blend.push_back(blend.to_driver());
				}
				if (desc.state->cull) m_state.cull = rnd::to_driver_cull_state(*desc.state->cull);
				m_polygon = desc.state->polygon.value_or(rnd::pass_polygon_mode::fill);
			}
		}

		void execute(rnd::view_context& view, rnd::driver::driver_interface& drv) override
		{
			PROFILE_SCOPE("Pass.Draw");
			PROFILE_GPU_SCOPE("Pass.Draw");
			const rnd::render_packet_t& packet = view.packet();
			rnd::render_context& context = view.renderer();
			// The view's lights go to set 0 for a material's own shaders, also when the pass is left out; the sky reads none.
			if (m_from_material && m_queue != rnd::pass_filter_queue::sky) {
				context.write_lights(packet.lights.to_gpu_params());
			}
			if (m_queue == rnd::pass_filter_queue::sky) {
				if (!packet.skybox_material.has_value()) return;
			} else if (m_skip_empty && opaque_draws(packet).empty() && transparent_draws(packet).empty()) {
				return;
			}

			rnd::driver::render_pass_desc pass;
			if (!view.attachments(pass)) return;
			drv.begin_render_pass(pass);

			rnd::driver::pipeline_desc state = m_state;
			state.polygon = m_polygon == rnd::pass_polygon_mode::camera ? rnd::scene_polygon(packet.camera)
				: m_polygon == rnd::pass_polygon_mode::line ? rnd::driver::polygon_mode::LINE : rnd::driver::polygon_mode::FILL;
			rnd::driver::set_target_formats(drv, state, pass);
			state.set_layouts = m_queue == rnd::pass_filter_queue::sky ? context.layouts().skybox() : context.layouts().scene();
			rnd::pass_pipelines pipelines(drv, context, state);

			context.write_view(view_params(packet.camera));
			context.bind_frame();
			drv.set_viewport(packet.camera.viewport);

			if (m_queue == rnd::pass_filter_queue::sky) {
				draw_sky(packet, context, drv, pipelines);
			} else {
				draw_queue(packet, context, drv, pipelines);
			}
			drv.end_render_pass();
		}

	private:
		std::span<const rnd::draw_call_t> opaque_draws(const rnd::render_packet_t& packet) const
		{
			const bool wanted = m_queue == rnd::pass_filter_queue::opaque || m_queue == rnd::pass_filter_queue::all;
			return wanted ? std::span<const rnd::draw_call_t>(packet.opaque_draws) : std::span<const rnd::draw_call_t>{};
		}

		std::span<const rnd::draw_call_t> transparent_draws(const rnd::render_packet_t& packet) const
		{
			const bool wanted = m_queue == rnd::pass_filter_queue::transparent || m_queue == rnd::pass_filter_queue::all;
			return wanted ? std::span<const rnd::draw_call_t>(packet.transparent_draws) : std::span<const rnd::draw_call_t>{};
		}

		void draw_queue(const rnd::render_packet_t& packet, rnd::render_context& context, rnd::driver::driver_interface& drv,
			rnd::pass_pipelines& pipelines)
		{
			// The mode's variant of each material variant, for this view (frame temporary, as the z-prepass kept it).
			const auto opaque = opaque_draws(packet);
			const auto transparent = transparent_draws(packet);
			std::pmr::vector<rnd::variant_id> mode_variants(ds::frame_allocator());
			if (m_mode_program) {
				// with_program adds at most one variant per draw.
				mode_variants.reserve(context.variants().size() + opaque.size() + transparent.size());
				mode_variants.resize(context.variants().size());
			}
			const auto variant_of = [&](const rnd::compiled_material& material, bool opaque) {
				const rnd::variant_id source = opaque ? material.opaque : material.base;
				if (!m_mode_program) return source;
				if (!source.is_valid()) return source;
				if (source.value >= mode_variants.size()) mode_variants.resize(source.value + 1);
				rnd::variant_id& variant = mode_variants[source.value];
				if (!variant.is_valid()) variant = context.variants().with_program(source, *m_mode_program);
				return variant;
			};
			const auto draw = [&](const rnd::draw_call_t& dc, std::uint32_t object, bool opaque) {
				auto* va = context.geometry(packet.geometry_of(dc));
				if (!va) return;
				if (!context.draw_fits(packet.geometry_of(dc), dc.indices_count, dc.vx_begin, dc.ind_begin)) return;
				// The variant comes from the instance, not from the draw: the instance may have been compiled again after the draw was made.
				if (!pipelines.bind(variant_of(context.material(dc.material), opaque))) return;
				rnd::configure_pass(context, dc.material);
				context.bind_object(object, packet.skin_of(dc));
				drv.draw_indices(va, dc.indices_count, dc.vx_begin, dc.ind_begin);
			};
			for (std::size_t i = 0; i < opaque.size(); ++i) draw(opaque[i], packet.opaque_object(i), true);
			for (std::size_t i = 0; i < transparent.size(); ++i) draw(transparent[i], packet.transparent_object(i), false);
		}

		// The sky contract (EPIC-85 section 4): the packet's sky material on the cube, its cubemap (the material's first
		// sampler) in the pass set; no draw while the cubemap is still loading.
		void draw_sky(const rnd::render_packet_t& packet, rnd::render_context& context, rnd::driver::driver_interface& drv,
			rnd::pass_pipelines& pipelines)
		{
			if (!m_cube) {
				m_cube = drv.create_vertex_array();
				m_cube_vertices = drv.create_buffer();
				m_cube_vertices->reserve(sizeof(k_cube_vertices));
				m_cube_vertices->set_layout({
					{rnd::driver::SHADER_DATA_TYPE::VEC3_F, "position"},
					{rnd::driver::SHADER_DATA_TYPE::VEC3_F, "normal"},
					{rnd::driver::SHADER_DATA_TYPE::VEC2_F, "texture_position"}
				});
				m_cube->add_vertex_buffer(m_cube_vertices);
				m_cube_indices = drv.create_buffer();
				m_cube->set_index_buffer(m_cube_indices);
			}
			m_cube_vertices->set_data_ptr(k_cube_vertices, 8);
			m_cube_indices->set_data_ptr(k_cube_indices, 36);

			const rnd::compiled_material& material = context.material(packet.skybox_material->material);
			const rnd::driver::texture_handle cubemap = material.runtime.samplers.empty() ? rnd::driver::texture_handle{}
				: context.texture(material.runtime.samplers[0]);
			if (cubemap && pipelines.bind(material.base)) {
				rnd::driver::bind_group_desc inputs;
				inputs.layout = context.layouts().sky;
				inputs.entries.push_back({ rnd::driver::binding_type::texture, rnd::bindings::sky_slot, {}, 0, 0, cubemap });
				drv.set_bind_group(rnd::driver::pass_set, drv.create_bind_group(inputs, rnd::driver::lifetime::transient));
				drv.draw_indices(m_cube, 36);
			}
		}

		rnd::pass_filter_queue m_queue = rnd::pass_filter_queue::opaque;
		bool m_from_material = true;
		bool m_skip_empty = false;
		rnd::pass_polygon_mode m_polygon = rnd::pass_polygon_mode::fill;
		rnd::driver::pipeline_desc m_state;
		std::optional<rnd::shader_config::shader_program_data> m_mode_program;

		std::unique_ptr<rnd::driver::vertex_array_interface> m_cube;
		std::shared_ptr<rnd::driver::buffer_interface> m_cube_vertices;
		std::shared_ptr<rnd::driver::buffer_interface> m_cube_indices;
	};

	class draw_pass_type final : public rnd::pipeline_pass_type
	{
	public:
		draw_pass_type(desc::desc_system& descs, const res::resource_system& resources, const rnd::shader_pass_fallbacks& fallbacks)
			: m_descs(descs), m_resources(resources), m_fallbacks(fallbacks)
		{
		}

		std::string_view name() const override { return "draw"; }
		std::string_view params_schema() const override { return {}; }

		void validate(const boost::json::object& pass, std::vector<std::string>& problems) const override
		{
			const rnd::pass_desc desc = read(pass);
			if (const auto mode = shader_pass_of(desc)) {
				const auto it = m_fallbacks.find(*mode);
				if (it == m_fallbacks.end()) {
					problems.push_back(std::format("the shader_pass mode '{}' has no engine program for a shader that does not declare it", *mode));
				} else {
					rnd::check_shader_files(m_resources, it->second, std::format("the engine program of mode '{}'", *mode), problems);
				}
			}
		}

		std::unique_ptr<rnd::pass_instance> create(const boost::json::object& pass) const override
		{
			const rnd::pass_desc desc = read(pass);
			std::optional<rnd::shader_config::shader_program_data> program;
			if (const auto mode = shader_pass_of(desc)) {
				const auto it = m_fallbacks.find(*mode);
				if (it == m_fallbacks.end()) return nullptr;
				program = it->second;
			}
			return std::make_unique<draw_pass>(desc, std::move(program));
		}

	private:
		rnd::pass_desc read(const boost::json::object& pass) const
		{
			rnd::pass_desc desc;
			desc.deserialize(m_descs, pass);
			return desc;
		}

		// Until shaders declare their modes (#1620 PR 3) every material takes the engine's program of the mode.
		static std::optional<std::string> shader_pass_of(const rnd::pass_desc& desc)
		{
			if (!desc.shader || desc.shader->source.value_or(rnd::pass_shader_source::material) != rnd::pass_shader_source::shader_pass) {
				return std::nullopt;
			}
			return desc.shader->shader_pass.value_or(std::string{});
		}

		desc::desc_system& m_descs;
		const res::resource_system& m_resources;
		const rnd::shader_pass_fallbacks& m_fallbacks;
	};
}

void rnd::check_shader_files(const res::resource_system& resources, const shader_config::shader_program_data& program,
	std::string_view what, std::vector<std::string>& problems)
{
	for (const res::tag& file : { program.get_vertex_shader(), program.get_fragment_shader() }) {
		// Resolved as a load resolves it (require_sync), so an aliased path is not reported missing.
		if (file != res::tag::null && !resources.exists(resources.resolve_alias(file))) {
			problems.push_back(std::format("{}: the shader file '{}' is not there", what, file.view()));
		}
	}
}

std::shared_ptr<rnd::pipeline_pass_type> rnd::make_draw_pass_type(desc::desc_system& descs, const res::resource_system& resources,
	const shader_pass_fallbacks& fallbacks)
{
	return std::make_shared<draw_pass_type>(descs, resources, fallbacks);
}
