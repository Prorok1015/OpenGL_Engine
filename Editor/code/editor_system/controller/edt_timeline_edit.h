#pragma once
#include <snk/scene/scn_timeline_desc.h>
#include <boost/json/object.hpp>
#include <boost/json/value.hpp>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The edits of a .anim.desc as its document holds it (#1987, EPIC-83 US-83-E), for the timeline window and the agent's
// commands alike. An edit changes only the tracks or the event it names, so the rest of the file is saved as it was,
// and reads and checks only those. A refused edit leaves the object untouched.
namespace edt::timeline_edit
{
	// Keys of a track are at least this far apart: a key moved or set closer is stopped there or is that key.
	inline constexpr float k_min_key_gap = 1e-4f;

	struct result
	{
		// Empty: done. Otherwise why not, with the JSON pointer of the value at fault.
		std::string error;
		std::string pointer;
		// The track, key or event the edit made or changed.
		std::size_t index = 0;
		// move_keys, move_key: how far the keys moved, after the stops.
		float shift = 0.0f;

		explicit operator bool() const { return error.empty(); }
	};

	struct track_address
	{
		std::vector<std::string> target;
		std::string component;
		std::string path;
	};

	struct key_ref
	{
		std::size_t track = 0;
		std::size_t key = 0;
	};

	// What is wrong with a timeline as a whole, the reasons of scn::timeline_problems.
	std::vector<std::string> problems_of(const boost::json::object& timeline);
	// A key's value: a number (float), a bool or 0/1 (bool), an array of numbers (vec2..4, color, quat w x y z), a
	// value name (enum) or a tag (tag).
	result add_track(boost::json::object& timeline, const track_address& address, scn::timeline_value_type type, float time,
		const boost::json::value& value);
	result remove_track(boost::json::object& timeline, std::size_t track);

	// Adds a key, or gives the key already at `time` the value. The segment a new key splits keeps its interpolation on
	// both sides.
	result set_key(boost::json::object& timeline, std::size_t track, float time, const boost::json::value& value);
	// The key stops at its neighbours and at the ends of the timeline: keys never change places.
	result move_key(boost::json::object& timeline, std::size_t track, std::size_t key, float time);
	// The keys move together, of one track or of several: the shift is cut to what the nearest key that stays and the
	// ends of the timeline leave to every one of them. All of them move, or none (a key that is not there).
	result move_keys(boost::json::object& timeline, std::span<const key_ref> keys, float shift);
	// The last key of a track is not removed: a track without keys is not a track.
	result remove_key(boost::json::object& timeline, std::size_t track, std::size_t key);
	// The same for keys of one track or of several: all of them go, or none.
	result remove_keys(boost::json::object& timeline, std::span<const key_ref> keys);
	// `interp`: a name or {"bezier": [x1, y1, x2, y2]}, for the segment from key `segment` to the next.
	result set_interp(boost::json::object& timeline, std::size_t track, std::size_t segment, const boost::json::value& interp);

	// The same interpolation for several segments, named by the key each starts at: all of them or none.
	result set_interps(boost::json::object& timeline, std::span<const key_ref> segments, const boost::json::value& interp);

	struct pasted_key
	{
		std::size_t track = 0;
		float time = 0.0f;
		boost::json::value value;
		// Of the segment from this key; null: what the track has there.
		boost::json::value interp;
	};

	// Sets every key (one at the same time takes the value), then the interpolations: all of them or none.
	result paste_keys(boost::json::object& timeline, std::span<const pasted_key> keys);

	// `data`: null for none.
	result add_event(boost::json::object& timeline, float time, std::string_view name, const boost::json::value& data);
	// The event keeps its place in the list, whatever its time.
	result set_event(boost::json::object& timeline, std::size_t event, float time, std::string_view name, const boost::json::value& data);
	result remove_event(boost::json::object& timeline, std::size_t event);

	// Refused when a key or an event would be left after the end.
	result set_duration(boost::json::object& timeline, float duration);
	result set_wrap(boost::json::object& timeline, scn::timeline_wrap wrap);
}
