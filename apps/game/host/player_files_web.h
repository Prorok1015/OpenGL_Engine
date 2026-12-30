#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

namespace ds { class app_data_storage; }
namespace res { class folder_keeper; }

// The saves and the settings of the player over reloads of the page (#2281): user:// is memory, its copy is in the
// browser's storage (apps/game/web/player_files.js).
namespace snk::game_host::detail
{
	class player_files
	{
	public:
		// Puts the kept files back, then calls `done`: also when the storage did not open, the game then runs without it.
		static void load(std::function<void()> done);

		// The services of the engine are up, no game module is: from now on "saved" means kept.
		explicit player_files(ds::app_data_storage& services);

		// What was written while the game started and nobody asked for.
		void keep_now();
		// Once a frame: looks now and then whether the settings were written, nobody waits for those.
		void frame();
		// The page is hidden and may never come back: writes what waits and keeps it.
		void page_hidden();
		// After the services are gone, which write the settings once more. `done` in any case, once nothing is copied.
		void close(std::function<void()> done);

	private:
		std::uint64_t settings_stamp() const;

		ds::app_data_storage& m_services;
		std::filesystem::path m_settings;
		std::shared_ptr<res::folder_keeper> m_keeper;
		std::uint64_t m_kept_stamp = 0;
		int m_frames = 0;
	};
}
