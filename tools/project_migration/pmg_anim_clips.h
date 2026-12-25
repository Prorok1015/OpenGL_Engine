#pragma once
#include <snk/project_migration/pmg_project_steps.h>
#include <boost/json/object.hpp>
#include <string>
#include <string_view>

// engine.anim_clips (post, EPIC-83 US-83-C, #1474): what it needs to know of a desc, and the step.
namespace prj::migration
{
	inline constexpr std::string_view k_clip_advice = "Import the model again to get its animation back";

	struct anim_clips_state
	{
		// A clip inside the desc can move to a .anim.desc of its own.
		bool convertible = false;
		// The clips that cannot, and the override records that change a clip by its place in the old list; empty: none.
		std::string left;
	};

	// Reads both forms of animation_collection_desc: a clip as an element (version 1) or under "inline" (version 2).
	anim_clips_state anim_clips_of(const boost::json::object& root);

	bool anim_clips_needed(const scan_result& scan);
	void anim_clips_apply(project_step_context& context);
}
