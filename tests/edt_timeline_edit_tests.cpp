#include <boost/test/unit_test.hpp>
#include "edt_timeline_edit.h"
#include <snk/desc/desc_schema_ops.h>
#include <boost/json.hpp>
#include <string>
#include <vector>

// The edits of a .anim.desc (#1987): the invariants of the keys, refusals that leave the file alone, and tracks
// nobody edited kept as written.

namespace json = boost::json;
namespace te = edt::timeline_edit;

namespace
{
	json::object timeline()
	{
		return json::parse(R"({"__type":"timeline_desc","__version":1,"duration":2,"wrap":"once","tracks":[
			{"target":[],"component":"transform","path":"/position","type":"vec3","times":[0,1,2],"values":[0,0,0, 1,0,0, 2,0,0],"interp":["step","ease_in"]},
			{"target":["9f1c2a7b3d4e5f60"],"component":"material","path":"/uniforms/emissive","type":"color","times":[0.5],"values":[0.10000000149011612,0,0,1]}
		]})").as_object();
	}

	std::vector<double> numbers(const json::object& file, std::size_t track, std::string_view list)
	{
		std::vector<double> out;
		for (const json::value& v : file.at("tracks").as_array()[track].as_object().at(list).as_array()) out.push_back(v.to_number<double>());
		return out;
	}

	std::vector<std::string> interp(const json::object& file, std::size_t track)
	{
		std::vector<std::string> out;
		for (const json::value& v : file.at("tracks").as_array()[track].as_object().at("interp").as_array()) out.emplace_back(v.as_string());
		return out;
	}

	std::string other_track(const json::object& file) { return json::serialize(file.at("tracks").as_array()[1]); }
}

BOOST_AUTO_TEST_SUITE(EdtTimelineEditTests)

BOOST_AUTO_TEST_CASE(ANewKeySplitsItsSegmentAndTheOtherTracksStayAsWritten)
{
	json::object file = timeline();
	const std::string untouched = other_track(file);

	const te::result added = te::set_key(file, 0, 1.5f, json::array{ 5, 6, 7 });
	BOOST_REQUIRE_MESSAGE(added, added.error);
	BOOST_TEST(added.index == 2u);
	BOOST_TEST(numbers(file, 0, "times") == (std::vector<double>{ 0, 1, 1.5, 2 }), boost::test_tools::per_element());
	BOOST_TEST(numbers(file, 0, "values") == (std::vector<double>{ 0, 0, 0, 1, 0, 0, 5, 6, 7, 2, 0, 0 }), boost::test_tools::per_element());
	BOOST_TEST(interp(file, 0) == (std::vector<std::string>{ "step", "ease_in", "ease_in" }), boost::test_tools::per_element());
	BOOST_TEST((other_track(file) == untouched));

	const te::result replaced = te::set_key(file, 0, 1.5f, json::array{ 8, 8, 8 });
	BOOST_REQUIRE_MESSAGE(replaced, replaced.error);
	BOOST_TEST(numbers(file, 0, "times").size() == 4u);
	BOOST_TEST(numbers(file, 0, "values")[6] == 8.0);
}

BOOST_AUTO_TEST_CASE(AMovedKeyStopsAtItsNeighboursAndAtTheEnds)
{
	json::object file = timeline();
	BOOST_REQUIRE(te::move_key(file, 0, 1, 5.0f));
	BOOST_TEST(numbers(file, 0, "times")[1] < 2.0);
	BOOST_TEST(numbers(file, 0, "times")[1] > 1.99);
	BOOST_REQUIRE(te::move_key(file, 0, 1, -5.0f));
	BOOST_TEST(numbers(file, 0, "times")[1] > 0.0);
	BOOST_TEST(numbers(file, 0, "times")[1] < 0.01);
	BOOST_REQUIRE(te::move_key(file, 0, 2, 9.0f));
	BOOST_TEST(numbers(file, 0, "times")[2] == 2.0);
	BOOST_TEST(numbers(file, 0, "values")[3] == 1.0);
}

BOOST_AUTO_TEST_CASE(SelectedKeysMoveTogetherUpToTheNearestKeyThatStays)
{
	json::object file = timeline();
	BOOST_REQUIRE(te::set_key(file, 0, 0.5f, json::array{ 0, 0, 0 }));
	// Track 0 has 0, 0.5, 1, 2; track 1 has 0.5.
	const std::vector<te::key_ref> pair{ { 0, 2 }, { 0, 1 }, { 0, 1 } };
	const te::result moved = te::move_keys(file, pair, 0.25f);
	BOOST_REQUIRE_MESSAGE(moved, moved.error);
	BOOST_TEST(moved.shift == 0.25f);
	BOOST_TEST(numbers(file, 0, "times") == (std::vector<double>{ 0, 0.75, 1.25, 2 }), boost::test_tools::per_element());

	// The last of the pair stops before the key at 2 and both move by that much.
	BOOST_REQUIRE(te::move_keys(file, pair, 5.0f));
	BOOST_TEST(numbers(file, 0, "times")[2] < 2.0);
	BOOST_TEST(numbers(file, 0, "times")[2] - numbers(file, 0, "times")[1] == 0.5, boost::test_tools::tolerance(1e-4));

	// Over two tracks: the key of the second track, at 0.5, has less room before 0 than those of the first.
	json::object two = timeline();
	const std::vector<te::key_ref> both{ { 0, 1 }, { 1, 0 } };
	const te::result left = te::move_keys(two, both, -3.0f);
	BOOST_REQUIRE_MESSAGE(left, left.error);
	BOOST_TEST(left.shift == -0.5f);
	BOOST_TEST(numbers(two, 0, "times")[1] == 0.5);
	BOOST_TEST(numbers(two, 1, "times")[0] == 0.0);

	const json::object before = two;
	BOOST_TEST(!te::move_keys(two, std::vector<te::key_ref>{ { 0, 1 }, { 1, 4 } }, 0.1f));
	BOOST_TEST((two == before));
}

BOOST_AUTO_TEST_CASE(AKeySetBetweenTwoCloseKeysTakesTheNearest)
{
	json::object file = timeline();
	file.at("tracks").as_array()[1].as_object()["times"] = json::array{ 0.5, 0.50008 };
	file.at("tracks").as_array()[1].as_object()["values"] = json::array{ 1, 0, 0, 1, 0, 1, 0, 1 };
	const te::result set = te::set_key(file, 1, 0.50006f, json::array{ 0, 0, 1, 1 });
	BOOST_REQUIRE_MESSAGE(set, set.error);
	BOOST_TEST(set.index == 1u);
	BOOST_TEST(numbers(file, 1, "values")[0] == 1.0);
	BOOST_TEST(numbers(file, 1, "values")[6] == 1.0);
}

BOOST_AUTO_TEST_CASE(AnEditedEventKeepsAFieldNobodyKnows_AndUntouchedTracksKeepTheirBytes)
{
	json::object file = timeline();
	file["events"] = json::array{ json::object{ { "time", 1.0 }, { "name", "flip" }, { "note", "keep me" } } };
	const std::string first = json::serialize(file.at("tracks").as_array()[0]);
	const std::string second = other_track(file);
	BOOST_REQUIRE(te::set_event(file, 0, 0.5f, "turn", nullptr));
	const json::object& event = file.at("events").as_array()[0].as_object();
	BOOST_TEST((event.at("note").as_string() == "keep me"));
	BOOST_TEST((event.at("name").as_string() == "turn"));
	BOOST_TEST((json::serialize(file.at("tracks").as_array()[0]) == first));
	BOOST_TEST((other_track(file) == second));

	BOOST_REQUIRE(te::set_key(file, 0, 1.5f, json::array{ 1, 1, 1 }));
	BOOST_REQUIRE(te::move_key(file, 0, 1, 0.75f));
	BOOST_REQUIRE(te::set_interp(file, 0, 0, "linear"));
	BOOST_REQUIRE(te::remove_key(file, 0, 2));
	BOOST_REQUIRE(te::set_duration(file, 3.0f));
	BOOST_TEST((other_track(file) == second));
}

BOOST_AUTO_TEST_CASE(ARemovedKeyJoinsItsSegments_TheLastOneStays)
{
	json::object file = timeline();
	BOOST_REQUIRE(te::remove_key(file, 0, 1));
	BOOST_TEST(numbers(file, 0, "times") == (std::vector<double>{ 0, 2 }), boost::test_tools::per_element());
	BOOST_TEST(numbers(file, 0, "values") == (std::vector<double>{ 0, 0, 0, 2, 0, 0 }), boost::test_tools::per_element());
	BOOST_TEST(interp(file, 0) == (std::vector<std::string>{ "step" }), boost::test_tools::per_element());

	const json::object before = file;
	const te::result refused = te::remove_key(file, 1, 0);
	BOOST_TEST(!refused);
	BOOST_TEST(refused.pointer == "/tracks/1/times");
	BOOST_TEST((file == before));
}

// A track that is already broken does not stop the edits of the others, and is named by its own index.
BOOST_AUTO_TEST_CASE(AProblemIsNamedWhereItIs_AndAnotherTracksDoesNotCount)
{
	json::object file = timeline();
	file.at("tracks").as_array()[0].as_object()["values"] = json::array{ 1 };
	BOOST_REQUIRE(te::set_key(file, 1, 1.0f, json::array{ 0, 1, 0, 1 }));
	const te::result refused = te::set_key(file, 1, 3.0f, json::array{ 0, 1, 0, 1 });
	BOOST_TEST(!refused);
	BOOST_TEST(refused.pointer.starts_with("/tracks/1/times"), refused.pointer);
}

BOOST_AUTO_TEST_CASE(WhatDoesNotFitIsRefusedAndTheFileIsLeftAlone)
{
	json::object file = timeline();
	const json::object before = file;
	BOOST_TEST(!te::set_key(file, 0, 0.5f, json::array{ 1, 2 }));
	BOOST_TEST(!te::set_key(file, 0, 3.0f, json::array{ 1, 2, 3 }));
	BOOST_TEST(!te::set_key(file, 7, 0.5f, 1.0));
	BOOST_TEST(!te::set_interp(file, 0, 0, "hermite"));
	BOOST_TEST(!te::set_interp(file, 0, 0, nullptr));
	BOOST_TEST(!te::set_interp(file, 0, 0, json::array{}));
	BOOST_TEST(!te::set_interp(file, 0, 0, json::array{ "linear" }));
	BOOST_TEST(!te::set_interp(file, 0, 2, "linear"));
	BOOST_TEST(!te::add_track(file, { {}, "transform", "/position" }, scn::timeline_value_type::vec3, 0.0f, json::array{ 0, 0, 0 }));
	BOOST_TEST(!te::set_duration(file, 1.5f));
	BOOST_TEST(!te::add_event(file, 3.0f, "late", nullptr));
	BOOST_TEST(!te::add_event(file, 1.0f, "", nullptr));
	BOOST_TEST((file == before));
}

BOOST_AUTO_TEST_CASE(TracksInterpolationAndEventsAreAddedAndRemoved)
{
	json::object file = timeline();
	const te::result track = te::add_track(file, { { "9f1c2a7b3d4e5f60" }, "transform", "/rotation" }, scn::timeline_value_type::quat,
		0.0f, json::array{ 1, 0, 0, 0 });
	BOOST_REQUIRE_MESSAGE(track, track.error);
	BOOST_TEST(track.index == 2u);
	BOOST_REQUIRE(te::remove_track(file, 2));
	BOOST_TEST((file == timeline()));

	BOOST_REQUIRE(te::set_interp(file, 0, 1, json::object{ { "bezier", json::array{ 0.25, 0, 0.75, 1 } } }));
	BOOST_TEST(file.at("tracks").as_array()[0].as_object().at("interp").as_array()[1].is_object());

	const te::result event = te::add_event(file, 1.0f, "flip", json::object{ { "volume", 0.5 } });
	BOOST_REQUIRE_MESSAGE(event, event.error);
	BOOST_REQUIRE(te::set_event(file, event.index, 0.5f, "flip", nullptr));
	BOOST_TEST(!file.at("events").as_array()[0].as_object().contains("data"));
	BOOST_REQUIRE(te::remove_event(file, 0));
	BOOST_TEST(file.at("events").as_array().empty());

	BOOST_REQUIRE(te::set_duration(file, 4.0f));
	BOOST_REQUIRE(te::set_wrap(file, scn::timeline_wrap::ping_pong));
	BOOST_TEST((file.at("wrap").as_string() == "ping_pong"));
}

BOOST_AUTO_TEST_CASE(ATimelineWithAParentIsNotEdited)
{
	json::object file = timeline();
	file["__parent"] = "res://base.anim.desc";
	const json::object before = file;
	BOOST_TEST(!te::set_key(file, 0, 0.5f, json::array{ 1, 1, 1 }));
	BOOST_TEST(!te::remove_track(file, 0));
	BOOST_TEST(!te::set_wrap(file, scn::timeline_wrap::loop));
	BOOST_TEST((file == before));
}

BOOST_AUTO_TEST_CASE(SeveralKeysAreRemovedInOneEdit_OrNoneIs)
{
	json::object file = timeline();
	const json::object before = file;
	const std::vector<te::key_ref> everything{ { 0, 0 }, { 1, 0 } };
	BOOST_TEST(!te::remove_keys(file, everything));
	BOOST_TEST((file == before));

	BOOST_REQUIRE(te::set_key(file, 1, 1.0f, json::array{ 1, 1, 1, 1 }));
	const std::vector<te::key_ref> keys{ { 0, 2 }, { 1, 0 }, { 0, 0 }, { 0, 2 } };
	const te::result removed = te::remove_keys(file, keys);
	BOOST_REQUIRE_MESSAGE(removed, removed.error);
	BOOST_TEST(numbers(file, 0, "times") == (std::vector<double>{ 1 }), boost::test_tools::per_element());
	BOOST_TEST(numbers(file, 0, "values") == (std::vector<double>{ 1, 0, 0 }), boost::test_tools::per_element());
	BOOST_TEST(file.at("tracks").as_array()[0].as_object().at("interp").as_array().empty());
	BOOST_TEST(numbers(file, 1, "times") == (std::vector<double>{ 1 }), boost::test_tools::per_element());
}

BOOST_AUTO_TEST_CASE(SeveralSegmentsTakeOneInterpolation_OrNone)
{
	json::object file = timeline();
	const std::string before = json::serialize(file);
	const std::vector<te::key_ref> wrong{ { 0, 0 }, { 0, 2 } };
	BOOST_TEST(!te::set_interps(file, wrong, "linear"));
	BOOST_TEST((json::serialize(file) == before));

	const std::vector<te::key_ref> both{ { 0, 0 }, { 0, 1 } };
	BOOST_REQUIRE(te::set_interps(file, both, "linear"));
	BOOST_TEST(interp(file, 0) == (std::vector<std::string>{ "linear", "linear" }), boost::test_tools::per_element());
}

BOOST_AUTO_TEST_CASE(PastedKeysKeepTheirInterpolation_AndOneThatDoesNotFitPastesNone)
{
	json::object file = timeline();
	const std::string before = json::serialize(file);
	const std::vector<te::pasted_key> past_the_end{ { 0, 0.5f, json::array{ 1, 1, 1 }, nullptr }, { 0, 3.0f, json::array{ 1, 1, 1 }, nullptr } };
	BOOST_TEST(!te::paste_keys(file, past_the_end));
	BOOST_TEST((json::serialize(file) == before));

	// The later key first: a key pasted after it must not split its segment.
	const std::vector<te::pasted_key> two{ { 0, 1.5f, json::array{ 3, 3, 3 }, "ease_out" }, { 0, 1.25f, json::array{ 2, 2, 2 }, "linear" } };
	BOOST_REQUIRE(te::paste_keys(file, two));
	BOOST_TEST(numbers(file, 0, "times") == (std::vector<double>{ 0, 1, 1.25, 1.5, 2 }), boost::test_tools::per_element());
	BOOST_TEST(interp(file, 0) == (std::vector<std::string>{ "step", "ease_in", "linear", "ease_out" }), boost::test_tools::per_element());
}

BOOST_AUTO_TEST_CASE(APasteIntoSeveralTracks_RefusedAtTheLast_PastesNone)
{
	json::object file = timeline();
	const std::string before = json::serialize(file);
	const std::vector<te::pasted_key> keys{ { 0, 0.5f, json::array{ 1, 1, 1 }, nullptr }, { 1, 1.0f, json::array{ 1, 1 }, nullptr } };
	BOOST_TEST(!te::paste_keys(file, keys));
	BOOST_TEST((json::serialize(file) == before));
}

BOOST_AUTO_TEST_SUITE_END()
