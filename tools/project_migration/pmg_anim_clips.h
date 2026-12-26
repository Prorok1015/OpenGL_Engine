#pragma once
#include <snk/project_migration/pmg_project_steps.h>
#include <boost/json/value.hpp>
#include <string>
#include <string_view>
#include <vector>

// engine.anim_clips (post, EPIC-83 US-83-C, #1474): what it needs to know of a desc, and the step.
namespace prj::migration
{
	inline constexpr std::string_view k_clip_advice = "Import the model again to get its animation back";

	// Types of the old skeleton player that no engine registers since 0.4 (animation_clip_desc, animation_controller_desc):
	// known to the scan, or a project that holds one would never count as migrated.
	bool retired_animation_type(std::string_view type);

	struct prepared_clips
	{
		// The desc with a reference in place of every clip that can move to a .anim.desc of its own. The file is not made: the
		// reference stands for it.
		boost::json::value root;
		bool convertible = false;
		// The clips that cannot, for the report.
		std::vector<std::string> left;
	};

	// Reads both forms of animation_collection_desc: a clip as an element (version 1) or under "inline" (version 2). `path`: the
	// file, project-relative.
	prepared_clips prepare_clips(boost::json::value root, const std::string& path);

	bool anim_clips_needed(const scan_result& scan);
	void anim_clips_apply(project_step_context& context);
}
