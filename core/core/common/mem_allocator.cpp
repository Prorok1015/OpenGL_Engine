#include <snk/common/mem_allocator.h>
#include <snk/common/eng_memory_report.h>
#include <atomic>
#include <cstddef>
#include <snk/common/mem_linear_allocator.h>
#include <snk/common/mem_debug_resource.h>
#include <snk/common/logger/engine_log.h>

namespace {

	constexpr std::size_t default_frame_capacity = 2 * 1024 * 1024; // 2 MB

	std::atomic<std::uint64_t> held_bytes{ 0 };
	std::atomic<std::uint64_t> held_buffers{ 0 };

	struct frame_allocator_storage
	{
		ds::linear_resource linear;
#ifndef NDEBUG
		ds::debug_resource  debug;
#endif

		explicit frame_allocator_storage(std::size_t capacity)
			: linear(capacity)
#ifndef NDEBUG
			, debug(&linear)
#endif
		{
			egLOG_INFO("memory/frame_allocator", "Frame allocator initialized: {} bytes", capacity);
			held_bytes += linear.capacity();
			++held_buffers;
		}

		~frame_allocator_storage()
		{
			held_bytes -= linear.capacity();
			--held_buffers;
		}
		frame_allocator_storage(const frame_allocator_storage&) = delete;
		frame_allocator_storage& operator=(const frame_allocator_storage&) = delete;

		std::pmr::memory_resource* resource() noexcept
		{
#ifndef NDEBUG
			return &debug;
#else
			return &linear;
#endif
		}

		void reset() noexcept
		{
			note_peak();
#ifndef NDEBUG
			auto leaks = debug.report_leaks();
			if (leaks > 0) {
				egLOG_WARN("memory/frame_allocator", "Frame allocator: {} leaked allocations before reset", leaks);
			}
#endif
			linear.reset();
		}

		void note_peak() noexcept
		{
			if (linear.used() > peak) {
				peak = linear.used();
			}
		}

		std::size_t peak = 0;
	};

	frame_allocator_storage& get_storage()
	{
		thread_local frame_allocator_storage storage(default_frame_capacity);
		return storage;
	}

} // anonymous namespace

namespace ds {

	std::pmr::memory_resource* frame_allocator()
	{
		return get_storage().resource();
	}

	void frame_allocator_reset()
	{
		get_storage().reset();
	}

	frame_allocator_stats frame_allocator_usage()
	{
		auto& storage = get_storage();
		storage.note_peak();
		return { storage.linear.used(), storage.peak, storage.linear.capacity(), storage.linear.overflow_block_count() };
	}

	frame_allocator_buffers frame_allocator_held()
	{
		return { held_bytes.load(), held_buffers.load() };
	}

} // namespace ds
