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

namespace aud
{
	// The loaded sounds and their decoded files, within a budget. Main thread.
	class sound_bank
	{
	public:
		enum class state : std::uint8_t { loading, ready, failed };

		// Lives until clear().
		struct sound
		{
			res::tag tag;
			res::res_handle<sound_resource> handle;
			std::shared_ptr<const sound_resource> loaded;
			state status = state::loading;
			// Its files changed: asked for again at the next poll().
			bool stale = false;
		};

		enum class pcm_state : std::uint8_t { decoding, ready, failed, no_room };
		struct pcm_result
		{
			pcm_state status = pcm_state::decoding;
			std::shared_ptr<const pcm_buffer> pcm;
		};

		sound_bank(res::resource_system& resources, ds::task_system& tasks, std::size_t budget);
		~sound_bank();
		sound_bank(const sound_bank&) = delete;
		sound_bank& operator=(const sound_bank&) = delete;

		void set_budget(std::size_t bytes) { m_budget = bytes; }
		// The file has broken parts: a line in the log, once a file.
		void say_damaged(const res::tag& file);
		// Decoded whole, in memory.
		static std::size_t pcm_bytes_of(const clip_resource& clip);
		// Decoded while it plays, by its desc and its length.
		static bool is_streamed(const sound_desc& settings, const clip_resource& clip);

		// Starts the load the first time.
		sound& get(const res::tag& tag);
		// A failed sound says so once, until a change of its files loads it again.
		state poll(sound& which);
		// pcm_of() would not say `no_room` now.
		bool fits(const std::shared_ptr<const clip_resource>& clip);
		// Starts the decoding the first time. `no_room`: said once a file; it plays as a stream then.
		pcm_result pcm_of(const std::shared_ptr<const clip_resource>& clip);
		// Drops every sound and every decoded file no voice holds. No pointer to a sound may be kept.
		void clear();

		std::size_t pcm_bytes() const { return m_bytes; }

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

		res::resource_system& m_resources;
		ds::task_system& m_tasks;
		std::size_t m_budget;
		std::size_t m_bytes = 0;
		std::uint64_t m_uses = 0;
		std::unordered_map<res::tag, std::unique_ptr<sound>> m_sounds;
		decoded_files m_decoded;
		std::unordered_set<res::tag> m_damaged_said;
		std::unordered_set<res::tag> m_no_room_said;
		ds::lifetime m_lifetime{ ds::lifetime_option::cancel_on_destroy };
	};
}
