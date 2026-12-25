#include <boost/test/unit_test.hpp>
#include "game_host_module.h"
#include "test_temp_dir.hpp"
#include <snk/common/fs_paths.h>
#include <filesystem>
#include <string>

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

BOOST_AUTO_TEST_CASE(AGameWithoutItsPackNamesTheMissingFile_AndOptionsOnlyToWhoGaveOne)
{
	test_util::temp_dir dir("game_host_no_pack");
	const std::filesystem::path game = dir.path() / "My.Game.exe";

	const std::string to_player = snk::game_host::no_project_reason(game, false);
	BOOST_TEST(to_player.find(fs_paths::utf8_of(dir.path() / "My.Game.pak")) != std::string::npos, to_player);
	BOOST_TEST(to_player.find("--") == std::string::npos, to_player);

	const std::string headless = snk::game_host::no_project_reason(game, true);
	BOOST_TEST(headless.find("--headless needs --project") != std::string::npos, headless);
}

BOOST_AUTO_TEST_SUITE_END()
