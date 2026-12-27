#pragma once
#include <snk/audio/aud_audio.h>
#include <snk/common/snk_api.h>
#include <snk/model_codec/res_tag.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// Base only (include_base/, not installed in the SDK).
namespace aud
{
	struct sound_command
	{
		enum class kind : std::uint8_t { play, stop, preload, play_music, stop_music };

		kind what = kind::play;
		voice_id voice{};
		res::tag sound{};
		play_params params{};
		float fade_seconds = 0.f;
		// sound_port::world of the world that asked.
		std::uint64_t world = 0;
	};

	// What the worlds of one set asked of the sound this frame (#1972). The set owns it, aud::audio_system takes the commands.
	// Main thread.
	class SNK_API command_queue
	{
	public:
		static constexpr std::size_t k_max_starts = 256;
		// Counted apart: a stop lost among too many starts would leave its sound playing.
		static constexpr std::size_t k_max_stops = 1024;

		explicit command_queue(std::string set_name);

		voice_id play(std::uint64_t world, const res::tag& sound, const play_params& params);
		bool stop(std::uint64_t world, voice_id voice, float fade_seconds);
		bool preload(std::uint64_t world, const res::tag& sound);
		bool play_music(std::uint64_t world, const res::tag& sound, float fade_seconds);
		bool stop_music(std::uint64_t world, float fade_seconds);

		const std::string& set_name() const { return m_set_name; }
		// The number of the last voice given out, and going on from it in the set that takes the place of this one (a reload of the
		// module in Play): the worlds may still name the old voices. The queue then counts as restored until take_restored().
		std::uint64_t last_voice() const { return m_last_voice; }
		void restore(std::uint64_t last_voice);
		bool take_restored() { return std::exchange(m_restored, false); }

		// What the music of the set goes with (aud::music_places): it stands while somebody but the queue keeps the ticket, and ends
		// when nobody does. The set that takes the place of this one gets it with keep_music().
		std::shared_ptr<void> music_ticket() const { return m_music; }
		void keep_music(std::shared_ptr<void> ticket);

		// Closed (Edit): refuses every command and drops those waiting.
		void set_open(bool open);
		// The worlds of the set go (another level). What they asked for goes too, but for the music, which is the set's: a play_music()
		// beside the request of the level counts. Between the two calls, while the worlds are destroyed, every command is dropped.
		void worlds_go();
		void worlds_gone() { m_going = false; }
		// Grows by one at every worlds_go(): a sound started before belongs to worlds that are gone.
		std::uint64_t worlds_epoch() const { return m_worlds_epoch; }

		// `out` gets the commands in the order they came; the queue is empty after.
		void take(std::vector<sound_command>& out);

		// A number no other world of the set has had.
		std::uint64_t next_world() { return ++m_last_world; }

	private:
		enum class remark : std::uint8_t { closed, no_name, no_number, many_starts, many_stops, count };

		// True the first time.
		bool say(remark what) { return !std::exchange(m_said[static_cast<std::size_t>(what)], true); }
		bool accepts(const res::tag* sound);
		bool has_room(std::size_t& used, std::size_t limit, remark full);

		std::string m_set_name;
		std::vector<sound_command> m_commands;
		std::size_t m_starts = 0;
		std::size_t m_stops = 0;
		std::uint64_t m_last_voice = 0;
		std::uint64_t m_last_world = 0;
		std::uint64_t m_worlds_epoch = 0;
		std::shared_ptr<void> m_music;
		bool m_open = true;
		bool m_going = false;
		bool m_restored = false;
		std::array<bool, static_cast<std::size_t>(remark::count)> m_said{};
	};

	// In the ctx of every world of a set.
	struct sound_port
	{
		command_queue* queue = nullptr;
		std::uint64_t world = 0;
	};
}
