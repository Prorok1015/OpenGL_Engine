#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <boost/describe.hpp>
#include <boost/json/value.hpp>
#include <snk/common/snk_api.h>
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/model_codec/res_tag.h>
#include <snk/scene/scn_timeline_limits.h>

// A timeline of keyed values and events (.anim.desc, EPIC-83 section 5, #1472): tracks address a field of a component of a
// node, keys are parallel arrays, times in seconds. timeline_problems checks it; a load refuses a value of the wrong shape, a
// bad duration or a file over a limit, warns about any other problem and marks its track or event invalid.
namespace scn
{
	enum class timeline_wrap : std::uint8_t { once, loop, ping_pong };
	BOOST_DESCRIBE_ENUM(timeline_wrap, once, loop, ping_pong)

	// How a player wraps the clips it plays (#1474): as_clip leaves it to each clip's own `wrap`.
	enum class timeline_player_wrap : std::uint8_t { as_clip, once, loop, ping_pong };
	BOOST_DESCRIBE_ENUM(timeline_player_wrap, as_clip, once, loop, ping_pong)

	constexpr timeline_wrap wrap_of(timeline_player_wrap player, timeline_wrap clip) noexcept
	{
		switch (player) {
		case timeline_player_wrap::as_clip: return clip;
		case timeline_player_wrap::once: return timeline_wrap::once;
		case timeline_player_wrap::loop: return timeline_wrap::loop;
		case timeline_player_wrap::ping_pong: return timeline_wrap::ping_pong;
		}
		return clip;
	}

	// The JSON names are float, vec2, vec3, vec4, color, quat, bool, enum and tag (desc::enum_names below).
	enum class timeline_value_type : std::uint8_t { float_, vec2, vec3, vec4, color, quat, bool_, enum_, tag };
	BOOST_DESCRIBE_ENUM(timeline_value_type, float_, vec2, vec3, vec4, color, quat, bool_, enum_, tag)

	// `unsupported`: a name the file has that is no kind ("hermite" or an unknown one), kept so that the check can name it.
	enum class timeline_interp_kind : std::uint8_t { step, linear, slerp, ease_in, ease_out, ease_in_out, bezier, unsupported };

	// The interpolation of one segment: a kind, the CSS cubic-bezier points (x1, y1, x2, y2) of `bezier`.
	struct timeline_interp
	{
		timeline_interp_kind kind = timeline_interp_kind::linear;
		std::array<float, 4> bezier{ 0.0f, 0.0f, 1.0f, 1.0f };
		// The name as written, for `unsupported`.
		std::string name{};
		bool operator==(const timeline_interp&) const = default;
	};

	// "interp" of a track: one string for every segment (`uniform`), or one entry per segment. Empty: not written.
	struct timeline_interp_list
	{
		std::vector<timeline_interp> segments{};
		bool uniform = false;
		bool operator==(const timeline_interp_list&) const = default;
	};

	// "data" of an event: the person's JSON as read, handed on uninterpreted. Null: the file has none.
	struct timeline_event_data
	{
		json::value value{};
		bool operator==(const timeline_event_data&) const = default;
	};

	struct timeline_track
	{
		std::vector<std::string> target{};
		std::string component{};
		std::string path{};
		timeline_value_type type = timeline_value_type::float_;
		std::vector<float> times{};
		// `stride_of(type)` numbers per key; a quat is w, x, y, z as written, made unit by the sampler.
		std::vector<float> values{};
		std::vector<res::tag> tags{};
		std::vector<std::string> enums{};
		timeline_interp_list interp{};
		// Not in the file: the load found a problem in this track, nothing should play it.
		bool invalid = false;
	};
	BOOST_DESCRIBE_STRUCT(timeline_track, (), (target, component, path, type, times, values, tags, enums, interp))

	struct timeline_marker
	{
		float time = 0.0f;
		std::string name{};
		timeline_event_data data{};
		// Not in the file: the load found a problem in this event, nothing should send it.
		bool invalid = false;
	};
	BOOST_DESCRIBE_STRUCT(timeline_marker, (), (time, name, data))

	class timeline_desc;


	// Numbers per key: float and bool 1, vec2 2, vec3 3, vec4, color and quat 4; enum and tag keep no numbers (0).
	constexpr std::size_t stride_of(timeline_value_type type) noexcept
	{
		switch (type) {
		case timeline_value_type::float_:
		case timeline_value_type::bool_: return 1;
		case timeline_value_type::vec2: return 2;
		case timeline_value_type::vec3: return 3;
		case timeline_value_type::vec4:
		case timeline_value_type::color:
		case timeline_value_type::quat: return 4;
		case timeline_value_type::enum_:
		case timeline_value_type::tag: return 0;
		}
		return 0;
	}

	// Bool, enum and tag keys hold until the next key.
	constexpr bool is_stepped(timeline_value_type type) noexcept
	{
		return type == timeline_value_type::bool_ || type == timeline_value_type::enum_ || type == timeline_value_type::tag;
	}
}

namespace desc
{
	template<>
	struct enum_names<scn::timeline_wrap> {
		static constexpr std::string_view name = "timeline_wrap";
	};

	template<>
	struct enum_names<scn::timeline_player_wrap> {
		static constexpr std::string_view name = "timeline_player_wrap";
	};

	template<>
	struct enum_names<scn::timeline_value_type> {
		static constexpr std::string_view name = "timeline_value_type";
		static constexpr std::array<std::pair<scn::timeline_value_type, std::string_view>, 3> overrides{ {
			{ scn::timeline_value_type::float_, "float" },
			{ scn::timeline_value_type::bool_, "bool" },
			{ scn::timeline_value_type::enum_, "enum" },
		} };
	};

	// A string or a list of strings and {"bezier": [x1, y1, x2, y2]}. An unknown name reads (as `unsupported`), any other
	// value does not fit.
	template<>
	struct SNK_API json_codec<scn::timeline_interp_list>
	{
		static json::value to_json(const scn::timeline_interp_list& interp);
		static bool from_json(scn::timeline_interp_list& interp, const json::value& in);
	};

	// Any JSON value, kept as it is; timeline_problems refuses one that is not an object.
	template<>
	struct SNK_API json_codec<scn::timeline_event_data>
	{
		static json::value to_json(const scn::timeline_event_data& data);
		static bool from_json(scn::timeline_event_data& data, const json::value& in);
	};

	template<>
	inline constexpr auto field_attrs<scn::timeline_track> = attrs(
		f("target").tooltip("Node ids from the timeline's owner down to the animated node; empty: the owner itself"),
		f("component").tooltip("The component of the node whose field is animated"),
		f("path").tooltip("JSON pointer of the animated field in the component, e.g. /rotation"),
		f("type").tooltip("float, vec2, vec3, vec4, color, quat (w, x, y, z), bool, enum or tag"),
		f("times").tooltip("Key times in seconds, strictly increasing, within [0, duration]"),
		f("values").write_if_valid().tooltip("The numbers of the keys, one stride per key (float, vec*, color, quat, bool)"),
		f("tags").write_if_valid().tooltip("One tag per key (type tag)"),
		f("enums").write_if_valid().tooltip("One value name per key (type enum)"),
		f("interp").kind(field_kind::custom).tooltip("step, linear, slerp, ease_in, ease_out, ease_in_out or {\"bezier\": [x1, y1, x2, y2]}: one for every segment, or a list with one per segment"));

	template<>
	inline constexpr auto field_attrs<scn::timeline_marker> = attrs(
		f("time").tooltip("When the event fires, in seconds within [0, duration]"),
		f("name").tooltip("The name of the event"),
		f("data").kind(field_kind::custom).free_json().tooltip("Optional JSON object handed with the event"));

	template<>
	inline constexpr auto field_attrs<scn::timeline_desc> = attrs(
		f("duration").tooltip("Length of the timeline in seconds"),
		f("wrap").tooltip("once, loop or ping_pong"),
		f("tracks").ref("timeline_track").tooltip("The animated fields with their keys"),
		f("events").ref("timeline_marker").write_if_valid().tooltip("Named events at points in time"));
}

namespace scn
{
	class SNK_API timeline_desc : public desc::schema_desc<timeline_desc, desc::schema_kind::desc>
	{
	public:
		static constexpr std::string_view __type = "timeline_desc";
		using base_type = desc::desc_base;

		// The file is checked against the schema before anything is read: a value of the wrong shape or a list over a limit
		// refuses the load at its full pointer, a key no field reads is a load warning (the first 16, then their count). Then
		// timeline_problems runs: a problem that refuses the file throws, any other is a load warning that marks its track or
		// event invalid.
		virtual void deserialize(desc::desc_system& desc_system, const json::object& object) override;

		float duration = 1.0f;
		timeline_wrap wrap = timeline_wrap::once;
		std::vector<timeline_track> tracks;
		std::vector<timeline_marker> events;

		BOOST_DESCRIBE_CLASS(timeline_desc, (), (duration, wrap, tracks, events), (), ())
	};

	// The custom fields of the elements, by path, for desc_system::mark_document.
	inline constexpr std::array<std::string_view, 2> k_timeline_codec_fields{ "tracks/interp", "events/data" };

	struct timeline_problem
	{
		// A JSON pointer into the file: "/tracks/2/times/3".
		std::string pointer;
		std::string reason;
		// The track or the event it is in; npos: none.
		std::size_t track = static_cast<std::size_t>(-1);
		std::size_t event = static_cast<std::size_t>(-1);
		// A bad duration or a list over a limit: the whole file is refused, not one track.
		bool refuses_file = false;
	};

	// The problems of `timeline` (EPIC-83 section 5), in file order, at most one per track and one per event (the first found).
	// A bad duration and a list over a limit refuse the file; a quat key of length 0 and a track at the address (target,
	// component, path) of an earlier one are problems of that track.
	SNK_API std::vector<timeline_problem> timeline_problems(const timeline_desc& timeline);

	// The interpolation of segment `segment` (from key `segment` to the next one): its own entry, the one for every segment,
	// or without "interp" step for bool, enum and tag, slerp for quat and linear for the rest.
	SNK_API timeline_interp interp_of(const timeline_track& track, std::size_t segment);
}
