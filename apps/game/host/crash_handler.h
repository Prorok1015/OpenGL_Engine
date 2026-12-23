#pragma once
#include <filesystem>

// What a shipped game leaves behind when it dies (#594): the run and the reason in crash.log, written with nothing that
// could hang a broken process; the engine log holds what came before (it is flushed every second). The signal or the
// exception then goes where it would have gone, so the exit code and the system's dump stay. The stack kept for a stack
// overflow is the installing thread's alone (sigaltstack, SetThreadStackGuarantee): another thread's writes nothing.
namespace snk::game_host::detail
{
	// `program`: what the run is told as, beside its process id and start time.
	void install_crash_handler(const std::filesystem::path& file, const char* program);
	// The log folder became known: further crashes are written there. The file left behind goes when empty.
	void move_crash_file(const std::filesystem::path& file);
	void remove_crash_handler();
}
