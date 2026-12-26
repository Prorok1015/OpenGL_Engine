#include <boost/test/unit_test.hpp>
#include "edt_build_diagnostics.h"
#include "edt_code_commands.h"
#include "edt_tool_text.h"
#include <string>

// What a build prints about a project in a folder with a non-ASCII name (#2032).

BOOST_AUTO_TEST_SUITE(EdtToolTextTests)

BOOST_AUTO_TEST_CASE(Utf8AndAsciiLines_StayAsTheyAre)
{
	for (const std::string line : { "", "[1/2] Building CXX object a.obj",
		"C:\\\xD0\x98\xD0\xB3\xD1\x80\xD0\xB0\\game.cpp(1): error C2065: 'x': undeclared identifier" }) {
		BOOST_TEST(edt::utf8_tool_line(line) == line);
	}
}

#ifdef _WIN32
BOOST_AUTO_TEST_CASE(ALineInTheOemPage_NamesTheFileInUtf8)
{
	const std::string printed = "C:\\\x88\xA3\xE0\xA0\\game.cpp(1): error C2065: 'x': undeclared identifier";
	edt::build_output_parser parser;
	parser.feed(edt::utf8_from_code_page(printed, 866));
	const auto rows = parser.take();
	BOOST_REQUIRE(rows.size() == 1u);
	BOOST_TEST(rows[0].file == "C:\\\xD0\x98\xD0\xB3\xD1\x80\xD0\xB0\\game.cpp");
}

BOOST_AUTO_TEST_CASE(ALineThatIsNotUtf8_IsConvertedFromThePageOfTheSystem)
{
	const std::string line = edt::utf8_tool_line("C:\\\x88\xA3\xE0\xA0\\game.cpp(1): error C2065: 'x'");
	BOOST_TEST(edt::is_valid_utf8(line));
	BOOST_TEST(line.find("\xEF\xBF\xBD") == std::string::npos);
	BOOST_TEST(line.ends_with("\\game.cpp(1): error C2065: 'x'"));
}
#endif

BOOST_AUTO_TEST_SUITE_END()
