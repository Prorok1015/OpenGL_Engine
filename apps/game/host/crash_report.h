#pragma once
#include <cstddef>

// What crash.log says of the dying thread (#1867), written piece by piece with no memory asked for and no lock of ours:
// a broken process keeps what was written before it broke again.
namespace snk::game_host::detail
{
	using raw_writer = void (*)(const char* text, std::size_t size);

	// On the main thread, before a crash: what the calls below need and could not load then.
	void prepare_crash_report();
	// "thread: 'snk-io-0' (id 4242)"; the thread of prepare_crash_report is 'main'.
	void write_crash_thread(raw_writer write);
	// "stack:", a line "<file>+0x<offset>" for every call, then a line for every file named there with the id of its symbols
	// (.pdb: GUID and age, as symbol servers have it; Linux: the build id). Files are named without their folders.
	void write_crash_stack(raw_writer write);
}
