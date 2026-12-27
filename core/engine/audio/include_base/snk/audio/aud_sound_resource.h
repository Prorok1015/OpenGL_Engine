#pragma once
#include <snk/audio/aud_sound_desc.h>
#include <snk/audio/aud_sound_file.h>
#include <snk/common/snk_api.h>
#include <snk/model_codec/res_tag.h>
#include <snk/resource/resources/res_resource_base.h>
#include <snk/resource/resources/res_resource_handle.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

namespace desc { class desc_system; }
namespace res { class resource_system; }

// Base only (include_base/, not installed in the SDK).
namespace aud
{
	// A .wav or .ogg file: its bytes, checked by open_sound, and what its headers say. It is decoded by whoever plays it.
	class clip_resource : public res::resource_entry
	{
	public:
		clip_resource(const res::tag& tag, file_bytes file, const sound_info& info)
			: res::resource_entry(tag), m_file(std::move(file)), m_info(info) {}

		std::string_view kind_name() const override { return "clip_resource"; }
		const file_bytes& file() const { return m_file; }
		const sound_info& info() const { return m_info; }

	private:
		file_bytes m_file;
		sound_info m_info;
	};

	// A `*.sound.desc` with its files loaded. Only read once made, from any thread.
	class sound_resource : public res::resource_entry
	{
	public:
		// `cached`: handles of the same files. The cache knows a file only while a handle of it lives, so without them another sound of
		// the file would load and decode it again.
		sound_resource(const res::tag& tag, sound_desc settings, std::vector<std::shared_ptr<const clip_resource>> clips,
			std::vector<res::res_handle<clip_resource>> cached)
			: res::resource_entry(tag), m_settings(std::move(settings)), m_clips(std::move(clips)), m_cached(std::move(cached)) {}

		std::string_view kind_name() const override { return "sound_resource"; }
		const sound_desc& settings() const { return m_settings; }
		// One for each of settings().clips, in their order; at least one.
		const std::vector<std::shared_ptr<const clip_resource>>& clips() const { return m_clips; }

	private:
		sound_desc m_settings;
		std::vector<std::shared_ptr<const clip_resource>> m_clips;
		std::vector<res::res_handle<clip_resource>> m_cached;
	};

	// What a file takes once it is decoded whole.
	SNK_API std::size_t decoded_bytes(const sound_info& info);
	// Whether a file of such a sound is decoded while it plays, by its desc and its length.
	SNK_API bool is_streamed(const sound_desc& settings, const sound_info& info);

	// The type "sound_desc", a document. Main thread.
	SNK_API void register_sound_descs(desc::desc_system& descs);
	SNK_API void unregister_sound_descs(desc::desc_system& descs);

	// Teaches `resources` to load clip_resource and sound_resource; a change of a sound file or of a desc loads the sound again.
	// `descs` knows "sound_desc" and outlives the registration. Give it the engine's root resources: what is loaded through a game
	// module's layer goes with that layer. Main thread.
	SNK_API void register_sound_support(res::resource_system& resources, desc::desc_system& descs);
	SNK_API void unregister_sound_support(res::resource_system& resources);
}
