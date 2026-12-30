#include <boost/test/unit_test.hpp>
#include <snk/resource/res_folder_keeper.h>
#include <chrono>
#include <optional>
#include <string>

namespace {
	struct keeper_fixture
	{
		int copies = 0;
		res::folder_keeper keeper{ [this] { ++copies; } };

		bool pending(std::uint64_t copy) const { return !keeper.answer(copy); }
		bool kept(std::uint64_t copy) const { return keeper.answer(copy) == std::optional<std::string>{ "" }; }
	};
}

// res::folder_keeper (#2281): when the player's files are copied to the browser's storage, and what is said of a save.
BOOST_FIXTURE_TEST_SUITE(ResFolderKeeper, keeper_fixture)

BOOST_AUTO_TEST_CASE(ASaveIsKeptOnlyWhenItsCopyEnded)
{
	const auto save = keeper.request();
	BOOST_TEST(copies == 1);
	BOOST_TEST(keeper.busy());
	BOOST_TEST(pending(save));
	keeper.finished("");
	BOOST_TEST(kept(save));
	BOOST_TEST(!keeper.busy());
}

BOOST_AUTO_TEST_CASE(WhatIsWrittenDuringACopyGoesWithOneMore)
{
	const auto first = keeper.request();
	const auto second = keeper.request();
	const auto third = keeper.request();
	BOOST_TEST(copies == 1);
	keeper.finished("");
	BOOST_TEST(copies == 2);
	BOOST_TEST(kept(first));
	BOOST_TEST(pending(second));
	BOOST_TEST(pending(third));
	keeper.finished("");
	BOOST_TEST(copies == 2);
	BOOST_TEST(kept(second));
	BOOST_TEST(kept(third));
}

BOOST_AUTO_TEST_CASE(AnOldSaveStaysKeptWhateverComesLater)
{
	const auto old = keeper.request();
	keeper.finished("");
	keeper.request();
	BOOST_TEST(kept(old));
	keeper.finished("");
	BOOST_TEST(kept(old));
	keeper.request();
	keeper.finished("no room left");
	BOOST_TEST(kept(old));
}

BOOST_AUTO_TEST_CASE(AFailedCopySaysWhyAndALaterOneMakesUpForIt)
{
	const auto save = keeper.request();
	keeper.finished("no room left");
	BOOST_TEST(keeper.answer(save).value_or("pending") == "no room left");
	const auto next = keeper.request();
	BOOST_TEST(pending(save));
	keeper.finished("");
	BOOST_TEST(kept(save));
	BOOST_TEST(kept(next));
}

BOOST_AUTO_TEST_CASE(AFailureWithAnotherCopyWaitingIsNotTheAnswerYet)
{
	const auto first = keeper.request();
	keeper.request();
	keeper.finished("stopped");
	BOOST_TEST(copies == 2);
	BOOST_TEST(pending(first));
	keeper.finished("");
	BOOST_TEST(kept(first));
}

BOOST_AUTO_TEST_CASE(AFailedCopyIsMadeAgainLaterAndLater)
{
	using namespace std::chrono_literals;
	std::chrono::steady_clock::time_point now{};
	const auto after = [&](std::chrono::seconds time) {
		now += time;
		keeper.retry(now);
	};
	const auto save = keeper.request();
	int expected = 1;
	for (const std::chrono::seconds wait : { 1s, 5s, 30s, 30s }) {
		keeper.finished("no room left");
		after(0s);
		after(wait - 1s);
		BOOST_TEST(copies == expected);
		after(1s);
		BOOST_TEST(copies == ++expected);
	}
	keeper.finished("");
	BOOST_TEST(kept(save));
	after(100s);
	after(100s);
	BOOST_TEST(copies == expected);
}

BOOST_AUTO_TEST_CASE(ANewSaveDoesNotWaitForTheRetry)
{
	keeper.request();
	keeper.finished("no room left");
	keeper.retry({});
	keeper.request();
	BOOST_TEST(copies == 2);
}

BOOST_AUTO_TEST_CASE(ACopyThatEndsAtOnce)
{
	res::folder_keeper* self = nullptr;
	res::folder_keeper at_once{ [&self] { self->finished(""); } };
	self = &at_once;
	const auto save = at_once.request();
	BOOST_TEST(at_once.answer(save).value_or("pending").empty());
	BOOST_TEST(!at_once.busy());
}

BOOST_AUTO_TEST_SUITE_END()
