#include <boost/test/unit_test.hpp>
#include "game_host_module.h"
#include "test_temp_dir.hpp"
#include <filesystem>

// Which pack a packaged game runs from (US-71-A).
BOOST_AUTO_TEST_SUITE(GameHostPack)

BOOST_AUTO_TEST_CASE(ThePackHasTheNameOfTheExecutable)
{
	test_util::temp_dir dir("game_host_pack");
	const std::filesystem::path pack = dir.path() / "My.Game.pak";
	BOOST_TEST(snk::game_host::pack_beside(dir.path() / "My.Game").empty());
	dir.write("My.Game.pak", "");
	for (const char* name : { "My.Game", "My.Game.exe", "My.Game.EXE" }) {
		BOOST_TEST((snk::game_host::pack_beside(dir.path() / name) == pack), name);
	}
	BOOST_TEST(snk::game_host::pack_beside(dir.path() / "Other.exe").empty());
	BOOST_TEST(snk::game_host::pack_beside({}).empty());
}

BOOST_AUTO_TEST_SUITE_END()
