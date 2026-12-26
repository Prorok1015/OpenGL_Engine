#pragma once
#include "edt_sound_preview.h"
#include <snk/audio/aud_sound_desc.h>
#include <snk/audio/aud_sound_file.h>
#include <snk/model_codec/res_tag.h>
#include <snk/resource/resources/res_resource_handle.hpp>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace res { class resource_system; }

namespace edt
{
	// What is known of a set of sound files, read again when they change on the disk. The files themselves are let go of at once. Main thread.
	class sound_file_facts
	{
	public:
		struct fact
		{
			enum class state { loading, ready, failed };

			state now = state::loading;
			aud::sound_info info;
			std::size_t file_bytes = 0;
			std::string error;
		};

		explicit sound_file_facts(res::resource_system& resources) : m_resources(resources) {}
		~sound_file_facts() { show({}); }
		sound_file_facts(const sound_file_facts&) = delete;
		sound_file_facts& operator=(const sound_file_facts&) = delete;

		void show(const std::vector<res::tag>& files);
		// Once a frame.
		void update();
		// By the place in show().
		const fact& of(std::size_t index) const { return m_items[index]->known; }

	private:
		struct item
		{
			res::tag file;
			res::res_handle<aud::clip_resource> handle;
			fact known;
			bool stale = true;
		};

		res::resource_system& m_resources;
		std::vector<std::unique_ptr<item>> m_items;
	};

	// The window of a sound (#1976) without ImGui: its files, which of them is listened to, and the Play button. A `*.sound.desc` with
	// the values as they are edited, or a bare sound file.
	class sound_window_model
	{
	public:
		// `owner`: of the preview. Both outlive the model.
		sound_window_model(sound_preview& preview, res::resource_system& resources, std::string owner);
		~sound_window_model();
		sound_window_model(const sound_window_model&) = delete;
		sound_window_model& operator=(const sound_window_model&) = delete;

		// What is heard follows: the volume and the pitch at once, another loop or file from its start.
		void set_sound(aud::sound_desc sound);
		void set_file(const res::tag& file);
		// Once a frame.
		void update();

		const std::vector<res::tag>& files() const { return m_sound.clips; }
		std::size_t selected() const { return m_selected; }
		void select(std::size_t index);

		// "1.25 s, 48000 Hz, stereo"
		std::string format_text(std::size_t index) const;
		// "file 120 KB, decoded 469 KB, plays from memory"
		std::string size_text(std::size_t index) const;
		// Why the file cannot be played; empty: it can, or it still loads.
		const std::string& file_error(std::size_t index) const { return m_facts.of(index).error; }

		// Play, or Stop while it plays.
		void toggle();
		// Why Play is off; empty: it is on. Stop is never off.
		std::string refusal() const;
		sound_preview::status status() const { return m_preview.status_of(m_owner); }
		ui_probe* probe() const { return m_preview.probe(); }

	private:
		void play();

		sound_preview& m_preview;
		std::string m_owner;
		aud::sound_desc m_sound;
		std::size_t m_selected = 0;
		sound_file_facts m_facts;
	};

	// "0:01.2 / 1:04.0"
	std::string sound_position_text(double position_seconds, double length_seconds);
}
