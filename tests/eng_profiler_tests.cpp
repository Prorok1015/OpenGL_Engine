#include <boost/test/unit_test.hpp>
#include <snk/common/eng_profiler.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <string_view>
#include <thread>
#include <vector>

BOOST_AUTO_TEST_SUITE(ProfilerTests)

BOOST_AUTO_TEST_CASE(ScopedZone_DurationPositive)
{
	auto& td = ds::profiler_get_thread_data();
	uint32_t before = td.write_index;

	{
		ds::scoped_profiler_zone zone("TestZone");
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}

	BOOST_TEST(td.write_index == before + 1);
	auto& entry = td.entries[(td.write_index - 1) % ds::PROFILER_RING_BUFFER_SIZE];
	BOOST_TEST(entry.duration_us > 0.0f);
	BOOST_TEST(std::string(entry.name) == "TestZone");
}

BOOST_AUTO_TEST_CASE(ScopedZone_NestedDepth)
{
	auto& td = ds::profiler_get_thread_data();
	uint32_t before = td.write_index;

	{
		ds::scoped_profiler_zone outer("Outer");
		{
			ds::scoped_profiler_zone inner("Inner");
		}
		// inner wrote at before, outer not yet
	}
	// now outer wrote at before+1

	BOOST_TEST(td.write_index == before + 2);

	// Inner was pushed first (destroyed first in nested scope)
	auto& inner_entry = td.entries[(before) % ds::PROFILER_RING_BUFFER_SIZE];
	auto& outer_entry = td.entries[(before + 1) % ds::PROFILER_RING_BUFFER_SIZE];

	BOOST_TEST(std::string(inner_entry.name) == "Inner");
	BOOST_TEST(inner_entry.depth == 1);

	BOOST_TEST(std::string(outer_entry.name) == "Outer");
	BOOST_TEST(outer_entry.depth == 0);
}

BOOST_AUTO_TEST_CASE(RingBuffer_WrapsCorrectly)
{
	auto& td = ds::profiler_get_thread_data();

	// Push more than buffer size
	for (uint32_t i = 0; i < ds::PROFILER_RING_BUFFER_SIZE + 100; ++i) {
		td.push_entry("Wrap", static_cast<float>(i));
	}

	BOOST_TEST(td.entry_count() == ds::PROFILER_RING_BUFFER_SIZE);

	// Oldest entry should be 100 (the first 100 were overwritten)
	uint32_t start = td.write_index % ds::PROFILER_RING_BUFFER_SIZE;
	BOOST_TEST(td.entries[start].duration_us == 100.0f);
}

BOOST_AUTO_TEST_CASE(FrameMark_IncrementsFrameNumber)
{
	auto& td = ds::profiler_get_thread_data();
	uint64_t frame_before = td.frame_number;

	ds::profiler_mark_frame("TestFrame");
	BOOST_TEST(td.frame_number == frame_before + 1);

	ds::profiler_mark_frame("TestFrame");
	BOOST_TEST(td.frame_number == frame_before + 2);
}

BOOST_AUTO_TEST_CASE(FrameMark_DoesNotPushEntry)
{
	auto& td = ds::profiler_get_thread_data();

	// profiler_mark_frame only manages frame boundaries (increments frame_number,
	// resets depth). It does NOT push an entry — timing is done via PROFILE_SCOPE.
	ds::profiler_mark_frame("Frame");
	uint32_t idx_after = td.write_index;

	ds::profiler_mark_frame("Frame");
	BOOST_TEST(td.write_index == idx_after);
}

BOOST_AUTO_TEST_CASE(Snapshot_ReturnsEntries)
{
	(void)ds::profiler_get_thread_data();

	{
		ds::scoped_profiler_zone zone("SnapshotTest");
	}

	auto snapshot = ds::profiler_snapshot();
	BOOST_TEST(snapshot.size() > 0u);

	bool found = false;
	for (auto& e : snapshot) {
		if (e.name && std::string(e.name) == "SnapshotTest") {
			found = true;
			break;
		}
	}
	BOOST_TEST(found);
}

namespace {

bool holds(const std::vector<ds::profile_entry>& entries, std::string_view name)
{
	return std::ranges::any_of(entries, [&](const ds::profile_entry& entry) { return entry.name && entry.name == name; });
}

void wait_for(const std::atomic<bool>& flag)
{
	while (!flag) std::this_thread::yield();
}

}

// #1810: its entries lie in the memory of the thread, which goes with it.
BOOST_AUTO_TEST_CASE(Snapshot_ReadsAThreadWhileItRuns_NotAfterItEnded)
{
	std::atomic<bool> zone_ended{ false };
	std::atomic<bool> may_end{ false };
	std::jthread worker([&] {
		{
			ds::scoped_profiler_zone zone("Short life");
		}
		zone_ended = true;
		wait_for(may_end);
	});
	wait_for(zone_ended);
	BOOST_TEST(holds(ds::profiler_snapshot(), "Short life"));
	may_end = true;
	worker.join();
	BOOST_TEST(!holds(ds::profiler_snapshot(), "Short life"));
}

// For the TSan run: threads write and end while another one reads.
BOOST_AUTO_TEST_CASE(Snapshot_WhileOtherThreadsWriteAndEnd)
{
	std::atomic<bool> stop{ false };
	std::atomic<bool> writes{ false };
	std::vector<std::jthread> threads;
	for (int i = 0; i < 3; ++i) {
		threads.emplace_back([&] {
			while (!stop) {
				std::jthread([] { ds::scoped_profiler_zone zone("Brief"); }).join();
				ds::scoped_profiler_zone zone("Busy");
				writes = true;
			}
		});
	}
	wait_for(writes);
	bool whole = true;
	for (int i = 0; i < 50; ++i) {
		for (const ds::profile_entry& entry : ds::profiler_snapshot()) whole = whole && entry.name != nullptr && entry.duration_us >= 0.f;
	}
	stop = true;
	threads.clear();
	BOOST_TEST(whole);
}

BOOST_AUTO_TEST_CASE(AZoneOfAWorker_IsInTheFrameItEndedIn)
{
	std::atomic<bool> zone_open{ false };
	std::atomic<bool> may_close{ false };
	std::atomic<bool> zone_ended{ false };
	std::atomic<bool> may_end{ false };
	std::jthread worker([&] {
		{
			ds::scoped_profiler_zone zone("Worker over a frame");
			zone_open = true;
			wait_for(may_close);
		}
		zone_ended = true;
		wait_for(may_end);
	});
	wait_for(zone_open);
	const uint64_t began = ds::profiler_current_frame();
	ds::profiler_mark_frame("Frame");
	may_close = true;
	wait_for(zone_ended);
	ds::profiler_mark_frame("Frame");
	const std::vector<ds::profile_entry> entries = ds::profiler_snapshot();
	may_end = true;
	const auto ended = std::ranges::find_if(entries, [](const ds::profile_entry& entry) {
		return entry.name && std::string_view(entry.name) == "Worker over a frame";
	});
	BOOST_REQUIRE((ended != entries.end()));
	BOOST_TEST(ended->frame_number == began + 1);
}

// #2147
BOOST_AUTO_TEST_CASE(SelfTimes_AddUpToTheTopLevelZonesOfTheThread)
{
	const std::thread::id frame_thread = std::this_thread::get_id();
	const std::thread::id worker;
	const auto zone = [](const char* name, float us, uint8_t depth, std::thread::id thread, ds::profiler_timeline timeline = ds::profiler_timeline::cpu) {
		return ds::profile_entry{ name, us, depth, timeline, 1, thread };
	};
	const char* const draw = "Draw";
	const std::vector<ds::profile_entry> entries{
		zone(draw, 10.0f, 2, frame_thread),
		zone("Decode", 500.0f, 0, worker),
		zone(draw, 20.0f, 2, frame_thread),
		zone("Render", 50.0f, 1, frame_thread),
		zone("[GPU] Draw", 300.0f, 1, frame_thread, ds::profiler_timeline::gpu),
		zone("Update", 30.0f, 1, frame_thread),
		zone("Frame", 100.0f, 0, frame_thread),
		zone("After", 5.0f, 0, frame_thread),
	};
	const std::vector<ds::zone_self_time> self = ds::profiler_self_times(entries, frame_thread);
	const auto of = [&](std::string_view name) {
		const auto it = std::ranges::find_if(self, [&](const ds::zone_self_time& z) { return name == z.name; });
		return it == self.end() ? -1.0f : it->self_us;
	};
	BOOST_TEST(self.size() == 5u);
	BOOST_TEST(of("Draw") == 30.0f);
	BOOST_TEST(of("Render") == 20.0f);
	BOOST_TEST(of("Update") == 30.0f);
	BOOST_TEST(of("Frame") == 20.0f);
	BOOST_TEST(of("After") == 5.0f);
	float sum = 0.0f;
	for (const ds::zone_self_time& z : self) sum += z.self_us;
	BOOST_TEST(sum == 105.0f);
}

BOOST_AUTO_TEST_CASE(Macro_ProfileScope_Compiles)
{
	PROFILE_SCOPE("MacroTest");
	// If this compiles, the macro works
	BOOST_TEST(true);
}

BOOST_AUTO_TEST_CASE(Macro_ProfileFunction_Compiles)
{
	PROFILE_FUNCTION();
	BOOST_TEST(true);
}

BOOST_AUTO_TEST_CASE(Macro_ProfileFrame_Compiles)
{
	PROFILE_FRAME("TestFrame");
	BOOST_TEST(true);
}

BOOST_AUTO_TEST_CASE(CurrentFrame_ReturnsValue)
{
	uint64_t frame = ds::profiler_current_frame();
	ds::profiler_mark_frame("Frame");
	BOOST_TEST(ds::profiler_current_frame() == frame + 1);
}

BOOST_AUTO_TEST_SUITE_END()
