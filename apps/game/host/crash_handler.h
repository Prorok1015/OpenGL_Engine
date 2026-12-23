#pragma once
#include <filesystem>

// What a shipped game leaves behind when it dies (#594): one line in crash.log, written with nothing that could hang a
// broken process; the engine log holds what came before it (it is flushed every second). The signal or the exception
// then goes where it would have gone, so the exit code and the system's dump stay. The stack overflow of a thread other
// than the one that installed the handler writes nothing on POSIX (sigaltstack is per thread).
namespace snk::game_host::detail
{
	void install_crash_handler(const std::filesystem::path& file);
	// The log folder became known: further crashes are written there. The file left behind goes when empty.
	void move_crash_file(const std::filesystem::path& file);
	void remove_crash_handler();
}
