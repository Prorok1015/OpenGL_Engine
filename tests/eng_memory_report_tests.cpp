#include <boost/test/unit_test.hpp>
#include "test_manual_tasks.hpp"
#include <snk/application/app_metrics_command.h>
#include <snk/command/cmd_registry.h>
#include <snk/common/eng_frame_metrics.h>
#include <snk/common/eng_memory_report.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/logger/engine_log_sinks.h>
#include <snk/common/mem_allocator.h>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <algorithm>
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

// ds::memory_report and the memory sections of `metrics.get` (#1816) on a clock the test moves by hand.

namespace
{
	using namespace std::chrono_literals;
	namespace json = boost::json;

	struct memory_fixture
	{
		std::chrono::steady_clock::time_point now{ 1h };
		ds::frame_metrics metrics{ [this] { return now; } };
		int asked = 0;

		void run(int frames)
		{
			for (int i = 0; i < frames; ++i) {
				metrics.begin_frame();
				now += 100ms;
			}
		}

		ds::memory_registration add(std::string module, std::uint64_t bytes)
		{
			return metrics.memory().add(std::move(module), [this, bytes](ds::memory_rows& rows) {
				++asked;
				rows.cpu("things", bytes, 1);
			});
		}

		std::string modules() const
		{
			std::string out;
			if (const ds::memory_snapshot* memory = metrics.memory().snapshot()) {
				for (const ds::memory_row& row : memory->cpu) out += row.module + ";";
			}
			return out;
		}
	};
}

BOOST_FIXTURE_TEST_SUITE(MemoryReportTests, memory_fixture)

BOOST_AUTO_TEST_CASE(TheOwners_AreAskedOnceASecond_AndOnlyWhileSomebodyLooks)
{
	const auto held = add("a", 10);
	run(30);
	BOOST_TEST(asked == 0);
	BOOST_TEST((metrics.memory().snapshot() == nullptr));

	metrics.watch();
	run(1);
	BOOST_TEST(asked == 1);
	BOOST_REQUIRE(metrics.memory().snapshot());
	run(9);
	BOOST_TEST(asked == 1);
	run(1);
	BOOST_TEST(asked == 2);

	run(60);
	const int after_the_watch = asked;
	BOOST_TEST((metrics.memory().snapshot() == nullptr));
	run(30);
	BOOST_TEST(asked == after_the_watch);
}

BOOST_AUTO_TEST_CASE(AnOwnerThatWent_TakesItsRowsWithIt_AndOneThatCameBackHasThemOnce)
{
	const auto stays = add("stays", 1);
	auto reloaded = add("module", 2);
	metrics.watch();
	run(1);
	BOOST_TEST(modules() == "stays;module;");
	reloaded.reset();
	BOOST_TEST(!reloaded.active());
	run(10);
	BOOST_TEST(modules() == "stays;");
	reloaded = add("module", 3);
	run(10);
	BOOST_TEST(modules() == "stays;module;");
}

BOOST_AUTO_TEST_CASE(AnOwnerMayGo_WhileTheOwnersAreAsked)
{
	// The first drops itself and the one after it; what it captured stays until it returned.
	ds::memory_registration self;
	ds::memory_registration next;
	auto captured = std::make_shared<int>(7);
	const std::weak_ptr<int> alive = captured;
	self = metrics.memory().add("self", [&, captured](ds::memory_rows& rows) {
		self.reset();
		next.reset();
		rows.cpu("things", static_cast<std::uint64_t>(*captured), 1);
	});
	captured.reset();
	next = add("next", 1);
	const auto last = add("last", 1);
	metrics.watch();
	run(1);
	BOOST_TEST(modules() == "self;last;");
	BOOST_TEST(alive.expired());
	run(10);
	BOOST_TEST(modules() == "last;");
}

BOOST_AUTO_TEST_CASE(AnOwnerAddedWhileTheOwnersAreAsked_IsAskedTheNextTime)
{
	ds::memory_registration added;
	const auto adds = metrics.memory().add("adds", [&](ds::memory_rows& rows) {
		rows.cpu("things", 1, 1);
		if (!added.active()) added = add("added", 2);
	});
	metrics.watch();
	run(1);
	BOOST_TEST(modules() == "adds;");
	run(10);
	BOOST_TEST(modules() == "adds;added;");
}

BOOST_AUTO_TEST_CASE(TheReportMayGo_BeforeItsOwners)
{
	auto short_lived = std::make_unique<ds::frame_metrics>();
	auto registration = short_lived->memory().add("a", [](ds::memory_rows&) {});
	BOOST_TEST(registration.active());
	short_lived.reset();
	BOOST_TEST(!registration.active());
	ds::memory_registration moved = std::move(registration);
	moved.reset();
}

BOOST_AUTO_TEST_CASE(WhatNobodyAccountsFor_IsTheProcessWithoutTheRows)
{
	ds::memory_snapshot memory;
	memory.cpu.push_back({ .module = "a", .what = "x", .bytes = 30, .count = 1 });
	memory.cpu.push_back({ .module = "a", .what = "y", .bytes = std::nullopt, .count = 5 });
	BOOST_TEST(memory.accounted() == 30u);
	BOOST_TEST(!memory.unaccounted().has_value());
	memory.process = ds::process_memory{ .bytes = 100 };
	BOOST_TEST(memory.unaccounted().value() == 70u);
	memory.process->bytes = 20;
	BOOST_TEST(memory.unaccounted().value() == 0u);
}

BOOST_AUTO_TEST_CASE(TheCommand_AnswersTheMemory_AndSaysWhatItDoesNotKnow)
{
	const ds::task_system tasks{ test_util::manual_tasks() };
	cmd::command_registry commands;
	const cmd::registration registered = app::register_metrics_command(commands, metrics, tasks, nullptr);
	const auto owner = metrics.memory().add("scene", [](ds::memory_rows& rows) {
		rows.cpu("components", 400, 3);
		rows.cpu("components of the game", std::nullopt, 2);
		rows.video("geometry", 64, 1);
		rows.textures({ .bytes = 10, .budget = 20, .unloaded = 1 });
	});
	std::optional<ds::process_memory> process;
	metrics.memory().set_process_probe([&process] { return process; });
	const auto get = [&] {
		cmd::result result = commands.invoke("metrics.get", json::parse(R"({"sections":["memory","video_memory"]})"), cmd::origin::test());
		BOOST_REQUIRE_MESSAGE(result.ok, result.error);
		return std::move(result.value.as_object());
	};

	const json::object first = get();
	BOOST_TEST(first.at("memory_state").as_string() == "measuring");
	BOOST_TEST(!first.contains("memory"));

	run(1);
	const json::object unknown = get();
	BOOST_TEST(unknown.at("memory_state").as_string() == "ready");
	BOOST_TEST(unknown.at("memory").at("process_bytes").is_null());
	BOOST_TEST(unknown.at("memory").at("unaccounted_bytes").is_null());
	const json::array& rows = unknown.at("memory").at("rows").as_array();
	BOOST_REQUIRE_EQUAL(rows.size(), 2u);
	BOOST_TEST(rows[0].at("bytes").to_number<int>() == 400);
	BOOST_TEST(rows[1].at("bytes").is_null());
	BOOST_TEST(rows[1].at("count").to_number<int>() == 2);
	BOOST_TEST(unknown.at("video_memory").at("texture_budget_bytes").to_number<int>() == 20);
	BOOST_REQUIRE_EQUAL(unknown.at("video_memory").at("rows").as_array().size(), 1u);

	process = ds::process_memory{ .bytes = 1000, .kind = ds::process_memory_kind::resident };
	run(10);
	const json::object known = get();
	BOOST_TEST(known.at("memory").at("process_bytes").to_number<int>() == 1000);
	BOOST_TEST(known.at("memory").at("process_kind").as_string() == "resident");
	BOOST_TEST(known.at("memory").at("unaccounted_bytes").to_number<int>() == 600);
}

BOOST_AUTO_TEST_CASE(TheFrameAllocatorOfAThread_IsHeldWhileTheThreadLives)
{
	(void)ds::frame_allocator();
	const ds::frame_allocator_buffers before = ds::frame_allocator_held();
	BOOST_TEST(before.threads >= 1u);
	ds::frame_allocator_buffers inside;
	std::size_t capacity = 0;
	std::thread([&] {
		(void)ds::frame_allocator();
		capacity = ds::frame_allocator_usage().capacity;
		inside = ds::frame_allocator_held();
	}).join();
	BOOST_TEST(inside.threads == before.threads + 1);
	BOOST_TEST(inside.bytes == before.bytes + capacity);
	BOOST_TEST(ds::frame_allocator_held().threads == before.threads);
	BOOST_TEST(ds::frame_allocator_held().bytes == before.bytes);
}

BOOST_AUTO_TEST_CASE(TheJournal_CountsWhatItKeeps)
{
	struct journal_guard
	{
		std::size_t capacity = engine::log_journal_capacity();
		std::optional<engine::log_level> level = engine::log_journal_min_level();
		~journal_guard()
		{
			engine::set_log_journal_capacity(capacity);
			engine::set_log_journal_min_level(level);
		}
	} const guard;
	engine::set_log_journal_min_level(engine::log_level::trace);
	engine::set_log_journal_capacity(0);
	BOOST_TEST(engine::log_journal_held().bytes == 0u);
	engine::set_log_journal_capacity(2);
	const std::string text(100, 'x');
	const std::uint64_t one = sizeof(engine::log_entry) + 3 + text.size();
	for (std::uint64_t i = 1; i <= 4; ++i) {
		engine::log_message("mem", engine::log_level::info, text);
		BOOST_TEST(engine::log_journal_held().entries == std::min<std::uint64_t>(i, 2));
		BOOST_TEST(engine::log_journal_held().bytes == one * std::min<std::uint64_t>(i, 2));
	}
	engine::set_log_journal_capacity(1);
	BOOST_TEST(engine::log_journal_held().bytes == one);
}

BOOST_AUTO_TEST_SUITE_END()
