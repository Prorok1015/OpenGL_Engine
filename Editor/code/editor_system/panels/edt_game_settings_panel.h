#pragma once
#include "edt_game_settings_view.h"
#include <snk/editor/edt_panel_base.h>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>

namespace gs { class game_settings_registry; }

namespace edt
{
	// "Game Settings" (View menu, closed by default; #1544, EPIC-66): the settings the loaded game module declared, grouped by
	// category, each with its caption, description, value and the layer the value comes from (default, project, user, --set).
	// An edit goes to the player's layer and the player's file; Reset takes it away; a value from outside (a file read again,
	// --set) shows without a restart. Only draws the rows of `game_settings_view::model`, which does the checks and the writes.
	class game_settings_panel : public panel_base
	{
	public:
		using registry_getter = std::function<const gs::game_settings_registry*()>;

		game_settings_panel();

		void set_registry_getter(registry_getter getter) { m_registry = std::move(getter); }

	protected:
		void on_render() override;

	private:
		void draw_row(const game_settings_view::row& row);
		void show(const game_settings_view::edit_result& result);

		registry_getter m_registry;
		game_settings_view::model m_model;
		std::string m_message;
		bool m_message_is_problem = false;
		char m_filter[128] = {};
		// The value of the widget being edited, kept between frames until the edit ends.
		std::uint32_t m_editing = 0;
		double m_edit_number = 0.0;
		std::string m_edit_text;
	};
}
