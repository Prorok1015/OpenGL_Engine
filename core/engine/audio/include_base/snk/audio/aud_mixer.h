#pragma once
#include <snk/audio/aud_category.h>
#include <snk/common/snk_api.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

// Base only (include_base/, not installed in the SDK).
namespace aud
{
	// Decoded sound, interleaved. Never changes once a voice plays it.
	struct pcm_buffer
	{
		std::uint32_t channels = 0;
		std::uint32_t sample_rate = 0;
		std::vector<std::int16_t> samples;

		std::size_t frames() const { return channels == 0 ? 0 : samples.size() / channels; }
	};

	class pcm_stream;

	// 0: no voice.
	using mixer_voice = std::uint64_t;

	struct voice_options
	{
		category group = category::sfx;
		float volume = 1.f;
		float pitch = 1.f;
		bool loop = false;
		float fade_in_seconds = 0.f;
		// Starts held, as after set_paused(true).
		bool paused = false;
		// Heard at `volume`, whatever the master gain and the gain of the group are.
		bool past_gains = false;
	};

	// Mixes voices into stereo float frames (EPIC-75 section 5, #1970). It opens no device: whoever wants the sound calls render(),
	// a device's callback or a test.
	// render() runs on one thread at a time, everything else on the main thread; both may run at once. render() allocates
	// nothing, takes no mutex and writes no log. Nothing may call render() once the destructor starts.
	class SNK_API mixer
	{
	public:
		static constexpr std::uint32_t k_channels = 2;

		// Throws std::runtime_error when miniaudio refuses the rate or there is no memory.
		explicit mixer(std::uint32_t sample_rate = 48000);
		~mixer();
		mixer(const mixer&) = delete;
		mixer& operator=(const mixer&) = delete;

		std::uint32_t sample_rate() const;

		// 0, with a line in the log, for a buffer that is empty, holds a part of a frame, or has other than 1 or 2 channels, and for
		// a pitch or a volume that is no positive number (a volume may be 0).
		mixer_voice start(std::shared_ptr<const pcm_buffer> sound, const voice_options& options = {});
		// The same of a sound decoded while it plays; whether it loops is the stream's own.
		mixer_voice start_stream(std::shared_ptr<pcm_stream> sound, const voice_options& options = {});
		// The voice fades out and ends; the fade goes on only while render() is called. Without a fade, and when it is paused, it ends
		// at once. Again, to end sooner: the new fade counts, from the level it has; a later end changes nothing. A voice that is gone: nothing.
		void stop(mixer_voice voice, float fade_seconds = 0.f);
		// Holds the voice where it is, a fade in with it. A voice that fades out is not held: it ends.
		void set_paused(mixer_voice voice, bool paused);
		// Spread over 20 ms, as the gains below. A value that is no volume changes nothing.
		void set_volume(mixer_voice voice, float volume);
		// At once. A value that is no pitch changes nothing.
		void set_pitch(mixer_voice voice, float pitch);

		// Gains, not the player's slider values. A change is spread over 20 ms, so it does not click.
		void set_master_gain(float gain);
		void set_group_gain(category group, float gain);

		// Frees the voices that ended and returns how many; call it once a frame. Until then an ended voice still counts.
		std::size_t collect();
		std::size_t voice_count() const;
		bool has_voice(mixer_voice voice) const;
		// Whether a voice is there that is not held.
		bool is_sounding() const;
		// By render(), since the start.
		std::uint64_t frames_mixed() const;

		// Fills all of `out`, k_channels samples a frame; a sample left over past the last whole frame is 0.
		void render(std::span<float> out);

	private:
		struct impl;
		std::unique_ptr<impl> m_impl;
	};
}
