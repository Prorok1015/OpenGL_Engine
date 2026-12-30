#include <snk/game_host/game_host.h>
#include "game_run.h"
#include "player_files_web.h"
#include <emscripten.h>
#include <emscripten/eventloop.h>
#include <emscripten/html5.h>
#include <map>
#include <memory>
#include <optional>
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
		std::optional<snk::game_host::detail::player_files> files;
	};

	std::unique_ptr<page_run> s_page;

	void end_page()
	{
		const int exit_code = s_page->game.finish();
		const auto exit = [exit_code] {
			s_page.reset();
			emscripten_force_exit(exit_code);
		};
		if (s_page->files) {
			s_page->files->close(exit);
		} else {
			exit();
		}
	}

	void frame()
	{
		if (s_page->game.step()) {
			s_page->files->frame();
			return;
		}
		emscripten_cancel_main_loop();
		emscripten_set_visibilitychange_callback(nullptr, false, nullptr);
		end_page();
	}

	bool on_visibility(int, const EmscriptenVisibilityChangeEvent* event, void*)
	{
		if (event->hidden) s_page->files->page_hidden();
		return false;
	}

	void start_page()
	{
		s_page->game.before_modules([](ds::app_data_storage& services) { s_page->files.emplace(services); });
		if (!s_page->game.start()) {
			end_page();
			return;
		}
		s_page->files->keep_now();
		emscripten_set_visibilitychange_callback(nullptr, false, on_visibility);
		emscripten_set_main_loop(frame, 0, false);
	}
}

// The browser calls each frame: the page draws and takes input only between them. Returns before the game starts, which
// waits for the files of the player.
int snk::game_host::run(int argc, char* argv[], std::map<std::string, app::modules::module_entry> compiled_in,
	host_options options)
{
	s_page = std::make_unique<page_run>(argc, argv, std::move(compiled_in), options);
	// Until emscripten_force_exit: main() returns now.
	emscripten_runtime_keepalive_push();
	detail::player_files::load(start_page);
	return 0;
}
