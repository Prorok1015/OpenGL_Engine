#include <boost/test/unit_test.hpp>
#include <snk/desc/desc_json_same.h>
#include <boost/json.hpp>
#include <cstdint>
#include <random>
#include <vector>

namespace
{
	namespace json = boost::json;

	// Few keys and values, so two documents made apart are equal often enough; every number kind of Boost.JSON.
	json::value random_document(std::mt19937& random, int depth)
	{
		switch (random() % (depth > 0 ? 9 : 7)) {
		case 0: return nullptr;
		case 1: return random() % 2 == 0;
		case 2: return static_cast<std::int64_t>(random() % 3) - 1;
		case 3: return static_cast<std::uint64_t>(random() % 2);
		case 4: return static_cast<double>(random() % 2);
		case 5: return random() % 2 == 0 ? "a" : "1";
		case 6: return -0.0;
		case 7: {
			json::array array;
			for (auto left = random() % 3; left > 0; --left) array.push_back(random_document(random, depth - 1));
			return array;
		}
		default: {
			json::object object;
			for (auto left = random() % 3; left > 0; --left) object[random() % 2 == 0 ? "a" : "b"] = random_document(random, depth - 1);
			return object;
		}
		}
	}
}

BOOST_AUTO_TEST_SUITE(DescJsonSame)

BOOST_AUTO_TEST_CASE(AnswersAsTheOperatorDoes_OnRandomDocuments)
{
	std::mt19937 random{ 1994 };
	std::size_t equal = 0;
	for (int round = 0; round < 20000; ++round) {
		const json::value a = random_document(random, 2);
		const json::value b = random_document(random, 2);
		equal += a == b ? 1 : 0;
		BOOST_TEST_REQUIRE(desc::same_json(a, b) == (a == b), json::serialize(a) << " and " << json::serialize(b));
		BOOST_TEST_REQUIRE(desc::same_json(a, a));
	}
	BOOST_TEST(equal > 100u);
}

BOOST_AUTO_TEST_CASE(NumbersOfKinds_AndKeyOrder_AreAsTheOperatorTakesThem)
{
	BOOST_TEST(desc::same_json(json::value(std::int64_t{ 1 }), json::value(std::uint64_t{ 1 })));
	BOOST_TEST(!desc::same_json(json::value(std::int64_t{ 1 }), json::value(1.0)));
	BOOST_TEST(!desc::same_json(json::value(std::int64_t{ -1 }), json::value(~std::uint64_t{ 0 })));
	BOOST_TEST(desc::same_json(json::parse(R"({"a":1,"b":2})"), json::parse(R"({"b":2,"a":1})")));
}

BOOST_AUTO_TEST_SUITE_END()
