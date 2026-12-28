#pragma once

#include <algorithm>
#include <chrono>
#include <thread>
#include <array>
#include <mutex>
#include <string_view>
#include <vector>
#include <cstdint>
#include <snk/common/snk_api.h>

namespace ds
{
	static constexpr uint32_t PROFILER_RING_BUFFER_SIZE = 4096;

	// Timeline IDs - each represents a separate execution context
	enum class profiler_timeline : uint8_t
	{
		cpu = 0,
		gpu = 1,
		// Future: audio, job_system, etc.
	};

	struct profile_entry
	{
		const char* name = nullptr;
		float duration_us = 0.0f;
		uint8_t depth = 0;
		profiler_timeline timeline = profiler_timeline::cpu;
		uint64_t frame_number = 0;
		std::thread::id thread_id{};
	};

	// The frame that runs now, the same for every thread: profiler_mark_frame begins the next one.
	SNK_API uint64_t profiler_current_frame();

	// The zones of one thread, written by it alone (profiler_forget_entries empties them). The thread reads its own without
	// the lock.
	struct profiler_thread_data
	{
		std::array<profile_entry, PROFILER_RING_BUFFER_SIZE> entries{};
		uint32_t write_index = 0;
		uint8_t current_depth = 0;
		// Of the last profiler_mark_frame this thread made.
		uint64_t frame_number = 0;
		// A snapshot of another thread reads the entries meanwhile.
		mutable std::mutex mutex;

		void push_entry(const char* name, float duration_us, profiler_timeline tl = profiler_timeline::cpu)
		{
			const uint64_t frame = profiler_current_frame();
			const std::lock_guard lock(mutex);
			auto& e = entries[write_index % PROFILER_RING_BUFFER_SIZE];
			e.name = name;
			e.duration_us = duration_us;
			e.depth = current_depth;
			e.timeline = tl;
			e.frame_number = frame;
			e.thread_id = std::this_thread::get_id();
			++write_index;
		}

		uint32_t entry_count() const
		{
			return write_index < PROFILER_RING_BUFFER_SIZE
				? write_index
				: PROFILER_RING_BUFFER_SIZE;
		}
	};

	// Thread data access (lazy-registers thread on first call)
	SNK_API profiler_thread_data& profiler_get_thread_data();

	// Begins the next frame, for all threads: the main thread calls it.
	SNK_API void profiler_mark_frame(const char* name);

	// Copy the entries of every thread that still runs
	SNK_API std::vector<profile_entry> profiler_snapshot();

	// The zones that ended in this frame, thread by thread
	std::vector<profile_entry> profiler_snapshot_frame(uint64_t frame_number);

	// Aggregate stats for a single zone across a frame
	struct zone_stats
	{
		const char* name = nullptr;
		float total_us = 0.0f;
		float max_us = 0.0f;
		uint32_t call_count = 0;
		profiler_timeline timeline = profiler_timeline::cpu;

		float avg_us() const { return call_count > 0 ? total_us / call_count : 0.0f; }
	};

	// Get raw entries for the last completed frame (preserves depth and order)
	std::vector<profile_entry> profiler_last_frame_entries();

	// Get per-zone aggregate stats for the last completed frame
	std::vector<zone_stats> profiler_last_frame_stats();

	// Drops the entries of every thread: a name may point into a library that was unloaded. Whoever keeps names of entries
	// drops them when profiler_forgotten_count changes.
	void profiler_forget_entries();
	uint64_t profiler_forgotten_count();

	// The thread that begins the frames
	std::thread::id profiler_frame_thread();

	struct zone_self_time
	{
		const char* name = nullptr;
		float self_us = 0.0f;
	};

	// The CPU zones of `thread`, each without the zones inside it: together they are the time of its top-level zones.
	// `entries` stand in the order the zones ended.
	inline std::vector<zone_self_time> profiler_self_times(const std::vector<profile_entry>& entries, std::thread::id thread)
	{
		std::vector<zone_self_time> result;
		std::array<float, 257> inside{};
		for (const profile_entry& entry : entries) {
			if (entry.thread_id != thread || entry.timeline != profiler_timeline::cpu) continue;
			float& children = inside[entry.depth + 1u];
			const float self_us = std::max(entry.duration_us - children, 0.0f);
			children = 0.0f;
			inside[entry.depth] += entry.duration_us;
			const auto same = std::find_if(result.begin(), result.end(), [&](const zone_self_time& zone) { return zone.name == entry.name; });
			if (same != result.end()) same->self_us += self_us;
			else result.push_back({ entry.name, self_us });
		}
		return result;
	}

	// The same text, kept until the process ends: a zone needs a name that outlives what it names. Takes a lock, so call
	// it once and keep the pointer.
	const char* profiler_name(std::string_view text);

	// Dump last frame stats to engine log (category "profiler")
	void profiler_dump_to_log();

	class scoped_profiler_zone
	{
	public:
		explicit scoped_profiler_zone(const char* name)
			: name_(name)
			, start_(std::chrono::high_resolution_clock::now())
		{
			auto& td = profiler_get_thread_data();
			depth_ = td.current_depth;
			++td.current_depth;
		}

		~scoped_profiler_zone()
		{
			auto end = std::chrono::high_resolution_clock::now();
			float us = std::chrono::duration<float, std::micro>(end - start_).count();

			auto& td = profiler_get_thread_data();
			--td.current_depth;
			td.push_entry(name_, us);
		}

		scoped_profiler_zone(const scoped_profiler_zone&) = delete;
		scoped_profiler_zone& operator=(const scoped_profiler_zone&) = delete;

	private:
		const char* name_;
		uint8_t depth_;
		std::chrono::high_resolution_clock::time_point start_;
	};

} // namespace ds

// Macro helpers for unique variable names
#define PROFILE_CONCAT_IMPL(a, b) a##b
#define PROFILE_CONCAT(a, b) PROFILE_CONCAT_IMPL(a, b)

// Unified check - use ENGINE_PROFILE_ENABLED in client code instead of
// checking ENGINE_PROFILE_INTERNAL || ENGINE_PROFILE_TRACY everywhere
#if defined(ENGINE_PROFILE_INTERNAL) || defined(ENGINE_PROFILE_TRACY)
#define ENGINE_PROFILE_ENABLED 1
#endif

#if defined(ENGINE_PROFILE_ENABLED)

#define PROFILE_SCOPE(name) \
	ds::scoped_profiler_zone PROFILE_CONCAT(_profiler_zone_, __LINE__)(name)

#define PROFILE_FUNCTION() \
	PROFILE_SCOPE(__FUNCTION__)

#define PROFILE_FRAME(name) \
	ds::profiler_mark_frame(name)

#else

#define PROFILE_SCOPE(name) (void)0
#define PROFILE_FUNCTION() (void)0
#define PROFILE_FRAME(name) (void)0

#endif

// Default no-op for GPU profiling - overridden by rnd_gpu_profiler.h when included
#if !defined(PROFILE_GPU_SCOPE)
#define PROFILE_GPU_SCOPE(name) (void)0
#endif
