#include <snk/audio/aud_pcm_stream.h>
#include <snk/platform/plt_thread_priority.h>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <stop_token>
#include <thread>
#include <utility>
#include <vector>

namespace
{
	constexpr std::size_t k_block_frames = 4096;
	constexpr std::chrono::milliseconds k_round{ 20 };

	aud::pcm_stream* emptiest(const std::vector<std::shared_ptr<aud::pcm_stream>>& streams)
	{
		aud::pcm_stream* found = nullptr;
		float least = 1.f;
		for (const auto& stream : streams) {
			if (stream->written()) continue;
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

	// Guards `streams` and `changed`. Never held while a file is decoded, so add() does not wait for that.
	std::mutex mutex;
	std::condition_variable_any wake;
	std::vector<std::weak_ptr<pcm_stream>> streams;
	bool changed = false;
	const bool threaded;
	// The streams of one round. Empty between the rounds, so that a stream goes with its voice.
	std::vector<std::shared_ptr<pcm_stream>> round;
	// Last: it stops before the rest goes.
	std::jthread thread;

	// With the lock.
	void take_round()
	{
		changed = false;
		std::erase_if(streams, [this](const std::weak_ptr<pcm_stream>& known) {
			auto stream = known.lock();
			if (!stream || stream->written()) return true;
			round.push_back(std::move(stream));
			return false;
		});
	}

	bool has_changed()
	{
		const std::lock_guard lock(mutex);
		return changed;
	}

	void fill_round(const std::stop_token& stop)
	{
		while (pcm_stream* next = emptiest(round)) {
			next->fill(k_block_frames);
			if (stop.stop_requested() || has_changed()) break;
		}
		round.clear();
	}

	void run(const std::stop_token& stop)
	{
		plt::raise_thread_priority();
		std::unique_lock lock(mutex);
		while (!stop.stop_requested()) {
			take_round();
			if (round.empty()) {
				wake.wait(lock, stop, [this] { return changed; });
				continue;
			}
			lock.unlock();
			fill_round(stop);
			lock.lock();
			wake.wait_for(lock, stop, k_round, [this] { return changed; });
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
		m_impl->changed = true;
	}
	if (!m_impl->threaded) return;
	if (m_impl->thread.joinable()) {
		m_impl->wake.notify_one();
	} else {
		m_impl->thread = std::jthread([state = m_impl.get()](const std::stop_token& stop) { state->run(stop); });
	}
}

void aud::stream_feeder::feed()
{
	if (m_impl->threaded) return;
	{
		const std::lock_guard lock(m_impl->mutex);
		m_impl->take_round();
	}
	m_impl->fill_round({});
}
