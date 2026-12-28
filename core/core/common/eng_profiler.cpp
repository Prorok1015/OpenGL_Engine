#include <snk/common/eng_profiler.h>
#include <snk/common/logger/engine_log.h>

#include <atomic>
#include <mutex>
#include <algorithm>
#include <unordered_map>
#include <set>
#include <string>

namespace ds
{
	namespace
	{
		struct thread_registry
		{
			std::mutex mutex;
			std::vector<profiler_thread_data*> threads;
		};

		// Never destroyed: a detached thread may end after the statics are gone.
		thread_registry& registry()
		{
			static thread_registry& all = *new thread_registry;
			return all;
		}

		std::atomic<uint64_t> g_frame{ 0 };
		std::atomic<uint64_t> g_forgotten{ 0 };
		std::atomic<std::thread::id> g_frame_thread{};

		struct registered_thread_data : profiler_thread_data
		{
			registered_thread_data()
			{
				const std::lock_guard lock(registry().mutex);
				registry().threads.push_back(this);
			}

			~registered_thread_data()
			{
				const std::lock_guard lock(registry().mutex);
				std::erase(registry().threads, this);
			}
		};

		template<typename Filter>
		std::vector<profile_entry> collect(Filter&& wanted)
		{
			// Held to the end: a thread that finishes waits with its entries until they are read.
			const std::lock_guard lock(registry().mutex);
			std::vector<profile_entry> result;
			for (const profiler_thread_data* thread : registry().threads) {
				const std::lock_guard thread_lock(thread->mutex);
				const uint32_t count = thread->entry_count();
				const uint32_t oldest = thread->write_index - count;
				for (uint32_t i = 0; i < count; ++i) {
					const profile_entry& entry = thread->entries[(oldest + i) % PROFILER_RING_BUFFER_SIZE];
					if (wanted(entry)) result.push_back(entry);
				}
			}
			return result;
		}
	} // anonymous namespace

	profiler_thread_data& profiler_get_thread_data()
	{
		thread_local registered_thread_data tls_data;
		return tls_data;
	}

	void profiler_mark_frame(const char* /*name*/)
	{
		auto& td = profiler_get_thread_data();

		// Frame boundary management only — no entry push.
		// Frame timing should be captured via PROFILE_SCOPE at the call site.
		g_frame_thread = std::this_thread::get_id();
		td.frame_number = ++g_frame;
		td.current_depth = 0;
	}

	std::vector<profile_entry> profiler_snapshot()
	{
		return collect([](const profile_entry&) { return true; });
	}

	std::vector<profile_entry> profiler_snapshot_frame(uint64_t frame_number)
	{
		return collect([frame_number](const profile_entry& entry) { return entry.frame_number == frame_number; });
	}

	uint64_t profiler_current_frame()
	{
		return g_frame;
	}

	std::vector<profile_entry> profiler_last_frame_entries()
	{
		uint64_t frame = profiler_current_frame();
		if (frame == 0) return {};
		return profiler_snapshot_frame(frame - 1);
	}

	std::vector<zone_stats> profiler_last_frame_stats()
	{
		uint64_t frame = profiler_current_frame();
		if (frame == 0) return {};

		// Get entries from the previous completed frame
		auto entries = profiler_snapshot_frame(frame - 1);

		std::unordered_map<const char*, zone_stats> stats_map;
		for (auto& e : entries) {
			if (!e.name) continue;
			auto& s = stats_map[e.name];
			s.name = e.name;
			s.total_us += e.duration_us;
			s.max_us = std::max(s.max_us, e.duration_us);
			s.timeline = e.timeline;
			++s.call_count;
		}

		std::vector<zone_stats> result;
		result.reserve(stats_map.size());
		for (auto& [_, s] : stats_map) {
			result.push_back(s);
		}

		// Sort by total time descending
		std::sort(result.begin(), result.end(),
			[](const zone_stats& a, const zone_stats& b) { return a.total_us > b.total_us; });

		return result;
	}

	void profiler_forget_entries()
	{
		const std::lock_guard lock(registry().mutex);
		for (profiler_thread_data* thread : registry().threads) {
			const std::lock_guard thread_lock(thread->mutex);
			thread->write_index = 0;
		}
		++g_forgotten;
	}

	uint64_t profiler_forgotten_count()
	{
		return g_forgotten;
	}

	std::thread::id profiler_frame_thread()
	{
		return g_frame_thread;
	}

	const char* profiler_name(std::string_view text)
	{
		struct name_pool
		{
			std::mutex mutex;
			std::set<std::string, std::less<>> names;
		};
		static name_pool& pool = *new name_pool;
		const std::lock_guard lock(pool.mutex);
		auto it = pool.names.find(text);
		if (it == pool.names.end()) it = pool.names.emplace(text).first;
		return it->c_str();
	}

	void profiler_dump_to_log()
	{
		auto stats = profiler_last_frame_stats();
		if (stats.empty()) {
			egLOG_INFO("profiler", "No profiler data for last frame");
			return;
		}

		uint64_t frame = profiler_current_frame();
		egLOG_INFO("profiler", "=== Profiler dump (frame {}) ===", frame - 1);
		egLOG_INFO("profiler", "{:<30s} {:>10s} {:>10s} {:>10s} {:>6s}",
			"Zone", "Total(us)", "Avg(us)", "Max(us)", "Calls");

		for (auto& s : stats) {
			egLOG_INFO("profiler", "{:<30s} {:>10.1f} {:>10.1f} {:>10.1f} {:>6d}",
				s.name, s.total_us, s.avg_us(), s.max_us, s.call_count);
		}

		egLOG_INFO("profiler", "=== End profiler dump ===");
	}

} // namespace ds
