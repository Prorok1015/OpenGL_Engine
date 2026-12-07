#include <boost/test/unit_test.hpp>
#include <boost/json.hpp>
#include <snk/resource/res_pretty_json.h>
#include <limits>
#include <sstream>
#include <string>

// #1650: NaN and ±Inf have no JSON number text. write_pretty_json used to write NaN as null (it did not read back as a
// number) and ±Inf as ±1e99999; it now refuses the document, names the field by its JSON Pointer and writes nothing.
namespace {

namespace json = boost::json;

constexpr double k_nan = std::numeric_limits<double>::quiet_NaN();
constexpr double k_inf = std::numeric_limits<double>::infinity();

json::value document_with(double value)
{
	return json::value{ { "__type", "sample_desc" },
		{ "fields", { { "speed", 1.5 }, { "a/b~c", value } } },
		{ "items", json::array{ 1, json::object{ { "x", 0.25 } } } } };
}

}

BOOST_AUTO_TEST_SUITE(ResPrettyJson)

BOOST_AUTO_TEST_CASE(NonFiniteNumbers_AreRefused_WithTheirPointer_AndNothingIsWritten)
{
	for (const double value : { k_nan, k_inf, -k_inf }) {
		std::ostringstream os;
		try {
			res::write_pretty_json(os, document_with(value));
			BOOST_FAIL("a non-finite number was written");
		} catch (const res::non_finite_number& refused) {
			BOOST_TEST(refused.pointer() == "/fields/a~1b~0c");
			BOOST_TEST(std::string{ refused.what() }.find("/fields/a~1b~0c") != std::string::npos);
		}
		BOOST_TEST(os.str().empty());
		BOOST_CHECK_THROW(res::pretty_json_bytes(document_with(value)), res::non_finite_number);
	}
}

BOOST_AUTO_TEST_CASE(FirstNonFinite_FindsItInObjectsAndArrays)
{
	BOOST_TEST(!res::first_non_finite(document_with(2.0)).has_value());
	BOOST_TEST(res::first_non_finite(document_with(k_nan)).value_or("") == "/fields/a~1b~0c");
	const json::value in_array{ { "items", json::array{ 0.5, json::object{ { "x", k_inf } } } } };
	BOOST_TEST(res::first_non_finite(in_array).value_or("") == "/items/1/x");
	BOOST_TEST(res::first_non_finite(json::value(k_nan)).value_or("none") == "");
}

BOOST_AUTO_TEST_CASE(FiniteNumbers_AreWrittenAsBefore)
{
	const json::value written = json::parse(std::string{ [] {
		std::ostringstream os;
		res::write_pretty_json(os, document_with(-3.0));
		return os.str();
	}() });
	BOOST_TEST(written.at("fields").at("a/b~c").as_double() == -3.0);
	BOOST_TEST(written.at("fields").at("speed").as_double() == 1.5);
	BOOST_TEST(written.at("items").at(1).at("x").as_double() == 0.25);
}

BOOST_AUTO_TEST_SUITE_END()
