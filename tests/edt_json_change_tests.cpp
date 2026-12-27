#include <boost/test/unit_test.hpp>
#include <boost/json.hpp>
#include "controller/edt_json_change.h"
#include <algorithm>
#include <random>
#include <string>
#include <vector>

namespace json = boost::json;

namespace {

struct random_edits
{
	std::mt19937 rng{ 1988 };

	std::size_t below(std::size_t n) { return std::uniform_int_distribution<std::size_t>(0, n - 1)(rng); }

	json::value value(int depth)
	{
		switch (below(depth > 0 ? 6 : 4)) {
		case 0: return static_cast<std::int64_t>(below(5));
		case 1: return static_cast<double>(below(5));
		case 2: return json::value("s" + std::to_string(below(3)));
		case 3: return nullptr;
		case 4: {
			json::array out;
			for (std::size_t i = below(4); i > 0; --i) out.push_back(value(depth - 1));
			return out;
		}
		default: {
			json::object out;
			for (std::size_t i = below(4); i > 0; --i) out[key()] = value(depth - 1);
			return out;
		}
		}
	}

	std::string key() { return std::string(1, static_cast<char>('a' + below(6))); }

	void edit(json::value& at, int depth)
	{
		if (json::object* object = at.if_object(); object && !object->empty() && below(3) != 0) {
			edit((object->begin() + below(object->size()))->value(), depth - 1);
		} else if (json::array* items = at.if_array(); items && !items->empty() && below(3) != 0) {
			edit((*items)[below(items->size())], depth - 1);
		} else if (object) {
			edit_object(*object, depth);
		} else if (items) {
			edit_array(*items, depth);
		} else {
			at = value(std::max(depth, 0));
		}
	}

	void edit_object(json::object& object, int depth)
	{
		if (!object.empty() && below(3) == 0) {
			object.erase(object.begin() + below(object.size()));
		} else if (!object.empty() && below(4) == 0) {
			std::vector<std::pair<std::string, json::value>> entries;
			for (const auto& entry : object) entries.emplace_back(entry.key(), entry.value());
			std::ranges::shuffle(entries, rng);
			object.clear();
			for (auto& [name, held] : entries) object.emplace(name, std::move(held));
		} else {
			object[key()] = value(std::max(depth - 1, 0));
		}
	}

	void edit_array(json::array& items, int depth)
	{
		if (!items.empty() && below(4) == 0) {
			// Every element at once: more than half changed.
			for (json::value& item : items) edit(item, depth - 1);
		} else if (!items.empty() && below(3) == 0) {
			items.erase(items.begin() + below(items.size()));
		} else if (!items.empty() && below(3) == 0) {
			std::ranges::shuffle(items, rng);
		} else {
			items.insert(items.begin() + below(items.size() + 1), value(std::max(depth - 1, 0)));
		}
	}
};

}

BOOST_AUTO_TEST_SUITE(EdtJsonChangeTests)

// The reference is the full snapshot the history held before: serialized, so key order and number kinds count.
BOOST_AUTO_TEST_CASE(RandomEdits_UndoAndRedoMatchTheFullSnapshots)
{
	random_edits random;
	for (int round = 0; round < 200; ++round) {
		std::vector<json::object> snapshots{ json::object{ { "__type", "test" } } };
		std::vector<edt::json_change> changes;
		for (int step = 0; step < 30; ++step) {
			json::value next = snapshots.back();
			for (std::size_t n = 1 + random.below(3); n > 0; --n) random.edit(next, 3);
			if (!next.is_object()) next = snapshots.back();
			changes.push_back(edt::json_change::between(snapshots.back(), next.get_object()));
			snapshots.push_back(next.get_object());
		}
		json::object value = snapshots.back();
		for (std::size_t i = changes.size(); i-- > 0;) {
			BOOST_REQUIRE(changes[i].holds(value, false));
			BOOST_REQUIRE(changes[i].apply(value, false));
			BOOST_REQUIRE_EQUAL(json::serialize(value), json::serialize(snapshots[i]));
		}
		for (std::size_t i = 0; i < changes.size(); ++i) {
			BOOST_REQUIRE(changes[i].holds(value, true));
			BOOST_REQUIRE(changes[i].apply(value, true));
			BOOST_REQUIRE_EQUAL(json::serialize(value), json::serialize(snapshots[i + 1]));
		}
	}
}

// A drag of a key of every track changes every element of "tracks": the record keeps the keys that moved, not the clip.
BOOST_AUTO_TEST_CASE(AnElementOfEveryObjectOfAnArray_KeepsOnlyThose)
{
	json::array tracks;
	for (int track = 0; track < 100; ++track) {
		json::array times;
		for (int key = 0; key < 100; ++key) times.emplace_back(key * 0.5);
		tracks.emplace_back(json::object{ { "path", "/position" }, { "times", std::move(times) } });
	}
	const json::object before{ { "tracks", tracks } };
	json::object after = before;
	for (json::value& track : after.at("tracks").as_array()) track.as_object().at("times").as_array()[1] = 0.75;
	const edt::json_change moved = edt::json_change::between(before, after);
	BOOST_TEST(moved.held_values() == 200u);
	json::object value = after;
	BOOST_REQUIRE(moved.holds(value, false));
	BOOST_REQUIRE(moved.apply(value, false));
	BOOST_TEST((json::serialize(value) == json::serialize(before)));

	// The first key of every track removed: each times array is one splice of one key.
	json::object shorter = before;
	for (json::value& track : shorter.at("tracks").as_array()) {
		json::array& times = track.as_object().at("times").as_array();
		times.erase(times.begin());
	}
	const edt::json_change removed = edt::json_change::between(before, shorter);
	BOOST_TEST(removed.held_values() == 100u);
	value = shorter;
	BOOST_REQUIRE(removed.apply(value, false));
	BOOST_TEST((json::serialize(value) == json::serialize(before)));
}

// An element is named by its index: another length of an array on the way, and the index may name another element.
BOOST_AUTO_TEST_CASE(AStepUnderAnArray_DoesNotHoldAfterAnElementCameOrWent)
{
	const json::object before = json::parse(R"({"l":[{"t":1},{"t":2}]})").as_object();
	const json::object after = json::parse(R"({"l":[{"t":1},{"t":3}]})").as_object();
	const edt::json_change change = edt::json_change::between(before, after);
	BOOST_TEST(change.holds(after, false));
	BOOST_TEST(!change.holds(json::parse(R"({"l":[{"t":0},{"t":3},{"t":3}]})").as_object(), false));
	BOOST_TEST(!change.holds(json::parse(R"({"l":[{"t":3}]})").as_object(), false));
}

// A few numbers of a long list are one stretch, not a step each.
BOOST_AUTO_TEST_CASE(TheSecondHalfOfAList_IsOneStretch)
{
	json::array times;
	for (int i = 0; i < 100; ++i) times.emplace_back(i * 1.0);
	const json::object before{ { "times", times } };
	json::object after = before;
	for (std::size_t i = 60; i < 100; ++i) after.at("times").as_array()[i] = static_cast<double>(i) + 0.5;
	const edt::json_change change = edt::json_change::between(before, after);
	BOOST_TEST(change.held_values() == 80u);
	json::object value = after;
	BOOST_REQUIRE(change.apply(value, false));
	BOOST_TEST((json::serialize(value) == json::serialize(before)));
}

// Changes at both ends of a list (a loop closed: its first and last key) keep the ends, not what lies between.
BOOST_AUTO_TEST_CASE(ChangesAtBothEndsOfAList_DoNotKeepWhatLiesBetween)
{
	json::array times;
	for (int i = 0; i < 1000; ++i) times.emplace_back(i * 1.0);
	const json::object before{ { "times", times } };
	json::object after = before;
	for (const std::size_t i : { 0u, 1u, 4u, 999u }) after.at("times").as_array()[i] = static_cast<double>(i) + 0.5;
	const edt::json_change change = edt::json_change::between(before, after);
	// The first three changes are one stretch of five values, the last one is its own: of both sides.
	BOOST_TEST(change.held_values() == 12u);
	json::object value = after;
	BOOST_REQUIRE(change.holds(value, false));
	BOOST_REQUIRE(change.apply(value, false));
	BOOST_TEST((json::serialize(value) == json::serialize(before)));
	BOOST_REQUIRE(change.apply(value, true));
	BOOST_TEST((json::serialize(value) == json::serialize(after)));
}

BOOST_AUTO_TEST_CASE(AGuidAddedBySave_StaysThroughUndo)
{
	const json::object before{ { "a", 1 }, { "b", 2 } };
	const json::object after{ { "a", 3 } };
	const edt::json_change change = edt::json_change::between(before, after);
	json::object saved{ { "__guid", "g" }, { "a", 3 } };
	BOOST_REQUIRE(change.apply(saved, false));
	BOOST_TEST(json::serialize(saved) == R"({"__guid":"g","a":1,"b":2})");
}

BOOST_AUTO_TEST_CASE(AShiftedArray_DoesNotHold)
{
	const json::object before{ { "items", json::array{ 1, 2 } } };
	const json::object after{ { "items", json::array{ 1, 2, 3 } } };
	const edt::json_change change = edt::json_change::between(before, after);
	BOOST_TEST(change.holds(after, false));
	BOOST_TEST(!change.holds(json::object{ { "items", json::array{ 0, 1, 2, 3 } } }, false));
}

BOOST_AUTO_TEST_CASE(OddKeysSignedZeroAndLargeIntegers_RoundTripAsWritten)
{
	const json::object before{ { "/", 0.0 }, { "~", std::uint64_t{ 18446744073709551615u } }, { "", json::array{ 1, 2, 3 } } };
	const json::object after{ { "/", -0.0 }, { "~", std::uint64_t{ 1 } }, { "", json::array{ 4, 5, 6 } } };
	const edt::json_change change = edt::json_change::between(before, after);
	json::object value = after;
	BOOST_REQUIRE(change.apply(value, false));
	BOOST_TEST(json::serialize(value) == json::serialize(before));
	BOOST_REQUIRE(change.apply(value, true));
	BOOST_TEST(json::serialize(value) == json::serialize(after));
}

BOOST_AUTO_TEST_CASE(ApplyHeld_MovesThePlacesThatHold_AndRedoesExactlyThose)
{
	const json::object before = json::parse(R"({"a":"x","b":"y","t":[1,2],"u":[{"k":1}]})").as_object();
	const json::object after = json::parse(R"({"a":{"p":"x"},"b":{"p":"y"},"t":[1,3],"u":[{"k":2}]})").as_object();
	const edt::json_change change = edt::json_change::between(before, after);

	// someone changed `b`, grew `t` and changed the length of `u`
	const json::object others = json::parse(R"({"a":{"p":"x"},"b":"z","t":[1,3,4],"u":[{"k":2},{"k":2}]})").as_object();
	json::object state = others;
	const std::vector<bool> taken = change.apply_held(state, false);
	BOOST_TEST(json::serialize(state) == R"({"a":"x","b":"z","t":[1,3,4],"u":[{"k":2},{"k":2}]})");

	change.apply_held(state, true, &taken);
	BOOST_TEST(json::serialize(state) == json::serialize(others));
}

BOOST_AUTO_TEST_SUITE_END()
