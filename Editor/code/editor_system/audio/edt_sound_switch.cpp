#include "edt_sound_switch.h"
#include "../core/edt_settings.h"
#include <snk/audio/aud_audio_system.h>
#include <snk/common/logger/engine_log.h>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace json = boost::json;

namespace
{
	constexpr std::string_view k_settings_name = "audio.json";
	constexpr std::string_view k_muted = "game_is_muted";
}

edt::sound_settings edt::load_sound_settings(res::resource_system& resources)
{
	const std::optional<std::string> text = read_setting(resources, k_settings_name);
	if (!text) return {};
	boost::system::error_code error;
	const json::value held = json::parse(*text, error);
	const json::object* object = held.if_object();
	const json::value* muted = object ? object->if_contains(k_muted) : nullptr;
	if (error || !object || (muted && !muted->is_bool())) {
		egLOG_WARN("audio", "{} cannot be read: the sound is on", settings_tag(k_settings_name).view());
		return {};
	}
	return { .game_is_muted = muted && muted->get_bool() };
}

bool edt::save_sound_settings(res::resource_system& resources, const sound_settings& settings)
{
	return write_setting(resources, k_settings_name, json::serialize(json::object{ { k_muted, settings.game_is_muted } }));
}

edt::sound_switch::sound_switch(std::function<aud::audio_system*()> audio, res::resource_system& resources)
	: m_audio(std::move(audio))
	, m_resources(resources)
	, m_settings(load_sound_settings(resources))
{
	apply();
}

void edt::sound_switch::apply() const
{
	if (aud::audio_system* audio = m_audio ? m_audio() : nullptr) audio->set_muted(m_settings.game_is_muted);
}

void edt::sound_switch::set_muted(bool muted)
{
	if (muted == m_settings.game_is_muted) return;
	m_settings.game_is_muted = muted;
	apply();
	if (!save_sound_settings(m_resources, m_settings)) {
		egLOG_WARN("audio", "{} could not be written: the choice holds until the editor closes", settings_tag(k_settings_name).view());
	}
}

void edt::sound_switch::on_play_state(play_state state, play_reason reason)
{
	const bool starts = state != play_state::stopped && !std::exchange(m_plays, state != play_state::stopped);
	if (starts && is_muted() && reason != play_reason::module_reloaded) egLOG_INFO("audio", "the sound is off: Game View");
}
