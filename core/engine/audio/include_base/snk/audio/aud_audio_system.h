#pragma once
#include <snk/audio/aud_audio_source.h>
#include <snk/audio/aud_category.h>
#include <snk/audio/aud_command_queue.h>
#include <snk/audio/aud_mixer.h>
#include <snk/common/snk_api.h>
#include <snk/model_codec/res_tag.h>
#include <entt/entity/entity.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <unordered_set>
#include <vector>

namespace ds { class task_system; }
namespace res { class resource_system; }

// Base only (include_base/, not installed in the SDK).
namespace aud
{
	class clip_resource;

	enum class device_state : std::uint8_t
	{
		// This output uses no device.
		none,
		// Not needed yet, or nothing sounded for long.
		resting,
		opening,
		playing,
		// There is none, or it was lost. It is looked for while something sounds.
		missing,
	};

	struct device_status
	{
		device_state state = device_state::none;
		// Of the device that plays or rests, as the system gave it: shown to a person only through text_escape::escaped_text.
		std::string name;
		std::uint32_t losses = 0;
	};

	// Where the mixed sound goes. Main thread.
	class SNK_API sound_output
	{
	public:
		virtual ~sound_output();
		// The time of one frame passed; called every frame, also without voices. Destroyed before the mixer.
		virtual void advance(mixer& voices, float seconds) = 0;
		// Every frame before advance(): whether the game may ask for a sound at any moment, so that none has to wait for the device.
		virtual void expect_sound(bool expected);
		virtual device_status status() const;
	};

	// Without a device: the sound is mixed at the speed of the frames and thrown away, so voices go on and end as they would.
	// At most 100 ms a frame; what a longer frame leaves is dropped, not made up for.
	class SNK_API null_output final : public sound_output
	{
	public:
		static constexpr float k_longest_seconds = 0.1f;

		void advance(mixer& voices, float seconds) override;

	private:
		std::vector<float> m_scratch;
	};

	struct world_sound_state
	{
		// sound_port::world.
		std::uint64_t world = 0;
		// world_time_scale::unscaled: a time scale of 0 does not stop its sounds.
		bool unscaled = false;
	};

	struct set_sound_state
	{
		// context_set::serial.
		std::uint64_t set = 0;
		command_queue* queue = nullptr;
		// False in Pause and in Step: every sound stands.
		bool running = true;
		// The time scale is 0: sfx and voice stand.
		bool time_stands = false;
		std::span<const world_sound_state> worlds;
		// The music plays although the set does not run.
		bool music_goes_on = false;
	};

	// What the player chose, 0 to 1 each.
	struct player_volumes
	{
		float master = 1.f;
		// By category.
		std::array<float, k_category_count> groups{ 1.f, 1.f, 1.f, 1.f };

		bool operator==(const player_volumes&) const = default;
	};

	struct preview_options
	{
		// At most 1 is taken: the player's volumes do not soften a preview.
		float volume = 1.f;
		float pitch = 1.f;
		bool loop = false;
	};

	enum class preview_state : std::uint8_t { none, loading, playing, failed };

	struct preview_status
	{
		preview_state state = preview_state::none;
		// In the file, whatever the pitch.
		double position_seconds = 0.0;
		double length_seconds = 0.0;
		// A part of the file was skipped so far.
		bool damaged = false;
	};

	// Voices started since the start, by category; a preview is none of them.
	using sound_starts = std::array<std::uint64_t, k_category_count>;

	struct audio_stats
	{
		// Without those fading out.
		std::size_t voices = 0;
		std::size_t held = 0;
		// play() commands whose sound is not there yet.
		std::size_t waiting = 0;
		std::size_t sources = 0;
		std::size_t pcm_bytes = 0;
		// Of the loaded sound files, as they are on the disk.
		std::size_t clip_bytes = 0;
		// Voices whose file is decoded while they play.
		std::size_t streams = 0;
		// How often one of them had to wait for that, since the start.
		std::uint64_t interruptions = 0;
		// Sets whose music plays or stands. Music is in none of the numbers above but the last.
		std::size_t music = 0;
		// Music that fades out.
		std::size_t music_fading = 0;
	};

	// Plays what the sets of worlds ask for (EPIC-75 sections 5 to 8, #1972). It knows no world: the frame stage "audio" tells it
	// the state of every set and every audio_source, once a frame. A set, a world or an entity it is not told of is gone, and its
	// sounds fade out in 10 ms.
	//   begin_frame(); for each set in Play, Pause or Step: update_set(), update_source() for its entities; end_frame()
	// The music of a set does so once nobody keeps its command_queue::music_ticket.
	// Sounds are loaded through `resources`, the engine's root system: they outlive a game module. Main thread; files are decoded
	// on ds::lane::compute, long ones on a thread of its own while they play (aud::stream_feeder). Both services outlive it.
	class SNK_API audio_system
	{
	public:
		static constexpr std::size_t k_max_voices = 64;
		// Of all sets. A loop never gives way, so the rest is kept for short sounds; one more loop waits.
		static constexpr std::size_t k_max_loops = 48;
		static constexpr float k_cut_fade_seconds = 0.01f;
		// A sound without a loop that could not start for longer than this is dropped.
		static constexpr float k_latest_start_seconds = 0.25f;
		static constexpr std::size_t k_default_streams = 8;
		static constexpr std::size_t k_default_pcm_budget = std::size_t{ 64 } << 20;
		static constexpr std::size_t k_default_clip_budget = std::size_t{ 64 } << 20;

		audio_system(res::resource_system& resources, ds::task_system& tasks);
		~audio_system();
		audio_system(const audio_system&) = delete;
		audio_system& operator=(const audio_system&) = delete;

		// Null: a null_output.
		void set_output(std::unique_ptr<sound_output> output);
		// The gain is the square of a volume: the ear hears steps of a slider as more even then. A change is spread over 20 ms.
		void set_volumes(const player_volumes& volumes);
		// Everything goes on unheard, whatever the volumes; spread over 20 ms too.
		void set_muted(bool muted);
		const player_volumes& volumes() const;
		bool is_muted() const;
		// Whether the person is at the program's window. Without them no sound is expected, and the device stops after silence.
		void set_focused(bool focused);
		// Of all decoded sound together. Sounds that do not play go first; one that still does not fit is decoded while it
		// plays.
		void set_pcm_budget(std::size_t bytes);
		// Of all loaded sound files together, as they are on the disk. Past it the sounds that nothing plays, waits for or names in
		// an audio_source go, a preloaded one last; the next start loads such a sound again.
		void set_clip_budget(std::size_t bytes);
		// Of sounds decoded while they play. One more ends the oldest short one of them; a loop waits.
		void set_max_streams(std::size_t count);

		void begin_frame();
		void update_set(const set_sound_state& state);
		// Of the set given last. `world`: one of its worlds.
		void update_source(const world_sound_state& world, entt::entity entity, const audio_source& source);
		void end_frame(float seconds);

		// Plays one file to the person who works on it (EPIC-75 section 11, #1976): one at a time, a new one ends the old one. It
		// belongs to no set, takes no place of the game's sounds, is in none of audio_stats, and is heard whatever set_volumes()
		// and set_muted() say. It starts within a few frames; the file on the disk is not touched.
		void play_preview(const clip_resource& clip, const preview_options& options);
		// Of the preview that plays or loads; its loop stays as it started.
		void change_preview(float volume, float pitch);
		void stop_preview();
		// A preview that ended is `none`; a failed one stays so until the next call of the two above.
		preview_status preview() const;

		audio_stats stats() const;
		sound_starts starts() const;
		// One line in the log, for the end of a program: what was started and through which device. Nothing when nothing was.
		void log_summary() const;
		// Of which a broken part was skipped since the start, a preview's too; one repaired since stays among them.
		const std::unordered_set<res::tag>& damaged_files() const;
		device_status device() const;

	private:
		struct impl;
		std::unique_ptr<impl> m_impl;
	};
}
