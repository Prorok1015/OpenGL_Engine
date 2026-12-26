#pragma once
#include <snk/common/snk_api.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <span>
#include <string>

// Base only (include_base/, not installed in the SDK).
namespace aud
{
	class mixer;

	// Hands the mixer to the callback of a device and takes it back (EPIC-75 section 5, #1974). fill() runs on one thread at a time,
	// the device's; the rest on the main thread. fill() allocates nothing, takes no mutex and writes no log.
	class SNK_API device_feed
	{
	public:
		// k_channels samples a frame. Without a mixer it is silence.
		void fill(std::span<float> out) noexcept;

		// From the next block on the device mixes, from silence up over 5 ms. Nobody else may until shut().
		void open(mixer& voices);
		// Waits for the block being mixed. After it the caller may mix or destroy the mixer.
		void shut();
		// shut() after 5 ms down to silence, once the device had the time to play that, or after `longest`.
		void fade_out(std::chrono::milliseconds longest);

		bool is_open() const { return m_mixer != nullptr; }
		// How often fill() ran.
		std::uint32_t blocks() const { return m_blocks.load(std::memory_order_acquire); }

	private:
		enum class state : std::uint8_t { closed, rising, open, falling };

		// Written while the state is closed and no block is mixed.
		mixer* m_mixer = nullptr;
		// How far it is up from silence, in frames; it goes on over blocks shorter than the way.
		std::uint32_t m_level = 0;
		std::atomic<state> m_state = state::closed;
		std::atomic<std::uint32_t> m_inside = 0;
		std::atomic<std::uint32_t> m_blocks = 0;
	};

	// What device_output needs of a sound device, so that a test can stand in for one. All of it is called on one thread, not the
	// main one, and may take as long as the system does. An implementation touches nothing of the engine but the feed and writes no
	// log: when the system never answers at the exit, its thread is left behind.
	class SNK_API sound_device
	{
	public:
		struct description
		{
			std::string name{};
			std::uint32_t sample_rate = 0;
			float latency_ms = 0.f;
		};

		virtual ~sound_device();
		// The default device of the system, stopped. It calls the feed, which outlives it, for stereo float at `sample_rate`,
		// whatever its own format is. Throws std::runtime_error with the reason; it is closed then.
		virtual description open(device_feed& feed, std::uint32_t sample_rate) = 0;
		// Throws std::runtime_error with the reason.
		virtual void start() = 0;
		// It stays open.
		virtual void stop() = 0;
		// After it the feed is not called. Of a closed device: nothing.
		virtual void close() = 0;
		// False once it stopped by itself: unplugged, or its server is gone.
		virtual bool is_running() const = 0;
		// Whether the system sent the sound to another device since the last call.
		virtual bool take_moved() = 0;
		// Of an open device; empty when the system does not tell.
		virtual std::string name() = 0;
	};

	enum class device_backend : std::uint8_t
	{
		// WASAPI, Core Audio, PulseAudio, else ALSA. The libraries of the last two are opened while the game runs: without them
		// there is no device.
		system,
		// Of miniaudio: it calls back in time and plays nothing.
		null,
	};

	SNK_API std::unique_ptr<sound_device> make_sound_device(device_backend backend);
}
