#pragma once
#include "edt_data_document_panel.h"
#include "edt_timeline_node_preview.h"
#include "edt_timeline_targets.h"
#include "edt_timeline_settings.h"
#include "edt_timeline_window_model.h"
#include <boost/json/object.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace edt
{
	// The window of a .anim.desc (#1989, EPIC-83 US-83-E): a ruler, the tracks grouped by node with their keys, and the
	// selected key. Every edit goes through timeline_edit into the data document, so Save and undo are the document's.
	class timeline_window_panel final : public data_document_panel
	{
	public:
		using key_id = timeline_window_model::key_id;

		struct point
		{
			float x = 0.0f;
			float y = 0.0f;
		};

		timeline_window_panel(data_document& document, editor_services& services, document_id id, bool quiet = false);

		timeline_window_model& model() { return m_model; }
		// The snap step shared by every timeline window and Editor Settings; unset: the window keeps its own.
		struct snap_port
		{
			std::function<float()> get;
			// The error, empty when the step was stored.
			std::function<std::string(float)> set;
		};
		void set_snap_port(snap_port port) { m_snap = std::move(port); }
		// The sizes of the names and of the key panel (timeline_settings, whose snap is not looked at); unset: the window
		// keeps its own.
		struct size_port
		{
			std::function<timeline_settings()> get;
			// Called when an edge is let go; the error, empty when they were stored.
			std::function<std::string(const timeline_settings&)> set;
		};
		void set_size_port(size_port port) { m_sizes_port = std::move(port); }
		// Shows only the tracks whose node, component or field holds `text`, whatever the case of ASCII letters.
		void set_search(std::string text) { m_search = std::move(text); }
		// The live preview on a node (#1990): `selected` names the node Preview takes when it is switched on. Unset: the
		// window has no preview.
		struct preview_port
		{
			timeline_node_preview* preview = nullptr;
			std::function<std::optional<timeline_node_preview::target>()> selected;
			// The clip as it is now, as a file holds it.
			std::function<std::vector<std::byte>()> bytes;
			// What "+ Track" and "Animate" offer (timeline_offer_of).
			std::function<timeline_offer(const scn::timeline_desc& clip)> targets;
			// The name of the node at `target` under the object the window works with: empty when it has none or there is no
			// such node, nullopt when there is no object.
			std::function<std::optional<std::string>(const std::vector<std::string>& target)> node_name = nullptr;
		};
		void set_preview_port(preview_port port) { m_preview = std::move(port); }
		// "Make my own copy" of an imported clip; answers why there is none, empty when the copy is made.
		void set_copy_port(std::function<std::string()> make_copy) { m_make_copy = std::move(make_copy); }
		// Shared by the windows, so keys are pasted from one clip into another.
		void set_clipboard(std::shared_ptr<timeline_clipboard> clipboard) { m_clipboard = std::move(clipboard); }
		// A track for `field` of `node` with its first key at the cursor, shown selected. False: refused (refusal()).
		bool add_track(const timeline_target_node& node, const timeline_target_field& field);
		// The item of the Inspector's "Animate" for this window's clip and the field of the node at `path`, `component` as the
		// Inspector names it. True: a track was added.
		bool draw_animate_item(const std::vector<std::uint64_t>& path, std::string_view component, std::string_view pointer);
		// Why the last edit was refused; empty: it was not.
		const std::string& refusal() const { return m_refusal; }
		// Where the last frame drew them, in screen coordinates; nullopt: not drawn.
		std::optional<point> key_position(key_id key) const;
		std::optional<point> lane_position(std::size_t track, float time) const;
		std::optional<point> ruler_position(float time) const;
		// The draggable edges of the names column and of the key panel.
		std::optional<point> names_edge_position() const { return m_names_edge; }
		std::optional<point> panel_edge_position() const { return m_panel_edge; }
		// Pixels of the key panel that are only reached by scrolling.
		float key_panel_hidden() const { return m_key_panel_hidden; }
		std::optional<point> event_position(std::size_t event) const;
		std::optional<point> events_lane_position(float time) const;
		// The selected event's name (0) and data (1) fields.
		std::optional<point> event_field_position(std::size_t field) const;
		// What the data field of the selected event holds, written or not.
		std::string event_data_text() const;
		// Typed into an event's fields and not written yet. Data that did not parse is not: it stays in the field.
		bool has_typed_text() const { return m_event_text && (m_event_text->name_typed || m_event_text->data_typed); }
		// The handle (0 or 1) of the bezier graph.
		std::optional<point> bezier_handle_position(std::size_t handle) const;

	protected:
		// Under the tracks, a bezier key's graph is in view.
		std::pair<float, float> first_size() const override { return { 560.f, 720.f }; }
		void draw_body() override;
		void on_hidden() override;

	private:
		struct lane
		{
			std::size_t track = 0;
			float y = 0.0f;
		};
		struct box_corner
		{
			// In the content of the rows, so the box keeps what was under it when they scroll or pan.
			float time = 0.0f;
			float y = 0.0f;
		};
		struct key_mark
		{
			key_id key;
			point at;
		};
		struct key_drag
		{
			boost::json::object before;
			float start_x = 0.0f;
			float grabbed_time = 0.0f;
			bool moved = false;
			// The document as this gesture left it: anything else changed it, and the gesture is over.
			std::uint64_t generation = 0;
			std::optional<float> shift{};
			// A press on one of several selected keys that moves nothing selects that one.
			std::optional<key_id> only{};
			// The drag moves this event, not keys.
			std::optional<std::size_t> event{};
		};

		// `own_edit`: the change since the last read is this window's, so the selection still names the same keys.
		void refresh_model(bool own_edit = false);
		bool drag_is_stale() const;
		std::string read_only_note() const;
		void draw_clip_header(bool read_only);
		void draw_ruler(float names_width, float width);
		void draw_preview_bar();
		void draw_add_track(bool read_only);
		void draw_target_node(std::size_t at);
		// Adds a track with the value the field holds now, at the cursor of now.
		bool add_track_of(const std::vector<std::uint64_t>& path, const std::string& component, const std::string& pointer);
		void draw_names_hint();
		// The live preview follows the document and the cursor.
		void follow_preview();
		void draw_rows(float names_width, bool read_only);
		void filter_tracks();
		// A handle of `width` x `height` at the cursor; dragging it right adds `sign` times the distance to `column`.
		struct edge_size
		{
			float& stored;
			float shown;
			// 1: grows as the edge goes along its axis; -1: against it.
			float sign;
			float least;
			float most;
		};
		// `across`: the edge stands upright and is dragged sideways.
		std::optional<point> draw_edge(const char* id, float width, float height, bool across, const edge_size& size);
		void handle_canvas(bool read_only);
		void handle_keys(bool read_only);
		void draw_key_panel(bool read_only);
		void draw_value(key_id key);
		void delete_selected();
		void end_drag(bool cancel);
		const key_mark* mark_at(point at) const;
		const lane* lane_at(float y) const;
		void select_in_box(point mouse);
		// A box corner under the mouse reaches no row that is off screen.
		float box_y(float mouse_y) const;

		template<typename Operation>
		bool apply(Operation&& operation);
		// Takes one list ("tracks" or "events") of `timeline` into the document.
		bool put_list(boost::json::object timeline, std::string_view list);
		void handle_events_lane(bool read_only, point mouse);
		void draw_event_panel(bool read_only);
		void draw_interp();
		void draw_bezier(const scn::timeline_interp& interp, const std::vector<timeline_edit::key_ref>& segments);
		void copy_keys();
		void cut_keys();
		void paste_keys();
		// The paste that was refused for the end of the clip, with the clip made longer: one record.
		void draw_extend_and_paste();
		// Why the last edit was refused; the offer to lengthen the clip for a paste belongs to its own refusal only.
		void refuse(std::string why);
		// Writes what was typed into the event's fields to the event it was typed for.
		void commit_event_text();
		void cancel_bezier_drag();

		data_document& m_timeline;
		timeline_window_model m_model;
		std::uint64_t m_read_generation = 0;
		bool m_read = false;
		bool m_fit = true;
		// The clip follows the width of the lanes until a person zooms or pans.
		bool m_view_moved = false;
		float m_fitted_width = 0.0f;
		std::string m_refusal;
		std::vector<lane> m_lanes;
		std::vector<key_mark> m_marks;
		float m_lanes_left = 0.0f;
		float m_lanes_width = 0.0f;
		float m_ruler_y = 0.0f;
		snap_port m_snap;
		size_port m_sizes_port;
		timeline_settings m_sizes;
		std::optional<point> m_names_edge;
		std::optional<point> m_panel_edge;
		float m_key_panel_hidden = 0.0f;
		std::string m_search;
		preview_port m_preview;
		// What the "+ Track" menu shows, taken when it opens.
		timeline_offer m_offer;
		timeline_offer m_animate_offer;
		std::uint64_t m_animate_generation = 0;
		std::optional<std::size_t> m_reveal_track;
		std::function<std::string()> m_make_copy;
		std::uint64_t m_published_generation = 0;
		double m_published_at = 0.0;
		// What the last published version took, seconds.
		double m_publish_cost = 0.0;
		float m_shown_time = 0.0f;
		std::optional<key_drag> m_drag;
		std::shared_ptr<timeline_clipboard> m_clipboard = std::make_shared<timeline_clipboard>();
		struct refused_paste
		{
			float time = 0.0f;
			float duration = 0.0f;
		};
		std::optional<refused_paste> m_refused_paste;
		std::vector<std::pair<std::size_t, point>> m_event_marks;
		float m_events_y = 0.0f;
		// The fields of the selected event as they are typed: of the event they were opened for.
		struct event_text
		{
			std::size_t event = 0;
			// The document they were read from: changed by anyone else, the index may name another event.
			std::uint64_t generation = 0;
			std::string name{};
			std::string data{};
			// Why the data is not written; the text stays as typed.
			std::string data_error{};
			bool name_typed = false;
			bool data_typed = false;
		};
		std::optional<event_text> m_event_text;
		std::array<std::optional<point>, 2> m_event_fields;
		std::array<std::optional<point>, 2> m_bezier_handles;
		struct bezier_drag
		{
			std::array<float, 4> before{};
			std::vector<timeline_edit::key_ref> segments;
			std::size_t handle = 0;
			// As this gesture left the document: changed by anyone else, the indices are not these keys'.
			std::uint64_t generation = 0;
		};
		std::optional<bezier_drag> m_bezier_drag;
		bool m_drag_cancelled = false;
		std::optional<box_corner> m_box_from;
		// Every open row, also the ones scrolled out, with y from the top of the content.
		std::vector<lane> m_rows;
		float m_content_top = 0.0f;
		// The part of the rows that is on screen.
		float m_rows_top = 0.0f;
		float m_rows_bottom = 0.0f;
		float m_lanes_right = 0.0f;
		std::vector<bool> m_columns;
		std::array<float, 3> m_euler{};
		bool m_euler_edited = false;
	};
}
