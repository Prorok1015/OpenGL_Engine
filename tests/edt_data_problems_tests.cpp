#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include "edt_data_problems.h"
#include <snk/desc/desc_describe.h>
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_system.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/resource/resolvers/res_control_block.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// #2256: a number outside its field's range is a warning of the load, and the load warnings of documents only the game
// reads are the rows of the source "data".

namespace data_test {

	struct entry
	{
		int price = 0;
		float weight = 1.0f;
	};
	BOOST_DESCRIBE_STRUCT(entry, (), (price, weight))

	class catalog : public desc::schema_desc<catalog>
	{
	public:
		static constexpr std::string_view __type = "data_test.catalog";
		using base_type = desc::desc_base;

		int money = 10;
		float chance = 0.5f;
		std::vector<entry> items;

		BOOST_DESCRIBE_CLASS(catalog, (), (money, chance, items), (), ())
	};

	class shop : public desc::schema_desc<shop>
	{
	public:
		static constexpr std::string_view __type = "data_test.shop";

		res::res_handle<catalog> stock;

		BOOST_DESCRIBE_CLASS(shop, (), (stock), (), ())
	};
}

template<> inline constexpr auto desc::field_attrs<data_test::entry> = desc::attrs(
	desc::f("price").range(0, 100),
	desc::f("weight").range(0.1, 2));

template<> inline constexpr auto desc::field_attrs<data_test::catalog> = desc::attrs(
	desc::f("money").range(0, 1000),
	desc::f("chance").range(0.1, 0.9),
	desc::f("items").ref("data_test.entry"));

namespace {

struct data_fixture : test_util::null_engine_fixture
{
	data_fixture() : null_engine_fixture(false)
	{
		auto& descs = storage.require<desc::desc_system>();
		BOOST_REQUIRE(descs.register_schema(desc::schema_generator<data_test::entry>::make("data_test.entry", 1, desc::schema_kind::structure)));
		BOOST_REQUIRE(descs.register_document<data_test::catalog>("data_test.catalog"));
		BOOST_REQUIRE(descs.register_document<data_test::shop>("data_test.shop"));
	}

	res::resource_system& resources() { return storage.require<res::resource_system>(); }

	res::tag file(std::string_view name, std::string_view body)
	{
		const res::tag tag{ "memory://data_problems/" + std::string(name) };
		const std::string text = R"({"__type":"data_test.catalog",)" + std::string(body) + "}";
		BOOST_REQUIRE(resources().store(tag, test_util::to_bytes(text)));
		listed.push_back(tag);
		return tag;
	}

	void follow(std::uint64_t revision = 1, std::uint64_t code = 1)
	{
		publisher.follow(problems, revision, code, [this] { return listed; },
			[this](const res::tag& tag) { return stamps[std::string(tag.view())] + "x"; },
			[this](const res::tag& tag, bool) {
				++loads;
				return resources().require<desc::desc_base>(tag);
			},
			{ .descs = &storage.require<desc::desc_system>(), .tasks = check_tasks, .paused = paused });
	}

	void follow_to_the_end(std::uint64_t revision = 1, std::uint64_t code = 1)
	{
		follow(revision, code);
		for (int i = 0; i < 200 && publisher.reading(); ++i) {
			test_util::pump(tasks);
			follow(revision, code);
		}
		BOOST_REQUIRE(!publisher.reading());
	}

	std::vector<edt::problem> rows() const
	{
		std::vector<edt::problem> out;
		for (const auto& item : problems.list()) {
			if (item.source == edt::data_problem_publisher::source) out.push_back(item.item);
		}
		return out;
	}

	std::vector<std::string> pointers() const
	{
		std::vector<std::string> out;
		for (const edt::problem& row : rows()) out.push_back(row.notes.empty() ? std::string{} : row.notes.front());
		std::ranges::sort(out);
		return out;
	}

	edt::editor_events events;
	edt::problem_list problems{ &events };
	edt::data_problem_publisher publisher;
	std::vector<res::tag> listed;
	std::map<std::string, std::string> stamps;
	int loads = 0;
	bool paused = false;
	ds::task_system* check_tasks = &tasks;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtDataProblems, data_fixture)

BOOST_AUTO_TEST_CASE(ANumberOutsideItsRange_IsAWarningAtItsPointer_AndIsKept)
{
	const res::tag tag = file("out.desc", R"("money":5000,"chance":0.1,"items":[{"price":1},{"price":101,"weight":0.1}])");

	follow_to_the_end();

	const std::vector<std::string> expected{ "/items/1/price", "/money" };
	BOOST_TEST(pointers() == expected, boost::test_tools::per_element());
	for (const edt::problem& row : rows()) {
		BOOST_TEST((row.severity == edt::problem_severity::warning));
		BOOST_TEST(row.file == tag.view());
	}
	const auto document = resources().require_sync<data_test::catalog>(tag).get_sync();
	BOOST_REQUIRE(document);
	BOOST_TEST(document->money == 5000);
}

BOOST_AUTO_TEST_CASE(ALongListOutsideItsRange_IsCutWithACount)
{
	std::string items = R"("items":[{"price":-1})";
	for (int i = 1; i < 50; ++i) items += R"(,{"price":-1})";
	file("long.desc", items + "]");

	follow_to_the_end();

	BOOST_REQUIRE(rows().size() == 21u);
	BOOST_TEST(std::ranges::count_if(rows(), [](const edt::problem& row) { return row.message.find("and 30 more") != std::string::npos; }) == 1);
}

BOOST_AUTO_TEST_CASE(TheRowsGoWithTheCodeThatReadThem)
{
	file("out.desc", R"("money":-1)");
	follow_to_the_end();
	BOOST_TEST(rows().size() == 1u);

	listed.clear();
	follow_to_the_end(1, 2);

	BOOST_TEST(rows().empty());
}

BOOST_AUTO_TEST_CASE(ManyDocuments_AreReadAFewAtATime_AndClearStopsThem)
{
	for (int i = 0; i < 20; ++i) file(std::to_string(i) + ".desc", R"("money":-1)");

	follow();

	BOOST_TEST(loads == static_cast<int>(edt::data_problem_publisher::k_max_at_once));
	publisher.clear(problems);
	test_util::pump(tasks);
	BOOST_TEST(!publisher.reading());
	BOOST_TEST(rows().empty());
}

BOOST_AUTO_TEST_CASE(AnUnchangedDocument_IsNotReadAgain)
{
	file("same.desc", R"("money":1)");
	follow_to_the_end(1);

	follow_to_the_end(2);

	BOOST_TEST(loads == 1);
}

BOOST_AUTO_TEST_CASE(TheCheckOfTheType_GivesRowsAtItsPointers)
{
	storage.require<desc::desc_system>().register_validator<data_test::catalog>([](const data_test::catalog& catalog, desc::validation_report& report) {
		if (catalog.money == 1) report.error("/money", "one coin buys nothing");
	});
	file("poor.desc", R"("money":1)");
	file("rich.desc", R"("money":2)");

	follow_to_the_end();

	BOOST_REQUIRE(rows().size() == 1u);
	BOOST_TEST((rows().front().severity == edt::problem_severity::error));
	BOOST_TEST(rows().front().message == "one coin buys nothing");
	BOOST_TEST(pointers().front() == "/money");
}

BOOST_AUTO_TEST_CASE(ACheckThatThrows_IsARowNamingTheType)
{
	storage.require<desc::desc_system>().register_validator<data_test::catalog>([](const data_test::catalog&, desc::validation_report&) {
		throw std::out_of_range("no item 7");
	});
	file("broken.desc", R"("money":1)");

	follow_to_the_end();

	BOOST_REQUIRE(rows().size() == 1u);
	BOOST_TEST(rows().front().message.find("data_test.catalog") != std::string::npos);
	BOOST_TEST(rows().front().message.find("no item 7") != std::string::npos);
}

// Runs under TSan at night: the check reads on a pool thread while the file of its document changes on the main one.
BOOST_AUTO_TEST_CASE(ADocumentChangedDuringItsCheck_IsSaidSlow_AndCheckedAgain)
{
	ds::task_system pool;
	check_tasks = &pool;
	publisher.slow_after = std::chrono::milliseconds(0);
	std::atomic<bool> entered = false;
	std::atomic<bool> release = false;
	storage.require<desc::desc_system>().register_validator<data_test::catalog>([&](const data_test::catalog& catalog, desc::validation_report& report) {
		entered = true;
		while (!release) std::this_thread::yield();
		if (catalog.money == 1) report.error("/money", "one coin buys nothing");
	});
	const res::tag tag = file("edited.desc", R"("money":1)");
	while (!entered) {
		follow();
		test_util::pump(tasks);
	}
	follow();
	BOOST_REQUIRE(rows().size() == 1u);
	BOOST_TEST(rows().front().message.find("has been running for") != std::string::npos);

	BOOST_REQUIRE(resources().store(tag, test_util::to_bytes(R"({"__type":"data_test.catalog","money":2})")));
	resources().signal_changed(tag);
	test_util::pump(tasks);
	stamps[std::string(tag.view())] = "changed";
	follow(2);
	release = true;
	for (int i = 0; i < 100000 && (publisher.reading() || !rows().empty()); ++i) {
		test_util::pump(tasks);
		follow(2);
		std::this_thread::yield();
	}

	BOOST_TEST(rows().empty());
	BOOST_TEST(loads == 2);
	publisher.drop_loads();
}

BOOST_AUTO_TEST_CASE(TheCheckWaitsForWhatTheDocumentRefersTo_AlsoWhileAnAdapterProcessesIt)
{
	int checks_run = 0;
	storage.require<desc::desc_system>().register_validator<data_test::shop>([&](const data_test::shop& shop, desc::validation_report& report) {
		++checks_run;
		if (!shop.stock.get()) report.error("/stock", "no stock");
	});
	const res::tag goods{ "memory://data_problems/goods.desc" };
	BOOST_REQUIRE(resources().store(goods, test_util::to_bytes(R"({"__type":"data_test.catalog"})")));
	const auto held = resources().require_sync<data_test::catalog>(goods);
	held.get_control_block()->status = core::res::res_status::processing;
	const res::tag shop{ "memory://data_problems/shop.desc" };
	BOOST_REQUIRE(resources().store(shop, test_util::to_bytes(R"({"__type":"data_test.shop","stock":"memory://data_problems/goods.desc"})")));
	listed.push_back(shop);

	for (int i = 0; i < 20; ++i) {
		follow();
		test_util::pump(tasks);
	}
	BOOST_TEST(checks_run == 0);

	held.get_control_block()->status = core::res::res_status::ready;
	follow_to_the_end();

	BOOST_TEST(checks_run == 1);
	BOOST_TEST(rows().empty());
}

BOOST_AUTO_TEST_CASE(NothingIsReadWhilePaused_AndItIsReadAfter)
{
	file("late.desc", R"("money":-1)");
	follow();
	BOOST_TEST(loads == 1);

	paused = true;
	follow();
	test_util::pump(tasks);
	follow();
	BOOST_TEST(loads == 1);
	BOOST_TEST(rows().empty());

	paused = false;
	follow_to_the_end();

	BOOST_TEST(loads == 2);
	BOOST_TEST(rows().size() == 1u);
}

BOOST_AUTO_TEST_CASE(DroppingTheLoadsWaitsForTheRunningCheck_AndADeletedDocumentLeavesNoRow)
{
	ds::task_system pool;
	check_tasks = &pool;
	std::atomic<bool> entered = false;
	std::atomic<bool> release = false;
	std::atomic<bool> finished = false;
	storage.require<desc::desc_system>().register_validator<data_test::catalog>([&](const data_test::catalog&, desc::validation_report& report) {
		entered = true;
		while (!release) std::this_thread::yield();
		report.error("", "checked");
		finished = true;
	});
	file("gone.desc", R"("money":1)");
	while (!entered) {
		follow();
		test_util::pump(tasks);
	}
	listed.clear();
	follow(2);

	std::thread releaser([&] {
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
		release = true;
	});
	publisher.drop_loads();
	BOOST_TEST(finished.load());
	releaser.join();
	follow(3);

	BOOST_TEST(rows().empty());
}

BOOST_AUTO_TEST_CASE(ACheckOfATypeThatIsNoDocument_IsRefused)
{
	BOOST_TEST(!storage.require<desc::desc_system>().add_validator("data_test.entry", [](const desc::desc_base&, desc::validation_report&) {}));
}

BOOST_AUTO_TEST_SUITE_END()
