#include <boost/test/unit_test.hpp>
#include <snk/common/logger/engine_log.h>
#include <snk/common/logger/engine_log_sinks.h>
#include "test_temp_dir.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>

// The log file is named late (#713): the process starts with none, and what it logged before is written when one is chosen.

namespace {

std::string read_file(const std::filesystem::path& file)
{
	std::ifstream in(file, std::ios::binary);
	std::ostringstream text;
	text << in.rdbuf();
	return text.str();
}

bool holds_within(const std::filesystem::path& file, const std::string& line, std::chrono::seconds limit)
{
	const auto deadline = std::chrono::steady_clock::now() + limit;
	while (read_file(file).find(line) == std::string::npos) {
		if (std::chrono::steady_clock::now() > deadline) return false;
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
	return true;
}

// The test process's logger is shared: the file is dropped again whatever the test did.
struct log_file_guard
{
	~log_file_guard() { engine::set_log_file(""); }
};

}

BOOST_AUTO_TEST_SUITE(EngineLogFileTests)

BOOST_AUTO_TEST_CASE(AFileChosenLate_GetsTheLinesLoggedBeforeIt_AndTheOnesAfter)
{
	engine::init_logger();
	test_util::temp_dir dir("engine_log_file_late");
	log_file_guard guard;
	const auto previous_capacity = engine::log_journal_capacity();
	engine::set_log_journal_capacity(1000);

	egLOG_WARN("test", "line before the file 713-a");
	const std::filesystem::path file = dir.path() / "logs" / "engine.log";
	engine::set_log_file(file.string());
	egLOG_WARN("test", "line after the file 713-b");
	engine::set_log_file("");

	const std::string text = read_file(file);
	BOOST_CHECK_MESSAGE(text.find("line before the file 713-a") != std::string::npos, text);
	BOOST_CHECK_MESSAGE(text.find("line after the file 713-b") != std::string::npos, text);
	engine::set_log_journal_capacity(previous_capacity);
}

BOOST_AUTO_TEST_CASE(AnEmptyPath_DropsTheFile_SoLaterLinesAreNotWrittenToIt)
{
	engine::init_logger();
	test_util::temp_dir dir("engine_log_file_dropped");
	log_file_guard guard;
	const std::filesystem::path file = dir.path() / "engine.log";

	engine::set_log_file(file.string());
	egLOG_WARN("test", "while the file is there 713-c");
	engine::set_log_file("");
	egLOG_WARN("test", "after the file is dropped 713-d");

	const std::string text = read_file(file);
	BOOST_CHECK_MESSAGE(text.find("while the file is there 713-c") != std::string::npos, text);
	BOOST_CHECK_MESSAGE(text.find("after the file is dropped 713-d") == std::string::npos, text);
}

BOOST_AUTO_TEST_CASE(TheSamePathChosenAgain_DoesNotRepeatTheLinesAlreadyInTheFile)
{
	engine::init_logger();
	test_util::temp_dir dir("engine_log_file_again");
	log_file_guard guard;
	const auto previous_capacity = engine::log_journal_capacity();
	engine::set_log_journal_capacity(1000);
	const std::filesystem::path file = dir.path() / "engine.log";

	egLOG_WARN("test", "once only 713-f");
	engine::set_log_file(file.string());
	engine::set_log_file(file.string());
	engine::set_log_file("");

	const std::string text = read_file(file);
	const auto first = text.find("once only 713-f");
	BOOST_CHECK_MESSAGE(first != std::string::npos, text);
	BOOST_CHECK_MESSAGE(text.find("once only 713-f", first + 1) == std::string::npos, text);
	engine::set_log_journal_capacity(previous_capacity);
}

BOOST_AUTO_TEST_CASE(TheLinesThatDoNotFit_AreCountedInOneLine)
{
	engine::init_logger();
	test_util::temp_dir dir("engine_log_file_counted");
	log_file_guard guard;
	const auto previous_capacity = engine::log_journal_capacity();
	engine::set_log_journal_capacity(2);

	for (int i = 0; i < 5; ++i) {
		egLOG_WARN("test", "numbered line {} 713-e", i);
	}
	const std::filesystem::path file = dir.path() / "engine.log";
	engine::set_log_file(file.string());
	engine::set_log_file("");

	const std::string text = read_file(file);
	BOOST_CHECK_MESSAGE(text.find("earlier log lines are not in this file") != std::string::npos, text);
	BOOST_CHECK_MESSAGE(text.find("numbered line 4 713-e") != std::string::npos, text);
	BOOST_CHECK_MESSAGE(text.find("numbered line 0 713-e") == std::string::npos, text);
	engine::set_log_journal_capacity(previous_capacity);
}

BOOST_AUTO_TEST_CASE(FlushLog_PutsAnInfoLineInTheFileAtOnce)
{
	engine::init_logger();
	test_util::temp_dir dir("engine_log_file_flush");
	log_file_guard guard;
	const std::filesystem::path file = dir.path() / "engine.log";
	engine::set_log_file(file.string());
	BOOST_TEST(engine::log_file_path() == file.string());

	egLOG_INFO("test", "flushed by hand 594-a");
	engine::flush_log();
	BOOST_TEST(read_file(file).find("flushed by hand 594-a") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AFlushInterval_WritesInfoLines_AlsoAfterTheLoggerWasMadeAgain)
{
	engine::init_logger();
	test_util::temp_dir dir("engine_log_file_interval");
	log_file_guard guard;
	const std::filesystem::path file = dir.path() / "engine.log";

	for (const char* line : { "by the clock 594-b", "by the clock again 594-c" }) {
		engine::set_log_file(file.string());
		engine::set_log_flush_interval(std::chrono::seconds(1));
		egLOG_INFO("test", "{}", line);
		BOOST_TEST(holds_within(file, line, std::chrono::seconds(10)), line);
		engine::set_log_flush_interval(std::chrono::seconds(0));
		engine::set_log_file("");
		engine::shutdown_logger();
		engine::init_logger();
	}
}

BOOST_AUTO_TEST_CASE(NoneAsTheConsole_MakesNoConsoleSink)
{
	engine::shutdown_logger();
	engine::init_logger(engine::console_target::none);
	BOOST_TEST(engine::console_sink_count(engine::console_target::stdout_) == 0u);
	BOOST_TEST(engine::console_sink_count(engine::console_target::stderr_) == 0u);
	engine::shutdown_logger();
	engine::init_logger(engine::console_target::stdout_);
}

BOOST_AUTO_TEST_SUITE_END()
