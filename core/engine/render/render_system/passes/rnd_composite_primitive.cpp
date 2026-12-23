#include "rnd_pipeline_primitives.h"
#include <snk/render/rnd_pass_desc.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/rnd_render_context.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/driver/rnd_buffer_interface.h>
#include <snk/driver/rnd_buffer_layout.h>
#include <snk/driver/rnd_vertex_array_interface.h>
#include "rnd_pass_pipelines.h"
#include <snk/common/eng_profiler.h>
#include <snk/common/mem_allocator.h>
#include <snk/desc/desc_system.h>
#include <snk/resource/res_system.h>
#include "rnd_gpu_profiler.h"

#include <boost/json.hpp>
#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <memory_resource>
#include <string>
#include <string_view>
#include <vector>

namespace
{
	constexpr std::uint32_t k_overlay_slot = 0;

	struct overlay_vertex
	{
		glm::vec2 position;
		glm::vec2 uv;
	};

	rnd::shader_config::shader_program_data overlay_program(const res::resource_system& resources)
	{
		return rnd::shader_config::shader_program_data::build()
			.set_vertex_shader(resources.engine_file("shaders/overlay.vert"))
			.set_fragment_shader(resources.engine_file("shaders/overlay.frag"));
	}

	class composite_pass final : public rnd::pass_instance
	{
	public:
		composite_pass(const rnd::pass_desc& desc, const res::resource_system& resources, const rnd::texture_manager& textures)
			: m_textures(textures), m_program(overlay_program(resources))
		{
			m_state.depth.enabled = false;
			m_state.depth.write_mask = false;
			if (desc.state && desc.state->depth) m_state.depth = desc.state->depth->to_driver();
			if (desc.state && desc.state->blend) {
				for (const rnd::pass_blend_desc& blend : *desc.state->blend) m_state.blend.push_back(blend.to_driver());
			} else {
				rnd::pass_blend_desc premultiplied;
				premultiplied.src = rnd::pass_blend_factor::one;
				premultiplied.dst = rnd::pass_blend_factor::one_minus_src_alpha;
				m_state.blend.push_back(premultiplied.to_driver());
			}
		}

		void execute(rnd::view_context& view, rnd::driver::driver_interface& drv) override
		{
			PROFILE_SCOPE("Pass.Composite");
			PROFILE_GPU_SCOPE("Pass.Composite");
			const auto& overlays = view.packet().overlays;
			if (overlays.empty()) return;

			rnd::driver::render_pass_desc pass;
			if (!view.attachments(pass)) return;
			ensure_resources(drv);
			drv.begin_render_pass(pass);

			rnd::render_context& context = view.renderer();
			rnd::driver::pipeline_desc state = m_state;
			rnd::driver::set_target_formats(drv, state, pass);
			state.set_layouts = context.layouts().composite();
			state.set_layouts[rnd::driver::pass_set] = m_layout;
			rnd::pass_pipelines pipelines(drv, context, state);
			const glm::ivec4 area = view.render_area();
			drv.set_viewport(area);
			upload(overlays, { area.z, area.w });

			if (!m_variant.is_valid()) {
				rnd::shader_config config;
				config.cdata.program = m_program;
				m_variant = context.variants().intern(config.cdata);
			}
			if (pipelines.bind(m_variant)) {
				for (std::size_t i = 0; i < overlays.size(); ++i) {
					if (!overlays[i].texture.is_valid() || overlays[i].rect_px.z < 1 || overlays[i].rect_px.w < 1) continue;
					const rnd::driver::texture_handle texture = m_textures.binding_or_placeholder(overlays[i].texture).handle;
					rnd::driver::bind_group_desc group;
					group.layout = m_layout;
					group.entries.push_back({ rnd::driver::binding_type::texture, k_overlay_slot, {}, 0, 0, texture });
					drv.set_bind_group(rnd::driver::pass_set, drv.create_bind_group(group, rnd::driver::lifetime::transient));
					drv.draw_indices(m_quads.get(), static_cast<unsigned int>(std::size(k_quad)), static_cast<unsigned int>(i * k_corners), 0);
				}
			}
			drv.end_render_pass();
		}

	private:
		static constexpr std::size_t k_corners = 4;
		static constexpr std::uint32_t k_quad[]{ 0, 1, 2, 0, 2, 3 };

		// Four corners an overlay, from the bottom left one counterclockwise.
		void upload(const std::pmr::vector<rnd::view_overlay>& overlays, glm::ivec2 view_size)
		{
			std::pmr::vector<overlay_vertex> vertices(ds::frame_allocator());
			vertices.reserve(overlays.size() * k_corners);
			const auto clip = [size = glm::vec2(view_size)](int x, int y) {
				return glm::vec2{ static_cast<float>(x) / size.x * 2.f - 1.f, 1.f - static_cast<float>(y) / size.y * 2.f };
			};
			for (const rnd::view_overlay& overlay : overlays) {
				const glm::ivec4& rect = overlay.rect_px;
				const glm::vec2 low = clip(rect.x, rect.y + rect.w);
				const glm::vec2 high = clip(rect.x + rect.z, rect.y);
				const glm::vec2 uv_low{ overlay.uv_rect.x, overlay.uv_rect.y };
				const glm::vec2 uv_high = uv_low + glm::vec2{ overlay.uv_rect.z, overlay.uv_rect.w };
				vertices.push_back({ low, uv_low });
				vertices.push_back({ { high.x, low.y }, { uv_high.x, uv_low.y } });
				vertices.push_back({ high, uv_high });
				vertices.push_back({ { low.x, high.y }, { uv_low.x, uv_high.y } });
			}
			const std::size_t bytes = vertices.size() * sizeof(overlay_vertex);
			if (bytes > m_capacity) {
				m_capacity = bytes * 2;
				m_vertices->reserve(m_capacity);
			}
			m_vertices->set_data(vertices.data(), bytes, rnd::driver::BUFFER_BINDING::DYNAMIC);
		}

		void ensure_resources(rnd::driver::driver_interface& drv)
		{
			if (m_quads) return;
			m_quads = drv.create_vertex_array();
			m_vertices = drv.create_buffer();
			m_vertices->set_layout({
				{rnd::driver::SHADER_DATA_TYPE::VEC2_F, "aPos"},
				{rnd::driver::SHADER_DATA_TYPE::VEC2_F, "aUv"},
			});
			m_quads->add_vertex_buffer(m_vertices);
			m_indices = drv.create_buffer();
			m_indices->set_data_ptr(k_quad, std::size(k_quad));
			m_quads->set_index_buffer(m_indices);

			// The driver gives one layout for equal descriptions and keeps it.
			rnd::driver::bind_group_layout_desc layout;
			layout.entries.push_back({ rnd::driver::binding_type::texture, k_overlay_slot, rnd::driver::shader_stage::fragment, false });
			m_layout = drv.create_bind_group_layout(layout);
		}

		const rnd::texture_manager& m_textures;
		rnd::shader_config::shader_program_data m_program;
		rnd::variant_id m_variant;
		rnd::driver::pipeline_desc m_state;
		rnd::driver::bind_group_layout_handle m_layout;

		std::unique_ptr<rnd::driver::vertex_array_interface> m_quads;
		std::shared_ptr<rnd::driver::buffer_interface> m_vertices;
		std::shared_ptr<rnd::driver::buffer_interface> m_indices;
		std::size_t m_capacity = 0;
	};

	class composite_pass_type final : public rnd::pipeline_pass_type
	{
	public:
		composite_pass_type(desc::desc_system& descs, const res::resource_system& resources, const rnd::texture_manager& textures)
			: m_descs(descs), m_resources(resources), m_textures(textures)
		{
		}

		std::string_view name() const override { return "composite"; }
		std::string_view params_schema() const override { return {}; }

		void validate(const boost::json::object& pass, std::vector<std::string>& problems) const override
		{
			const rnd::pass_desc desc = read(pass);
			if (desc.source != rnd::pass_composite_source::overlays) {
				problems.push_back("a composite pass names its source: \"overlays\"");
			}
			if (desc.shader) {
				problems.push_back("a composite pass draws with its own shader and names none");
			}
			rnd::check_shader_files(m_resources, overlay_program(m_resources), "its program", problems);
		}

		std::unique_ptr<rnd::pass_instance> create(const boost::json::object& pass) const override
		{
			return std::make_unique<composite_pass>(read(pass), m_resources, m_textures);
		}

	private:
		rnd::pass_desc read(const boost::json::object& pass) const
		{
			rnd::pass_desc desc;
			desc.deserialize(m_descs, pass);
			return desc;
		}

		desc::desc_system& m_descs;
		const res::resource_system& m_resources;
		const rnd::texture_manager& m_textures;
	};
}

std::shared_ptr<rnd::pipeline_pass_type> rnd::make_composite_pass_type(desc::desc_system& descs, const res::resource_system& resources,
	const texture_manager& textures)
{
	return std::make_shared<composite_pass_type>(descs, resources, textures);
}
