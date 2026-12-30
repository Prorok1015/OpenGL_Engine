#include <boost/test/unit_test.hpp>
#include "game_run.h"
#include <string>

namespace {
	// Refused before it opens anything: a game migrates nothing.
	struct refused_run
	{
		std::string program = "game";
		std::string headless = "--headless";
		std::string refused = "--migrate";
		char* argv[3] = { program.data(), headless.data(), refused.data() };
		snk::game_host::detail::game_run game{ 3, argv, {}, {} };
	};
}

BOOST_AUTO_TEST_SUITE(GameHostRun)

// A page may ask for one more frame before it learns that the game is over (#2281).
BOOST_FIXTURE_TEST_CASE(AFrameAfterTheRunEndedKeepsItsExitCode, refused_run)
{
	BOOST_TEST(!game.start());
	BOOST_TEST(!game.step());
	BOOST_TEST(!game.step());
	BOOST_TEST(game.finish() == 2);
}

BOOST_AUTO_TEST_SUITE_END()
