#pragma once
#include <snk/audio/aud_audio_system.h>
#include <snk/audio/aud_mixer.h>
#include <snk/audio/aud_pcm_stream.h>
#include <snk/model_codec/res_tag.h>
#include <cstdint>
#include <memory>
#include <optional>

namespace aud
{
	// The preview of an audio_system. Always a stream: a file of any length starts at once and takes no room of the game's. Main
	// thread.
	class sound_preview
	{
	public:
		explicit sound_preview(stream_feeder& feeder) : m_feeder(feeder) {}

		void play(mixer& voices, const clip_resource& clip, const preview_options& options);
		void change(mixer& voices, float volume, float pitch);
		void stop(mixer& voices);
		// After the feeder's feed().
		void start_loaded(mixer& voices);
		// After the mixer collected its voices.
		void forget_ended(const mixer& voices);

		// The file that plays or loads, once a broken part of it was skipped.
		std::optional<res::tag> damaged_file() const;
		bool is_loading() const { return m_state == preview_state::loading; }
		preview_status status() const;

	private:
		void end(preview_state state);

		stream_feeder& m_feeder;
		preview_state m_state = preview_state::none;
		preview_options m_options;
		std::shared_ptr<pcm_stream> m_stream;
		res::tag m_file;
		std::uint64_t m_frames = 0;
		mixer_voice m_voice = 0;
	};
}
