#pragma once
#include <snk/game_host/game_host.h>
#include <snk/application/app_module_interface.h>
#include <chrono>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

// The shipping host's own module (#591): loads the project's start level on the first frames and ends the run when
// that is asked for or the level cannot be had.
namespace snk::game_host
{
	// What the run came to; run() reads it after the loop, before shutdown removes it.
	struct run_outcome
	{
		int exit_code = 0;
		// The start level loaded: the game ran.
		bool started = false;
	};

	// The pack a packaged game lies next to: "<game>.pak" beside "<game>.exe" (any letter case) or "<game>". Empty when there is
	// none.
	std::filesystem::path pack_beside(const std::filesystem::path& executable);

	// Why a run with no --project and no pack beside the executable cannot start. A player who starts the game knows neither
	// option: they are named only to who gave --headless.
	std::string no_project_reason(const std::filesystem::path& executable, bool headless);

	// The longest a level may keep its first picture back: game/first_picture_wait_seconds, else the project's first_picture_wait,
	// else 5 seconds.
	std::chrono::duration<float> first_picture_wait(const ds::app_data_storage& data);
	// False for a run nobody looks at, which has to go on at once: without a window, in deterministic time, or one that ends with
	// its level.
	bool shows_pictures(ds::app_data_storage& data);
	// Puts a gs::first_picture into the storage and tells it of every level the game goes to.
	void hold_pictures(ds::app_data_storage& data);

	class game_host_module final : public app::modules::module_interface
	{
	public:
		void register_services(ds::app_data_storage& data) override;
		void initialize_services(ds::app_data_storage& data) override;
		void shutdown_services(ds::app_data_storage& data) override;

		std::string_view name() const override { return "game_host"; }
		std::vector<std::string_view> depends_on() const override { return { "core", "engine" }; }
	};
}
