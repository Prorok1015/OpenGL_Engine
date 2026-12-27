#pragma once
#include "edt_timeline_clipboard.h"
#include "edt_timeline_edit.h"
#include <boost/json/object.hpp>
#include <boost/json/value.hpp>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace edt
{
	// What the timeline window holds of a clip besides its document (#1989, EPIC-83 US-83-E): the parsed tracks, the
	// selection, the cursor and the view of the time axis. Pure: the edits go into an object the window hands in.
	class timeline_window_model
	{
	public:
		using key_id = std::pair<std::size_t, std::size_t>; // track, key

		struct group
		{
			std::string label;
			std::vector<std::size_t> tracks;
		};

		static constexpr float k_min_pixels_per_second = 10.0f;
		static constexpr float k_max_pixels_per_second = 4000.0f;

		// Reads `timeline` again. A selection of keys that are not there any more is dropped.
		void refresh(const boost::json::object& timeline);
		const scn::timeline_desc& clip() const { return m_clip; }
		const std::vector<group>& groups() const { return m_groups; }
		// The first problem of the clip as timeline_problems finds it; nullopt: none.
		const std::optional<scn::timeline_problem>& problem() const { return m_problem; }
		// False: the file has a shape no track can be read from.
		bool readable() const { return m_readable; }
		// The track has no problem and a value for every key: only such a track is sampled or has its values shown.
		bool usable(std::size_t track) const { return track < m_usable.size() && m_usable[track]; }
		// The duration as a range the cursor and the view can live in.
		float length() const { return m_clip.duration > 0.0f ? m_clip.duration : 0.0f; }

		bool is_expanded(const std::string& group) const { return m_expanded.contains(group); }
		void toggle_expanded(const std::string& group);
		void expand_group_of(std::size_t track);

		// Tracks a search leaves out: nothing of them stays selected, so no key press edits what is not seen.
		void set_hidden(std::vector<bool> hidden);
		bool is_hidden(std::size_t track) const { return track < m_hidden.size() && m_hidden[track]; }

		const std::set<key_id>& selection() const { return m_selection; }
		bool is_selected(key_id key) const { return m_selection.contains(key); }
		std::optional<std::size_t> selected_track() const { return m_track; }
		void select(key_id key);
		void toggle(key_id key);
		// From the last selected key of the track to `key`; only `key` when the track has none.
		void select_range(key_id key);
		void select_also(key_id key) { m_selection.insert(key); m_track = key.first; m_event.reset(); }
		void select_track(std::size_t track) { m_track = track; }
		void clear_selection() { m_selection.clear(); m_event.reset(); }
		// After a change from outside every index may name another track or key.
		void forget_indices() { m_selection.clear(); m_track.reset(); m_event.reset(); }
		// An event and keys are not selected together.
		std::optional<std::size_t> selected_event() const { return m_event; }
		void select_event(std::size_t event) { m_selection.clear(); m_track.reset(); m_event = event; }
		// Every key of the selected track; when all are selected already, every key of the clip.
		void select_all();

		float cursor() const { return m_cursor; }
		void set_cursor(float time);
		// Seconds; 0: off.
		float snap() const { return m_snap; }
		void set_snap(float step) { m_snap = step > 0.0f ? step : 0.0f; }
		float snapped(float time) const;
		void step_cursor(int steps);
		// The cursor to the previous (-1) or next (+1) key of the selected track.
		void jump_to_key(int direction);

		float pixels_per_second() const { return m_pixels_per_second; }
		float scroll() const { return m_scroll; }
		float x_of(float time) const { return (time - m_scroll) * m_pixels_per_second; }
		float time_at(float x) const { return m_scroll + x / m_pixels_per_second; }
		// Keeps the time under `x` where it is.
		void zoom(float factor, float x);
		void pan(float pixels);
		void fit(float width);

		// The value of `track` at `time` as a key holds it: what a key added there is given.
		boost::json::value value_at(std::size_t track, float time) const;
		timeline_edit::result add_key(boost::json::object& timeline, std::size_t track, float time) const;
		// All of the selection or nothing: a track is not left without keys.
		timeline_edit::result remove_selected(boost::json::object& timeline) const;
		timeline_edit::result move_selected(boost::json::object& timeline, float shift) const;
		// The event keeps its name and data.
		timeline_edit::result move_event(boost::json::object& timeline, std::size_t event, float time) const;

		// The selected keys as a paste takes them.
		timeline_clipboard copy_selected() const;

		struct paste_plan
		{
			// Why nothing can be pasted; empty: `keys` can.
			std::string refused;
			// Set when the clip has no track for a key: its node and field, for a message with the node's name.
			std::optional<std::pair<std::vector<std::string>, std::string>> missing;
			// Set when the clip only has to be this long.
			std::optional<float> needs_duration;
			std::vector<timeline_edit::pasted_key> keys;
		};
		// Where the clipboard's keys go from `time` on: the tracks of the same address, or for keys of one track the
		// selected track of its type.
		paste_plan plan_paste(const timeline_clipboard& clipboard, float time) const;
		// Selects the keys the paste put in.
		void select_pasted(std::span<const timeline_edit::pasted_key> keys);

		// The "interp" entry of the segment from `key`; null for the last key.
		boost::json::value interp_at(key_id key) const;

	private:
		scn::timeline_desc m_clip;
		std::vector<group> m_groups;
		std::optional<scn::timeline_problem> m_problem;
		std::vector<bool> m_usable;
		std::vector<bool> m_hidden;
		bool m_readable = true;
		std::set<std::string> m_expanded;
		std::set<key_id> m_selection;
		std::optional<std::size_t> m_track;
		std::optional<std::size_t> m_event;
		float m_cursor = 0.0f;
		float m_snap = 1.0f / 30.0f;
		float m_pixels_per_second = 200.0f;
		float m_scroll = 0.0f;
	};
}
