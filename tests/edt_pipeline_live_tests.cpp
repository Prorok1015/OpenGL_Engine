#include <boost/test/unit_test.hpp>
#include "edt_pipeline_live.h"

#include <algorithm>
#include <string>
#include <vector>

namespace
{
	struct live_fixture
	{
		std::vector<std::string> log;
		bool building = false;
		std::optional<std::vector<std::byte>> content = std::vector<std::byte>{ std::byte{ 1 } };
		const res::tag file{ "res://own.pipeline.desc" };
		edt::pipeline_live_publisher publisher{ edt::pipeline_live_publisher::ports{
			.write = [this](const res::tag& copy, const std::vector<std::byte>&) { log.push_back("write " + copy.string()); return true; },
			.erase = [this](const res::tag& copy) { log.push_back("erase " + copy.string()); },
			.set_live = [this](const res::tag& of, const res::tag&) { log.push_back("set " + of.string()); },
			.clear_live = [this](const res::tag& of) { log.push_back("clear " + of.string()); },
			.building = [this](const res::tag&) { return building; },
		} };

		void follow(std::uint64_t generation, bool dirty = true)
		{
			publisher.follow(1, file, generation, dirty, [this] { return content; });
		}

		std::size_t count(std::string_view what) const
		{
			return static_cast<std::size_t>(std::ranges::count_if(log, [what](const std::string& line) { return line.starts_with(what); }));
		}
	};
}

BOOST_FIXTURE_TEST_SUITE(EdtPipelineLiveTests, live_fixture)

BOOST_AUTO_TEST_CASE(ADocumentThatWasOnlyOpened_HasNoCopy)
{
	follow(1, false);
	publisher.forget(1);
	BOOST_TEST(log.empty());
}

BOOST_AUTO_TEST_CASE(AnEditIsWrittenOnce_AndAnUndoAfterItToo)
{
	follow(2);
	follow(2);
	BOOST_TEST(count("write") == 1u);
	BOOST_TEST(count("set res://own.pipeline.desc") == 1u);
	// Back to the saved state: the copy stays, and equals the file.
	follow(3, false);
	BOOST_TEST(count("write") == 2u);
	BOOST_TEST(count("set") == 1u);
}

BOOST_AUTO_TEST_CASE(TheNextCopyWaitsForTheBuildOfTheLast)
{
	follow(1);
	building = true;
	follow(2);
	follow(3);
	BOOST_TEST(count("write") == 1u);
	building = false;
	follow(3);
	BOOST_TEST(count("write") == 2u);
}

BOOST_AUTO_TEST_CASE(AValueThatCannotBeSaved_LeavesTheLastCopy)
{
	follow(1);
	content.reset();
	follow(2);
	BOOST_TEST(count("write") == 1u);
	BOOST_TEST(count("clear") == 0u);
}

BOOST_AUTO_TEST_CASE(ClosingTheDocumentAndShuttingDown_ErasesTheCopy)
{
	follow(1);
	publisher.forget(1);
	BOOST_TEST(count("clear res://own.pipeline.desc") == 1u);
	BOOST_TEST(count("erase") == 1u);

	follow(1);
	publisher.clear();
	BOOST_TEST(count("erase") == 2u);
	std::size_t files = 0;
	publisher.for_each_file([&files](const res::tag&) { ++files; });
	BOOST_TEST(files == 0u);
}

BOOST_AUTO_TEST_SUITE_END()
