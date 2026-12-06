#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include <snk/scene/scn_timeline_desc.h>
#include <snk/scene/scn_timeline_sample.h>
#include <snk/desc/adapters/desc_adapter_t.h>
#include <snk/resource/res_diagnostics.h>
#include <snk/resource/res_pretty_json.h>
#include <boost/json.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <format>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The timeline of .anim.desc (#1472, EPIC-83 section 5): the file saves what it read, every rule of the format is a problem
// with its JSON pointer, a load refuses a broken shape or a file over a limit and marks a bad track invalid; the sampler.

namespace {

namespace json = boost::json;

std::string canonical(std::string_view text)
{
	const std::vector<std::byte> bytes = res::pretty_json_bytes(json::parse(text));
	return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

// The example of EPIC-83 section 5 with numbers a float keeps exactly, the event's data without a tag (#1472 PR 1).
constexpr const char* k_example = R"({
	"__type": "timeline_desc", "__version": 1,
	"duration": 0.5, "wrap": "once",
	"tracks": [
		{ "target": ["9f1c2a7b3d4e5f60"], "component": "transform", "path": "/rotation", "type": "quat",
			"times": [0.0, 0.5], "values": [1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0], "interp": ["slerp"] },
		{ "target": [], "component": "material", "path": "/uniforms/emissive", "type": "color",
			"times": [0.0, 0.25, 0.5], "values": [0.0, 0.0, 0.0, 1.0, 1.0, 0.75, 0.25, 1.0, 0.0, 0.0, 0.0, 1.0],
			"interp": [{ "bezier": [0.5, 0.0, 0.75, 1.0] }, "ease_out"] },
		{ "target": [], "component": "scn.material_desc", "path": "/mlt_desc", "type": "tag",
			"times": [0.0, 0.25], "tags": ["res://materials/card_front.mat.desc", "res://materials/card_back.mat.desc"] }
	],
	"events": [ { "time": 0.25, "name": "card_flip", "data": { "volume": 0.8, "loud": true, "times": 2 } } ]
})";

struct timeline_fixture : test_util::scene_env
{
	timeline_fixture()
		: adapter(*rs, *descs)
	{
	}

	scn::timeline_desc read(std::string_view text)
	{
		scn::timeline_desc timeline;
		timeline.deserialize(*descs, json::parse(text).as_object());
		return timeline;
	}

	static json::object fields_of(const scn::timeline_desc& timeline)
	{
		json::object out;
		timeline.serialize(out);
		return out;
	}

	std::vector<res::diagnostic> diagnostics_of(const res::tag& tag)
	{
		auto handle = require_loaded<desc::desc_base>(tag);
		res::diagnostics_collector collector;
		collector.collect(handle.get_control_block());
		return collector.items();
	}

	static const res::diagnostic* at(const std::vector<res::diagnostic>& items, std::string_view path)
	{
		const auto it = std::ranges::find_if(items, [&](const res::diagnostic& d) { return d.json_path == path; });
		return it == items.end() ? nullptr : &*it;
	}

	core::desc::desc_adapter_t adapter;
};

// A timeline of one second with one good track of each storage.
scn::timeline_desc good_timeline()
{
	scn::timeline_desc timeline;
	timeline.duration = 1.0f;
	scn::timeline_track position;
	position.component = "transform";
	position.path = "/position";
	position.type = scn::timeline_value_type::vec3;
	position.times = { 0.0f, 0.5f, 1.0f };
	position.values = { 0, 0, 0, 1, 2, 3, 0, 0, 0 };
	timeline.tracks.push_back(position);
	scn::timeline_track material;
	material.component = "scn.material_desc";
	material.path = "/mlt_desc";
	material.type = scn::timeline_value_type::tag;
	material.times = { 0.0f, 0.5f };
	material.tags = { res::tag{ "res://a.mat.desc" }, res::tag{ "res://b.mat.desc" } };
	timeline.tracks.push_back(material);
	scn::timeline_track mode;
	mode.component = "camera";
	mode.path = "/projection";
	mode.type = scn::timeline_value_type::enum_;
	mode.times = { 0.0f };
	mode.enums = { "perspective" };
	timeline.tracks.push_back(mode);
	scn::timeline_marker marker;
	marker.time = 0.5f;
	marker.name = "half";
	timeline.events.push_back(marker);
	return timeline;
}

scn::timeline_track one_track(scn::timeline_value_type type, std::vector<float> times, std::vector<float> values)
{
	scn::timeline_track track;
	track.component = "transform";
	track.path = "/x";
	track.type = type;
	track.times = std::move(times);
	track.values = std::move(values);
	return track;
}

scn::timeline_desc with_track(scn::timeline_track track)
{
	scn::timeline_desc timeline;
	timeline.duration = 1.0f;
	timeline.tracks.push_back(std::move(track));
	return timeline;
}

scn::timeline_interp_list uniform(scn::timeline_interp_kind kind)
{
	scn::timeline_interp_list list;
	list.uniform = true;
	list.segments.push_back(scn::timeline_interp{ kind });
	return list;
}

scn::timeline_interp_list per_segment(std::vector<scn::timeline_interp> segments)
{
	scn::timeline_interp_list list;
	list.segments = std::move(segments);
	return list;
}

const scn::timeline_problem* problem_at(const std::vector<scn::timeline_problem>& problems, std::string_view pointer)
{
	const auto it = std::ranges::find_if(problems, [&](const scn::timeline_problem& p) { return p.pointer == pointer; });
	return it == problems.end() ? nullptr : &*it;
}

bool says(const std::vector<scn::timeline_problem>& problems, std::string_view pointer, std::string_view part)
{
	const scn::timeline_problem* found = problem_at(problems, pointer);
	return found && found->reason.find(part) != std::string::npos;
}

std::string many_keys_track(std::size_t keys)
{
	std::string times;
	std::string values;
	times.reserve(keys * 8);
	values.reserve(keys * 4);
	for (std::size_t i = 0; i < keys; ++i) {
		if (i) {
			times += ",";
			values += ",";
		}
		times += std::to_string(static_cast<double>(i) / static_cast<double>(keys));
		values += "0";
	}
	return R"({ "component": "transform", "path": "/x", "type": "float", "times": [)" + times + R"(], "values": [)" + values + "] }";
}

} // namespace

BOOST_FIXTURE_TEST_SUITE(ScnTimelineDescTests, timeline_fixture)

BOOST_AUTO_TEST_CASE(TheTimelineIsADocumentType_ItsTagsAreAPlainListOfTags)
{
	const desc::type_schema* timeline = descs->find_schema("timeline_desc");
	BOOST_REQUIRE(timeline);
	BOOST_TEST(timeline->is_document);
	BOOST_TEST(descs->current_version("timeline_desc") == 1);
	const desc::type_schema* track = descs->find_schema("timeline_track");
	BOOST_REQUIRE(track);
	const desc::field_schema* tags = track->find_field("/tags");
	BOOST_REQUIRE(tags);
	BOOST_CHECK((tags->kind == desc::field_kind::array));
	BOOST_CHECK((tags->element == desc::field_kind::res_tag));
	const desc::field_schema* interp = track->find_field("/interp");
	BOOST_REQUIRE(interp);
	BOOST_CHECK((interp->kind == desc::field_kind::custom));
	const desc::field_schema* type = track->find_field("/type");
	BOOST_REQUIRE(type);
	BOOST_TEST(type->ref_type == "timeline_value_type");
	BOOST_REQUIRE(descs->schemas().find_enum("timeline_value_type"));
	BOOST_TEST(descs->schemas().find_enum("timeline_value_type")->find("float") != nullptr);
	BOOST_REQUIRE(descs->find_schema("timeline_marker"));
	static_assert(desc::kind_of<std::vector<res::tag>> == desc::field_kind::array);
	static_assert(desc::element_kind_of<std::vector<res::tag>>() == desc::field_kind::res_tag);
	static_assert(!desc::has_json_codec<std::vector<res::tag>>);
}

// The clips of the CI's card project (tools/headless/card_glow, #1473 and PR 5 of #1472) load without a problem, and the
// turn of flip_card.anim.desc is written as unit quaternions.
BOOST_AUTO_TEST_CASE(TheCardProjectsClips_LoadWithoutProblems)
{
	for (const char* name : { "glow_card.anim.desc", "flip_card.anim.desc" }) {
		const std::filesystem::path path = std::filesystem::path{ SNK_REPO_ROOT_DIR } / "tools/headless/card_glow/res/anim" / name;
		std::ifstream in(path, std::ios::binary);
		BOOST_REQUIRE_MESSAGE(in, path.string());
		put(name, std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()));
		const auto timeline = load<scn::timeline_desc>(tag_of(name));
		BOOST_REQUIRE_MESSAGE(timeline, name);
		BOOST_TEST(timeline_problems(*timeline).empty(), name);
		for (const scn::timeline_track& track : timeline->tracks) {
			if (track.type != scn::timeline_value_type::quat) continue;
			for (std::size_t i = 0; i + 3 < track.values.size(); i += 4) {
				const float length = std::sqrt(track.values[i] * track.values[i] + track.values[i + 1] * track.values[i + 1]
					+ track.values[i + 2] * track.values[i + 2] + track.values[i + 3] * track.values[i + 3]);
				BOOST_TEST(length == 1.0f, boost::test_tools::tolerance(1e-5f));
			}
		}
	}
}

BOOST_AUTO_TEST_CASE(TheExampleFile_SavesToItsOwnBytes)
{
	rs->unregistrate_resolver(res::tag::default_protocol());
	auto& ram_res = rs->registrate_resolver<test_util::ram_resolver>(res::tag::default_protocol());
	const std::string text = canonical(k_example);
	const res::tag tag = res::tag::make("anims/flip.anim.desc");
	ram_res.files[tag] = test_util::to_bytes(text);

	const auto timeline = load<scn::timeline_desc>(tag);
	BOOST_REQUIRE(timeline);
	BOOST_TEST(timeline_problems(*timeline).empty());
	BOOST_REQUIRE_EQUAL(timeline->tracks.size(), 3u);
	BOOST_CHECK((timeline->tracks[0].type == scn::timeline_value_type::quat));
	BOOST_TEST(timeline->tracks[2].tags[1].string() == "res://materials/card_back.mat.desc");
	BOOST_CHECK((timeline->tracks[1].interp.segments[0].kind == scn::timeline_interp_kind::bezier));
	BOOST_TEST(timeline->tracks[1].interp.segments[0].bezier[0] == 0.5f);
	BOOST_REQUIRE_EQUAL(timeline->events.size(), 1u);
	BOOST_TEST(timeline->events[0].data.value.as_object().at("volume").as_double() == 0.8);

	const std::vector<std::byte> saved = adapter.serialize(tag, timeline);
	BOOST_CHECK_MESSAGE(saved == ram_res.files.at(tag), "the timeline did not save to its own bytes");
}

// The numbers of EPIC-83 section 5 as written there (0.6, 0.42...), each f32 as its shortest text: a save gives the same bytes
// (#1524; it wrote 0.6000000238418579 before).
BOOST_AUTO_TEST_CASE(TheExampleOfTheDesign_WithItsOwnNumbers_SavesToItsOwnBytes)
{
	rs->unregistrate_resolver(res::tag::default_protocol());
	auto& ram_res = rs->registrate_resolver<test_util::ram_resolver>(res::tag::default_protocol());
	const std::string text = canonical(R"({
		"__type": "timeline_desc", "__version": 1,
		"duration": 0.6, "wrap": "once",
		"tracks": [
			{ "target": ["9f1c2a7b3d4e5f60"], "component": "transform", "path": "/rotation", "type": "quat",
				"times": [0.0, 0.6], "values": [1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0], "interp": ["slerp"] },
			{ "target": [], "component": "material", "path": "/uniforms/emissive", "type": "color",
				"times": [0.0, 0.3, 0.6], "values": [0.0, 0.0, 0.0, 1.0, 1.0, 0.8, 0.2, 1.0, 0.0, 0.0, 0.0, 1.0],
				"interp": [{ "bezier": [0.42, 0.0, 0.58, 1.0] }, "ease_out"] },
			{ "target": [], "component": "scn.material_desc", "path": "/mlt_desc", "type": "tag",
				"times": [0.0, 0.3], "tags": ["res://materials/card_front.mat.desc", "res://materials/card_back.mat.desc"] }
		],
		"events": [ { "time": 0.3, "name": "card_flip", "data": { "volume": 0.8 } } ]
	})");
	const res::tag tag = res::tag::make("anims/flip_design.anim.desc");
	ram_res.files[tag] = test_util::to_bytes(text);

	const auto timeline = load<scn::timeline_desc>(tag);
	BOOST_REQUIRE(timeline);
	BOOST_TEST(timeline_problems(*timeline).empty());
	const std::vector<std::byte> saved = adapter.serialize(tag, timeline);
	const std::string saved_text(reinterpret_cast<const char*>(saved.data()), saved.size());
	BOOST_TEST(saved_text == text);
}

BOOST_AUTO_TEST_CASE(OneInterpStringForEverySegment_IsWrittenBackAsOneString_AndNoDataIsNotWritten)
{
	const scn::timeline_desc timeline = read(R"({ "duration": 1.0, "tracks": [ { "component": "transform", "path": "/x", "type": "float",
		"times": [0.0, 0.5, 1.0], "values": [0.0, 1.0, 0.0], "interp": "ease_in_out" } ],
		"events": [ { "time": 0.5, "name": "half" } ] })");
	BOOST_REQUIRE_EQUAL(timeline.tracks.size(), 1u);
	BOOST_TEST(timeline.tracks[0].interp.uniform);
	BOOST_TEST(timeline_problems(timeline).empty());
	const json::object saved = fields_of(timeline);
	const json::object& track = saved.at("tracks").as_array()[0].as_object();
	BOOST_TEST(track.at("interp").as_string() == "ease_in_out");
	BOOST_TEST(!track.contains("tags"));
	BOOST_TEST(!track.contains("enums"));
	BOOST_TEST(!saved.at("events").as_array()[0].as_object().contains("data"));
	BOOST_CHECK((scn::interp_of(timeline.tracks[0], 1).kind == scn::timeline_interp_kind::ease_in_out));
}

BOOST_AUTO_TEST_CASE(WithoutInterp_DiscreteTracksStep_AQuatSlerps_TheRestIsLinear)
{
	scn::timeline_track track = one_track(scn::timeline_value_type::bool_, { 0.0f, 1.0f }, { 0.0f, 1.0f });
	BOOST_CHECK((scn::interp_of(track, 0).kind == scn::timeline_interp_kind::step));
	track.type = scn::timeline_value_type::quat;
	BOOST_CHECK((scn::interp_of(track, 0).kind == scn::timeline_interp_kind::slerp));
	track.type = scn::timeline_value_type::vec2;
	BOOST_CHECK((scn::interp_of(track, 0).kind == scn::timeline_interp_kind::linear));
}

BOOST_AUTO_TEST_CASE(AGoodTimeline_HasNoProblem)
{
	BOOST_TEST(timeline_problems(good_timeline()).empty());
}

BOOST_AUTO_TEST_CASE(TheDurationIsAFiniteNumberAboveZero_ElseTheFileIsRefused)
{
	scn::timeline_desc timeline = good_timeline();
	for (const float bad : { 0.0f, -1.0f, std::numeric_limits<float>::quiet_NaN() }) {
		timeline.duration = bad;
		const auto problems = timeline_problems(timeline);
		BOOST_TEST(says(problems, "/duration", "above 0"));
		BOOST_REQUIRE(problem_at(problems, "/duration"));
		BOOST_TEST(problem_at(problems, "/duration")->refuses_file);
	}
	for (const char* duration : { "-1.0", "0.0", "0" }) {
		BOOST_TEST_CONTEXT(duration) {
			const std::string name = std::string("duration_") + (duration[0] == '-' ? "minus" : "zero") + std::to_string(std::string_view(duration).size()) + ".anim.desc";
			put(name, std::string(R"({ "__type": "timeline_desc", "duration": )") + duration + " }");
			BOOST_TEST(!load<scn::timeline_desc>(tag_of(name)));
			const std::vector<res::diagnostic> refused_diagnostics = diagnostics_of(tag_of(name));
			const res::diagnostic* refused = at(refused_diagnostics, "/duration");
			BOOST_REQUIRE_MESSAGE(refused, "no diagnostic at /duration");
			BOOST_TEST((refused->severity == res::diagnostic_severity::error));
		}
	}
}

BOOST_AUTO_TEST_CASE(KeyTimes_AreThere_Finite_StrictlyIncreasing_AndWithinTheDuration)
{
	BOOST_TEST(says(timeline_problems(with_track(one_track(scn::timeline_value_type::float_, {}, {}))), "/tracks/0/times", "at least one key"));
	const auto same = timeline_problems(with_track(one_track(scn::timeline_value_type::float_, { 0.0f, 0.5f, 0.5f }, { 0, 1, 2 })));
	BOOST_TEST(says(same, "/tracks/0/times/2", "strictly increasing"));
	BOOST_REQUIRE(problem_at(same, "/tracks/0/times/2"));
	BOOST_TEST(problem_at(same, "/tracks/0/times/2")->track == 0u);
	BOOST_TEST(!problem_at(same, "/tracks/0/times/2")->refuses_file);
	BOOST_TEST(says(timeline_problems(with_track(one_track(scn::timeline_value_type::float_, { 0.0f, 2.0f }, { 0, 1 }))),
		"/tracks/0/times/1", "outside [0, duration]"));
	BOOST_TEST(says(timeline_problems(with_track(one_track(scn::timeline_value_type::float_, { -0.5f, 0.5f }, { 0, 1 }))),
		"/tracks/0/times/0", "outside [0, duration]"));
	BOOST_TEST(says(timeline_problems(with_track(one_track(scn::timeline_value_type::float_,
		{ 0.0f, std::numeric_limits<float>::infinity() }, { 0, 1 }))), "/tracks/0/times/1", "finite"));
}

BOOST_AUTO_TEST_CASE(TheKeys_AreInTheArrayOfTheType_WithItsStride_AndFinite)
{
	BOOST_TEST(says(timeline_problems(with_track(one_track(scn::timeline_value_type::vec3, { 0.0f, 1.0f }, { 0, 0, 0, 1, 1 }))),
		"/tracks/0/values", "a vec3 key has 3"));
	BOOST_TEST(says(timeline_problems(with_track(one_track(scn::timeline_value_type::quat, { 0.0f }, { 1, 0, 0 }))),
		"/tracks/0/values", "a quat key has 4"));
	BOOST_TEST(says(timeline_problems(with_track(one_track(scn::timeline_value_type::float_, { 0.0f, 1.0f },
		{ 0, std::numeric_limits<float>::quiet_NaN() }))), "/tracks/0/values/1", "finite"));
	BOOST_TEST(says(timeline_problems(with_track(one_track(scn::timeline_value_type::bool_, { 0.0f, 1.0f }, { 0, 0.5f }))),
		"/tracks/0/values/1", "0 or 1"));

	scn::timeline_track tag = one_track(scn::timeline_value_type::tag, { 0.0f, 1.0f }, { 0, 1 });
	BOOST_TEST(says(timeline_problems(with_track(tag)), "/tracks/0/values", "keeps its keys in \"tags\""));
	tag.values.clear();
	BOOST_TEST(says(timeline_problems(with_track(tag)), "/tracks/0/tags", "0 entries for 2 keys"));
	tag.tags = { res::tag{ "res://a.desc" } };
	BOOST_TEST(says(timeline_problems(with_track(tag)), "/tracks/0/tags", "1 entries for 2 keys"));

	scn::timeline_track both = one_track(scn::timeline_value_type::float_, { 0.0f }, { 0 });
	both.enums = { "x" };
	BOOST_TEST(says(timeline_problems(with_track(both)), "/tracks/0/enums", "keeps its keys in \"values\""));

	scn::timeline_track names = one_track(scn::timeline_value_type::enum_, { 0.0f, 1.0f }, {});
	names.enums = { "a" };
	BOOST_TEST(says(timeline_problems(with_track(names)), "/tracks/0/enums", "1 entries for 2 keys"));
	names.enums = { "a", "" };
	BOOST_TEST(says(timeline_problems(with_track(names)), "/tracks/0/enums/1", "names a value"));
}

BOOST_AUTO_TEST_CASE(TheAddressOfATrack_IsChecked)
{
	scn::timeline_track track = one_track(scn::timeline_value_type::float_, { 0.0f }, { 0 });
	track.target = { "9f1c2a7b3d4e5f60", "" };
	BOOST_TEST(says(timeline_problems(with_track(track)), "/tracks/0/target/1", "empty"));
	track.target = { "9f1c2a7b3d4e5f60" };
	track.component = "";
	BOOST_TEST(says(timeline_problems(with_track(track)), "/tracks/0/component", "empty"));
	track.component = "transform";
	track.path = "rotation";
	BOOST_TEST(says(timeline_problems(with_track(track)), "/tracks/0/path", "JSON pointer"));
	track.path = "/a~2b";
	BOOST_TEST(problem_at(timeline_problems(with_track(track)), "/tracks/0/path"));
}

BOOST_AUTO_TEST_CASE(ATrackGetsOneProblem_TheFirstFound)
{
	scn::timeline_track track = one_track(scn::timeline_value_type::bool_, { 0.0f, 0.5f, 0.5f, 3.0f }, { 0, 2, std::numeric_limits<float>::quiet_NaN() });
	track.target = { "" };
	track.component = "";
	track.path = "x";
	track.interp = uniform(scn::timeline_interp_kind::linear);
	scn::timeline_desc timeline = with_track(track);
	timeline.tracks.push_back(one_track(scn::timeline_value_type::float_, {}, {}));
	timeline.tracks.back().path = "/y";
	const auto problems = timeline_problems(timeline);
	BOOST_REQUIRE_EQUAL(problems.size(), 2u);
	BOOST_TEST(problems[0].pointer == "/tracks/0/target/0");
	BOOST_TEST(problems[0].track == 0u);
	BOOST_TEST(problems[1].pointer == "/tracks/1/times");
	BOOST_TEST(problems[1].track == 1u);
}

BOOST_AUTO_TEST_CASE(AQuatKeyOfLengthZeroOrTooLong_IsAProblem_OtherKeysStayAsWritten)
{
	BOOST_TEST(says(timeline_problems(with_track(one_track(scn::timeline_value_type::quat, { 0.0f, 1.0f }, { 1, 0, 0, 0, 0, 0, 0, 0 }))),
		"/tracks/0/values/4", "length 0"));
	BOOST_TEST(says(timeline_problems(with_track(one_track(scn::timeline_value_type::quat, { 0.0f, 1.0f }, { 1, 0, 0, 0, 3e30f, 3e30f, 0, 0 }))),
		"/tracks/0/values/4", "too long"));

	put("quats.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "tracks": [
		{ "component": "transform", "path": "/rotation", "type": "quat", "times": [0.0, 1.0], "values": [2.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.5] },
		{ "component": "transform", "path": "/other", "type": "quat", "times": [0.0, 1.0], "values": [1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0] } ] })");
	const auto timeline = load<scn::timeline_desc>(tag_of("quats.anim.desc"));
	BOOST_REQUIRE(timeline);
	BOOST_TEST((timeline->tracks[0].values == std::vector<float>{ 2, 0, 0, 0, 0, 0, 0, 0.5f }));
	BOOST_TEST(!timeline->tracks[0].invalid);
	BOOST_TEST(timeline->tracks[1].invalid);
	BOOST_TEST(at(diagnostics_of(tag_of("quats.anim.desc")), "/tracks/1/values/4"));

	// The sampler makes the keys unit: at a key and between them.
	std::array<float, 4> out{};
	std::size_t hint = 0;
	scn::sample(timeline->tracks[0], 0.0f, out, hint);
	BOOST_TEST(std::fabs(out[0] - 1.0f) < 1e-6f);
	scn::sample(timeline->tracks[0], 1.0f, out, hint);
	BOOST_TEST(std::fabs(out[3] - 1.0f) < 1e-6f);
	scn::sample(timeline->tracks[0], 0.5f, out, hint);
	BOOST_TEST(std::fabs(out[0] * out[0] + out[1] * out[1] + out[2] * out[2] + out[3] * out[3] - 1.0f) < 1e-5f);
}

BOOST_AUTO_TEST_CASE(TwoRoundsOfLoadAndSave_GiveTheSameBytes)
{
	const std::string file = R"({ "__type": "timeline_desc", "duration": 1.0, "tracks": [
		{ "component": "transform", "path": "/rotation", "type": "quat", "times": [0.0, 1.0],
		  "values": [0.70710677, 0.0, 0.70710677, 0.0, 0.5, 0.5, 0.5, 0.5], "interp": "slerp" },
		{ "component": "transform", "path": "/position", "type": "vec3", "times": [0.0, 0.6],
		  "values": [0.1, 0.2, 0.3, 0.7, 0.8, 0.9], "interp": [{ "bezier": [0.42, 0.0, 0.58, 1.0] }] } ] })";
	const scn::timeline_desc first = read(file);
	const std::string once = json::serialize(fields_of(first));
	const scn::timeline_desc second = read(once);
	const std::string twice = json::serialize(fields_of(second));
	BOOST_TEST(once == twice);
	BOOST_TEST((first.tracks[0].values == second.tracks[0].values));
	BOOST_TEST(!first.tracks[0].invalid);
	BOOST_TEST(!first.tracks[1].invalid);
}

BOOST_AUTO_TEST_CASE(ATrackAtTheAddressOfAnEarlierOne_IsWarnedAboutAndDisabled)
{
	scn::timeline_desc timeline = with_track(one_track(scn::timeline_value_type::float_, { 0.0f }, { 0 }));
	timeline.tracks.push_back(one_track(scn::timeline_value_type::float_, { 0.0f }, { 1 }));
	timeline.tracks.push_back(one_track(scn::timeline_value_type::float_, { 0.0f }, { 2 }));
	timeline.tracks.back().target = { "9f1c2a7b3d4e5f60" };
	const auto problems = timeline_problems(timeline);
	BOOST_REQUIRE_EQUAL(problems.size(), 1u);
	BOOST_TEST(says(problems, "/tracks/1", "as /tracks/0"));
	BOOST_TEST(problems[0].track == 1u);

	put("twice.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "tracks": [
		{ "component": "transform", "path": "/x", "type": "float", "times": [0.0], "values": [0.0] },
		{ "component": "transform", "path": "/x", "type": "float", "times": [0.0], "values": [1.0] } ] })");
	const auto loaded = load<scn::timeline_desc>(tag_of("twice.anim.desc"));
	BOOST_REQUIRE(loaded);
	BOOST_TEST(!loaded->tracks[0].invalid);
	BOOST_TEST(loaded->tracks[1].invalid);
	const std::vector<res::diagnostic> warned_diagnostics = diagnostics_of(tag_of("twice.anim.desc"));
	const res::diagnostic* warned = at(warned_diagnostics, "/tracks/1");
	BOOST_REQUIRE_MESSAGE(warned, "no diagnostic at /tracks/1");
	BOOST_TEST((warned->severity == res::diagnostic_severity::warning));
}

BOOST_AUTO_TEST_CASE(TheInterpolations_FitTheTypeAndTheSegments)
{
	using kind = scn::timeline_interp_kind;
	scn::timeline_track track = one_track(scn::timeline_value_type::float_, { 0.0f, 0.5f, 1.0f }, { 0, 1, 0 });
	track.interp = uniform(kind::ease_in);
	BOOST_TEST(timeline_problems(with_track(track)).empty());
	track.interp = per_segment({ { kind::linear }, { kind::ease_out } });
	BOOST_TEST(timeline_problems(with_track(track)).empty());
	track.interp = per_segment({ { kind::linear } });
	BOOST_TEST(says(timeline_problems(with_track(track)), "/tracks/0/interp", "1 entries for 2 segments"));
	track.interp = per_segment({ { kind::linear }, { kind::slerp } });
	BOOST_TEST(says(timeline_problems(with_track(track)), "/tracks/0/interp/1", "only for a quat"));

	scn::timeline_interp curve{ kind::bezier };
	curve.bezier = { 1.5f, 0.0f, 0.5f, 1.0f };
	track.interp = per_segment({ curve, { kind::step } });
	BOOST_TEST(says(timeline_problems(with_track(track)), "/tracks/0/interp/0", "within [0, 1]"));
	curve.bezier = { 0.5f, -2.0f, 0.5f, 3.0f };
	track.interp = per_segment({ curve, { kind::step } });
	BOOST_TEST(timeline_problems(with_track(track)).empty(), "y may leave [0, 1]");
	curve.bezier = { 0.5f, std::numeric_limits<float>::infinity(), 0.5f, 1.0f };
	track.interp = per_segment({ curve, { kind::step } });
	BOOST_TEST(says(timeline_problems(with_track(track)), "/tracks/0/interp/0", "finite"));

	scn::timeline_track flag = one_track(scn::timeline_value_type::bool_, { 0.0f, 1.0f }, { 0, 1 });
	flag.interp = uniform(kind::linear);
	BOOST_TEST(says(timeline_problems(with_track(flag)), "/tracks/0/interp", "only by step"));
	flag.interp = uniform(kind::step);
	BOOST_TEST(timeline_problems(with_track(flag)).empty());

	scn::timeline_track turn = one_track(scn::timeline_value_type::quat, { 0.0f, 1.0f }, { 1, 0, 0, 0, 0, 0, 0, 1 });
	turn.interp = uniform(kind::linear);
	BOOST_TEST(says(timeline_problems(with_track(turn)), "/tracks/0/interp", "use slerp"));
	for (const kind allowed : { kind::slerp, kind::step, kind::ease_in, kind::ease_out, kind::ease_in_out, kind::bezier }) {
		turn.interp = uniform(allowed);
		BOOST_TEST(timeline_problems(with_track(turn)).empty());
	}

	scn::timeline_track single = one_track(scn::timeline_value_type::float_, { 0.5f }, { 1 });
	BOOST_TEST(timeline_problems(with_track(single)).empty());
	single.interp = uniform(kind::linear);
	BOOST_TEST(timeline_problems(with_track(single)).empty());
	single.interp = per_segment({ { kind::linear } });
	BOOST_TEST(says(timeline_problems(with_track(single)), "/tracks/0/interp", "for 0 segments"));
}

BOOST_AUTO_TEST_CASE(HermiteAndUnknownNames_ReadAndAreProblems)
{
	const scn::timeline_desc timeline = read(R"({ "duration": 1.0, "tracks": [
		{ "component": "transform", "path": "/x", "type": "float", "times": [0.0, 1.0], "values": [0.0, 1.0], "interp": "hermite" },
		{ "component": "transform", "path": "/y", "type": "float", "times": [0.0, 0.5, 1.0], "values": [0.0, 1.0, 0.0],
			"interp": ["linear", "wobble"] } ] })");
	const auto problems = timeline_problems(timeline);
	BOOST_TEST(says(problems, "/tracks/0/interp", "hermite interpolation is not supported in v1"));
	BOOST_TEST(says(problems, "/tracks/1/interp/1", "unknown interpolation 'wobble'"));
	const json::object saved = fields_of(timeline);
	BOOST_TEST(saved.at("tracks").as_array()[0].as_object().at("interp").as_string() == "hermite");
	BOOST_TEST(saved.at("tracks").as_array()[1].as_object().at("interp").as_array()[1].as_string() == "wobble");
}

BOOST_AUTO_TEST_CASE(TheBezierPoints_AreWrittenAsEveryFloatOfADesc)
{
	const scn::timeline_desc timeline = read(R"({ "duration": 1.0, "tracks": [ { "component": "transform", "path": "/x", "type": "float",
		"times": [0.0, 1.0], "values": [0.0, 1.0], "interp": [ { "bezier": [0.42, 0, 0.58, 1] } ] } ] })");
	const json::object saved = fields_of(timeline);
	const json::array& points = saved.at("tracks").as_array()[0].as_object().at("interp").as_array()[0]
		.as_object().at("bezier").as_array();
	BOOST_REQUIRE_EQUAL(points.size(), 4u);
	BOOST_TEST(points[0].as_double() == 0.42);
	BOOST_TEST(points[1].is_double());
	BOOST_TEST(points[1].as_double() == 0.0);
	BOOST_TEST(points[2].as_double() == 0.58);
	BOOST_TEST(points[3].as_double() == 1.0);
	// The same writer as the values of the track.
	const json::value& value = saved.at("tracks").as_array()[0].as_object().at("values").as_array()[1];
	BOOST_TEST(value.is_double());
}

BOOST_AUTO_TEST_CASE(AnEvent_IsWithinTheDuration_HasAName_AndItsDataIsAnObject)
{
	scn::timeline_desc timeline = good_timeline();
	timeline.events[0].time = 2.0f;
	scn::timeline_marker nameless = good_timeline().events[0];
	nameless.name.clear();
	scn::timeline_marker list = good_timeline().events[0];
	list.data.value = json::array{ 1, 2 };
	scn::timeline_marker text = list;
	text.data.value = "loud";
	scn::timeline_marker number = list;
	number.data.value = 3;
	scn::timeline_marker object = list;
	object.data.value = json::object{ { "volume", 0.5 } };
	timeline.events.insert(timeline.events.end(), { nameless, list, text, number, object });
	const auto problems = timeline_problems(timeline);
	BOOST_TEST(says(problems, "/events/0/time", "outside [0, duration]"));
	BOOST_TEST(says(problems, "/events/1/name", "a name"));
	BOOST_REQUIRE(problem_at(problems, "/events/0/time"));
	BOOST_TEST(problem_at(problems, "/events/0/time")->track == static_cast<std::size_t>(-1));
	BOOST_TEST(problem_at(problems, "/events/0/time")->event == 0u);
	BOOST_TEST(!problem_at(problems, "/events/0/time")->refuses_file);
	for (const char* pointer : { "/events/2/data", "/events/3/data", "/events/4/data" }) {
		BOOST_TEST(says(problems, pointer, "a JSON object"), pointer);
	}
	BOOST_TEST(!problem_at(problems, "/events/5/data"));
}

BOOST_AUTO_TEST_CASE(ABadEvent_Loads_IsWarnedAbout_AndOnlyItIsDisabled)
{
	put("bad_event.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "events": [
		{ "time": 0.5, "name": "fine" }, { "time": 3.0, "name": "late" }, { "time": 0.5, "name": "" }, { "time": 0.5, "name": "list", "data": [1] } ] })");
	const auto timeline = load<scn::timeline_desc>(tag_of("bad_event.anim.desc"));
	BOOST_REQUIRE(timeline);
	BOOST_REQUIRE_EQUAL(timeline->events.size(), 4u);
	BOOST_TEST(!timeline->events[0].invalid);
	BOOST_TEST(timeline->events[1].invalid);
	BOOST_TEST(timeline->events[2].invalid);
	BOOST_TEST(timeline->events[3].invalid);
	const auto items = diagnostics_of(tag_of("bad_event.anim.desc"));
	for (const char* pointer : { "/events/1/time", "/events/2/name", "/events/3/data" }) {
		const res::diagnostic* warned = at(items, pointer);
		BOOST_REQUIRE_MESSAGE(warned, pointer);
		BOOST_TEST((warned->severity == res::diagnostic_severity::warning));
	}
}

BOOST_AUTO_TEST_CASE(ABadTrack_Loads_IsWarnedAboutWithItsPointer_AndOnlyItIsInvalid)
{
	put("bad_track.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "tracks": [
		{ "component": "transform", "path": "/x", "type": "float", "times": [0.0, 1.0], "values": [0.0, 1.0] },
		{ "component": "transform", "path": "/y", "type": "float", "times": [0.0, 0.5, 0.5], "values": [0.0, 1.0, 2.0] } ] })");
	const auto timeline = load<scn::timeline_desc>(tag_of("bad_track.anim.desc"));
	BOOST_REQUIRE(timeline);
	BOOST_REQUIRE_EQUAL(timeline->tracks.size(), 2u);
	BOOST_TEST(!timeline->tracks[0].invalid);
	BOOST_TEST(timeline->tracks[1].invalid);
	const auto items = diagnostics_of(tag_of("bad_track.anim.desc"));
	const res::diagnostic* warned = at(items, "/tracks/1/times/2");
	BOOST_REQUIRE_MESSAGE(warned, "no diagnostic at /tracks/1/times/2");
	BOOST_TEST((warned->severity == res::diagnostic_severity::warning));
	BOOST_TEST(warned->kind == res::diagnostic_kind::schema);
	BOOST_TEST(!at(items, "/tracks/0/times/1"));
}

BOOST_AUTO_TEST_CASE(AValueOfTheWrongShape_AtAnyDepth_RefusesTheLoad_AtItsFullPointer)
{
	const std::pair<const char*, const char*> cases[] = {
		{ R"({ "__type": "timeline_desc", "duration": 1.0, "tracks": [
			{ "component": "transform", "path": "/x", "type": "float", "times": [0.0], "values": [0.0] },
			{ "target": "9f1c2a7b3d4e5f60", "component": "transform", "path": "/y", "type": "float", "times": [0.0], "values": [0.0] } ] })",
			"/tracks/1/target" },
		{ R"({ "__type": "timeline_desc", "duration": 1.0, "tracks": [
			{ "component": "transform", "path": "/x", "type": "float", "times": [0.0, 1.0], "values": [0.0, 1.0], "interp": [5] } ] })",
			"/tracks/0/interp" },
		{ R"({ "__type": "timeline_desc", "duration": 1.0, "tracks": [
			{ "component": "transform", "path": "/x", "type": "vec5", "times": [0.0], "values": [0.0] } ] })",
			"/tracks/0/type" },
		{ R"({ "__type": "timeline_desc", "duration": 1.0, "tracks": [
			{ "component": "transform", "path": "/x", "type": "float", "times": [0.0, "1"], "values": [0.0, 1.0] } ] })",
			"/tracks/0/times" },
		{ R"({ "__type": "timeline_desc", "duration": 1.0, "tracks": [ 7 ] })", "/tracks/0" },
		{ R"({ "__type": "timeline_desc", "duration": 1.0, "events": [ { "time": "late", "name": "e" } ] })", "/events/0/time" },
		{ R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "bounce" })", "/wrap" },
	};
	std::size_t index = 0;
	for (const auto& [text, pointer] : cases) {
		BOOST_TEST_CONTEXT(pointer) {
			const std::string name = std::format("shape_{}.anim.desc", index++);
			put(name, text);
			BOOST_TEST(!load<scn::timeline_desc>(tag_of(name)));
			const std::vector<res::diagnostic> refused_diagnostics = diagnostics_of(tag_of(name));
			const res::diagnostic* refused = at(refused_diagnostics, pointer);
			BOOST_REQUIRE_MESSAGE(refused, "no diagnostic at the full pointer");
			BOOST_TEST((refused->severity == res::diagnostic_severity::error));
		}
	}
}

BOOST_AUTO_TEST_CASE(ATrackWithAProblem_DoesNotTakeItsAddressFromALaterGoodTrack)
{
	scn::timeline_desc timeline = with_track(one_track(scn::timeline_value_type::float_, { 0.5f, 0.25f }, { 0, 1 }));
	timeline.tracks.push_back(one_track(scn::timeline_value_type::float_, { 0.0f }, { 1 }));
	const auto problems = timeline_problems(timeline);
	BOOST_REQUIRE_EQUAL(problems.size(), 1u);
	BOOST_TEST(problems[0].track == 0u);
}

BOOST_AUTO_TEST_CASE(ManyKeysNoFieldReads_AreWarnedAboutAsTheFirst16AndTheirCount)
{
	std::string keys;
	for (int i = 0; i < 20; ++i) keys += std::format("\"extra{}\": {}, ", i, i);
	put("noisy.anim.desc", "{ \"__type\": \"timeline_desc\", " + keys + "\"duration\": 1.0 }");
	const auto timeline = load<scn::timeline_desc>(tag_of("noisy.anim.desc"));
	BOOST_REQUIRE(timeline);
	const auto items = diagnostics_of(tag_of("noisy.anim.desc"));
	const auto per_key = std::ranges::count_if(items, [](const res::diagnostic& d) { return d.json_path.starts_with("/extra"); });
	BOOST_TEST(per_key == 16);
	const auto summary = std::ranges::find_if(items, [](const res::diagnostic& d) { return d.reason.find("20 in all") != std::string::npos; });
	BOOST_TEST((summary != items.end()));
}

BOOST_AUTO_TEST_CASE(AKeyNoFieldReads_IsAWarningWithItsPointer)
{
	put("unknown.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "speed": 2, "tracks": [
		{ "component": "transform", "path": "/x", "type": "float", "times": [0.0], "values": [0.0], "ease": "in" } ],
		"events": [ { "time": 0.5, "name": "e", "sound": "x" } ] })");
	const auto timeline = load<scn::timeline_desc>(tag_of("unknown.anim.desc"));
	BOOST_REQUIRE(timeline);
	BOOST_TEST(!timeline->tracks[0].invalid);
	const auto items = diagnostics_of(tag_of("unknown.anim.desc"));
	for (const char* pointer : { "/speed", "/tracks/0/ease", "/events/0/sound" }) {
		const res::diagnostic* warned = at(items, pointer);
		BOOST_REQUIRE_MESSAGE(warned, pointer);
		BOOST_TEST((warned->severity == res::diagnostic_severity::warning));
	}
}

BOOST_AUTO_TEST_CASE(AFileOverALimit_IsRefusedBeforeItIsRead_NamingTheLimit)
{
	put("keys.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "tracks": [ )" + many_keys_track(scn::k_timeline_max_keys + 1) + "] }");
	BOOST_TEST(!load<scn::timeline_desc>(tag_of("keys.anim.desc")));
	const std::vector<res::diagnostic> keys_diagnostics = diagnostics_of(tag_of("keys.anim.desc"));
	const res::diagnostic* keys = at(keys_diagnostics, "/tracks/0/times");
	BOOST_REQUIRE_MESSAGE(keys, "no diagnostic at /tracks/0/times");
	BOOST_TEST((keys->severity == res::diagnostic_severity::error));
	BOOST_TEST(keys->reason.find("65536") != std::string::npos);

	const auto list_of = [](std::size_t count, std::string_view entry) {
		std::string out;
		out.reserve(count * (entry.size() + 1));
		for (std::size_t i = 0; i < count; ++i) {
			if (i) out += ",";
			out += entry;
		}
		return out;
	};
	const std::size_t over = scn::k_timeline_max_keys + 1;
	const std::pair<std::string, const char*> lists[] = {
		{ R"("type": "float", "times": [0.0], "values": [)" + list_of(scn::k_timeline_max_values + 1, "0") + "]", "/tracks/0/values" },
		{ R"("type": "tag", "times": [0.0], "tags": [)" + list_of(over, R"("res://a.desc")") + "]", "/tracks/0/tags" },
		{ R"("type": "enum", "times": [0.0], "enums": [)" + list_of(over, R"("a")") + "]", "/tracks/0/enums" },
		{ R"("type": "float", "times": [0.0], "values": [0.0], "interp": [)" + list_of(over, R"("step")") + "]", "/tracks/0/interp" },
		{ R"("type": "float", "times": [0.0], "values": [0.0], "target": [)" + list_of(over, R"("a")") + "]", "/tracks/0/target" },
	};
	std::size_t index = 0;
	for (const auto& [fields, pointer] : lists) {
		BOOST_TEST_CONTEXT(pointer) {
			const std::string name = std::format("list_{}.anim.desc", index++);
			put(name, R"({ "__type": "timeline_desc", "duration": 1.0, "tracks": [ { "component": "transform", "path": "/x", )" + fields + " } ] }");
			BOOST_TEST(!load<scn::timeline_desc>(tag_of(name)));
			const auto items = diagnostics_of(tag_of(name));
			const res::diagnostic* refused = at(items, pointer);
			BOOST_REQUIRE_MESSAGE(refused, "no diagnostic at the list");
			BOOST_TEST((refused->severity == res::diagnostic_severity::error));
			BOOST_TEST(refused->reason.find("at most") != std::string::npos);
			BOOST_TEST(std::ranges::count_if(items, [](const res::diagnostic& d) { return d.json_path.starts_with("/tracks/0"); }) == 1);
		}
	}

	std::string tracks;
	for (std::size_t i = 0; i <= scn::k_timeline_max_tracks; ++i) {
		tracks += std::string(i ? "," : "") + R"({ "component": "transform", "path": "/x", "type": "float", "times": [0.0], "values": [0.0] })";
	}
	put("tracks.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "tracks": [ )" + tracks + "] }");
	BOOST_TEST(!load<scn::timeline_desc>(tag_of("tracks.anim.desc")));
	const std::vector<res::diagnostic> many_tracks_diagnostics = diagnostics_of(tag_of("tracks.anim.desc"));
	const res::diagnostic* many_tracks = at(many_tracks_diagnostics, "/tracks");
	BOOST_REQUIRE_MESSAGE(many_tracks, "no diagnostic at /tracks");
	BOOST_TEST(many_tracks->reason.find("at most 4096") != std::string::npos);

	std::string events;
	for (std::size_t i = 0; i <= scn::k_timeline_max_events; ++i) {
		events += std::string(i ? "," : "") + R"({ "time": 0.5, "name": "e" })";
	}
	put("events.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "events": [ )" + events + "] }");
	BOOST_TEST(!load<scn::timeline_desc>(tag_of("events.anim.desc")));
	const std::vector<res::diagnostic> many_events_diagnostics = diagnostics_of(tag_of("events.anim.desc"));
	const res::diagnostic* many_events = at(many_events_diagnostics, "/events");
	BOOST_REQUIRE_MESSAGE(many_events, "no diagnostic at /events");
	BOOST_TEST(many_events->reason.find("at most 4096") != std::string::npos);

	put("at_limit.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "tracks": [ )" + many_keys_track(scn::k_timeline_max_keys) + "] }");
	BOOST_TEST(load<scn::timeline_desc>(tag_of("at_limit.anim.desc")));

	scn::timeline_track built = one_track(scn::timeline_value_type::float_, { 0.0f }, { 0.0f });
	built.enums.assign(over, "a");
	const auto problems = timeline_problems(with_track(built));
	BOOST_REQUIRE_EQUAL(problems.size(), 1u);
	BOOST_TEST(problems[0].pointer == "/tracks/0/enums");
	BOOST_TEST(problems[0].refuses_file);
}

BOOST_AUTO_TEST_SUITE_END()

// The sampler (#1472): CSS curves, segments with a hint, lerp, step and slerp.
BOOST_AUTO_TEST_SUITE(ScnTimelineSampleTests)

BOOST_AUTO_TEST_CASE(TheCurves_AreTheCssOnes)
{
	using kind = scn::timeline_interp_kind;
	for (const kind curve : { kind::linear, kind::ease_in, kind::ease_out, kind::ease_in_out, kind::slerp }) {
		BOOST_TEST(scn::ease({ curve }, 0.0f) == 0.0f);
		BOOST_TEST(scn::ease({ curve }, 1.0f) == 1.0f);
	}
	BOOST_TEST(scn::ease({ kind::linear }, 0.3f) == 0.3f);
	BOOST_TEST(scn::ease({ kind::step }, 0.7f) == 0.0f);
	BOOST_TEST(std::fabs(scn::ease({ kind::ease_in_out }, 0.5f) - 0.5f) < 1e-3f);
	BOOST_TEST(std::fabs(scn::ease({ kind::ease_in }, 0.5f) - 0.3153f) < 1e-3f);
	BOOST_TEST(std::fabs(scn::ease({ kind::ease_out }, 0.5f) - 0.6847f) < 1e-3f);
	BOOST_TEST(scn::ease({ kind::linear }, -1.0f) == 0.0f);
	BOOST_TEST(scn::ease({ kind::linear }, 2.0f) == 1.0f);

	scn::timeline_interp curve{ kind::bezier };
	curve.bezier = { 0.42f, 0.0f, 0.58f, 1.0f };
	BOOST_TEST(std::fabs(scn::ease(curve, 0.5f) - scn::ease({ kind::ease_in_out }, 0.5f)) < 1e-4f);
	curve.bezier = { 0.9f, 0.1f, 0.1f, 0.9f };
	float before = 0.0f;
	for (int i = 1; i <= 100; ++i) {
		const float now = scn::ease(curve, static_cast<float>(i) / 100.0f);
		BOOST_TEST(now >= before);
		before = now;
	}
	BOOST_TEST(std::fabs(before - 1.0f) < 1e-4f);
}

BOOST_AUTO_TEST_CASE(FindSegment_TakesTheHintForward_AndSearchesAJump)
{
	const std::array<float, 5> times{ 0.0f, 1.0f, 2.0f, 3.0f, 4.0f };
	BOOST_TEST(scn::find_segment(times, -1.0f, 0) == 0u);
	BOOST_TEST(scn::find_segment(times, 0.5f, 3) == 0u);
	BOOST_TEST(scn::find_segment(times, 4.0f, 0) == 4u);
	BOOST_TEST(scn::find_segment(times, 9.0f, 1) == 4u);
	std::size_t hint = 0;
	for (const auto& [t, segment] : std::array<std::pair<float, std::size_t>, 6>{ { { 0.2f, 0 }, { 1.0f, 1 }, { 1.5f, 1 }, { 2.1f, 2 }, { 3.0f, 3 }, { 3.9f, 3 } } }) {
		hint = scn::find_segment(times, t, hint);
		BOOST_TEST(hint == segment);
	}
	BOOST_TEST(scn::find_segment(times, 1.5f, 3) == 1u, "a jump back");
	BOOST_TEST(scn::find_segment(times, 3.5f, 0) == 3u, "a jump forward past hint + 1");
	BOOST_TEST(scn::find_segment(times, 2.5f, static_cast<std::size_t>(-1)) == 2u);
	BOOST_TEST(scn::find_segment(std::span<const float>{}, 1.0f, 0) == 0u);
	const std::array<float, 1> one{ 0.5f };
	BOOST_TEST(scn::find_segment(one, 1.0f, 0) == 0u);
}

BOOST_AUTO_TEST_CASE(ANumericTrack_LerpsBetweenItsKeys_AndHoldsTheEndsOutside)
{
	scn::timeline_track track;
	track.type = scn::timeline_value_type::vec3;
	track.times = { 1.0f, 3.0f };
	track.values = { 0, 10, -2, 4, 20, 2 };
	std::array<float, 3> out{};
	std::size_t hint = 0;
	scn::sample(track, 2.0f, out, hint);
	BOOST_TEST(out[0] == 2.0f);
	BOOST_TEST(out[1] == 15.0f);
	BOOST_TEST(out[2] == 0.0f);
	scn::sample(track, 0.0f, out, hint);
	BOOST_TEST((out == std::array<float, 3>{ 0, 10, -2 }));
	scn::sample(track, 5.0f, out, hint);
	BOOST_TEST((out == std::array<float, 3>{ 4, 20, 2 }));
	track.interp.uniform = true;
	track.interp.segments = { scn::timeline_interp{ scn::timeline_interp_kind::ease_in } };
	scn::sample(track, 2.0f, out, hint);
	BOOST_TEST(std::fabs(out[0] - 4.0f * scn::ease({ scn::timeline_interp_kind::ease_in }, 0.5f)) < 1e-5f);
}

BOOST_AUTO_TEST_CASE(AStep_HoldsTheLeftKey_AndSwitchesExactlyAtTheNextKey)
{
	scn::timeline_track track;
	track.type = scn::timeline_value_type::float_;
	track.times = { 0.0f, 1.0f, 2.0f };
	track.values = { 5, 7, 9 };
	track.interp.uniform = true;
	track.interp.segments = { scn::timeline_interp{ scn::timeline_interp_kind::step } };
	std::array<float, 1> out{};
	std::size_t hint = 0;
	scn::sample(track, 0.999f, out, hint);
	BOOST_TEST(out[0] == 5.0f);
	scn::sample(track, 1.0f, out, hint);
	BOOST_TEST(out[0] == 7.0f);

	scn::timeline_track names;
	names.type = scn::timeline_value_type::enum_;
	names.times = { 0.5f, 1.0f };
	names.enums = { "a", "b" };
	std::size_t step_hint = 0;
	BOOST_TEST(scn::step_index(names, 0.0f, step_hint) == 0u);
	BOOST_TEST(scn::step_index(names, 0.99f, step_hint) == 0u);
	BOOST_TEST(scn::step_index(names, 1.0f, step_hint) == 1u);
	BOOST_TEST(scn::step_index(names, 7.0f, step_hint) == 1u);
}

BOOST_AUTO_TEST_CASE(AQuat_SlerpsAlongTheShortArc_InWxyzOrder)
{
	const float half = std::sqrt(0.5f);
	scn::timeline_track track;
	track.type = scn::timeline_value_type::quat;
	track.times = { 0.0f, 1.0f };
	// Identity to 90 degrees about Z, stored w, x, y, z.
	track.values = { 1, 0, 0, 0, half, 0, 0, half };
	std::array<float, 4> out{};
	std::size_t hint = 0;
	scn::sample(track, 0.5f, out, hint);
	const float w = std::cos(0.3926991f);
	const float z = std::sin(0.3926991f);
	BOOST_TEST(std::fabs(out[0] - w) < 1e-5f);
	BOOST_TEST(std::fabs(out[1]) < 1e-6f);
	BOOST_TEST(std::fabs(out[2]) < 1e-6f);
	BOOST_TEST(std::fabs(out[3] - z) < 1e-5f);

	// The same end written as -q: the short arc, the same rotation.
	track.values = { 1, 0, 0, 0, -half, 0, 0, -half };
	scn::sample(track, 0.5f, out, hint);
	BOOST_TEST(std::fabs(out[0] - w) < 1e-5f);
	BOOST_TEST(std::fabs(out[3] - z) < 1e-5f);
	scn::sample(track, 1.0f, out, hint);
	BOOST_TEST(std::fabs(out[0] + half) < 1e-6f);
}

BOOST_AUTO_TEST_SUITE_END()
