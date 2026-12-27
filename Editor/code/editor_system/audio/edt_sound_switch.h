#pragma once
#include <snk/editor/edt_editor_events.h>
#include <functional>

namespace aud { class audio_system; }
namespace res { class resource_system; }

namespace edt
{
	// The person's settings of the sound (#1976): edt://settings/audio.json, never the project.
	struct sound_settings
	{
		bool game_is_muted = false;

		bool operator==(const sound_settings&) const = default;
	};

	// A missing file is the defaults; a bad one too, with a warning.
	sound_settings load_sound_settings(res::resource_system& resources);
	bool save_sound_settings(res::resource_system& resources, const sound_settings& settings);

	// The "no sound" button of the Game View: the game in Play goes on unheard, also after a restart of the editor. Main thread.
	class sound_switch
	{
	public:
		// `audio`: null when called without sound. Takes the settings and applies them.
		sound_switch(std::function<aud::audio_system*()> audio, res::resource_system& resources);

		bool is_muted() const { return m_settings.game_is_muted; }
		void set_muted(bool muted);
		// Says in the log at the start of Play why nothing is heard.
		void on_play_state(play_state state, play_reason reason);

	private:
		void apply() const;

		std::function<aud::audio_system*()> m_audio;
		res::resource_system& m_resources;
		sound_settings m_settings;
		bool m_plays = false;
	};
}
