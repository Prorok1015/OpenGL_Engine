#pragma once
#include <string>

namespace res { class resource_system; }

namespace edt
{
	// The person's timeline settings (#1989): edt://settings/timeline.json, never the project or the clip.
	struct timeline_settings
	{
		// The step keys snap to, in seconds; 0: off.
		float snap = 1.0f / 30.0f;
		// The widths of the window's columns, in pixels at the 13 px font (edt::em).
		float names_width = 180.0f;
		float panel_width = 240.0f;
		// Of the key panel when it lies under the tracks; a bezier key's fields and graph fit.
		float panel_height = 340.0f;

		bool operator==(const timeline_settings&) const = default;
	};

	inline constexpr float k_timeline_min_names_width = 80.0f;
	inline constexpr float k_timeline_min_panel_width = 160.0f;
	inline constexpr float k_timeline_max_column_width = 600.0f;
	inline constexpr float k_timeline_min_panel_height = 100.0f;
	inline constexpr float k_timeline_max_panel_height = 900.0f;

	// A missing or bad file is the defaults.
	timeline_settings load_timeline_settings(res::resource_system& resources);
	bool save_timeline_settings(res::resource_system& resources, const timeline_settings& settings);

	struct timeline_snap_choice
	{
		const char* label;
		float step;
	};
	inline constexpr timeline_snap_choice k_timeline_snaps[]{ { "off", 0.0f }, { "1/24 s", 1.0f / 24.0f }, { "1/30 s", 1.0f / 30.0f }, { "1/60 s", 1.0f / 60.0f } };
	// The label of `step`; "custom" for one that is no choice.
	const char* timeline_snap_label(float step);
}
