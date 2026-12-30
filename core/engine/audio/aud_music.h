#pragma once
#include "aud_sound_bank.h"
#include <snk/audio/aud_mixer.h>
#include <snk/audio/aud_pcm_stream.h>
#include <snk/model_codec/res_tag.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <unordered_set>
#include <vector>

namespace aud
{
	// The music of the sets: one place in each (EPIC-75 sections 7 and 8, #1973). Main thread.
	//
	// A place goes with the ticket of the set's command queue, not with the set: play_session keeps the ticket while the set is
	// built again after a reload of the module. Until the new set shows it, the music stands; when nobody holds it any more, the
	// music ends.
	class music_places
	{
	public:
		using ticket = std::shared_ptr<void>;

		music_places(sound_bank& bank, stream_feeder& feeder) : m_bank(bank), m_feeder(feeder) {}

		void begin_frame();
		// Each frame of each set that is not edited, before play() and stop().
		void update_set(std::uint64_t set, const ticket& of_set, bool running);
		// Of the set given last. The sound that plays or is about to: nothing.
		void play(const res::tag& sound, float fade_seconds);
		void stop(float fade_seconds);
		// Starts what has loaded, and holds or ends the music of the sets that are gone.
		void end_frame(mixer& voices);
		// After the mixer collected its voices.
		void forget_ended(const mixer& voices);

		bool empty() const { return m_places.empty(); }
		// Without those that fade out.
		std::size_t playing() const;
		std::size_t fading() const;
		std::uint64_t interruptions() const { return m_interruptions; }
		std::uint64_t started() const { return m_started; }

	private:
		struct track
		{
			mixer_voice voice = 0;
			std::shared_ptr<pcm_stream> stream;
			std::shared_ptr<const clip_resource> file;
			sound_bank::sound_ptr sound;
			std::uint32_t interruptions = 0;
		};

		// The sound asked for, until it can start.
		struct next_track
		{
			sound_bank::sound_ptr sound;
			float fade_seconds = 0.f;
			std::shared_ptr<const clip_resource> file{};
			bool as_stream = false;
			std::shared_ptr<pcm_stream> stream{};
			std::shared_ptr<const pcm_buffer> pcm{};
		};

		struct place
		{
			std::weak_ptr<void> of_set;
			std::uint64_t set = 0;
			bool seen = false;
			bool running = true;
			bool held = false;
			// The sound of `current`.
			res::tag sound;
			track current;
			std::optional<next_track> next;
			std::vector<track> leaving;
			// stop() asked for: how long the music takes to go.
			std::optional<float> stop_fade;
		};

		enum class readiness : std::uint8_t { wait, ready, failed };

		readiness prepare(next_track& next);
		void start_next(place& where, mixer& voices);
		void leave(place& where, mixer& voices, float fade_seconds);
		void hold(place& where, mixer& voices);
		void say_troubles(track& which);

		sound_bank& m_bank;
		stream_feeder& m_feeder;
		std::vector<place> m_places;
		std::optional<std::size_t> m_current;
		std::minstd_rand m_rng;
		std::unordered_set<res::tag> m_interrupted_said;
		std::uint64_t m_interruptions = 0;
		std::uint64_t m_started = 0;
	};
}
