#include "heap_allocation_counter.hpp"

#if SNK_TEST_COUNTS_HEAP

#include <array>
#include <cstdlib>
#include <format>
#include <new>
#include <stdexcept>

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define SNK_TEST_SANITIZER_HOOKS 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define SNK_TEST_SANITIZER_HOOKS 1
#endif
#endif
#ifndef SNK_TEST_SANITIZER_HOOKS
#define SNK_TEST_SANITIZER_HOOKS 0
#endif

#if defined(_MSC_VER)
#include <crtdbg.h>
#elif SNK_TEST_SANITIZER_HOOKS
#include <sanitizer/allocator_interface.h>
#elif defined(__GLIBC__)
#include <execinfo.h>
#define SNK_TEST_HEAP_BACKTRACE 1
#endif
#ifndef SNK_TEST_HEAP_BACKTRACE
#define SNK_TEST_HEAP_BACKTRACE 0
#endif

namespace
{
	constexpr std::size_t k_reported = 6;
	constexpr int k_frames = 14;

	struct allocation_record
	{
		std::size_t size = 0;
		std::array<void*, k_frames> frames{};
		int frame_count = 0;
	};

	// Constant-initialized: allocations reach it before main and from every thread.
	struct counter_state
	{
		bool counting = false;
		std::size_t count = 0;
		std::size_t bytes = 0;
		std::array<allocation_record, k_reported> records{};
	};
	constinit thread_local counter_state t_state;

	void note_allocation(std::size_t size) noexcept
	{
		counter_state& state = t_state;
		if (!state.counting) {
			return;
		}
		if (state.count < k_reported) {
			allocation_record& record = state.records[state.count];
			record.size = size;
#if SNK_TEST_HEAP_BACKTRACE
			state.counting = false;
			record.frame_count = backtrace(record.frames.data(), k_frames);
			state.counting = true;
#endif
		}
		++state.count;
		state.bytes += size;
	}

#if defined(_MSC_VER)
	// Another tool's hook, in place again once the count ends.
	_CRT_ALLOC_HOOK g_previous_hook = nullptr;

	int __cdecl crt_hook(int type, void* block, std::size_t size, int block_use, long request, const unsigned char* file, int line)
	{
		// The CRT's own blocks may not be looked at from here.
		if (block_use != _CRT_BLOCK && (type == _HOOK_ALLOC || type == _HOOK_REALLOC)) {
			note_allocation(size);
		}
		return g_previous_hook ? g_previous_hook(type, block, size, block_use, request, file, line) : 1;
	}
#elif SNK_TEST_SANITIZER_HOOKS
	void sanitizer_malloc_hook(const volatile void*, std::size_t size) { note_allocation(size); }
	void sanitizer_free_hook(const volatile void*) {}
#endif

	void install()
	{
#if defined(_MSC_VER)
		g_previous_hook = _CrtSetAllocHook(&crt_hook);
#elif SNK_TEST_SANITIZER_HOOKS
		static const int installed = __sanitizer_install_malloc_and_free_hooks(&sanitizer_malloc_hook, &sanitizer_free_hook);
		if (installed == 0) {
			throw std::runtime_error("the sanitizer did not take the malloc hook");
		}
#elif SNK_TEST_HEAP_BACKTRACE
		// The first call loads the unwinder, which allocates.
		std::array<void*, 1> frame{};
		(void)backtrace(frame.data(), 1);
#endif
	}
}

test_util::heap_allocation_counter::heap_allocation_counter()
{
	install();
	t_state = {};
	t_state.counting = true;
}

test_util::heap_allocation_counter::~heap_allocation_counter()
{
	stop();
}

void test_util::heap_allocation_counter::stop() noexcept
{
	if (!t_state.counting) {
		return;
	}
	t_state.counting = false;
#if defined(_MSC_VER)
	_CrtSetAllocHook(g_previous_hook);
	g_previous_hook = nullptr;
#endif
}

std::size_t test_util::heap_allocation_counter::count() const noexcept
{
	return t_state.count;
}

std::size_t test_util::heap_allocation_counter::bytes() const noexcept
{
	return t_state.bytes;
}

std::string test_util::heap_allocation_report()
{
	std::string text;
	for (std::size_t i = 0; i < k_reported && i < t_state.count; ++i) {
		const allocation_record& record = t_state.records[i];
		text += std::format("allocation {}: {} bytes\n", i, record.size);
#if SNK_TEST_HEAP_BACKTRACE
		if (char** symbols = backtrace_symbols(record.frames.data(), record.frame_count)) {
			for (int frame = 0; frame < record.frame_count; ++frame) {
				text += std::format("    {}\n", symbols[frame]);
			}
			std::free(symbols);
		}
#endif
	}
	return text;
}

#if !defined(_MSC_VER) && !SNK_TEST_SANITIZER_HOOKS
// The operators of the whole test program, and of the engine's shared library, which takes them from the executable.
// The array and nothrow forms of the standard library call these.
namespace
{
	void* allocate(std::size_t size, std::size_t alignment)
	{
		note_allocation(size);
		void* block = nullptr;
		if (alignment <= __STDCPP_DEFAULT_NEW_ALIGNMENT__) {
			block = std::malloc(size == 0 ? 1 : size);
		} else if (posix_memalign(&block, alignment, size == 0 ? 1 : size) != 0) {
			block = nullptr;
		}
		if (!block) {
			throw std::bad_alloc();
		}
		return block;
	}
}

void* operator new(std::size_t size) { return allocate(size, __STDCPP_DEFAULT_NEW_ALIGNMENT__); }
void* operator new(std::size_t size, std::align_val_t alignment) { return allocate(size, static_cast<std::size_t>(alignment)); }
void operator delete(void* block) noexcept { std::free(block); }
void operator delete(void* block, std::size_t) noexcept { std::free(block); }
void operator delete(void* block, std::align_val_t) noexcept { std::free(block); }
void operator delete(void* block, std::size_t, std::align_val_t) noexcept { std::free(block); }
#endif

#endif
