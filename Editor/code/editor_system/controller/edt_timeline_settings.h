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

		bool operator==(const timeline_settings&) const = default;
	};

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
