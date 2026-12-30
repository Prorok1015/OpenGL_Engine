#include <snk/game_host/game_host.h>
#include "game_run.h"
#include <utility>

int snk::game_host::run(int argc, char* argv[], std::map<std::string, app::modules::module_entry> compiled_in,
	host_options options)
{
	detail::game_run game{ argc, argv, std::move(compiled_in), options };
	if (game.start()) {
		while (game.step()) {}
	}
	return game.finish();
}
