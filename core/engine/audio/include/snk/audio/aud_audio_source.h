#pragma once
#include <snk/common/snk_api.h>
#include <snk/desc/desc_describe.h>
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/model_codec/res_tag.h>
#include <boost/describe.hpp>
#include <entt/entity/entity.hpp>
#include <entt/entity/fwd.hpp>
#include <string_view>

namespace aud
{
	class audio_source_desc;
}

namespace desc
{
	template<>
	inline constexpr auto field_attrs<aud::audio_source_desc> = attrs(
		f("sound").filter("sound.desc").write_if_valid().tooltip("What it plays: a .sound.desc"),
		f("playing").tooltip("Sounds in Play while this is on; switched off and on again it starts from the beginning"),
		f("volume").range(0.0, 4.0, 0.01).write_if_not_default().tooltip("Multiplier of the sound's own volume"));
}

namespace aud
{
	// A sound that goes with an entity (EPIC-75 section 7, #1972): it plays in Play while the entity lives and `playing` is on.
	// Another `sound` ends the old one and starts the new. A sound without a loop plays once; `playing` stays on after it.
	// It is read once a frame, after the update: `playing` off and on again within one frame changes nothing. To start a sound
	// anew, leave `playing` off for a frame, or call aud::play.
	struct audio_source
	{
		res::tag sound;
		bool playing = true;
		float volume = 1.f;
	};

	class SNK_API audio_source_desc : public desc::schema_desc<audio_source_desc, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "audio_source_desc";
		using base_type = desc::desc_base;

		audio_source_desc() = default;
		~audio_source_desc() = default;
		audio_source_desc(const audio_source_desc&) = default;
		audio_source_desc(audio_source_desc&&) = default;
		audio_source_desc& operator=(const audio_source_desc&) = default;
		audio_source_desc& operator=(audio_source_desc&&) = default;

		res::tag sound{};
		bool playing = true;
		float volume = 1.f;

		BOOST_DESCRIBE_CLASS(audio_source_desc, (), (sound, playing, volume), (), ())
	};

	SNK_API void assemble_audio_source(entt::registry& reg, entt::entity e, const audio_source_desc& desc, std::string_view name);
}
