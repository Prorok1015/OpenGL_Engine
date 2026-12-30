#include <snk/audio/aud_pcm_stream.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/snk_threads.h>
#include <snk/platform/plt_thread_priority.h>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stop_token>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>
// Last: it brings windows.h.
#include <snk/common/core_thread_utils.hpp>

namespace
{
	constexpr std::size_t k_block_frames = 4096;
	constexpr std::chrono::milliseconds k_round{ 20 };
	// Of a frame, where there are no threads at all. With them feed() fills every ring: a test and a recorded run get the same.
	constexpr std::chrono::milliseconds k_longest_feed{ 4 };

	aud::pcm_stream* emptiest(const std::vector<std::shared_ptr<aud::pcm_stream>>& streams)
	{
		aud::pcm_stream* found = nullptr;
		float least = 1.f;
		for (const auto& stream : streams) {
			// Held here alone: the voice is gone.
			if (stream->written() || stream.use_count() == 1) continue;
			if (const float full = stream->fullness(); full < least) {
				least = full;
				found = stream.get();
			}
		}
		return found;
	}
}

struct aud::stream_feeder::impl
{
	explicit impl(mode how) : threaded(how == mode::threaded) {}

	// Guards `streams`, `changed` and `spare`. Never held while a file is decoded, so add() does not wait for that.
	std::mutex mutex;
	std::condition_variable_any wake;
	std::vector<std::weak_ptr<pcm_stream>> streams;
	bool changed = false;
	bool threaded;
	// A larger `round`, made by add(): the thread itself never allocates.
	std::vector<std::shared_ptr<pcm_stream>> spare;
	// The streams of one round. Empty between the rounds, so that a stream goes with its voice.
	std::vector<std::shared_ptr<pcm_stream>> round;
	// Last: it stops before the rest goes.
	std::jthread thread;

	// With the lock. False: nothing is left to decode. `round` may hold streams even so: clear it without the lock, the last
	// reference to one may be there.
	bool take_round()
	{
		changed = false;
		if (spare.capacity() > round.capacity()) round.swap(spare);
		bool any = false;
		std::erase_if(streams, [&](const std::weak_ptr<pcm_stream>& known) {
			auto stream = known.lock();
			if (!stream) return true;
			const bool whole = stream->written();
			any = any || !whole;
			round.push_back(std::move(stream));
			return whole;
		});
		return any;
	}

	bool has_changed()
	{
		const std::lock_guard lock(mutex);
		return changed;
	}

	void fill_round(const std::stop_token& stop, std::chrono::steady_clock::time_point until = std::chrono::steady_clock::time_point::max())
	{
		while (pcm_stream* next = emptiest(round)) {
			next->fill(k_block_frames);
			if (stop.stop_requested() || has_changed() || std::chrono::steady_clock::now() >= until) break;
		}
		round.clear();
	}

	void run(const std::stop_token& stop)
	{
		core::thread::set_current_name("snk-audio-files");
		plt::raise_thread_priority();
		std::unique_lock lock(mutex);
		while (!stop.stop_requested()) {
			const bool any = take_round();
			lock.unlock();
			fill_round(stop);
			lock.lock();
			if (any) {
				wake.wait_for(lock, stop, k_round, [this] { return changed; });
			} else {
				wake.wait(lock, stop, [this] { return changed; });
			}
		}
	}
};

aud::stream_feeder::stream_feeder(mode how) : m_impl(std::make_unique<impl>(how)) {}

aud::stream_feeder::~stream_feeder() = default;

void aud::stream_feeder::add(const std::shared_ptr<pcm_stream>& stream)
{
	{
		const std::lock_guard lock(m_impl->mutex);
		m_impl->streams.push_back(stream);
		if (m_impl->spare.capacity() < m_impl->streams.size()) {
			std::vector<std::shared_ptr<pcm_stream>> larger;
			larger.reserve(2 * m_impl->streams.size());
			m_impl->spare.swap(larger);
		}
		m_impl->changed = true;
	}
	if (!m_impl->threaded) return;
	if (m_impl->thread.joinable()) {
		m_impl->wake.notify_one();
		return;
	}
	try {
		m_impl->thread = std::jthread([state = m_impl.get()](const std::stop_token& stop) { state->run(stop); });
	} catch (const std::system_error& error) {
		m_impl->threaded = false;
		egLOG_WARN("audio", "no thread for the long sounds, they are decoded between the frames: {}", error.what());
	}
}

void aud::stream_feeder::feed()
{
	if (m_impl->threaded) return;
	{
		const std::lock_guard lock(m_impl->mutex);
		m_impl->take_round();
	}
	if constexpr (core::thread::available) {
		m_impl->fill_round({});
	} else {
		m_impl->fill_round({}, std::chrono::steady_clock::now() + k_longest_feed);
	}
}
