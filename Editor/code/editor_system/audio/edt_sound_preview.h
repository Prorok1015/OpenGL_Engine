#pragma once
#include <snk/audio/aud_audio_system.h>
#include <snk/audio/aud_sound_desc.h>
#include <snk/audio/aud_sound_resource.h>
#include <snk/model_codec/res_tag.h>
#include <snk/resource/resources/res_resource_handle.hpp>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <utility>

namespace res { class resource_system; }
namespace edt { class ui_probe; }

namespace edt
{
	// Listening to a sound in the editor (#1976): one at a time, whoever asked last. Heard whatever the player's volumes and the
	// "no sound" button say, never during Play. Main thread; needs tick() once a frame.
	class sound_preview
	{
	public:
		struct ports
		{
			// Null when called: this editor has no sound, or it is gone.
			std::function<aud::audio_system*()> audio;
			res::resource_system& resources;
			std::function<bool()> play_active;
		};

		struct status
		{
			aud::preview_status sound;
			// Set when it could not be played.
			std::string error;

			bool active() const { return sound.state == aud::preview_state::loading || sound.state == aud::preview_state::playing; }
		};

		explicit sound_preview(ports wired);
		~sound_preview();
		sound_preview(const sound_preview&) = delete;
		sound_preview& operator=(const sound_preview&) = delete;

		// Why nothing may be played now; empty: it may.
		std::string refusal() const;

		// `owner` names the window that asked: only it sees the state and stops the sound.
		void play_file(std::string owner, const res::tag& file, const aud::preview_options& options);
		// A `*.sound.desc` as it is loaded, one of its files at random; `volume` multiplies its own. It ends once the owner asks for its
		// status no more: its button is gone.
		void play_sound(std::string owner, const res::tag& sound, float volume);
		void change(std::string_view owner, float volume, float pitch);
		void stop(std::string_view owner);
		void stop();
		// Of what `owner` plays; `none` when that is nothing.
		status status_of(std::string_view owner);

		void tick();

		// Of the windows that draw a Play button (editor/ui_probe); null: none.
		void set_ui_probe(std::shared_ptr<ui_probe> probe) { m_ui_probe = std::move(probe); }
		ui_probe* probe() const { return m_ui_probe.get(); }

	private:
		aud::audio_system* audio() const { return m_ports.audio ? m_ports.audio() : nullptr; }
		void begin(std::string owner);
		void load();
		void fail(std::string error);

		ports m_ports;
		std::string m_owner;
		std::string m_error;
		bool m_while_asked = false;
		bool m_asked = false;
		float m_volume = 1.f;
		aud::preview_options m_options;
		res::res_handle<aud::clip_resource> m_file;
		res::res_handle<aud::sound_resource> m_sound;
		std::minstd_rand m_rng;
		std::shared_ptr<ui_probe> m_ui_probe;
	};
}
