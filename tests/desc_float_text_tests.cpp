#include <boost/test/unit_test.hpp>
#include <boost/json.hpp>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <snk/desc/desc_describe.h>
#include <snk/desc/desc_float_text.h>
#include <snk/resource/res_pretty_json.h>

// #1524: an f32 of a desc is written as its shortest text (0.6, not 0.6000000238418579) and reads back as the same float.
namespace {

namespace json = boost::json;

std::string on_disk(const json::value& value)
{
	std::ostringstream out;
	res::write_pretty_json(out, value);
	std::string text = out.str();
	if (!text.empty() && text.back() == '\n') text.pop_back();
	return text;
}

std::string written(float value)
{
	return on_disk(json::value(desc::float_json_number(value)));
}

bool same_bits(float a, float b)
{
	return std::bit_cast<std::uint32_t>(a) == std::bit_cast<std::uint32_t>(b);
}

}

BOOST_AUTO_TEST_SUITE(DescFloatText)

BOOST_AUTO_TEST_CASE(AFloatIsWrittenAsItsShortestText)
{
	BOOST_TEST(written(0.6f) == "0.6");
	BOOST_TEST(written(0.42f) == "0.42");
	BOOST_TEST(written(0.1f) == "0.1");
	BOOST_TEST(written(37.3f) == "37.3");
	BOOST_TEST(written(-0.2f) == "-0.2");
	// An integral float stays a double in the file: ".0" keeps it from turning into an integer on the next load.
	BOOST_TEST(written(1.0f) == "1.0");
	BOOST_TEST(written(90.0f) == "90.0");
	BOOST_TEST(written(16777217.0f) == "16777216.0");
	BOOST_TEST(written(-0.0f) == "-0.0");
	BOOST_TEST(written(1e-4f) == "1e-04");
}

BOOST_AUTO_TEST_CASE(WhatIsWrittenReadsBackAsTheSameFloat_AtTheEdges)
{
	const float edges[] = { 0.6f, 0.42f, 0.1f, 0.35f, 1e-38f, 3.4e38f, 16777217.0f, -1.5f, 0.0f, -0.0f,
		std::numeric_limits<float>::denorm_min(), -std::numeric_limits<float>::denorm_min(), std::numeric_limits<float>::min(),
		std::numeric_limits<float>::max(), std::numeric_limits<float>::lowest(), std::numeric_limits<float>::epsilon() };
	for (const float value : edges) {
		const json::value parsed = json::parse(written(value));
		BOOST_TEST(same_bits(static_cast<float>(parsed.to_number<double>()), value), written(value));
	}
	BOOST_TEST(std::signbit(desc::float_json_number(-0.0f)));
}

BOOST_AUTO_TEST_CASE(WhatIsWrittenReadsBackAsTheSameFloat_OverTheRange)
{
	std::size_t checked = 0;
	for (std::uint64_t bits = 0; bits <= 0xFFFFFFFFull; bits += 65521) {
		const float value = std::bit_cast<float>(static_cast<std::uint32_t>(bits));
		if (!std::isfinite(value)) continue;
		const double number = desc::float_json_number(value);
		BOOST_TEST_REQUIRE(same_bits(static_cast<float>(number), value), bits);
		++checked;
	}
	BOOST_TEST(checked > 60000u);
}

BOOST_AUTO_TEST_CASE(ANonFiniteFloatIsKeptAsItsDouble)
{
	BOOST_TEST(std::isinf(desc::float_json_number(std::numeric_limits<float>::infinity())));
	BOOST_TEST(std::isnan(desc::float_json_number(std::numeric_limits<float>::quiet_NaN())));
}

// A number written as the shortest text, read as any desc reads it (to a float), and written again gives the same text.
BOOST_AUTO_TEST_CASE(ShortestTextIsWrittenBackAsItWasRead)
{
	for (const std::string_view text : { "0.6", "0.42", "0.1", "0.35", "37.3", "-0.2", "1.0", "1e-04", "250.5", "0.3860273" }) {
		const float read = static_cast<float>(json::parse(text).to_number<double>());
		BOOST_TEST(written(read) == text);
	}
}

BOOST_AUTO_TEST_CASE(TheDescriptionWriterUsesItForF32AndItsVectors_NotForF64)
{
	BOOST_TEST(on_disk(desc::value_to_json(0.6f)) == "0.6");
	BOOST_TEST(on_disk(desc::value_to_json(glm::vec3{ 0.1f, 0.2f, 0.3f })) == "[0.1, 0.2, 0.3]");
	BOOST_TEST(on_disk(desc::value_to_json(glm::quat{ 1.0f, 0.1f, 0.2f, 0.3f })) == "[0.1, 0.2, 0.3, 1.0]");
	BOOST_TEST(on_disk(desc::value_to_json(0.1)) == "0.1");
	BOOST_TEST(on_disk(desc::value_to_json(static_cast<double>(0.1f))) == "0.10000000149011612");
}

BOOST_AUTO_TEST_SUITE_END()
