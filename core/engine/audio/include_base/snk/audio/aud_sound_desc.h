#pragma once
#include <snk/audio/aud_category.h>
#include <snk/common/snk_api.h>
#include <snk/desc/desc_describe.h>
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/model_codec/res_tag.h>
#include <boost/describe.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aud
{
	BOOST_DESCRIBE_ENUM(category, music, sfx, ui, voice)

	// Where the samples of a sound are while it plays.
	enum class sound_load : std::uint8_t
	{
		// By the length: a short sound in memory, a long one as a stream.
		automatic,
		memory,
		stream,
	};
	BOOST_DESCRIBE_ENUM(sound_load, automatic, memory, stream)

	inline constexpr std::size_t k_max_sound_clips = 16;
	inline constexpr float k_max_sound_volume = 4.f;
	inline constexpr float k_min_sound_pitch = 0.25f;
	inline constexpr float k_max_sound_pitch = 4.f;
	inline constexpr int k_max_sound_instances = 64;

	class sound_desc;
}

namespace desc
{
	// Without a name the editor and the schema of the agents do not know the values.
	template<>
	struct enum_names<aud::category>
	{
		static constexpr std::string_view name = "sound_category";
	};

	template<>
	struct enum_names<aud::sound_load>
	{
		static constexpr std::string_view name = "sound_load";
		static constexpr std::array<std::pair<aud::sound_load, std::string_view>, 1> overrides{ { { aud::sound_load::automatic, "auto" } } };
	};

	template<>
	inline constexpr auto field_attrs<aud::sound_desc> = attrs(
		f("clips").filter("wav,ogg").tooltip("The sound files; with several, each start takes one at random"),
		f("category").write_if_not_default().tooltip("Which of the player's volumes it follows"),
		f("volume").range(0.0, aud::k_max_sound_volume, 0.01).write_if_not_default().tooltip("Multiplier of the loudness; 1: as in the file"),
		f("pitch").range(aud::k_min_sound_pitch, aud::k_max_sound_pitch, 0.01).write_if_not_default()
			.tooltip("Multiplier of the pitch, and of the speed with it"),
		f("volume_jitter").range(0.0, 1.0, 0.01).write_if_not_default().tooltip("Each start is quieter by a random part of up to this"),
		f("pitch_jitter").range(0.0, 0.5, 0.01).write_if_not_default().tooltip("Each start is higher or lower by a random part of up to this"),
		f("loop").write_if_not_default().tooltip("Starts again at its end"),
		f("load").write_if_not_default().tooltip("auto: a long sound plays as a stream, a short one from memory"),
		f("max_instances").range(1, aud::k_max_sound_instances, 1).write_if_not_default()
			.tooltip("How many of this sound play at once; one more ends the oldest"));
}

namespace aud
{
	// A sound of the game (EPIC-75 section 6, #1971): `*.sound.desc`, what code and components name. It loads as an aud::sound_resource.
	class SNK_API sound_desc : public desc::schema_desc<sound_desc, desc::schema_kind::desc>
	{
	public:
		static constexpr std::string_view __type = "sound_desc";
		using base_type = desc::desc_base;

		sound_desc() = default;
		~sound_desc() = default;
		sound_desc(const sound_desc&) = default;
		sound_desc(sound_desc&&) = default;
		sound_desc& operator=(const sound_desc&) = default;
		sound_desc& operator=(sound_desc&&) = default;

		std::vector<res::tag> clips;
		aud::category category = aud::category::sfx;
		float volume = 1.f;
		float pitch = 1.f;
		float volume_jitter = 0.f;
		float pitch_jitter = 0.f;
		bool loop = false;
		sound_load load = sound_load::automatic;
		int max_instances = 8;

		BOOST_DESCRIBE_CLASS(sound_desc, (), (clips, category, volume, pitch, volume_jitter, pitch_jitter, loop, load, max_instances), (), ())
	};

	// What is wrong with a desc: where (a JSON pointer) and why.
	struct sound_desc_problem
	{
		std::string json_path;
		std::string message;
	};
	// Everything the adapter checks of a desc read from `self`, but whether its files load.
	SNK_API std::optional<sound_desc_problem> check_sound_desc(const sound_desc& sound, const res::tag& self);
}
