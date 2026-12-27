#include <boost/test/unit_test.hpp>
#include "test_temp_dir.hpp"
#include "edt_decoder_copy.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// #1054: the decoder and exactly the DLLs it loads from its own folder, copied once per set of files for its AppContainer.

namespace fs = std::filesystem;

namespace {

std::string read_text(const fs::path& file)
{
	std::ifstream in(file, std::ios::binary);
	return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

struct copy_fixture
{
	copy_fixture()
	{
		decoder = dir.write("build/snk_model_decoder.exe", "the decoder");
		dir.write("build/snk_model_decoder.deps", "snk_engine.dll\r\nboost_json.dll\n\n");
		dir.write("build/snk_engine.dll", "the engine");
		dir.write("build/boost_json.dll", "json");
		dir.write("build/vcruntime140.dll", "the runtime");
		dir.write("build/editor.exe", "not the decoder's");
		dir.write("build/game.dll", "not listed");
	}

	test_util::temp_dir dir{ "decoder_copy" };
	fs::path decoder;
	const fs::path base = dir.path() / "copies";

	// The half made and the half removed count too.
	std::size_t folders_of_copies() const
	{
		std::size_t folders = 0;
		for (const fs::directory_entry& entry : fs::directory_iterator(base / "snk_model_decoder")) folders += entry.is_directory() ? 1 : 0;
		return folders;
	}
};

}

BOOST_FIXTURE_TEST_SUITE(EdtDecoderCopyTests, copy_fixture)

BOOST_AUTO_TEST_CASE(TheCopyHoldsTheDecoder_TheListedDlls_AndTheRuntime_AndNothingElse)
{
	std::string error;
	const auto copy = edt::make_decoder_copy(decoder, base, error);
	BOOST_REQUIRE_MESSAGE(copy.has_value(), error);
	BOOST_CHECK(copy->program == copy->folder / "snk_model_decoder.exe");
	BOOST_CHECK(copy->folder.parent_path() == base / "snk_model_decoder");
	BOOST_CHECK_EQUAL(read_text(copy->program), "the decoder");
	BOOST_CHECK_EQUAL(read_text(copy->folder / "snk_engine.dll"), "the engine");
	BOOST_CHECK_EQUAL(read_text(copy->folder / "boost_json.dll"), "json");
	BOOST_CHECK_EQUAL(read_text(copy->folder / "vcruntime140.dll"), "the runtime");
	BOOST_CHECK(!fs::exists(copy->folder / "editor.exe"));
	BOOST_CHECK(!fs::exists(copy->folder / "game.dll"));
	BOOST_CHECK(!fs::exists(copy->folder / "snk_model_decoder.deps"));
}

BOOST_AUTO_TEST_CASE(TheSameSet_IsCopiedOnce_AnotherSetGetsAnotherFolder_AndTheOldOneGoes)
{
	std::string error;
	auto first = edt::make_decoder_copy(decoder, base, error);
	BOOST_REQUIRE_MESSAGE(first.has_value(), error);
	auto again = edt::make_decoder_copy(decoder, base, error);
	BOOST_REQUIRE_MESSAGE(again.has_value(), error);
	BOOST_CHECK(again->folder == first->folder);
	const fs::path old_folder = first->folder;
	first.reset();
	again.reset();

	// Another engine with the same decoder is another set: no old DLL stays beside the new decoder.
	dir.write("build/snk_engine.dll", "the next engine");
	const auto next = edt::make_decoder_copy(decoder, base, error);
	BOOST_REQUIRE_MESSAGE(next.has_value(), error);
	BOOST_CHECK(next->folder != old_folder);
	BOOST_CHECK_EQUAL(read_text(next->folder / "snk_engine.dll"), "the next engine");
	BOOST_CHECK_EQUAL(folders_of_copies(), 1u);
	BOOST_CHECK(!fs::exists(old_folder.string() + ".0.lock"));
}

// #2114: two editors of two builds are open; one of the first build is opened twice.
BOOST_AUTO_TEST_CASE(ACopyAnEditorHolds_IsNotRemovedByAnotherBuild_UntilItsLastHolderGoes)
{
	std::string error;
	auto first = edt::make_decoder_copy(decoder, base, error);
	auto first_again = edt::make_decoder_copy(decoder, base, error);
	BOOST_REQUIRE_MESSAGE(first && first_again, error);
	const fs::path old_folder = first->folder;
	dir.write("build/snk_engine.dll", "the next engine");

	auto next = edt::make_decoder_copy(decoder, base, error);
	BOOST_REQUIRE_MESSAGE(next.has_value(), error);
	BOOST_CHECK(first->is_there());
	first.reset();
	next.reset();
	next = edt::make_decoder_copy(decoder, base, error);
	BOOST_REQUIRE_MESSAGE(next.has_value(), error);
	BOOST_CHECK(first_again->is_there());
	BOOST_CHECK_EQUAL(folders_of_copies(), 2u);

	first_again.reset();
	next = edt::make_decoder_copy(decoder, base, error);
	BOOST_REQUIRE_MESSAGE(next.has_value(), error);
	BOOST_CHECK(!fs::exists(old_folder));
	BOOST_CHECK(next->is_there());
}

BOOST_AUTO_TEST_CASE(EditorsThatMakeTheSameCopyAtOnce_AllGetItWhole)
{
	std::vector<std::optional<edt::decoder_copy>> copies(6);
	std::vector<std::string> errors(copies.size());
	{
		std::vector<std::jthread> editors;
		for (std::size_t i = 0; i < copies.size(); ++i) editors.emplace_back([&, i] { copies[i] = edt::make_decoder_copy(decoder, base, errors[i]); });
	}
	for (std::size_t i = 0; i < copies.size(); ++i) {
		BOOST_REQUIRE_MESSAGE(copies[i].has_value(), errors[i]);
		BOOST_CHECK(copies[i]->is_there());
		BOOST_CHECK(copies[i]->in_use != nullptr);
	}
	BOOST_CHECK_EQUAL(folders_of_copies(), 1u);
	for (const fs::directory_entry& entry : fs::directory_iterator(base / "snk_model_decoder")) {
		BOOST_CHECK_MESSAGE(!entry.path().filename().string().starts_with("new."), entry.path());
	}
}

BOOST_AUTO_TEST_CASE(OnlyWhatTheEditorMade_IsRemoved_WithTheLockFilesLeftBehind)
{
	const fs::path copies = base / "snk_model_decoder";
	const std::string old_key(64, 'a');
	const std::string lone_key(64, 'b');
	dir.write("copies/snk_model_decoder/" + old_key + "/snk_model_decoder.exe", "old");
	dir.write("copies/snk_model_decoder/new.0123/snk_model_decoder.exe", "half");
	dir.write("copies/snk_model_decoder/gone.0123/snk_model_decoder.exe", "half");
	dir.write("copies/snk_model_decoder/notes/mine.txt", "a person's");
	dir.write("copies/snk_model_decoder/mine.lock", "a person's");
	dir.write("copies/snk_model_decoder/" + old_key + ".0.lock", "");
	dir.write("copies/snk_model_decoder/" + lone_key + ".3.lock", "");
	std::string error;
	const auto copy = edt::make_decoder_copy(decoder, base, error);
	BOOST_REQUIRE_MESSAGE(copy.has_value(), error);

	BOOST_CHECK_EQUAL(folders_of_copies(), 2u);
	BOOST_CHECK(fs::exists(copies / "notes" / "mine.txt"));
	BOOST_CHECK(fs::exists(copies / "mine.lock"));
	BOOST_CHECK(!fs::exists(copies / (old_key + ".0.lock")));
	BOOST_CHECK(!fs::exists(copies / (lone_key + ".3.lock")));
}

BOOST_AUTO_TEST_CASE(AnImportThatEnds_DoesNotWaitForAnotherEditorsCopying)
{
	const platform::lock_attempt other = platform::file_lock::acquire(base / "snk_model_decoder", ".lock");
	BOOST_REQUIRE_MESSAGE(other.lock.has_value(), other.error);
	const auto started = std::chrono::steady_clock::now();
	edt::copy_wait wait;
	wait.deadline = started + std::chrono::milliseconds(200);
	std::string error;
	edt::copy_failure failure = edt::copy_failure::system;
	BOOST_CHECK(!edt::make_decoder_copy(decoder, base, error, &failure, wait).has_value());
	BOOST_CHECK(failure == edt::copy_failure::stopped);
	BOOST_CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(5));

	std::stop_source stop;
	stop.request_stop();
	BOOST_CHECK(!edt::make_decoder_copy(decoder, base, error, &failure, { stop.get_token() }).has_value());
	BOOST_CHECK(failure == edt::copy_failure::stopped);
}

BOOST_AUTO_TEST_CASE(ACopyWithAFileGoneOrCut_IsNotThere)
{
	std::string error;
	const auto copy = edt::make_decoder_copy(decoder, base, error);
	BOOST_REQUIRE_MESSAGE(copy.has_value(), error);
	BOOST_CHECK(copy->is_there());
	fs::resize_file(copy->folder / "snk_engine.dll", 3);
	BOOST_CHECK(!copy->is_there());
	fs::remove(copy->folder / "snk_engine.dll");
	BOOST_CHECK(!copy->is_there());
}

BOOST_AUTO_TEST_CASE(AChangedFileInTheCopy_IsReplaced)
{
	std::string error;
	const auto copy = edt::make_decoder_copy(decoder, base, error);
	BOOST_REQUIRE_MESSAGE(copy.has_value(), error);
	{
		std::ofstream tampered(copy->folder / "snk_engine.dll", std::ios::binary | std::ios::trunc);
		tampered << "planted";
	}
	const auto again = edt::make_decoder_copy(decoder, base, error);
	BOOST_REQUIRE_MESSAGE(again.has_value(), error);
	BOOST_CHECK_EQUAL(read_text(again->folder / "snk_engine.dll"), "the engine");
}

BOOST_AUTO_TEST_CASE(AListThatLeavesTheFolder_OrNamesAMissingFile_MakesNoCopy)
{
	std::string error;
	dir.write("build/snk_model_decoder.deps", "../outside.dll\n");
	BOOST_CHECK(!edt::make_decoder_copy(decoder, base, error).has_value());
	BOOST_CHECK_MESSAGE(error.find("outside.dll") != std::string::npos, error);

	error.clear();
	dir.write("build/snk_model_decoder.deps", "missing.dll\n");
	BOOST_CHECK(!edt::make_decoder_copy(decoder, base, error).has_value());
	BOOST_CHECK_MESSAGE(error.find("missing.dll") != std::string::npos, error);

	error.clear();
	fs::remove(dir.path() / "build" / "snk_model_decoder.deps");
	BOOST_CHECK(!edt::make_decoder_copy(decoder, base, error).has_value());
	BOOST_CHECK_MESSAGE(error.find(".deps") != std::string::npos, error);

	error.clear();
	BOOST_CHECK(!edt::make_decoder_copy(decoder, fs::path{}, error).has_value());
	BOOST_CHECK(!error.empty());
}

BOOST_AUTO_TEST_CASE(OnlyTheExitCodesOfALoaderThatFailed_SayTheDecoderCouldNotLoad)
{
	BOOST_CHECK(edt::is_loader_failure(static_cast<int>(0xC0000135u)));
	BOOST_CHECK(edt::is_loader_failure(static_cast<int>(0xC0000022u)));
	BOOST_CHECK(!edt::is_loader_failure(0));
	BOOST_CHECK(!edt::is_loader_failure(4));
	BOOST_CHECK(!edt::is_loader_failure(-1));
}

#if defined(_WIN32)
// The decoder this build made, with its runtime: the log line of make_decoder_copy is the measurement of #1158.
BOOST_AUTO_TEST_CASE(TheCopyOfTheBuiltDecoder_IsMade)
{
#if defined(SNK_MODEL_DECODER_PATH)
	std::string error;
	const auto copy = edt::make_decoder_copy(SNK_MODEL_DECODER_PATH, dir.path() / "built", error);
	BOOST_REQUIRE_MESSAGE(copy.has_value(), error);
	BOOST_CHECK(fs::is_regular_file(copy->program));
#else
	BOOST_TEST_MESSAGE("skipped: this build has no model decoder (SNK_MODEL_DECODER_PATH)");
#endif
}
#endif

BOOST_AUTO_TEST_SUITE_END()
