#pragma once
#include <snk/render/rnd_compiled_pipeline.h>
#include <snk/render/rnd_pipeline_pass.h>
#include <snk/render/rnd_pipeline_pass_registry.h>
#include "rnd_target_pool.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

// A compiled pipeline made runnable (EPIC-85, #1620): one pass_instance per pass, the pipeline's targets resolved
// per view. Engine state: no module makes or holds one.
namespace rnd
{
	class frame_stream_buffer;

	class pipeline_runtime
	{
	public:
		// The types come from `registry` once, here; a pass whose type is missing or makes no instance is a problem.
		// `stream`: what view_context::frame_stream gives the passes; it must outlive the runtime.
		pipeline_runtime(compiled_pipeline pipeline, const pipeline_pass_registry& registry, const frame_stream_buffer& stream);
		~pipeline_runtime();
		pipeline_runtime(const pipeline_runtime&) = delete;
		pipeline_runtime& operator=(const pipeline_runtime&) = delete;

		bool ok() const noexcept { return m_problems.empty(); }
		const std::vector<std::string>& problems() const noexcept { return m_problems; }
		const compiled_pipeline& pipeline() const noexcept { return m_pipeline; }

		// Draws a view through all the passes. It takes the pipeline's targets from `pool` and gives them back at its end, so no
		// view reads what another one left (#1621). The packet need not be one of context.packets() (view_order). False when no
		// pass drew into the camera's own colour target.
		// `under_overlays` (it may be empty) is called right before the first pass that lays the view's overlays over it; not
		// in a view without one, or where it has none to draw.
		bool execute_view(const render_packet_t& packet, render_context& context, driver::driver_interface& drv, target_pool& pool,
			const std::function<void()>& under_overlays = {});

	private:
		friend class frame_view_context;

		struct target
		{
			std::string name;
			std::optional<pipeline_camera_target_slot> camera;
			driver::texture_header::TYPE format = driver::texture_header::TYPE::RGBA8;
			driver::texture_usage usage = driver::texture_usage::color_target;
			render_targets::sampling sampling{};
		};

		struct pass_entry
		{
			const compiled_pipeline_pass* pass = nullptr;
			std::unique_ptr<pass_instance> instance;
			// Of the flags of a view, by k_view_conditions: those the pass asks for, and what they must be.
			std::uint32_t asked_flags = 0;
			std::uint32_t wanted_flags = 0;
			bool lays_overlays = false;
		};

		// A target of m_targets in the view being drawn.
		struct view_target
		{
			std::uint32_t pooled = target_pool::none;
			bool written = false;
		};

		const target* find_target(std::string_view name) const;

		compiled_pipeline m_pipeline;
		const frame_stream_buffer& m_stream;
		std::vector<target> m_targets;
		std::vector<pass_entry> m_passes;
		std::vector<std::string> m_problems;
		// One per m_targets; as it is made between two views.
		std::vector<view_target> m_view_targets;
	};
}
