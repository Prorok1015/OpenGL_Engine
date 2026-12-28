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
#include <string_view>
#include <vector>

// A compiled pipeline made runnable (EPIC-85, #1620): one pass_instance per pass, the pipeline's targets resolved
// per view. Engine state: no module makes or holds one.
namespace rnd
{
	class frame_stream_buffer;
	class pass_times;

	class pipeline_runtime
	{
	public:
		// The types come from `registry` once, here; a pass whose type is missing or makes no instance is a problem, except a
		// module's: that one is left out and the others draw.
		// `stream`: what view_context::frame_stream gives the passes; it must outlive the runtime.
		pipeline_runtime(compiled_pipeline pipeline, const pipeline_pass_registry& registry, const frame_stream_buffer& stream);
		~pipeline_runtime();
		pipeline_runtime(const pipeline_runtime&) = delete;
		pipeline_runtime& operator=(const pipeline_runtime&) = delete;

		bool ok() const noexcept { return m_problems.empty(); }
		const std::vector<std::string>& problems() const noexcept { return m_problems; }
		// Why passes are left out, those of a module and the ones that read what they write; a place of the file once.
		const std::vector<pipeline_problem>& left_out() const noexcept { return m_left_out; }
		// The module types the pipeline names and that were not there when it was built, or went since (drop_passes).
		const std::vector<std::string>& missing_types() const noexcept { return m_missing_types; }
		// Destroys the passes of the module type `type`, which goes away; the others draw on. False when no pass that runs names it,
		// one the type refused included: the next version of the type may take it.
		bool drop_passes(std::string_view type);
		const compiled_pipeline& pipeline() const noexcept { return m_pipeline; }

		// Draws a view through all the passes. It takes the pipeline's targets from `pool` and gives them back at its end, so no
		// view reads what another one left (#1621). The packet need not be one of context.packets() (view_order). False when no
		// pass drew into the camera's own colour target.
		// `under_overlays` (it may be empty) is called right before the first pass that lays the view's overlays over it; not
		// in a view without one, or where it has none to draw. `use_colors` (it may be empty) is told before each pass
		// that may draw objects whether it reads linear colours. `times` (null: nobody measures) times each pass on the GPU.
		bool execute_view(const render_packet_t& packet, render_context& context, driver::driver_interface& drv, target_pool& pool,
			const std::function<void()>& under_overlays = {}, const std::function<void(bool)>& use_colors = {}, pass_times* times = nullptr);
		// Whether a pass draws objects into `view.color` of a linear pipeline: they are needed with the colours of the screen too.
		bool shows_objects() const noexcept { return m_shows_objects; }

	private:
		friend class frame_view_context;

		struct target
		{
			std::string name;
			std::optional<pipeline_camera_target_slot> camera;
			driver::texture_header::TYPE format = driver::texture_header::TYPE::RGBA8;
			driver::texture_usage usage = driver::texture_usage::color_target;
			render_targets::sampling sampling{};
			// The side of a fixed target; 0: not one.
			int side = 0;
			// Of a scaled target, 0: not one. A part of the view's rectangle, or of the target `of` of m_targets.
			float scale = 0.f;
			std::optional<std::size_t> of;
			// Of a fixed_height target, 0: not one.
			int height = 0;

			// Else it is as large as the view's output.
			bool has_own_size() const { return side > 0 || scale > 0.f || height > 0; }
		};

		struct pass_entry
		{
			const compiled_pipeline_pass* pass = nullptr;
			std::unique_ptr<pass_instance> instance;
			// The views it is drawn in (bits of view_of); none when it is off or left out.
			std::uint32_t views = 0;
			// Of a linear pipeline: it writes targets of the pipeline's own. What goes into `view.color` is in the screen's colours.
			bool linear = false;
			// A draw pass or one of a module.
			bool draws_objects = false;
			bool lays_overlays = false;
		};

		// A target of m_targets in the view being drawn.
		struct view_target
		{
			std::uint32_t pooled = target_pool::none;
			bool written = false;
		};

		std::unique_ptr<pass_instance> make_module_pass(const compiled_pipeline_pass& pass, const pipeline_pass_registry& registry);
		// By the passes there are now: which views each is drawn in.
		void choose_views();
		void add_left_out(pipeline_problem problem);
		void tell_undrawn_debug_lines(const render_packet_t& packet);

		const target* find_target(std::string_view name) const;

		compiled_pipeline m_pipeline;
		const frame_stream_buffer& m_stream;
		std::vector<target> m_targets;
		std::vector<pass_entry> m_passes;
		std::vector<std::string> m_problems;
		std::vector<pipeline_problem> m_left_out;
		std::vector<std::string> m_missing_types;
		bool m_debug_lines_told = false;
		bool m_shows_objects = false;
		// One per m_targets; as it is made between two views.
		std::vector<view_target> m_view_targets;
	};
}
