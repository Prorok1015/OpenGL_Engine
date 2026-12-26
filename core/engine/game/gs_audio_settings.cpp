#include <snk/game/gs_audio_settings.h>
#include <snk/game/gs_game_settings_registry.h>
#include <snk/game/gs_settings.h>
#include <snk/common/logger/engine_log.h>
#include <snk/config/cfg_variables.h>
#include <algorithm>
#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace
{
	struct volume_setting
	{
		const char* name;
		const char* label;
		// Null: of all together.
		const aud::category* group;
	};

	constexpr aud::category k_music = aud::category::music;
	constexpr aud::category k_sfx = aud::category::sfx;
	constexpr aud::category k_ui = aud::category::ui;
	constexpr aud::category k_voice = aud::category::voice;

	constexpr std::array k_volumes{
		volume_setting{ "audio/master", "Master volume", nullptr },
		volume_setting{ "audio/music", "Music volume", &k_music },
		volume_setting{ "audio/sfx", "Effects volume", &k_sfx },
		volume_setting{ "audio/ui", "Interface volume", &k_ui },
		volume_setting{ "audio/voice", "Voice volume", &k_voice },
	};
	constexpr const char* k_mute = "audio/mute_in_background";

	bool is_volume(const gs::setting_info& info)
	{
		return (info.kind == gs::setting_kind::integer || info.kind == gs::setting_kind::real) && info.max > info.min;
	}

	std::string value_text(const gs::game_settings& settings, std::uint32_t id)
	{
		std::array<char, 64> text{};
		settings.copy_value(id, text.data(), text.size());
		return text.data();
	}

	float volume_of(const gs::game_settings& settings, const char* name)
	{
		gs::setting_info info;
		const std::uint32_t id = gs::find_setting(settings, name);
		if (id == 0 || !settings.describe(id, info) || !is_volume(info)) return 1.f;
		const auto value = cfg::parse_float(value_text(settings, id));
		if (!value) return 1.f;
		return static_cast<float>(std::clamp((static_cast<double>(*value) - info.min) / (info.max - info.min), 0.0, 1.0));
	}
}

void gs::audio_settings::declare(game_settings& settings)
{
	setting_info info;
	for (const volume_setting& volume : k_volumes) {
		const std::uint32_t id = find_setting(settings, volume.name);
		if (id == 0) {
			settings.declare_float(volume.name, 1.f, { .label = volume.label, .min = 0.0, .max = 1.0, .step = 0.01, .category = "audio" });
		} else if (settings.describe(id, info) && !is_volume(info)) {
			egLOG_WARN("audio", "the setting '{}' of the game is no number with a range: the engine does not read it, the volume is full", volume.name);
		}
	}
	const std::uint32_t mute = find_setting(settings, k_mute);
	if (mute == 0) {
		settings.declare_bool(k_mute, true, { .label = "Mute in background", .category = "audio" });
	} else if (settings.describe(mute, info) && info.kind != setting_kind::boolean) {
		egLOG_WARN("audio", "the setting '{}' of the game is no bool: the engine does not read it, the game is silent without focus", k_mute);
	}
}

void gs::audio_settings::update(const game_settings_registry& registry)
{
	const bool other = registry.revision() != m_revision;
	if (other) {
		m_revision = registry.revision();
		const std::vector<std::string> modules = registry.modules();
		// One game module at a time (gs::game_layer_factory).
		m_settings = modules.empty() ? nullptr : registry.find(modules.front());
	}
	if (!m_settings || (!other && m_settings->generation() == m_generation)) return;
	m_generation = m_settings->generation();
	read(*m_settings);
}

void gs::audio_settings::read(const game_settings& settings)
{
	for (const volume_setting& volume : k_volumes) {
		float& target = volume.group ? m_volumes.groups[static_cast<std::size_t>(*volume.group)] : m_volumes.master;
		target = volume_of(settings, volume.name);
	}
	setting_info info;
	const std::uint32_t mute = find_setting(settings, k_mute);
	m_mutes_in_background = mute == 0 || !settings.describe(mute, info) || info.kind != setting_kind::boolean
		|| value_text(settings, mute) == "true";
}
