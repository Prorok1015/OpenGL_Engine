#pragma once
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <boost/json/object.hpp>
#include <snk/common/snk_api.h>

namespace scn
{
	// The node a channel of a skeletal clip names, as the target of a timeline track: the node ids from the clip's player
	// down to it (empty: the player's own node). nullopt: the model has no such node.
	using clip_target_resolver = std::function<std::optional<std::vector<std::string>>(std::string_view node_name)>;

	// A clip in the form of animation_clip_desc's JSON ("name", "duration" and key times in ticks, "ticks_per_second",
	// "channels" by node name, each with "position", "rotation", "scale" lists of {value, time}) as a timeline_desc (EPIC-83
	// US-83-C): a track per non-empty list (component "transform", /position and /scale linear, /rotation slerp, quat as w,
	// x, y, z); times in seconds (ticks / ticks_per_second in double, written as f32; 0 ticks per second is 25, as the old
	// player reads it); the keys of a list in the order of their times (a stable sort), keys whose times round to one keep
	// the later; wrap "loop", the old controller's default. The result is empty when `error` says why the clip is no
	// timeline at all: past a limit of one .anim.desc (k_timeline_max_keys, k_timeline_max_tracks, the bytes
	// desc::pretty_json_bytes gives against res::json_byte_limit), no length, a negative or non-finite time or value, a
	// rotation of length 0, a key that is no number list. `skipped_channels` names the channels whose node the resolver
	// does not know, left out.
	// Base-only (include_base): the model import and the project migration call it, never a game module.
	SNK_API boost::json::object timeline_json_of_clip(const boost::json::object& clip, const clip_target_resolver& target_of,
		std::string& error, std::vector<std::string>& skipped_channels);
}
