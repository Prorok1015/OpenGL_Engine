#include <snk/audio/aud_device_output.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/text_escape.h>
#include <algorithm>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <string>
#include <system_error>
#include <utility>
#include <vector>
// Last: it brings windows.h.
#include <snk/common/core_thread_utils.hpp>

namespace
{
	using clock_type = std::chrono::steady_clock;

	constexpr float k_shortest_frame = 0.001f;
	constexpr std::size_t k_longest_name = 128;
	constexpr std::size_t k_longest_reason = 256;

	enum class wish : std::uint8_t { rest, play, quit };

	struct news
	{
		enum class kind : std::uint8_t { opened, failed, lost, moved };

		kind what = kind::opened;
		aud::sound_device::description device{};
		std::string reason{};
		// Lost again before it had played steadily: the first loss was told.
		bool again = false;
	};
}

// The thread touches nothing but this: it may outlive the engine's services (EPIC-75, #1974).
struct aud::device_output::shared
{
	shared(std::unique_ptr<sound_device> which, const device_times& how_long) : device(std::move(which)), times(how_long) {}

	void run()
	{
		core::thread::set_current_name("snk-audio");
		std::unique_lock lock(mutex);
		while (wanted != wish::quit) {
			if (state == device_state::playing) {
				watch(lock);
			} else if (wanted == wish::play && clock_type::now() >= next_try) {
				try_to_play(lock);
			} else if (wanted == wish::play) {
				wake.wait_until(lock, next_try, [this] { return wanted != wish::play; });
			} else {
				wake.wait(lock, [this] { return wanted != wish::rest; });
			}
		}
		lock.unlock();
		device->close();
		lock.lock();
		finished = true;
		wake.notify_all();
	}

	void watch(std::unique_lock<std::mutex>& lock)
	{
		if (stalled || !device->is_running()) {
			lose(lock);
			return;
		}
		if (wanted == wish::rest) {
			state = device_state::resting;
			pause = times.first_retry;
			lock.unlock();
			device->stop();
			lock.lock();
			return;
		}
		if (device->take_moved()) {
			lock.unlock();
			std::string now = device->name();
			lock.lock();
			name = now;
			told.push_back({ .what = news::kind::moved, .device = { .name = std::move(now) } });
		}
		wake.wait_for(lock, times.poll, [this] { return wanted != wish::play || stalled; });
	}

	void lose(std::unique_lock<std::mutex>& lock)
	{
		stalled = false;
		state = device_state::missing;
		++losses;
		const bool was_steady = clock_type::now() - started >= times.steady && feed.blocks() != blocks_before;
		if (was_steady) loses_again = false;
		told.push_back({ .what = news::kind::lost, .device = { .name = std::exchange(name, {}) }, .again = std::exchange(loses_again, true) });
		if (was_steady) {
			pause = times.first_retry;
			next_try = clock_type::now();
		} else {
			back_off();
		}
		close(lock);
	}

	void try_to_play(std::unique_lock<std::mutex>& lock)
	{
		const bool rested = opened;
		state = device_state::opening;
		blocks_before = feed.blocks();
		lock.unlock();
		sound_device::description found;
		std::string reason;
		bool plays = false;
		try {
			if (!rested) found = device->open(feed, sample_rate);
			device->start();
			plays = true;
		} catch (const std::exception& error) {
			reason = error.what();
		}
		lock.lock();
		if (plays) {
			opened = true;
			started = clock_type::now();
			state = device_state::playing;
			if (rested) return;
			name = found.name;
			told.push_back({ .what = news::kind::opened, .device = std::move(found) });
			return;
		}
		close(lock);
		// One that rested may be gone since: another may be there now.
		if (rested) {
			name.clear();
			return;
		}
		state = device_state::missing;
		told.push_back({ .what = news::kind::failed, .reason = std::move(reason) });
		back_off();
	}

	void close(std::unique_lock<std::mutex>& lock)
	{
		opened = false;
		lock.unlock();
		device->close();
		lock.lock();
	}

	void back_off()
	{
		next_try = clock_type::now() + pause;
		pause = std::min(2 * pause, times.longest_retry);
	}

	device_feed feed;
	const std::unique_ptr<sound_device> device;
	const device_times times;
	std::uint32_t sample_rate = 0;

	// Guards what follows. Never held while the device is asked for anything that may take long.
	std::mutex mutex;
	std::condition_variable wake;
	wish wanted = wish::rest;
	bool stalled = false;
	bool finished = false;
	device_state state = device_state::resting;
	std::string name;
	std::uint32_t losses = 0;
	std::vector<news> told;

	// Of the thread.
	bool opened = false;
	bool loses_again = false;
	std::uint32_t blocks_before = 0;
	std::chrono::milliseconds pause = times.first_retry;
	clock_type::time_point next_try{};
	clock_type::time_point started{};
};

aud::device_output::device_output(std::unique_ptr<sound_device> device, const device_times& times)
	: m_times(times), m_shared(std::make_shared<shared>(std::move(device), times)), m_silence(times.idle_seconds)
{
}

aud::device_output::~device_output()
{
	if (m_silence == 0.f) {
		m_shared->feed.fade_out(m_times.fade_out);
	} else {
		m_shared->feed.shut();
	}
	if (!m_thread.joinable()) return;
	std::unique_lock lock(m_shared->mutex);
	m_shared->wanted = wish::quit;
	m_shared->wake.notify_all();
	const bool finished = m_shared->wake.wait_for(lock, m_times.close, [this] { return m_shared->finished; });
	lock.unlock();
	if (finished) {
		m_thread.join();
	} else {
		egLOG_WARN("audio", "the sound device does not answer: it is left to the system");
		m_thread.detach();
	}
}

void aud::device_output::ask_for(bool sound, std::uint32_t sample_rate)
{
	if (m_asked == sound || m_no_thread) return;
	m_asked = sound;
	if (sound) m_patience = m_times.patience_seconds;
	{
		const std::lock_guard lock(m_shared->mutex);
		m_shared->wanted = sound ? wish::play : wish::rest;
	}
	if (m_thread.joinable()) {
		m_shared->wake.notify_all();
		return;
	}
	m_shared->sample_rate = sample_rate;
	try {
		m_thread = std::thread([state = m_shared] { state->run(); });
	} catch (const std::system_error& error) {
		m_no_thread = true;
		m_shared->state = device_state::missing;
		egLOG_WARN("audio", "no thread for the sound device, the game has no sound: {}", error.what());
	}
}

void aud::device_output::say_news()
{
	std::unique_lock lock(m_shared->mutex);
	if (m_shared->told.empty()) return;
	// After the return: a debug build of MSVC allocates for an empty vector too, and this runs every frame.
	const std::vector<news> told = std::exchange(m_shared->told, {});
	lock.unlock();
	for (const news& one : told) {
		// Without a device at hand the sounds go on in time, also while it is tried again.
		if (one.what == news::kind::failed || one.what == news::kind::lost) m_patience = 0.f;
		const std::string name = text_escape::escaped_text(one.device.name, k_longest_name);
		switch (one.what) {
		case news::kind::opened:
			egLOG_INFO("audio", "the sound goes to '{}': {} Hz, {:.0f} ms", name, one.device.sample_rate, one.device.latency_ms);
			break;
		case news::kind::moved:
			egLOG_INFO("audio", "the system sent the sound to another device, its default is '{}' now", name);
			break;
		case news::kind::lost:
			if (one.again) break;
			egLOG_WARN("audio", "the sound device '{}' is gone, another one is looked for", name);
			break;
		case news::kind::failed:
			if (std::exchange(m_failure_said, true)) break;
			egLOG_WARN("audio", "no sound device, the game goes on without: {}. It is looked for while the game has sounds",
				text_escape::escaped_text(one.reason, k_longest_reason));
			break;
		}
	}
}

void aud::device_output::advance(mixer& voices, float seconds)
{
	const float passed = std::clamp(seconds, 0.f, null_output::k_longest_seconds);
	const bool sounds = voices.is_sounding();
	m_silence = sounds || m_expected ? 0.f : std::min(m_silence + passed, m_times.idle_seconds);
	ask_for(m_silence < m_times.idle_seconds, voices.sample_rate());
	say_news();

	device_feed& feed = m_shared->feed;
	std::unique_lock lock(m_shared->mutex);
	const device_state now = m_shared->state;
	const bool plays = m_asked && now == device_state::playing && !m_shared->stalled;
	lock.unlock();
	if (plays) {
		m_patience = 0.f;
		if (!feed.is_open()) {
			feed.open(voices);
			m_stalled = 0.f;
			m_blocks = feed.blocks();
			m_waits_for_first_block = true;
			return;
		}
		const std::uint32_t before = std::exchange(m_blocks, feed.blocks());
		if (before != m_blocks) {
			m_stalled = 0.f;
			m_waits_for_first_block = false;
			return;
		}
		m_stalled += passed;
		if (m_stalled < (m_waits_for_first_block ? m_times.first_block_seconds : m_times.stalled_seconds)) return;
		lock.lock();
		m_shared->stalled = true;
		m_shared->wake.notify_all();
		lock.unlock();
	}
	if (feed.is_open()) feed.shut();
	if (m_asked && now != device_state::missing && m_patience > 0.f) {
		if (sounds) m_patience -= std::max(passed, k_shortest_frame);
		return;
	}
	m_without.advance(voices, seconds);
}

aud::device_status aud::device_output::status() const
{
	const std::lock_guard lock(m_shared->mutex);
	return { .state = m_shared->state, .name = m_shared->name, .losses = m_shared->losses };
}
