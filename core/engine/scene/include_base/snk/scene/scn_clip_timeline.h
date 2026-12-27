#pragma once
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <boost/json/object.hpp>
#include <boost/json/value.hpp>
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
	// the later; wrap "loop", the old controller's default. The result is the file as a writer stores it
	// (desc::pretty_json_bytes); empty when `error` says why the clip is no timeline at all: past a limit of one .anim.desc
	// (k_timeline_max_keys, k_timeline_max_tracks, `max_bytes`: what res::json_byte_limit gives for the file's name), no
	// length, a negative or non-finite time or value, a rotation a load would refuse (length 0, too long), a key that is
	// no number list. `skipped_channels` names the channels whose node the resolver does not know, left out.
	// Base-only (include_base): the model import (the engine's library and the decoder process, which links no engine and
	// compiles this file itself) and the project migration call it, never a game module.
	SNK_API std::vector<std::byte> timeline_file_of_clip(const boost::json::object& clip, const clip_target_resolver& target_of,
		std::size_t max_bytes, std::string& error, std::vector<std::string>& skipped_channels);

	// The name of a clip's file beside the desc `owner_file` ("robot.prefab.desc"), without ".anim.desc": "robot.<clip>", the
	// clip's name with '_' for anything but [A-Za-z0-9_-] and cut so that "_<number of 4 digits>.anim.desc" still fits a
	// file name. Empty: the owner's name leaves no room. The model import and the project migration name the files by it,
	// so a re-import of a migrated model writes the same ones.
	SNK_API std::string clip_timeline_stem(std::string_view owner_file, std::string_view clip_name);

	// The step 1 -> 2 of animation_collection_desc (#1474): a clip that was an element of "clips" becomes {"name", "inline":
	// the clip as it was}, which nothing plays and nothing loses; a type step writes no files, so the project step
	// engine.anim_clips turns "inline" into {"name", "timeline": a reference to a .anim.desc}.
	SNK_API void migrate_animation_collection_v1(boost::json::object& collection);
}
