#pragma once
#include <snk/project_migration/pmg_project_steps.h>
#include <boost/json/object.hpp>
#include <string>
#include <string_view>

// engine.anim_clips (post, EPIC-83 US-83-C, #1474): what it needs to know of a desc, and the step.
namespace prj::migration
{
	class desc_finder;

	inline constexpr std::string_view k_clip_advice = "Import the model again to get its animation back";

	// Types of the old skeleton player that no engine registers since 0.4 (animation_clip_desc, animation_controller_desc):
	// known to the scan, or a project that holds one would never count as migrated.
	bool retired_animation_type(std::string_view type);

	struct anim_clips_state
	{
		// A clip inside the desc can move to a .anim.desc of its own, or an animation_controller_desc (or an override of one)
		// can become a timeline_player_desc.
		bool convertible = false;
		// The clips and controllers that cannot, and the override records that change a clip by its place in the old list;
		// empty: none.
		std::string left;
	};

	// Reads both forms of animation_collection_desc: a clip as an element (version 1) or under "inline" (version 2).
	// `finder`: a controller of an instance names a clip of the prefab it instantiates.
	anim_clips_state anim_clips_of(const boost::json::object& root, const desc_finder& finder);

	bool anim_clips_needed(const scan_result& scan);
	void anim_clips_apply(project_step_context& context);
}
