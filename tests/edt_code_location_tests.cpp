#include <boost/test/unit_test.hpp>
#include "edt_code_commands.h"
#include "edt_code_location.h"
#include "test_temp_dir.hpp"
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

namespace
{
	struct code_fixture
	{
		code_fixture()
		{
			for (const char* file : { "project/code/src/game.cpp", "project/code/CMakeLists.txt", "project/code/run.bat",
				"project/code/build/gen.cpp", "project/outside.cpp" }) {
				fs::create_directories((dir.path() / file).parent_path());
				std::ofstream(dir.path() / file) << "x";
			}
		}

		std::string open(const std::string& file)
		{
			edt::problem row;
			row.file = file;
			return edt::open_code_row(row, code, [this](const fs::path& path) {
				opened.push_back(path);
				return std::string{};
			});
		}

		test_util::temp_dir dir{ "edt_code_location" };
		const fs::path code = dir.path() / "project" / "code";
		std::vector<fs::path> opened;
	};
}

BOOST_FIXTURE_TEST_SUITE(EdtCodeLocationTests, code_fixture)

BOOST_AUTO_TEST_CASE(ASourceOfTheProjectIsOpened_ByItsFullPathOrFromCode)
{
	BOOST_TEST(open((code / "src" / "game.cpp").string()).empty());
	BOOST_TEST(open("CMakeLists.txt").empty());
	BOOST_REQUIRE(opened.size() == 2u);
	BOOST_TEST(fs::equivalent(opened[0], code / "src" / "game.cpp"));
	BOOST_TEST(fs::equivalent(opened[1], code / "CMakeLists.txt"));
}

BOOST_AUTO_TEST_CASE(NothingElseIsOpened_AndTheReasonIsSaid)
{
	for (const char* file : { "", "missing.cpp", "../outside.cpp", "src/../../outside.cpp", "run.bat", "build/gen.cpp", "src" }) {
		BOOST_TEST_CONTEXT(file) {
			BOOST_TEST(!open(file).empty());
		}
	}
	std::error_code ec;
	fs::create_symlink(dir.path() / "project" / "outside.cpp", code / "src" / "link.cpp", ec);
	// Windows may refuse to make a link; then there is nothing to follow.
	if (!ec) BOOST_TEST(!open("src/link.cpp").empty());
	BOOST_TEST(opened.empty());
}

// Bytes of code page 1251 are no UTF-8, and the path conversion of MSVC throws on them (#2032).
BOOST_AUTO_TEST_CASE(ANameThatIsNotUtf8_IsRefusedWithAReason)
{
	std::string why;
	BOOST_CHECK_NO_THROW(why = open("C:\\\xC8\xE3\xF0\xE0\\code\\game.cpp"));
	BOOST_TEST(!why.empty());
	BOOST_TEST(edt::is_valid_utf8(why));
	BOOST_TEST(opened.empty());
}

BOOST_AUTO_TEST_SUITE_END()
