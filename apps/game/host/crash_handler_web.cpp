#include "crash_handler.h"

// The browser reports a trap with its own stack: no signals and no crash.log on the web.
namespace snk::game_host::detail
{
	void install_crash_handler(const std::filesystem::path&, const char*, const char*) {}
	void set_crash_game(const char*, const char*) {}
	void move_crash_file(const std::filesystem::path&) {}
	void remove_crash_handler() {}
}
