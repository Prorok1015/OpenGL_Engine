#pragma once
#include <snk/audio/aud_mixer.h>
#include <snk/audio/aud_sound_device.h>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace test_util
{
	// A sound card without the sound: what the test pulls out of it with play() is what a person would hear.
	struct sound_card
	{
		bool plays() const
		{
			const std::lock_guard lock(mutex);
			return running;
		}

		// The next frames, or none while the card does not run.
		std::vector<float> play(std::size_t frames = 480)
		{
			const std::lock_guard lock(mutex);
			if (!running) return {};
			std::vector<float> block(frames * aud::mixer::k_channels, 9.f);
			feed->fill(block);
			return block;
		}

		template<class T>
		void set(T sound_card::* what, T value)
		{
			{
				const std::lock_guard lock(mutex);
				this->*what = std::move(value);
			}
			changed.notify_all();
		}
		template<class T>
		T get(T sound_card::* what) const
		{
			const std::lock_guard lock(mutex);
			return this->*what;
		}

		mutable std::mutex mutex;
		std::condition_variable changed;
		bool there = true;
		bool hangs_in_open = false;
		bool hangs_in_close = false;
		bool running = false;
		bool moved = false;
		// Its device object was destroyed.
		bool let_go = false;
		std::string name = "Speakers";
		int opened = 0;
		int started = 0;
		int stopped = 0;
		aud::device_feed* feed = nullptr;
	};

	class card_device final : public aud::sound_device
	{
	public:
		explicit card_device(std::shared_ptr<sound_card> card) : m_card(std::move(card)) {}
		~card_device() override { m_card->set(&sound_card::let_go, true); }

		description open(aud::device_feed& feed, std::uint32_t sample_rate) override
		{
			std::unique_lock lock(m_card->mutex);
			++m_card->opened;
			m_card->changed.wait(lock, [this] { return !m_card->hangs_in_open; });
			if (!m_card->there) throw std::runtime_error("no card in the slot");
			m_card->feed = &feed;
			return { .name = m_card->name, .sample_rate = sample_rate, .latency_ms = 30.f };
		}
		void start() override
		{
			const std::lock_guard lock(m_card->mutex);
			++m_card->started;
			if (!m_card->there) throw std::runtime_error("the card was pulled out");
			m_card->running = true;
		}
		void stop() override
		{
			const std::lock_guard lock(m_card->mutex);
			++m_card->stopped;
			m_card->running = false;
		}
		void close() override
		{
			std::unique_lock lock(m_card->mutex);
			m_card->running = false;
			m_card->feed = nullptr;
			m_card->changed.wait(lock, [this] { return !m_card->hangs_in_close; });
		}
		bool is_running() const override { return m_card->plays(); }
		bool take_moved() override
		{
			const std::lock_guard lock(m_card->mutex);
			return std::exchange(m_card->moved, false);
		}
		std::string name() override { return m_card->get(&sound_card::name); }

	private:
		std::shared_ptr<sound_card> m_card;
	};
}
