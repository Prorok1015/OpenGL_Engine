#pragma once
#include <snk/render/rnd_compiled_pipeline.h>
#include <snk/render/rnd_pipeline_pass.h>
#include <snk/render/rnd_pipeline_pass_registry.h>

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

		// Runs the passes over the views of one priority group as the old passes did: pass by pass, each pass over the
		// group's views in packet order.
		void execute_group(std::span<render_packet_t> group, render_context& context, driver::driver_interface& drv);

	private:
		friend class frame_view_context;

		struct target
		{
			std::string name;
			std::optional<pipeline_camera_target_slot> camera;
			res::tag tag;
			driver::texture_header::TYPE format = driver::texture_header::TYPE::RGBA8;
			driver::texture_usage usage = driver::texture_usage::color_target;
			render_targets::sampling sampling{};
		};

		struct pass_entry
		{
			const compiled_pipeline_pass* pass = nullptr;
			std::unique_ptr<pass_instance> instance;
			std::optional<bool> target_is_texture;
		};

		// The views of the group being drawn, as the passes' conditions read them.
		struct view_state
		{
			bool target_is_texture = false;
			bool drawable = false;
		};

		const target* find_target(std::string_view name) const;

		compiled_pipeline m_pipeline;
		const frame_stream_buffer& m_stream;
		std::vector<target> m_targets;
		std::vector<pass_entry> m_passes;
		std::vector<std::string> m_problems;
		std::vector<view_state> m_views;
	};
}
