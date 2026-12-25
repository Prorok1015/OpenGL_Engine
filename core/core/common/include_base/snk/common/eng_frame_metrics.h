#pragma once
#include <snk/common/eng_memory_report.h>
#include <snk/common/snk_api.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// What a frame costs, for the editor's Metrics panel and `metrics.get` (EPIC-73, #1815). Compiled into every build, unlike
// PROFILE_SCOPE, and measured only while somebody looks.
namespace ds
{
	enum class metric_kind : std::uint8_t { stage, system, gpu_pass };

	enum class gpu_metrics : std::uint8_t { measuring, ready, unsupported };

	struct metric_row
	{
		std::string name;
		// A frame, on average over the window, and in the worst frame of it.
		float ms = 0.f;
		float worst_ms = 0.f;
		float calls = 0.f;
	};

	// The averages of one measured window.
	struct metrics_window
	{
		std::uint32_t frames = 0;
		float frame_ms = 0.f;
		float worst_frame_ms = 0.f;
		// The sleep of the frame rate limit, part of frame_ms.
		float wait_ms = 0.f;
		float draws = 0.f;
		float triangles = 0.f;
		// Of scn::debug_draw in all the worlds; the dropped ones are over the limit of a world.
		float debug_lines = 0.f;
		float debug_lines_dropped = 0.f;
		std::vector<metric_row> stages;
		std::vector<metric_row> systems;
		// Of frames drawn a few frames before the others; empty while gpu is not `ready`.
		std::vector<metric_row> gpu_passes;
		gpu_metrics gpu = gpu_metrics::measuring;
	};

	// A service of the app storage; main thread only. Without a watcher a frame costs a comparison here and at each place that
	// measures: nothing is timed, no GPU query is made and no memory is taken.
	class SNK_API frame_metrics
	{
	public:
		using time_point = std::chrono::steady_clock::time_point;
		using duration = std::chrono::steady_clock::duration;

		// How long one watch() keeps the measuring on, and how long a window is.
		static constexpr std::chrono::milliseconds k_watch_time{ 5000 };
		static constexpr std::chrono::milliseconds k_window{ 500 };

		// `clock`: tests only; null is steady_clock.
		explicit frame_metrics(std::function<time_point()> clock = {});

		// Asks for the numbers. The measuring starts at the next frame and stops k_watch_time after the last call.
		void watch();
		bool watched() const noexcept { return m_watched; }
		// Null until the first window since the measuring began is over.
		const metrics_window* window() const noexcept { return m_published ? &m_window : nullptr; }

		// The memory by owner, measured for the same watchers.
		memory_report& memory() noexcept { return m_memory; }
		const memory_report& memory() const noexcept { return m_memory; }

		// For the places that measure.
		time_point now() const;
		void begin_frame();
		void add(metric_kind kind, std::string_view name, duration time);
		void add_wait(duration time);
		void add_draws(std::uint64_t draws, std::uint64_t triangles);
		void add_debug_lines(std::uint64_t shown, std::uint64_t dropped);
		// The times of one more GPU frame were added.
		void end_gpu_frame();
		void set_gpu_unsupported() { m_gpu_unsupported = true; }

	private:
		struct row
		{
			std::string name;
			duration frame{};
			duration total{};
			duration worst{};
			std::uint32_t calls = 0;
		};
		struct table
		{
			std::vector<row> rows;
			// Where the next name is looked for first: the rows come in one order every frame.
			std::size_t next = 0;
		};

		table& table_of(metric_kind kind) { return m_tables[static_cast<std::size_t>(kind)]; }
		static void end_frame_of(table& rows);
		static std::vector<metric_row> take(table& rows, std::uint32_t frames);
		void clear_window(time_point at);
		void publish(time_point at);

		std::function<time_point()> m_clock;
		std::optional<time_point> m_watch_until;
		bool m_watched = false;
		bool m_published = false;
		bool m_gpu_unsupported = false;
		time_point m_window_start{};
		time_point m_frame_start{};
		std::uint32_t m_frames = 0;
		std::uint32_t m_gpu_frames = 0;
		duration m_worst_frame{};
		duration m_wait{};
		std::uint64_t m_draws = 0;
		std::uint64_t m_triangles = 0;
		std::uint64_t m_debug_lines = 0;
		std::uint64_t m_debug_lines_dropped = 0;
		std::array<table, 3> m_tables;
		metrics_window m_window;
		memory_report m_memory;
	};

	// Times a block for `metrics` (null: nobody measures). `name` must live as long as the scope.
	class metric_scope
	{
	public:
		metric_scope(frame_metrics* metrics, metric_kind kind, std::string_view name)
			: m_metrics(metrics && metrics->watched() ? metrics : nullptr), m_kind(kind), m_name(name)
		{
			if (m_metrics) m_start = m_metrics->now();
		}
		~metric_scope()
		{
			if (m_metrics) m_metrics->add(m_kind, m_name, m_metrics->now() - m_start);
		}
		metric_scope(const metric_scope&) = delete;
		metric_scope& operator=(const metric_scope&) = delete;

	private:
		frame_metrics* m_metrics;
		metric_kind m_kind;
		std::string_view m_name;
		frame_metrics::time_point m_start{};
	};
}
