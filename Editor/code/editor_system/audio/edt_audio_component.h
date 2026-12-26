#pragma once
#include "edt_sound_preview.h"
#include "edt_sound_switch.h"
#include <snk/command/cmd_log_commands.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/editor/edt_registration.h>
#include <snk/model_codec/res_tag.h>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace aud { class audio_system; }
namespace res { class resource_system; }

namespace edt
{
	class editor_context;
	class sound_file_panel;

	// The sound of the editor, whole (#1976): listening to a sound, the windows of sound files, the "no sound" switch of Play with its item
	// in the Play menu, and audio.status.
	class audio_component
	{
	public:
		struct ports
		{
			editor_context& context;
			// The engine's root system: a sound outlives a reload of the game module.
			res::resource_system& resources;
			// Null when called: this editor has no sound, or it is gone.
			std::function<aud::audio_system*()> audio;
			std::function<bool()> play_active;
			const cmd::log_read_filter* log_filter = nullptr;
		};

		explicit audio_component(ports wired);
		~audio_component();
		audio_component(const audio_component&) = delete;
		audio_component& operator=(const audio_component&) = delete;

		void install(std::vector<registration>& out);
		// Once a frame.
		void tick() { m_preview.tick(); }
		// The windows go before the context does.
		void shutdown();

		sound_preview& preview() { return m_preview; }
		sound_switch& game_sound() { return m_switch; }
		// Opens the window of a .wav or .ogg, or brings it to the front.
		void open_file(const res::tag& file);

	private:
		struct window
		{
			std::shared_ptr<sound_file_panel> panel;
			registration registered;
		};

		ports m_ports;
		sound_preview m_preview;
		sound_switch m_switch;
		std::map<std::string, window, std::less<>> m_windows;
		std::uint64_t m_serial = 0;
		connection m_play_state;
	};
}
