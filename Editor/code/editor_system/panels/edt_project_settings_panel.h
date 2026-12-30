#pragma once
#include "../settings/edt_project_settings.h"
#include "edt_schema_inspector.h"
#include <snk/editor/edt_panel_base.h>

#include <functional>
#include <optional>
#include <string>

namespace edt
{
	namespace picker { class catalog; }

	// "Project Settings" (View menu, closed by default, #2110): settings of the project's manifest; the game's version, the start
	// level and Lighting.
	// Only draws `project_settings::model`, which does the checks and the writes.
	class project_settings_panel : public panel_base
	{
	public:
		using catalog_getter = std::function<const picker::catalog*()>;

		project_settings_panel(project_settings::ports ports, catalog_getter catalog);

	protected:
		void on_before_begin() override;
		void on_render() override;
		void on_hidden() override;

	private:
		void draw_game_version();
		void draw_start_level();
		void draw_lighting();
		void draw_custom_pipeline();
		void draw_bloom();
		void drop_dragged_bloom();

		project_settings::model m_model;
		catalog_getter m_catalog;
		schema_ui::map_edit_state m_picker;
		std::string m_message;
		std::string m_version;
		bool m_version_edited = false;
		double m_read_at = 0.0;
		bool m_custom_wanted = false;
		// While the slider is held.
		std::optional<float> m_dragged_bloom;
	};
}
