#include <boost/test/unit_test.hpp>
#include "edt_exe_resources.h"
#include <cstddef>
#include <initializer_list>
#include <vector>

#ifdef _WIN32
#include <snk/platform/plt_process.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <random>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace {

std::vector<std::byte> bytes(std::initializer_list<int> values)
{
	std::vector<std::byte> out;
	for (const int value : values) out.push_back(static_cast<std::byte>(value));
	return out;
}

// One image of 4 bytes at offset 22.
const std::initializer_list<int> k_icon{ 0, 0, 1, 0, 1, 0, 16, 16, 0, 0, 1, 0, 32, 0, 4, 0, 0, 0, 22, 0, 0, 0, 9, 8, 7, 6 };

}

BOOST_AUTO_TEST_SUITE(EdtExeResourcesTests)

BOOST_AUTO_TEST_CASE(AVersionIsThreeOrFourNumbers)
{
	BOOST_CHECK((edt::parse_exe_version("1.2.3") == edt::exe_version{ 1, 2, 3, 0 }));
	BOOST_CHECK((edt::parse_exe_version("1.2.3.65535") == edt::exe_version{ 1, 2, 3, 65535 }));
	for (const char* bad : { "", "1", "1.2", "1.2.3.4.5", "1.2.x", "1.2.65536", "1.2.3 ", "-1.2.3", "1..3" }) {
		BOOST_CHECK_MESSAGE(!edt::parse_exe_version(bad), bad);
	}
}

BOOST_AUTO_TEST_CASE(AnIconBecomesAGroupAndItsImages)
{
	const auto icon = edt::parse_icon(bytes(k_icon));
	BOOST_REQUIRE(icon.has_value());
	BOOST_CHECK(icon->group == bytes({ 0, 0, 1, 0, 1, 0, 16, 16, 0, 0, 1, 0, 32, 0, 4, 0, 0, 0, 1, 0 }));
	BOOST_REQUIRE_EQUAL(icon->images.size(), 1u);
	BOOST_CHECK(icon->images[0] == bytes({ 9, 8, 7, 6 }));

	std::vector<std::byte> cut = bytes(k_icon);
	cut.pop_back();
	BOOST_CHECK(!edt::parse_icon(cut));
	BOOST_CHECK(!edt::parse_icon(bytes({ 0, 0, 2, 0, 1, 0 })));
}

#ifdef _WIN32
BOOST_AUTO_TEST_CASE(TheStampedResourcesAreReadBack)
{
	namespace fs = std::filesystem;
	const fs::path dir = fs::temp_directory_path() / std::format("snk_stamp_{:08x}", std::random_device{}());
	fs::create_directories(dir);
	const fs::path exe = dir / "stamped.exe";
	fs::copy_file(platform::current_executable(), exe);
	const std::vector<std::byte> ico = bytes(k_icon);
	std::ofstream(dir / "game.ico", std::ios::binary).write(reinterpret_cast<const char*>(ico.data()), ico.size());

	BOOST_REQUIRE_EQUAL(edt::stamp_executable(exe, dir / "game.ico", { 1, 2, 3, 4 }, u"stamped"), "");
	const HMODULE image = LoadLibraryExW(exe.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE);
	BOOST_REQUIRE(image != nullptr);
	const auto size_of = [image](int type) {
		const HRSRC found = FindResourceW(image, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(type));
		return found ? SizeofResource(image, found) : 0u;
	};
	BOOST_TEST(size_of(3) == 4u);
	BOOST_TEST(size_of(14) == 20u);
	BOOST_TEST(size_of(16) == edt::version_resource({ 1, 2, 3, 4 }, u"stamped").size());
	FreeLibrary(image);
	fs::remove_all(dir);
}
#endif

BOOST_AUTO_TEST_SUITE_END()
