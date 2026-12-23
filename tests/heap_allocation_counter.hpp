#pragma once
// Counts the heap allocations of the calling thread, those the engine's shared library makes too (#1629).
// Under a sanitizer its malloc hook counts them, elsewhere on Linux the operator new of unit_tests, in an MSVC Debug
// build the CRT's allocation hook. The MSVC release CRT has no such hook: a test that needs the counter is left out there.

#include <cstddef>
#include <string>

#if defined(__linux__) || (defined(_MSC_VER) && defined(_DEBUG))
#define SNK_TEST_COUNTS_HEAP 1
#else
#define SNK_TEST_COUNTS_HEAP 0
#endif

#if SNK_TEST_COUNTS_HEAP
namespace test_util
{
	// Counts from its construction to stop() (or its end). One at a time on a thread.
	class heap_allocation_counter
	{
	public:
		heap_allocation_counter();
		~heap_allocation_counter();
		heap_allocation_counter(const heap_allocation_counter&) = delete;
		heap_allocation_counter& operator=(const heap_allocation_counter&) = delete;

		void stop() noexcept;
		std::size_t count() const noexcept;
		std::size_t bytes() const noexcept;
	};

	// The places the last count saw allocate, each with its call stack (a sanitizer build has only the sizes).
	std::string heap_allocation_report();
}
#endif
