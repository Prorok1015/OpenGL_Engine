#include "sound_desk.h"

#include <snk/audio/aud_audio.h>
#include <snk/game/gs_game_module.h>
#include <snk/input/inp_action_state.h>
#include <snk/model_codec/res_tag.h>
#include <snk/scene/scn_debug_draw.h>
#include <entt/entity/registry.hpp>
#include <glm/vec3.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <format>
#include <string>
#include <string_view>

namespace
{
	constexpr std::string_view k_knock = "res://sounds/knock.sound.desc";
	constexpr std::array<std::string_view, 2> k_tunes{ "res://sounds/tune.sound.desc", "res://sounds/march.sound.desc" };
	constexpr float k_crossfade_seconds = 2.f;
	constexpr float k_volume_step = 0.1f;

	// The engine declares this setting after the module's register_content, so it is looked for by name while the game runs.
	gs::setting_float music_volume(const gs::game_settings& settings)
	{
		return gs::setting_float{ gs::find_setting(settings, "audio/music") };
	}

	float value_of(const gs::game_settings& settings, gs::setting_float setting)
	{
		std::array<char, 32> text{};
		settings.copy_value(setting.id, text.data(), text.size());
		const std::string_view written{ text.data() };
		float value = 1.f;
		std::from_chars(written.data(), written.data() + written.size(), value);
		return value;
	}

	class sound_desk final : public ecs::system_interface
	{
	public:
		explicit sound_desk(gs::game_settings* settings) : m_settings(settings) {}

		void update(entt::registry& reg)
		{
			if (!m_started) {
				m_started = true;
				play_tune(reg);
			}
			if (const auto* keys = reg.ctx().find<inp::action_state>()) press(reg, *keys);
			show(reg);
		}

	private:
		void press(const entt::registry& reg, const inp::action_state& keys)
		{
			if (keys.pressed("Jump")) aud::play(reg, res::tag{ std::string(k_knock) });
			if (keys.pressed("NextTune")) {
				m_tune = (m_tune + 1) % k_tunes.size();
				play_tune(reg);
			}
			if (keys.pressed("Silence")) {
				aud::stop_music(reg, k_crossfade_seconds);
				m_silent = true;
			}
			if (keys.pressed("MusicLouder")) change_volume(k_volume_step);
			if (keys.pressed("MusicQuieter")) change_volume(-k_volume_step);
		}

		void play_tune(const entt::registry& reg)
		{
			aud::play_music(reg, res::tag{ std::string(k_tunes[m_tune]) }, k_crossfade_seconds);
			m_silent = false;
		}

		void change_volume(float by)
		{
			const gs::setting_float volume = music_volume(*m_settings);
			if (m_settings->set(volume, std::clamp(value_of(*m_settings, volume) + by, 0.f, 1.f))) m_settings->save();
		}

		void show(const entt::registry& reg) const
		{
			namespace draw = scn::debug_draw;
			if (!draw::enabled(reg)) return;
			const int percent = static_cast<int>(value_of(*m_settings, music_volume(*m_settings)) * 100.f + 0.5f);
			const std::array<std::string, 4> lines{
				"Пробел: звук",
				std::format("M: другая музыка (играет {})", m_silent ? "тишина" : m_tune == 0 ? "первая" : "вторая"),
				"S: тишина",
				std::format("Вверх, вниз: громкость музыки, {} %", percent),
			};
			glm::vec3 at{ -4.f, 3.f, 0.f };
			for (const std::string& line : lines) {
				draw::text(reg, at, line, { .color = { 1.f, 1.f, 1.f, 1.f } });
				at.y -= 1.f;
			}
		}

		gs::game_settings* m_settings;
		std::size_t m_tune = 0;
		bool m_started = false;
		bool m_silent = false;
	};
}

void sandbox::package_sound_desk(gs::module_context& context)
{
	context.package_asset(k_knock);
	for (const std::string_view tune : k_tunes) context.package_asset(tune);
}

void sandbox::register_sound_desk_system(ecs::system_factory& systems, gs::game_settings& settings)
{
	systems.register_system<&sound_desk::update, sound_desk>(k_sound_desk_system, {}, &settings);
}
