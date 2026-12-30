#pragma once
#include <snk/common/mem_allocator.h>
#include <snk/driver/rnd_driver_interface.h>
#include <snk/render/rnd_render_context.h>

#include <algorithm>
#include <cstddef>
#include <memory_resource>
#include <vector>

namespace rnd
{
	// The polygon mode the scene passes draw a camera's geometry with.
	inline driver::polygon_mode scene_polygon(const camera_render_data_t& camera)
	{
		return camera.wireframe ? driver::polygon_mode::LINE : driver::polygon_mode::FILL;
	}

	// The pipelines one render pass draws with. The pass states what is fixed for all its draws (fixed-function
	// state and the formats of its targets); each material variant adds its program. The driver's pipeline cache
	// makes a pipeline once per distinct description, this only spares it a lookup for every draw.
	// Frame temporary: it keeps a frame-allocator vector, do not store it across frames.
	class pass_pipelines
	{
	public:
		pass_pipelines(driver::driver_interface& drv, render_context& context, driver::pipeline_desc base)
			: m_drv(drv)
			, m_context(context)
			, m_base(std::move(base))
			, m_by_variant(ds::frame_allocator())
			, m_by_variant_mirrored(ds::frame_allocator())
		{
			m_by_variant.reserve(m_context.variants().size() + 8);
		}

		// Binds the pipeline of a variant, unless it is the one bound already. False when the variant has no
		// program: there is nothing to draw it with.
		bool bind(variant_id variant)
		{
			return bind(get(variant, false));
		}

		// The same for a draw whose triangles come to the screen turned the other way round: its sides change places.
		bool bind_mirrored(variant_id variant)
		{
			return bind(get(variant, culls_one_side()));
		}

		// Whether bind_mirrored differs from bind.
		bool culls_one_side() const
		{
			return m_base.cull.enabled && m_base.cull.cull_mode != driver::face_culling_state::mode::FRONT_AND_BACK;
		}

		// The same for a program that does not come from a material variant.
		bool bind(const driver::shader_interface* program)
		{
			return bind(build(program, false));
		}

	private:
		bool bind(driver::pipeline_handle pipeline)
		{
			if (!pipeline) {
				return false;
			}
			if (pipeline != m_bound) {
				m_drv.bind_pipeline(pipeline);
				m_bound = pipeline;
			}
			return true;
		}

		// Null when the variant has no program.
		driver::pipeline_handle get(variant_id variant, bool mirrored)
		{
			if (!variant.is_valid()) {
				return {};
			}
			auto& made = mirrored ? m_by_variant_mirrored : m_by_variant;
			if (variant.value >= made.size()) {
				made.resize((std::max)(static_cast<std::size_t>(variant.value) + 1, m_context.variants().size()));
			}
			driver::pipeline_handle& slot = made[variant.value];
			if (!slot) {
				slot = build(m_context.program(variant), mirrored);
			}
			return slot;
		}

		driver::pipeline_handle build(const driver::shader_interface* program, bool mirrored)
		{
			if (!program) {
				return {};
			}
			driver::pipeline_desc desc = m_base;
			if (mirrored) {
				using side = driver::face_culling_state::mode;
				desc.cull.cull_mode = desc.cull.cull_mode == side::BACK ? side::FRONT : side::BACK;
			}
			desc.shader = program;
			return m_drv.create_pipeline(desc);
		}

		driver::driver_interface& m_drv;
		render_context& m_context;
		driver::pipeline_desc m_base;
		std::pmr::vector<driver::pipeline_handle> m_by_variant;
		std::pmr::vector<driver::pipeline_handle> m_by_variant_mirrored;
		driver::pipeline_handle m_bound;
	};
}
