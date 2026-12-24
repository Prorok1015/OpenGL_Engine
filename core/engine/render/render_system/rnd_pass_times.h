#pragma once
#include <snk/common/snk_api.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ds { class frame_metrics; }
namespace rnd::driver { class driver_interface; }

namespace rnd
{
	// The GPU time of the pipelines' passes for ds::frame_metrics (#1815): two timestamp queries a pass, read k_latency frames
	// later and never waited for. No query is made while nobody watches the metrics. Exported for the tests only.
	class SNK_API pass_times
	{
	public:
		static constexpr std::size_t k_latency = 3;

		explicit pass_times(driver::driver_interface& drv) : m_drv(drv) {}
		~pass_times();
		pass_times(const pass_times&) = delete;
		pass_times& operator=(const pass_times&) = delete;

		// Hands over the frame that is old enough and starts the next one. Null `metrics`: nobody measures.
		void begin_frame(ds::frame_metrics* metrics);

		// Times one pass of a view; passes do not nest.
		// MSVC does not export a nested class with its owner.
		class SNK_API scope
		{
		public:
			scope(pass_times* times, std::string_view pipeline, std::string_view pass);
			~scope();
			scope(const scope&) = delete;
			scope& operator=(const scope&) = delete;

		private:
			pass_times* m_times;
		};

	private:
		struct timed_pass
		{
			std::string name;
			std::uint32_t begin = 0;
			std::uint32_t end = 0;
		};
		struct frame
		{
			// Kept with their queries and names when the frame is used again.
			std::vector<timed_pass> passes;
			std::size_t used = 0;
			bool drawn = false;
		};

		void begin_pass(std::string_view pipeline, std::string_view pass);
		void end_pass();
		void hand_over(frame& done, ds::frame_metrics& metrics);

		driver::driver_interface& m_drv;
		std::array<frame, k_latency> m_frames;
		std::size_t m_slot = 0;
		// The frame being drawn; null while nobody measures.
		frame* m_current = nullptr;
	};
}
