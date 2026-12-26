#pragma once
#include "edt_data_document_panel.h"
#include "edt_sound_window_model.h"
#include <snk/editor/edt_panel_base.h>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace edt
{
	// The window of a sound_desc data document (#1976): the player above the fields, the files under them.
	class sound_window_panel final : public data_document_panel
	{
	public:
		sound_window_panel(data_document& document, editor_services& services, sound_preview& preview, res::resource_system& resources,
			document_id id, bool quiet = false);

		sound_window_model& model() { return m_model; }

	protected:
		void draw_before_fields() override;
		void draw_after_fields() override;

	private:
		void take_edits();

		data_document& m_sound_document;
		editor_services& m_sound_services;
		std::optional<std::uint64_t> m_taken;
		sound_window_model m_model;
	};

	// A sound file shown read-only (#1976).
	class sound_file_panel final : public panel_base
	{
	public:
		sound_file_panel(const std::string& id, const res::tag& file, sound_preview& preview, res::resource_system& resources);

		void set_on_close(std::function<void()> on_close) { m_on_close = std::move(on_close); }
		void request_focus() { m_focus = true; }
		sound_window_model& model() { return m_model; }

	protected:
		void on_before_begin() override;
		void on_render() override;
		void on_hidden() override;

	private:
		sound_window_model m_model;
		std::function<void()> m_on_close;
		bool m_focus = false;
	};
}
