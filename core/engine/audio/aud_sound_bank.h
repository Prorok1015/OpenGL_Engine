#pragma once
#include <snk/audio/aud_sound_file.h>
#include <snk/audio/aud_sound_resource.h>
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/model_codec/res_tag.h>
#include <snk/resource/res_system.h>
#include <snk/resource/resources/res_resource_handle.hpp>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace aud
{
	// The loaded sounds and their decoded files, each within a budget. Main thread.
	class sound_bank
	{
	public:
		enum class state : std::uint8_t { loading, ready, failed };

		// Kept while anybody holds it, and after that until trim() needs its room.
		struct sound
		{
			res::tag tag;
			res::res_handle<sound_resource> handle;
			std::shared_ptr<const sound_resource> loaded;
			state status = state::loading;
			// Its files changed: asked for again at the next poll().
			bool stale = false;
			// The sets that preloaded it and have not started it since.
			std::vector<std::uint64_t> preloaded_by;
			std::uint64_t last_held = 0;
		};
		using sound_ptr = std::shared_ptr<sound>;

		enum class pcm_state : std::uint8_t { decoding, ready, failed, no_room };
		struct pcm_result
		{
			pcm_state status = pcm_state::decoding;
			std::shared_ptr<const pcm_buffer> pcm;
		};

		sound_bank(res::resource_system& resources, ds::task_system& tasks, std::size_t pcm_budget, std::size_t clip_budget);
		~sound_bank();
		sound_bank(const sound_bank&) = delete;
		sound_bank& operator=(const sound_bank&) = delete;

		void set_budget(std::size_t bytes) { m_budget = bytes; }
		// Of the files as they are on the disk; one that several sounds name counts once.
		void set_clip_budget(std::size_t bytes) { m_clip_budget = bytes; }
		// The file has broken parts: a line in the log, once a file.
		void say_damaged(const res::tag& file);
		const std::unordered_set<res::tag>& damaged() const { return m_damaged_said; }

		// Starts the load the first time.
		sound_ptr get(const res::tag& tag);
		sound_ptr preload(const res::tag& tag, std::uint64_t set);
		// A failed sound says so once, until a change of its files loads it again.
		state poll(sound& which);
		// pcm_of() would not say `no_room` now.
		bool fits(const std::shared_ptr<const clip_resource>& clip);
		// Starts the decoding the first time. `no_room`: said once a file; it plays as a stream then.
		pcm_result pcm_of(const std::shared_ptr<const clip_resource>& clip);
		// Once a frame: past the clip budget the sounds nobody holds go, the one unheld for longest first, preloaded ones last. One
		// whose files the sounds in use have too stays: it would free nothing.
		void trim();
		// Its preloads are sounds like any other then.
		void forget_preloads(std::uint64_t set);
		// Drops every sound and every decoded file no voice holds.
		void clear();

		std::size_t pcm_bytes() const { return m_bytes; }
		std::size_t clip_bytes() const { return m_clip_bytes; }

	private:
		struct decoded
		{
			res::tag file;
			ds::task_handle<sound_decode_result> task;
			std::shared_ptr<const pcm_buffer> pcm;
			std::size_t bytes = 0;
			std::uint64_t last_used = 0;
			pcm_state status = pcm_state::decoding;
		};
		using decoded_files = std::map<std::weak_ptr<const clip_resource>, decoded, std::owner_less<>>;
		using sounds = std::unordered_map<res::tag, sound_ptr>;

		// By a voice.
		static bool held(const decoded& file) { return file.pcm.use_count() > 1; }
		decoded_files::iterator drop(decoded_files::iterator file);
		// Of files a voice holds or that are being decoded.
		std::size_t bytes_in_use() const;
		// Takes nothing out when the rest would not be enough.
		bool make_room(std::size_t bytes);
		void finish(decoded& file);
		// Also those nobody asks for again (a preload): until then they hold their room.
		void finish_decoded();
		// Those whose file is loaded no more: nobody can ask for them.
		void drop_orphans();
		void set_loaded(sound& which, std::shared_ptr<const sound_resource> loaded);
		void drop(sounds::iterator which);

		res::resource_system& m_resources;
		ds::task_system& m_tasks;
		std::size_t m_budget;
		std::size_t m_bytes = 0;
		std::size_t m_clip_budget;
		std::size_t m_clip_bytes = 0;
		std::uint64_t m_uses = 0;
		std::uint64_t m_frame = 0;
		sounds m_sounds;
		// How many loaded sounds name each file.
		std::unordered_map<const clip_resource*, std::size_t> m_clip_users;
		decoded_files m_decoded;
		std::unordered_set<res::tag> m_damaged_said;
		std::unordered_set<res::tag> m_no_room_said;
		bool m_clips_full_said = false;
		bool m_preload_dropped_said = false;
		ds::lifetime m_lifetime{ ds::lifetime_option::cancel_on_destroy };
	};
}
