#pragma once
#include <snk/audio/aud_audio_system.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

// Base only (include_base/, not installed in the SDK).
namespace aud
{
	// Plays blocks at the times they are given, by a clock of its own: Web Audio, or a test. Main thread; a frame is one sample
	// of each of mixer::k_channels.
	class SNK_API sound_queue
	{
	public:
		struct state
		{
			// False until the browser lets the page sound: after the first click or key.
			bool plays = false;
			// How often it was asked to play since it does not: the player clicked, so it may play in a moment.
			std::uint32_t wakes = 0;
			// Frames since the start of the clock.
			std::uint64_t now = 0;
		};

		virtual ~sound_queue();
		// False: there is none at this rate, and there will be none.
		virtual bool open(std::uint32_t sample_rate) = 0;
		virtual state look() = 0;
		virtual void put(std::span<const float> block, std::uint64_t at) = 0;
		// The clock stands until wake(), so that the computer may sleep.
		virtual void rest() = 0;
		virtual void wake() = 0;
	};

	// Where there are no threads (#2281): every frame mixes as much as is missing until `ahead_ms` from now. A longer frame leaves a
	// hole; the sound goes on after it, nothing is made up for. While the queue does not play, it is as null_output.
	class SNK_API queued_output final : public sound_output
	{
	public:
		static constexpr std::uint32_t k_ahead_ms = 80;

		explicit queued_output(std::unique_ptr<sound_queue> queue, std::uint32_t ahead_ms = k_ahead_ms);

		void advance(mixer& voices, float seconds) override;
		void expect_sound(bool expected) override { m_expected = expected; }
		device_status status() const override;

		std::uint32_t holes() const { return m_holes; }

	private:
		enum class phase : std::uint8_t { closed, open, resting, missing };

		void ask_for(bool sound, std::uint32_t sample_rate);
		// Whether the voices wait for the queue, which may play in a moment.
		bool waits(const sound_queue::state& state, bool sounds, float passed);
		void play(mixer& voices, std::uint64_t now, float seconds);

		std::unique_ptr<sound_queue> m_queue;
		null_output m_without;
		std::vector<float> m_block;
		std::uint32_t m_ahead_ms;
		phase m_phase = phase::closed;
		// The frame after the last one given; 0: nothing sounds.
		std::uint64_t m_end = 0;
		std::uint32_t m_wakes = 0;
		std::uint32_t m_holes = 0;
		float m_silence;
		float m_patience = 0.f;
		bool m_expected = false;
		bool m_plays = false;
		bool m_told = false;
	};

	// The sound of a browser page. Emscripten only.
	std::unique_ptr<sound_queue> make_page_sound();
}
