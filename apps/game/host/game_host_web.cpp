#include <snk/game_host/game_host.h>
#include "game_run.h"
#include <emscripten.h>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace
{
	// main() returns before the first frame, so what the run refers to lives here.
	struct page_run
	{
		page_run(int argc, char* argv[], std::map<std::string, app::modules::module_entry> compiled_in,
			snk::game_host::host_options options)
			: texts(argv, argv + argc), arguments(pointers(texts)), game(argc, arguments.data(), std::move(compiled_in), options)
		{}

		static std::vector<char*> pointers(std::vector<std::string>& texts)
		{
			std::vector<char*> out;
			for (std::string& text : texts) out.push_back(text.data());
			out.push_back(nullptr);
			return out;
		}

		std::vector<std::string> texts;
		std::vector<char*> arguments;
		snk::game_host::detail::game_run game;
	};

	std::unique_ptr<page_run> s_page;

	int close_page()
	{
		const int exit_code = s_page->game.finish();
		s_page.reset();
		return exit_code;
	}

	void frame()
	{
		if (s_page->game.step()) return;
		emscripten_cancel_main_loop();
		emscripten_force_exit(close_page());
	}
}

// The browser calls each frame: the page draws and takes input only between them. Returns at once when the game started.
int snk::game_host::run(int argc, char* argv[], std::map<std::string, app::modules::module_entry> compiled_in,
	host_options options)
{
	s_page = std::make_unique<page_run>(argc, argv, std::move(compiled_in), options);
	if (!s_page->game.start()) {
		return close_page();
	}
	emscripten_set_main_loop(frame, 0, false);
	return 0;
}
