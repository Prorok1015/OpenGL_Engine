#include <snk/audio/aud_audio_source.h>
#include <entt/entity/registry.hpp>

void aud::assemble_audio_source(entt::registry& reg, entt::entity e, const audio_source_desc& desc, std::string_view)
{
	reg.emplace_or_replace<audio_source>(e, audio_source{ .sound = desc.sound, .playing = desc.playing, .volume = desc.volume });
}
