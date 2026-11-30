#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include <snk/scene/scn_clip_timeline.h>
#include <snk/resource/res_json_body.h>
#include <snk/scene/scn_timeline_desc.h>
#include <cstddef>
#include <format>
#include <limits>
#include <utility>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <boost/json.hpp>

// EPIC-83 US-83-C (#1474): a skeletal clip in animation_clip_desc's JSON becomes a .anim.desc that loads without a problem.
namespace
{
	namespace json = boost::json;

	std::optional<std::vector<std::string>> bones(std::string_view node)
	{
		if (node == "Hips") return std::vector<std::string>{ "00000000000000a1" };
		if (node == "Spine") return std::vector<std::string>{ "00000000000000a1", "00000000000000a2" };
		return std::nullopt;
	}

	struct conversion
	{
		std::vector<std::byte> bytes;
		json::object timeline;
		std::string error;
		std::vector<std::string> skipped_channels;
	};

	conversion convert(const json::object& clip, const scn::clip_target_resolver& target_of = bones,
		std::size_t max_bytes = res::max_json_bytes)
	{
		conversion out;
		out.bytes = scn::timeline_file_of_clip(clip, target_of, max_bytes, out.error, out.skipped_channels);
		if (!out.bytes.empty()) {
			out.timeline = json::parse(std::string_view(reinterpret_cast<const char*>(out.bytes.data()), out.bytes.size())).as_object();
		}
		return out;
	}

	json::object key_of(json::array value, double time)
	{
		return json::object{ { "value", std::move(value) }, { "time", time } };
	}

	json::object one_list(std::string_view name, std::string_view list, json::array keys)
	{
		json::object clip = json::parse(std::format(R"({{"name":"{}","duration":1,"ticks_per_second":1}})", name)).as_object();
		clip["channels"] = json::object{ { "Hips", json::object{ { list, std::move(keys) } } } };
		return clip;
	}


	json::object clip_of(std::string_view text)
	{
		return json::parse(text).as_object();
	}

	const json::object& track(const conversion& out, std::size_t index)
	{
		return out.timeline.at("tracks").as_array().at(index).as_object();
	}

	float number(const json::value& value)
	{
		return static_cast<float>(value.to_number<double>());
	}
}

BOOST_FIXTURE_TEST_SUITE(ScnClipTimelineTests, test_util::scene_env)

BOOST_AUTO_TEST_CASE(TicksBecomeSeconds_AndEveryListATrackOnItsBone)
{
	const conversion out = convert(clip_of(R"({"name":"Walk","duration":2000,"ticks_per_second":1000,"channels":{
		"Hips":{"position":[{"value":[0,0,0],"time":0},{"value":[0,1,0],"time":500},{"value":[0,2,0],"time":1000}],
			"rotation":[{"value":[1,0,0,0],"time":0},{"value":[0.7071068,0,0.7071068,0],"time":2000}],"scale":[]},
		"Spine":{"scale":[{"value":[2,2,2],"time":250}]}}})"));
	BOOST_REQUIRE_MESSAGE(out.error.empty(), out.error);
	BOOST_TEST(out.skipped_channels.empty());
	BOOST_TEST(number(out.timeline.at("duration")) == 2.0f);
	BOOST_TEST(out.timeline.at("wrap").as_string() == "loop");
	BOOST_REQUIRE_EQUAL(out.timeline.at("tracks").as_array().size(), 3u);

	const json::object& position = track(out, 0);
	BOOST_TEST(position.at("component").as_string() == "transform");
	BOOST_TEST(position.at("path").as_string() == "/position");
	BOOST_TEST(position.at("type").as_string() == "vec3");
	BOOST_TEST(position.at("interp").as_string() == "linear");
	BOOST_TEST(position.at("target").as_array() == json::array{ "00000000000000a1" });
	const json::array& times = position.at("times").as_array();
	BOOST_REQUIRE_EQUAL(times.size(), 3u);
	BOOST_TEST(number(times[1]) == 0.5f);
	BOOST_TEST(number(times[2]) == 1.0f);
	BOOST_TEST(number(position.at("values").as_array()[4]) == 1.0f);

	const json::object& rotation = track(out, 1);
	BOOST_TEST(rotation.at("type").as_string() == "quat");
	BOOST_TEST(rotation.at("interp").as_string() == "slerp");
	// w, x, y, z as the old clip writes a quat, the order of .anim.desc too.
	BOOST_TEST(number(rotation.at("values").as_array()[4]) == 0.7071068f, boost::test_tools::tolerance(1e-6f));
	BOOST_TEST(number(rotation.at("values").as_array()[6]) == 0.7071068f, boost::test_tools::tolerance(1e-6f));

	const json::object& scale = track(out, 2);
	BOOST_TEST(scale.at("target").as_array() == (json::array{ "00000000000000a1", "00000000000000a2" }));
	BOOST_TEST(number(scale.at("times").as_array()[0]) == 0.25f);

	put("walk.anim.desc", std::string_view(reinterpret_cast<const char*>(out.bytes.data()), out.bytes.size()));
	const auto loaded = load<scn::timeline_desc>(tag_of("walk.anim.desc"));
	BOOST_REQUIRE(loaded);
	BOOST_TEST(scn::timeline_problems(*loaded).empty());
	BOOST_TEST(loaded->tracks.size() == 3u);
}

// The importer's order of channels is not the file's: Assimp's glTF importer gathers them in an unordered_map, so libstdc++
// and MSVC list them differently. The tracks go by node name, and the file is the same bytes everywhere.
BOOST_AUTO_TEST_CASE(TheTracks_GoByNodeName_WhateverOrderTheChannelsCameIn)
{
	const conversion spine_first = convert(clip_of(R"({"name":"Walk","duration":1,"ticks_per_second":1,"channels":{
		"Spine":{"scale":[{"value":[2,2,2],"time":0}]},"Hips":{"position":[{"value":[0,1,0],"time":0}]}}})"));
	const conversion hips_first = convert(clip_of(R"({"name":"Walk","duration":1,"ticks_per_second":1,"channels":{
		"Hips":{"position":[{"value":[0,1,0],"time":0}]},"Spine":{"scale":[{"value":[2,2,2],"time":0}]}}})"));
	BOOST_REQUIRE_MESSAGE(spine_first.error.empty(), spine_first.error);
	BOOST_REQUIRE_EQUAL(spine_first.timeline.at("tracks").as_array().size(), 2u);
	BOOST_TEST(track(spine_first, 0).at("path").as_string() == "/position");
	BOOST_TEST(track(spine_first, 1).at("path").as_string() == "/scale");
	BOOST_TEST((spine_first.bytes == hips_first.bytes));
}

BOOST_AUTO_TEST_CASE(NoRate_IsTwentyFiveTicksASecond_AndTheLastKeyLengthensAShortClip)
{
	const conversion out = convert(clip_of(R"({"name":"Idle","duration":10,"ticks_per_second":0,"channels":{
		"Hips":{"position":[{"value":[0,0,0],"time":0},{"value":[1,0,0],"time":50}]}}})"));
	BOOST_REQUIRE_MESSAGE(out.error.empty(), out.error);
	BOOST_TEST(number(track(out, 0).at("times").as_array()[1]) == 2.0f);
	BOOST_TEST(number(out.timeline.at("duration")) == 2.0f);
}

BOOST_AUTO_TEST_CASE(KeysThatRoundToOneTime_KeepTheLast)
{
	const conversion out = convert(clip_of(R"({"name":"Twitch","duration":1,"ticks_per_second":1,"channels":{
		"Hips":{"position":[{"value":[0,0,0],"time":0},{"value":[1,0,0],"time":0.5},{"value":[2,0,0],"time":0.50000000001},
			{"value":[3,0,0],"time":1}]}}})"));
	BOOST_REQUIRE_MESSAGE(out.error.empty(), out.error);
	const json::object& position = track(out, 0);
	BOOST_REQUIRE_EQUAL(position.at("times").as_array().size(), 3u);
	BOOST_TEST(number(position.at("values").as_array()[3]) == 2.0f);

	put("twitch.anim.desc", std::string_view(reinterpret_cast<const char*>(out.bytes.data()), out.bytes.size()));
	const auto loaded = load<scn::timeline_desc>(tag_of("twitch.anim.desc"));
	BOOST_REQUIRE(loaded);
	BOOST_TEST(scn::timeline_problems(*loaded).empty());
}

BOOST_AUTO_TEST_CASE(AChannelOfAnUnknownNode_IsLeftOutAndNamed)
{
	const conversion out = convert(clip_of(R"({"name":"Wave","duration":1,"ticks_per_second":1,"channels":{
		"Hips":{"position":[{"value":[0,0,0],"time":1}]},"Tail":{"position":[{"value":[0,0,0],"time":1}]}}})"));
	BOOST_REQUIRE_MESSAGE(out.error.empty(), out.error);
	BOOST_REQUIRE_EQUAL(out.skipped_channels.size(), 1u);
	BOOST_TEST(out.skipped_channels[0] == "Tail");
	BOOST_TEST(out.timeline.at("tracks").as_array().size() == 1u);
}

BOOST_AUTO_TEST_CASE(AClipPastALimitOrWithoutLength_OrNotOfNumbers_IsNoTimeline_WithItsReason)
{
	json::array keys;
	for (std::size_t i = 0; i <= scn::k_timeline_max_keys; ++i) {
		keys.push_back(json::object{ { "value", json::array{ 0, 0, 0 } }, { "time", static_cast<double>(i) } });
	}
	json::object huge = clip_of(R"({"name":"Huge","duration":1,"ticks_per_second":1})");
	huge["channels"] = json::object{ { "Hips", json::object{ { "position", std::move(keys) } } } };
	const conversion too_many = convert(huge);
	BOOST_TEST(too_many.timeline.empty());
	BOOST_TEST(too_many.error.find("clip 'Huge'") != std::string::npos, too_many.error);
	BOOST_TEST(too_many.error.find("'Hips'") != std::string::npos, too_many.error);
	BOOST_TEST(too_many.error.find("65536") != std::string::npos, too_many.error);

	const conversion empty = convert(clip_of(R"({"name":"Still","duration":0,"channels":{}})"));
	BOOST_TEST(empty.timeline.empty());
	BOOST_TEST(empty.error.find("no length") != std::string::npos, empty.error);

	const conversion broken = convert(clip_of(R"({"name":"Odd","duration":1,"ticks_per_second":1,"channels":{
		"Hips":{"rotation":[{"value":[1,0,0],"time":0}]}}})"));
	BOOST_TEST(broken.timeline.empty());
	BOOST_TEST(broken.error.find("clip 'Odd'") != std::string::npos, broken.error);

	const conversion words = convert(clip_of(R"({"name":"Words","duration":1,"ticks_per_second":1,"channels":{
		"Hips":{"position":[{"value":["a","b","c"],"time":0}]}}})"));
	BOOST_TEST(words.timeline.empty());
	BOOST_TEST(words.error.find("clip 'Words'") != std::string::npos, words.error);
}

BOOST_AUTO_TEST_CASE(KeysOutOfOrder_AreTakenInTheOrderOfTheirTimes)
{
	const conversion out = convert(one_list("Shuffled", "position",
		json::array{ key_of({ 1, 0, 0 }, 1.0), key_of({ 0, 0, 0 }, 0.0), key_of({ 5, 0, 0 }, 0.5) }));
	BOOST_REQUIRE_MESSAGE(out.error.empty(), out.error);
	const json::object& position = track(out, 0);
	const json::array& times = position.at("times").as_array();
	BOOST_REQUIRE_EQUAL(times.size(), 3u);
	BOOST_TEST(number(times[0]) == 0.0f);
	BOOST_TEST(number(times[1]) == 0.5f);
	BOOST_TEST(number(times[2]) == 1.0f);
	BOOST_TEST(number(position.at("values").as_array()[3]) == 5.0f);
	BOOST_TEST(number(position.at("values").as_array()[6]) == 1.0f);
}

BOOST_AUTO_TEST_CASE(ANegativeOrNonFiniteTimeOrValue_OrARotationOfLengthZero_IsNoTimeline)
{
	const double nan = std::numeric_limits<double>::quiet_NaN();
	const double inf = std::numeric_limits<double>::infinity();
	const std::vector<std::pair<std::string, json::object>> cases{
		{ "time -1", one_list("Back", "position", json::array{ key_of({ 0, 0, 0 }, -1.0) }) },
		{ "time inf", one_list("Far", "position", json::array{ key_of({ 0, 0, 0 }, inf) }) },
		{ "value nan", one_list("Nan", "scale", json::array{ key_of({ 1, nan, 1 }, 0.0) }) },
		{ "quat 0", one_list("Zero", "rotation", json::array{ key_of({ 0, 0, 0, 0 }, 0.0) }) },
	};
	for (const auto& [what, clip] : cases) {
		const conversion out = convert(clip);
		BOOST_TEST(out.timeline.empty(), what);
		BOOST_TEST(out.error.find("clip '") != std::string::npos, what << ": " << out.error);
		BOOST_TEST(out.error.find("'Hips'") != std::string::npos, what << ": " << out.error);
	}
}

BOOST_AUTO_TEST_CASE(MoreTracksThanOneFileHolds_IsNoTimeline)
{
	json::object channels;
	const std::size_t nodes = scn::k_timeline_max_tracks / 3 + 1;
	for (std::size_t i = 0; i < nodes; ++i) {
		channels[std::format("n{}", i)] = json::object{ { "position", json::array{ key_of({ 0, 0, 0 }, 1.0) } },
			{ "rotation", json::array{ key_of({ 1, 0, 0, 0 }, 1.0) } }, { "scale", json::array{ key_of({ 1, 1, 1 }, 1.0) } } };
	}
	json::object clip = clip_of(R"({"name":"Crowd","duration":1,"ticks_per_second":1})");
	clip["channels"] = std::move(channels);
	const conversion out = convert(clip, [](std::string_view) { return std::optional<std::vector<std::string>>{ std::vector<std::string>{} }; });
	BOOST_TEST(out.timeline.empty());
	BOOST_TEST(out.error.find(std::to_string(scn::k_timeline_max_tracks)) != std::string::npos, out.error);
}

// The model import passes res::max_json_bytes as the limit (the decoder process has no resource system to ask): it must be
// the limit a load of a .anim.desc applies.
BOOST_AUTO_TEST_CASE(TheImportsByteLimit_IsTheLoadsLimitOfAnAnimDesc)
{
	BOOST_TEST(res::json_byte_limit("x.anim.desc") == res::max_json_bytes);
	BOOST_TEST(res::json_byte_limit("memory://models/robot.Walk.anim.desc") == res::max_json_bytes);
}

// The limit is that of the bytes a writer stores (the result itself), as a load of the file applies it.
BOOST_AUTO_TEST_CASE(AClipPastTheByteLimitOfOneFile_IsNoTimeline)
{
	const json::object clip = one_list("Big", "position", json::array{ key_of({ 0, 0, 0 }, 0.0), key_of({ 1, 0, 0 }, 1.0) });
	const conversion fits = convert(clip);
	BOOST_REQUIRE(fits.error.empty());
	BOOST_TEST(convert(clip, bones, fits.bytes.size()).error.empty());
	const conversion out = convert(clip, bones, fits.bytes.size() - 1);
	BOOST_TEST(out.bytes.empty());
	BOOST_TEST(out.timeline.empty());
	BOOST_TEST(out.error.find("bytes") != std::string::npos, out.error);
	BOOST_TEST(out.error.find("clip 'Big'") != std::string::npos, out.error);
}

BOOST_AUTO_TEST_SUITE_END()
