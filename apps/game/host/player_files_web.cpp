#include "player_files_web.h"
#include <snk/common/ds/ds_store.hpp>
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/game/gs_user_settings_file.h>
#include <snk/resource/res_folder_keeper.h>
#include <snk/resource/res_save_service.h>
#include <snk/resource/res_system.h>
#include <chrono>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

extern "C" {
	// apps/game/web/player_files.js. `done` gets an empty text, or what went wrong.
	void snk_player_files_load(void (*done)(const char* error));
	void snk_player_files_keep(const char* folders, void (*done)(const char* error));
}

namespace
{
	constexpr int k_frames_between_looks = 60;

	std::function<void()> s_loaded;
	std::function<void()> s_closed;
	std::weak_ptr<res::folder_keeper> s_keeper;

	void on_loaded(const char* error)
	{
		if (*error != '\0') egLOG_WARN("save", "the game runs without saves of before, new ones go with the page: {}", error);
		std::exchange(s_loaded, nullptr)();
	}

	void on_kept(const char* error)
	{
		// It is tried again and again: told once.
		static std::string told;
		if (told != error) {
			told = error;
			if (!told.empty()) egLOG_WARN("save", "{}", told);
		}
		const std::shared_ptr<res::folder_keeper> keeper = s_keeper.lock();
		if (keeper) keeper->finished(error);
		if (s_closed && (!keeper || !keeper->busy())) std::exchange(s_closed, nullptr)();
	}
}

void snk::game_host::detail::player_files::load(std::function<void()> done)
{
	s_loaded = std::move(done);
	snk_player_files_load(on_loaded);
}

snk::game_host::detail::player_files::player_files(ds::app_data_storage& services) : m_services(services)
{
	const std::vector<std::filesystem::path> roots = services.require<res::resource_system>().mount_roots(res::tag::user);
	if (roots.empty()) return;
	m_settings = roots.back() / "settings";
	// Not the logs beside them.
	std::string folders = fs_paths::utf8_of(roots.back() / "saves") + '\n' + fs_paths::utf8_of(m_settings);
	m_keeper = std::make_shared<res::folder_keeper>([folders = std::move(folders)] { snk_player_files_keep(folders.c_str(), on_kept); });
	s_keeper = m_keeper;
	services.require<res::save_service>().set_keeper(m_keeper);
	m_kept_stamp = settings_stamp();
}

void snk::game_host::detail::player_files::keep_now()
{
	if (!m_keeper) return;
	m_kept_stamp = settings_stamp();
	m_keeper->request();
}

void snk::game_host::detail::player_files::frame()
{
	if (!m_keeper) return;
	m_keeper->retry(std::chrono::steady_clock::now());
	if (++m_frames < k_frames_between_looks) return;
	m_frames = 0;
	if (const std::uint64_t stamp = settings_stamp(); stamp != m_kept_stamp) {
		m_kept_stamp = stamp;
		m_keeper->request();
	}
}

void snk::game_host::detail::player_files::page_hidden()
{
	if (!m_keeper) return;
	m_services.require<gs::user_settings>().save_if_changed();
	m_services.require<res::save_service>().flush();
	keep_now();
}

void snk::game_host::detail::player_files::close(std::function<void()> done)
{
	if (!m_keeper) {
		done();
		return;
	}
	s_closed = std::move(done);
	m_keeper->request();
}

// Another number after any file of the settings was written.
std::uint64_t snk::game_host::detail::player_files::settings_stamp() const
{
	std::uint64_t stamp = 0;
	std::error_code ec;
	for (std::filesystem::recursive_directory_iterator it(m_settings, ec), end; !ec && it != end; it.increment(ec)) {
		if (!it->is_regular_file(ec)) continue;
		const auto written = static_cast<std::uint64_t>(it->last_write_time(ec).time_since_epoch().count());
		stamp = stamp * 1099511628211u + written + it->file_size(ec);
	}
	return stamp;
}
