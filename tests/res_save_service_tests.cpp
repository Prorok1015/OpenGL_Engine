#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/resource/res_mount_table.h>
#include <snk/resource/res_save_envelope.h>
#include <snk/resource/res_save_service.h>
#include <snk/resource/res_system.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <iterator>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

BOOST_TEST_DONT_PRINT_LOG_VALUE(res::save_status)
BOOST_TEST_DONT_PRINT_LOG_VALUE(res::load_status)
BOOST_TEST_DONT_PRINT_LOG_VALUE(res::envelope_status)
BOOST_TEST_DONT_PRINT_LOG_VALUE(ds::task_status)

// The save service (#1487, EPIC-66): a slot written transactionally under user://saves/, the previous bytes kept as
// <slot>.bak, the answer a value.
namespace {

namespace fs = std::filesystem;

std::vector<std::byte> bytes_of(std::string_view text)
{
	const auto* first = reinterpret_cast<const std::byte*>(text.data());
	return { first, first + text.size() };
}

std::string read_file(const fs::path& path)
{
	std::ifstream in(path, std::ios::binary);
	return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

std::vector<std::string> names_in(const fs::path& folder)
{
	std::vector<std::string> names;
	std::error_code ec;
	for (const auto& entry : fs::directory_iterator(folder, ec)) names.push_back(entry.path().filename().string());
	std::sort(names.begin(), names.end());
	return names;
}

using names = std::vector<std::string>;

struct save_fixture : test_util::ram_res_env
{
	save_fixture()
	{
		BOOST_REQUIRE(rs->add_mount(res::mount{ res::tag::user, { dir.path() }, res::mount_access::read_write }));
	}

	res::save_result write(std::string_view slot, std::string_view text, res::save_options options = {})
	{
		auto handle = service.write(slot, bytes_of(text), std::move(options));
		pump();
		BOOST_REQUIRE(handle.status() == ds::task_status::ready);
		return handle.get();
	}

	fs::path saves() const { return dir.path() / "saves"; }

	res::save_result write_sealed(std::string_view slot, std::string_view text, std::uint32_t format_version = 1)
	{
		auto handle = service.write_enveloped(slot, bytes_of(text), format_version);
		pump();
		BOOST_REQUIRE(handle.status() == ds::task_status::ready);
		return handle.get();
	}

	res::load_result load(std::string_view slot)
	{
		auto handle = service.read(slot);
		pump();
		BOOST_REQUIRE(handle.status() == ds::task_status::ready);
		return handle.get();
	}

	static void change_byte(const fs::path& file, std::size_t at)
	{
		std::string content = read_file(file);
		BOOST_REQUIRE(at < content.size());
		content[at] = static_cast<char>(content[at] ^ 0x5A);
		std::ofstream(file, std::ios::binary | std::ios::trunc) << content;
	}

	static std::string text_of(const std::vector<std::byte>& bytes)
	{
		return { reinterpret_cast<const char*>(bytes.data()), bytes.size() };
	}

	test_util::temp_dir dir{ "res_save_service" };
	res::save_service service{ tasks, *rs };
};

}

BOOST_AUTO_TEST_SUITE(ResSaveService)

BOOST_AUTO_TEST_CASE(ASlotIsAPortableRelativeNameThatIsNotAFileOfTheServiceItself)
{
	for (const char* good : { "slot1", "profiles/a/slot_2", "auto save 3", "a.sav", "a-b_c.d" }) {
		BOOST_TEST_CONTEXT(good) { BOOST_TEST(res::save_service::slot_problem(good).empty()); }
	}
	for (const char* bad : { "", "../x", "a/../x", "/abs", "a//b", "a\\b", ".hidden", "dir/.hidden", ".dir/x", "x.bak", "dir/x.tmp", "x.corrupt",
			"x.discarded", "x.DISCARDED", "x.BAK", "X.Bak", "x.TMP", "x.bak/y", "x.BAK/y/z", "C:x", "con", "nul.sav", "trailing.", "trailing ", "a<b", "a>b", "a\"b", "a|b",
			"a?b", "a*b", "bad\xFF", "bad\xC3", "over\xED\xA0\x80", "Save", "SLOT", "profiles/Slot", "caf\xC3\xA9", "caf\xC3\x89", "slot~1", "a@b" }) {
		BOOST_TEST_CONTEXT(bad) { BOOST_TEST(!res::save_service::slot_problem(bad).empty()); }
	}
	BOOST_TEST(!res::save_service::slot_problem(std::string(res::save_service::k_max_slot_bytes + 1, 'a')).empty());
	BOOST_TEST(!res::save_service::slot_problem(std::string(res::save_service::k_max_name_bytes + 1, 'a')).empty());
	BOOST_TEST(res::save_service::slot_problem(std::string(res::save_service::k_max_name_bytes, 'a')).empty());
}

BOOST_FIXTURE_TEST_CASE(TheFirstWriteMakesTheFile_WithoutABackup_AndLeavesNoTempFile, save_fixture)
{
	const res::save_result result = write("slot1", "one");
	BOOST_TEST(result.status == res::save_status::ok);
	BOOST_TEST(result.error.empty());
	BOOST_TEST(result.bytes == 3u);
	BOOST_TEST(!result.backup_made);
	BOOST_TEST(result.backup_error.empty());
	BOOST_TEST(read_file(saves() / "slot1.sav") == "one");
	BOOST_TEST(names_in(saves()) == names{ "slot1.sav" }, boost::test_tools::per_element());
}

BOOST_FIXTURE_TEST_CASE(EachWriteKeepsThePreviousBytesAsTheBackup, save_fixture)
{
	BOOST_REQUIRE(write("profiles/p1/slot", "one").status == res::save_status::ok);
	const res::save_result second = write("profiles/p1/slot", "two");
	BOOST_TEST(second.status == res::save_status::ok);
	BOOST_TEST(second.backup_made);
	BOOST_TEST(read_file(saves() / "profiles" / "p1" / "slot.sav") == "two");
	BOOST_TEST(read_file(saves() / "profiles" / "p1" / "slot.sav.bak") == "one");

	BOOST_REQUIRE(write("profiles/p1/slot", "three").status == res::save_status::ok);
	BOOST_TEST(read_file(saves() / "profiles" / "p1" / "slot.sav.bak") == "two");
	BOOST_TEST(names_in(saves() / "profiles" / "p1") == (names{ "slot.sav", "slot.sav.bak" }), boost::test_tools::per_element());
}

BOOST_FIXTURE_TEST_CASE(AFileThatIsEmptyOrNotValidIsNeverMadeTheBackup_SoTheLastGoodOneStays, save_fixture)
{
	BOOST_REQUIRE(write("slot", "good").status == res::save_status::ok);
	BOOST_REQUIRE(write("slot", "second").status == res::save_status::ok);
	BOOST_TEST(read_file(saves() / "slot.sav.bak") == "good");

	std::ofstream(saves() / "slot.sav", std::ios::binary | std::ios::trunc).close();
	const res::save_result after_empty = write("slot", "third");
	BOOST_TEST(after_empty.status == res::save_status::ok);
	BOOST_TEST(!after_empty.backup_made);
	BOOST_TEST(read_file(saves() / "slot.sav") == "third");
	BOOST_TEST(read_file(saves() / "slot.sav.bak") == "good");

	res::save_options judge;
	judge.is_valid = [](std::span<const std::byte> bytes) { return bytes.size() != 6u; };
	BOOST_TEST(write("slot", "fourth", judge).backup_made);
	BOOST_TEST(read_file(saves() / "slot.sav.bak") == "third");
	BOOST_TEST(!write("slot", "fifth", judge).backup_made);
	BOOST_TEST(read_file(saves() / "slot.sav.bak") == "third");

	res::save_options throwing;
	throwing.is_valid = [](std::span<const std::byte>) -> bool { throw std::runtime_error("bad"); };
	BOOST_TEST(!write("slot", "sixth", throwing).backup_made);
	BOOST_TEST(read_file(saves() / "slot.sav") == "sixth");
	BOOST_TEST(read_file(saves() / "slot.sav.bak") == "third");
}

BOOST_FIXTURE_TEST_CASE(AWriteThatStopsAtAnyStage_LeavesTheSlotOrItsBackupWhole_AndTheBackupIsNeverTheNewestCopy, save_fixture)
{
	BOOST_REQUIRE(write("slot", "v1").status == res::save_status::ok);
	BOOST_REQUIRE(write("slot", "v2").status == res::save_status::ok);
	BOOST_TEST(read_file(saves() / "slot.sav.bak") == "v1");

	const auto stop_at = [this](res::save_stage stage) {
		service.set_stage_hook_for_tests([stage](res::save_stage at) {
			if (at == stage) throw std::runtime_error("power cut");
		});
		const res::save_result result = write("slot", "v3");
		service.set_stage_hook_for_tests({});
		return result;
	};

	BOOST_TEST(stop_at(res::save_stage::before_read).status == res::save_status::io_error);
	BOOST_TEST(read_file(saves() / "slot.sav") == "v2");
	BOOST_TEST(read_file(saves() / "slot.sav.bak") == "v1");

	BOOST_TEST(stop_at(res::save_stage::before_replace).status == res::save_status::io_error);
	BOOST_TEST(read_file(saves() / "slot.sav") == "v2");
	BOOST_TEST(read_file(saves() / "slot.sav.bak") == "v1");

	// The new bytes are in place, the backup is not made yet: it still holds the generation before, not a copy of the
	// file the slot held until now.
	BOOST_TEST(stop_at(res::save_stage::after_replace).status == res::save_status::io_error);
	BOOST_TEST(read_file(saves() / "slot.sav") == "v3");
	BOOST_TEST(read_file(saves() / "slot.sav.bak") == "v1");
	BOOST_TEST(names_in(saves()) == (names{ "slot.sav", "slot.sav.bak" }), boost::test_tools::per_element());

	BOOST_TEST(write("slot", "v4").backup_made);
	BOOST_TEST(read_file(saves() / "slot.sav.bak") == "v3");
}

BOOST_FIXTURE_TEST_CASE(AWriteThatStopsBetweenItsTempFileAndTheRename_LeavesTheOldFileAndNoTempFile, save_fixture)
{
	BOOST_REQUIRE(write("slot", "v1").status == res::save_status::ok);
	BOOST_REQUIRE(write("slot", "v2").status == res::save_status::ok);

	// The slot's own file: the temp file is written and flushed, then the "crash".
	service.set_write_hook_for_tests([](platform::beneath::write_stage stage, const fs::path&) {
		if (stage == platform::beneath::write_stage::before_rename) throw std::runtime_error("power cut");
	});
	const res::save_result stopped = write("slot", "v3");
	BOOST_TEST(stopped.status == res::save_status::io_error);
	BOOST_TEST(read_file(saves() / "slot.sav") == "v2");
	BOOST_TEST(read_file(saves() / "slot.sav.bak") == "v1");
	BOOST_TEST(names_in(saves()) == (names{ "slot.sav", "slot.sav.bak" }), boost::test_tools::per_element());

	// The backup's file: the slot is the new one by then, the backup is the one before.
	service.set_write_hook_for_tests([](platform::beneath::write_stage stage, const fs::path& tmp) {
		if (stage == platform::beneath::write_stage::before_rename && tmp.filename().string().find(".bak.") != std::string::npos) {
			throw std::runtime_error("power cut");
		}
	});
	const res::save_result half = write("slot", "v3");
	BOOST_TEST(half.status == res::save_status::io_error);
	BOOST_TEST(read_file(saves() / "slot.sav") == "v3");
	BOOST_TEST(read_file(saves() / "slot.sav.bak") == "v1");
	BOOST_TEST(names_in(saves()) == (names{ "slot.sav", "slot.sav.bak" }), boost::test_tools::per_element());
	service.set_write_hook_for_tests({});
}

BOOST_FIXTURE_TEST_CASE(EachWriteOfASlot_HasATempFileOfItsOwn_AndLeavesNone, save_fixture)
{
	std::vector<std::string> temps;
	service.set_write_hook_for_tests([&temps, this](platform::beneath::write_stage stage, const fs::path& tmp) {
		if (stage != platform::beneath::write_stage::before_rename || tmp.filename().string().find(".bak.") != std::string::npos) return;
		BOOST_TEST(fs::exists(saves() / tmp.filename()));
		temps.push_back(tmp.filename().string());
	});
	BOOST_REQUIRE(write("slot", "v1").status == res::save_status::ok);
	BOOST_REQUIRE(write("slot", "v2").status == res::save_status::ok);
	service.set_write_hook_for_tests({});

	BOOST_REQUIRE(temps.size() == 2u);
	BOOST_TEST(temps[0] != temps[1]);
	for (const std::string& name : temps) {
		BOOST_TEST(name.starts_with(".slot.sav."), name);
		BOOST_TEST(name.ends_with(".tmp"), name);
		BOOST_TEST(name.size() == std::string_view(".slot.sav.").size() + 16 + std::string_view(".tmp").size(), name);
	}
	BOOST_TEST(read_file(saves() / "slot.sav") == "v2");
	BOOST_TEST(names_in(saves()) == (names{ "slot.sav", "slot.sav.bak" }), boost::test_tools::per_element());
}

BOOST_FIXTURE_TEST_CASE(ABackupThatCannotBeMade_DoesNotUndoTheSave_AndIsToldAsAValue, save_fixture)
{
	BOOST_REQUIRE(write("slot", "v1").status == res::save_status::ok);
	fs::create_directories(saves() / "slot.sav.bak");
	const res::save_result result = write("slot", "v2");
	BOOST_TEST(result.status == res::save_status::ok);
	BOOST_TEST(!result.backup_made);
	BOOST_TEST(!result.backup_error.empty());
	BOOST_TEST(read_file(saves() / "slot.sav") == "v2");
	BOOST_TEST(fs::is_directory(saves() / "slot.sav.bak"));
}

BOOST_FIXTURE_TEST_CASE(ARefusedWriteIsAValue_AndWritesNothing, save_fixture)
{
	const res::save_result bad_slot = write("../outside", "x");
	BOOST_TEST(bad_slot.status == res::save_status::refused);
	BOOST_TEST(!bad_slot.error.empty());
	BOOST_TEST(!fs::exists(dir.path() / "outside"));
	BOOST_TEST(!fs::exists(saves()));

	BOOST_TEST(write("x.BAK", "x").status == res::save_status::refused);
	BOOST_TEST(write("x.bak/y", "x").status == res::save_status::refused);
	BOOST_TEST(!fs::exists(saves()));

	auto too_big = service.write("slot", std::vector<std::byte>(res::save_service::k_max_bytes + 1));
	pump();
	BOOST_REQUIRE(too_big.status() == ds::task_status::ready);
	BOOST_TEST(too_big.get().status == res::save_status::too_large);
	BOOST_TEST(!fs::exists(saves()));

	fs::create_directories(saves() / "slot.sav");
	const res::save_result over_a_folder = write("slot", "x");
	BOOST_TEST(over_a_folder.status == res::save_status::refused);
	BOOST_TEST(fs::is_directory(saves() / "slot.sav"));
}

BOOST_FIXTURE_TEST_CASE(ALinkAtTheSlotOrItsBackup_IsNeverFollowed, save_fixture)
{
	fs::create_directories(saves());
	const fs::path outside = dir.path() / "outside.txt";
	std::ofstream(outside, std::ios::binary) << "keep";

	std::error_code ec;
	fs::create_symlink(outside, saves() / "linked.sav", ec);
	if (ec) {
		BOOST_TEST_MESSAGE("symlinks unavailable: " << ec.message());
		return;
	}
	BOOST_TEST(write("linked", "x").status == res::save_status::refused);
	BOOST_TEST(read_file(outside) == "keep");
	BOOST_TEST(fs::is_symlink(saves() / "linked.sav"));

	BOOST_REQUIRE(write("slot", "v1").status == res::save_status::ok);
	fs::create_symlink(outside, saves() / "slot.sav.bak");
	BOOST_REQUIRE(write("slot", "v2").status == res::save_status::ok);
	BOOST_TEST(read_file(outside) == "keep");
	BOOST_TEST(read_file(saves() / "slot.sav.bak") == "v1");
	BOOST_TEST(!fs::is_symlink(saves() / "slot.sav.bak"));

	fs::remove_all(saves());
	fs::create_directories(dir.path() / "elsewhere");
	fs::create_directory_symlink(dir.path() / "elsewhere", saves(), ec);
	BOOST_REQUIRE(!ec);
	const res::save_result through_a_link = write("slot", "x");
	BOOST_TEST(through_a_link.status != res::save_status::ok);
	BOOST_TEST(fs::is_empty(dir.path() / "elsewhere"));
}

BOOST_FIXTURE_TEST_CASE(AFileAtTheSlotThatCannotBeKept_DoesNotMakeTheSlotUnwritable, save_fixture)
{
	BOOST_REQUIRE(write("slot", "v1").status == res::save_status::ok);
	BOOST_REQUIRE(write("slot", "v2").status == res::save_status::ok);
	BOOST_TEST(read_file(saves() / "slot.sav.bak") == "v1");

	// Over the size a save may have: nobody can read it as a save, so it is not kept as the backup and is replaced.
	std::error_code ec;
	fs::resize_file(saves() / "slot.sav", res::save_service::k_max_bytes + 1, ec);
	if (ec) {
		BOOST_TEST_MESSAGE("no room for a big file: " << ec.message());
		return;
	}
	const res::save_result result = write("slot", "v3");
	BOOST_TEST(result.status == res::save_status::ok);
	BOOST_TEST(!result.backup_made);
	BOOST_TEST(read_file(saves() / "slot.sav") == "v3");
	BOOST_TEST(read_file(saves() / "slot.sav.bak") == "v1");
}

BOOST_FIXTURE_TEST_CASE(TheTempFilesACrashLeft_AreRemovedTheFirstTimeAFolderIsWritten_AndNothingElse, save_fixture)
{
	fs::create_directories(saves());
	const std::string stale = ".slot.0123456789abcdef.tmp";
	std::ofstream(saves() / stale, std::ios::binary) << "half";
	std::ofstream(saves() / ".keep", std::ios::binary) << "mine";
	std::ofstream(saves() / "other.tmp", std::ios::binary) << "mine";
	std::ofstream(saves() / ".notours.tmp", std::ios::binary) << "mine";

	BOOST_REQUIRE(write("slot", "v1").status == res::save_status::ok);
	BOOST_TEST(names_in(saves()) == (names{ ".keep", ".notours.tmp", "other.tmp", "slot.sav" }), boost::test_tools::per_element());
}

BOOST_FIXTURE_TEST_CASE(TheSweepOfTempFiles_LeavesFoldersLinksAndWhatIsInSubfolders, save_fixture)
{
	fs::create_directories(saves() / "sub");
	const std::string stale = ".slot.0123456789abcdef.tmp";
	std::ofstream(saves() / stale, std::ios::binary) << "half";
	std::ofstream(saves() / "sub" / stale, std::ios::binary) << "of a folder not written";
	fs::create_directories(saves() / ".dir.0123456789abcdef.tmp");
	std::ofstream(saves() / ".dir.0123456789abcdef.tmp" / "inner", std::ios::binary) << "mine";
	std::error_code ec;
	fs::create_symlink(dir.path() / "nowhere", saves() / ".link.0123456789abcdef.tmp", ec);
	const bool linked = !ec;

	BOOST_REQUIRE(write("slot", "v1").status == res::save_status::ok);
	BOOST_TEST(!fs::exists(saves() / stale));
	BOOST_TEST(fs::exists(saves() / "sub" / stale));
	BOOST_TEST(fs::is_directory(saves() / ".dir.0123456789abcdef.tmp"));
	BOOST_TEST(fs::exists(saves() / ".dir.0123456789abcdef.tmp" / "inner"));
	if (linked) BOOST_TEST(fs::is_symlink(saves() / ".link.0123456789abcdef.tmp"));
}

#ifndef _WIN32
BOOST_FIXTURE_TEST_CASE(AFileAtTheSlotThatCannotBeRead_IsReplacedAndNotKeptAsTheBackup, save_fixture)
{
	BOOST_REQUIRE(write("slot", "v1").status == res::save_status::ok);
	BOOST_REQUIRE(write("slot", "v2").status == res::save_status::ok);
	fs::permissions(saves() / "slot.sav", fs::perms::none);
	if (std::ifstream(saves() / "slot.sav", std::ios::binary).good()) {
		BOOST_TEST_MESSAGE("the file is readable whatever its mode (running as root): not testable here");
		return;
	}
	const res::save_result result = write("slot", "v3");
	BOOST_TEST(result.status == res::save_status::ok);
	BOOST_TEST(!result.backup_made);
	BOOST_TEST(read_file(saves() / "slot.sav") == "v3");
	BOOST_TEST(read_file(saves() / "slot.sav.bak") == "v1");
}
#endif

BOOST_FIXTURE_TEST_CASE(WhatIsSealed_IsReadBack_WithTheGamesVersion, save_fixture)
{
	BOOST_TEST(load("slot").status == res::load_status::missing);
	const res::save_result written = write_sealed("slot", "the progress", 3);
	BOOST_TEST(written.status == res::save_status::ok);
	const res::load_result loaded = load("slot");
	BOOST_TEST(loaded.status == res::load_status::ok);
	BOOST_TEST(text_of(loaded.bytes) == "the progress");
	BOOST_TEST(loaded.format_version == 3u);
	BOOST_TEST(!loaded.used_backup);
	BOOST_TEST(loaded.set_aside == 0u);
	BOOST_TEST(fs::file_size(saves() / "slot.sav") == res::k_save_header_bytes + 12u);
}

BOOST_FIXTURE_TEST_CASE(ADamagedSlotFile_IsSetAside_AndTheBackupIsRead, save_fixture)
{
	BOOST_REQUIRE(write_sealed("slot", "first", 1).status == res::save_status::ok);
	BOOST_REQUIRE(write_sealed("slot", "second", 2).status == res::save_status::ok);
	change_byte(saves() / "slot.sav", res::k_save_header_bytes + 1);

	const res::load_result loaded = load("slot");
	BOOST_TEST(loaded.status == res::load_status::ok_from_backup);
	BOOST_TEST(loaded.used_backup);
	BOOST_TEST(text_of(loaded.bytes) == "first");
	BOOST_TEST(loaded.format_version == 1u);
	BOOST_TEST(loaded.set_aside == 1u);
	BOOST_TEST(!loaded.error.empty());
	BOOST_TEST(fs::exists(saves() / "slot.sav.corrupt"));
	BOOST_TEST(!fs::exists(saves() / "slot.sav"));

	// Nothing is deleted, and a second read goes on from the backup without setting anything else aside.
	const res::load_result again = load("slot");
	BOOST_TEST(again.status == res::load_status::ok_from_backup);
	BOOST_TEST(again.set_aside == 0u);
	BOOST_TEST(text_of(again.bytes) == "first");
}

BOOST_FIXTURE_TEST_CASE(AMissingSlotFile_IsReadFromTheBackup_WithNothingSetAside, save_fixture)
{
	BOOST_REQUIRE(write_sealed("slot", "first").status == res::save_status::ok);
	BOOST_REQUIRE(write_sealed("slot", "second").status == res::save_status::ok);
	fs::remove(saves() / "slot.sav");
	const res::load_result loaded = load("slot");
	BOOST_TEST(loaded.status == res::load_status::ok_from_backup);
	BOOST_TEST(text_of(loaded.bytes) == "first");
	BOOST_TEST(loaded.set_aside == 0u);
	BOOST_TEST(names_in(saves()) == (names{ "slot.sav.bak" }), boost::test_tools::per_element());
}

BOOST_FIXTURE_TEST_CASE(AnEmptyOrCutSlotFile_IsDamaged_Too, save_fixture)
{
	BOOST_REQUIRE(write_sealed("slot", "first").status == res::save_status::ok);
	BOOST_REQUIRE(write_sealed("slot", "second").status == res::save_status::ok);
	std::ofstream(saves() / "slot.sav", std::ios::binary | std::ios::trunc).close();
	BOOST_TEST(load("slot").status == res::load_status::ok_from_backup);
	BOOST_TEST(fs::exists(saves() / "slot.sav.corrupt"));
}

BOOST_FIXTURE_TEST_CASE(BothFilesDamaged_AreSetAside_NothingIsDeleted_AndTheGameIsTold, save_fixture)
{
	BOOST_REQUIRE(write_sealed("slot", "first").status == res::save_status::ok);
	BOOST_REQUIRE(write_sealed("slot", "second").status == res::save_status::ok);
	change_byte(saves() / "slot.sav", res::k_save_header_bytes);
	change_byte(saves() / "slot.sav.bak", 3);

	const res::load_result loaded = load("slot");
	BOOST_TEST(loaded.status == res::load_status::corrupt);
	BOOST_TEST(loaded.bytes.empty());
	BOOST_TEST(loaded.set_aside == 2u);
	BOOST_TEST(!loaded.error.empty());
	BOOST_TEST(names_in(saves()) == (names{ "slot.sav.bak.corrupt", "slot.sav.corrupt" }), boost::test_tools::per_element());

	// What is left is no save: the slot is free for a new one.
	BOOST_TEST(load("slot").status == res::load_status::missing);
	BOOST_REQUIRE(write_sealed("slot", "fresh").status == res::save_status::ok);
	BOOST_TEST(text_of(load("slot").bytes) == "fresh");
}

BOOST_FIXTURE_TEST_CASE(ADamagedSlotFileWithoutABackup_IsCorrupt_AndKept, save_fixture)
{
	BOOST_REQUIRE(write_sealed("slot", "only").status == res::save_status::ok);
	change_byte(saves() / "slot.sav", res::k_save_header_bytes);
	const res::load_result loaded = load("slot");
	BOOST_TEST(loaded.status == res::load_status::corrupt);
	BOOST_TEST(loaded.set_aside == 1u);
	BOOST_TEST(fs::exists(saves() / "slot.sav.corrupt"));
}

BOOST_FIXTURE_TEST_CASE(TheFileSetAsideBefore_IsReplacedByTheNextOne_NotPiledUp, save_fixture)
{
	BOOST_REQUIRE(write_sealed("slot", "first").status == res::save_status::ok);
	change_byte(saves() / "slot.sav", res::k_save_header_bytes);
	BOOST_TEST(load("slot").status == res::load_status::corrupt);
	BOOST_REQUIRE(write_sealed("slot", "second").status == res::save_status::ok);
	change_byte(saves() / "slot.sav", res::k_save_header_bytes);
	const std::string second_damaged = read_file(saves() / "slot.sav");
	BOOST_TEST(load("slot").status == res::load_status::corrupt);
	BOOST_TEST(names_in(saves()) == (names{ "slot.sav.corrupt" }), boost::test_tools::per_element());
	BOOST_TEST(read_file(saves() / "slot.sav.corrupt") == second_damaged);
}

BOOST_FIXTURE_TEST_CASE(TheBackupCanBeTwoSavesOld_AndIsReadAsWhatItIs, save_fixture)
{
	BOOST_REQUIRE(write_sealed("slot", "v1").status == res::save_status::ok);
	BOOST_REQUIRE(write_sealed("slot", "v2").status == res::save_status::ok);
	BOOST_REQUIRE(write_sealed("slot", "v3").status == res::save_status::ok);
	service.set_stage_hook_for_tests([](res::save_stage at) {
		if (at == res::save_stage::after_replace) throw std::runtime_error("power cut");
	});
	BOOST_TEST(write_sealed("slot", "v4").status == res::save_status::io_error);
	service.set_stage_hook_for_tests({});

	// The slot holds v4 and its backup was not made: it is still the v2 of the write before.
	BOOST_TEST(text_of(load("slot").bytes) == "v4");
	change_byte(saves() / "slot.sav", res::k_save_header_bytes);
	const res::load_result loaded = load("slot");
	BOOST_TEST(loaded.status == res::load_status::ok_from_backup);
	BOOST_TEST(text_of(loaded.bytes) == "v2");
}

BOOST_FIXTURE_TEST_CASE(ADamagedSlotFile_NeverBecomesTheBackup_OfTheNextWrite, save_fixture)
{
	BOOST_REQUIRE(write_sealed("slot", "first").status == res::save_status::ok);
	BOOST_REQUIRE(write_sealed("slot", "second").status == res::save_status::ok);
	change_byte(saves() / "slot.sav", res::k_save_header_bytes);
	const res::save_result third = write_sealed("slot", "third");
	BOOST_TEST(third.status == res::save_status::ok);
	BOOST_TEST(!third.backup_made);
	std::ofstream(saves() / "slot.sav", std::ios::binary | std::ios::trunc).close();
	const res::load_result loaded = load("slot");
	BOOST_TEST(loaded.status == res::load_status::ok_from_backup);
	BOOST_TEST(text_of(loaded.bytes) == "first");
}

BOOST_FIXTURE_TEST_CASE(ASaveOfANewerBuild_IsNotReadNorReplacedByItsBackup, save_fixture)
{
	BOOST_REQUIRE(write_sealed("slot", "first").status == res::save_status::ok);
	BOOST_REQUIRE(write_sealed("slot", "second").status == res::save_status::ok);
	std::string newer = read_file(saves() / "slot.sav");
	newer[4] = 2;
	std::ofstream(saves() / "slot.sav", std::ios::binary | std::ios::trunc) << newer;

	const res::load_result loaded = load("slot");
	BOOST_TEST(loaded.status == res::load_status::unsupported_version);
	BOOST_TEST(loaded.bytes.empty());
	BOOST_TEST(loaded.set_aside == 0u);
	BOOST_TEST(read_file(saves() / "slot.sav") == newer);
	BOOST_TEST(names_in(saves()) == (names{ "slot.sav", "slot.sav.bak" }), boost::test_tools::per_element());

	// An older build that saves does not overwrite it either: the write is refused and nothing changes.
	const std::string backup = read_file(saves() / "slot.sav.bak");
	const res::save_result refused = write_sealed("slot", "from the older build");
	BOOST_TEST(refused.status == res::save_status::refused);
	BOOST_TEST(!refused.error.empty());
	BOOST_TEST(read_file(saves() / "slot.sav") == newer);
	BOOST_TEST(read_file(saves() / "slot.sav.bak") == backup);
	BOOST_TEST(names_in(saves()) == (names{ "slot.sav", "slot.sav.bak" }), boost::test_tools::per_element());
	BOOST_TEST(load("slot").status == res::load_status::unsupported_version);
}

BOOST_FIXTURE_TEST_CASE(AnEnvelopeVersionOfZero_IsDamage_ItIsSetAsideAndTheBackupIsRead, save_fixture)
{
	BOOST_REQUIRE(write_sealed("slot", "first").status == res::save_status::ok);
	BOOST_REQUIRE(write_sealed("slot", "second").status == res::save_status::ok);
	std::string zero = read_file(saves() / "slot.sav");
	zero[4] = 0;
	std::ofstream(saves() / "slot.sav", std::ios::binary | std::ios::trunc) << zero;

	const res::load_result loaded = load("slot");
	BOOST_TEST(loaded.status == res::load_status::ok_from_backup);
	BOOST_TEST(text_of(loaded.bytes) == "first");
	BOOST_TEST(loaded.set_aside == 1u);
	BOOST_TEST(read_file(saves() / "slot.sav.corrupt") == zero);

	// And it does not stop a write either: a file of version 0 is replaced, not kept.
	std::ofstream(saves() / "slot.sav", std::ios::binary | std::ios::trunc) << zero;
	BOOST_TEST(write_sealed("slot", "third").status == res::save_status::ok);
}

BOOST_FIXTURE_TEST_CASE(ADamagedSlotFileAndABackupOfANewerBuild_IsNewer_AndTheDamagedOneIsSetAside, save_fixture)
{
	BOOST_REQUIRE(write_sealed("slot", "first").status == res::save_status::ok);
	BOOST_REQUIRE(write_sealed("slot", "second").status == res::save_status::ok);
	change_byte(saves() / "slot.sav", res::k_save_header_bytes);
	std::string newer = read_file(saves() / "slot.sav.bak");
	newer[4] = 2;
	std::ofstream(saves() / "slot.sav.bak", std::ios::binary | std::ios::trunc) << newer;

	const res::load_result loaded = load("slot");
	BOOST_TEST(loaded.status == res::load_status::unsupported_version);
	BOOST_TEST(loaded.set_aside == 1u);
	BOOST_TEST(read_file(saves() / "slot.sav.bak") == newer);
	BOOST_TEST(fs::exists(saves() / "slot.sav.corrupt"));
}

BOOST_FIXTURE_TEST_CASE(ALinkAtTheSlotFile_IsNotFollowed_WhenItIsRead, save_fixture)
{
	BOOST_REQUIRE(write_sealed("slot", "first").status == res::save_status::ok);
	BOOST_REQUIRE(write_sealed("slot", "second").status == res::save_status::ok);
	const fs::path outside = dir.path() / "outside.bin";
	std::ofstream(outside, std::ios::binary) << read_file(saves() / "slot.sav");
	fs::remove(saves() / "slot.sav");
	std::error_code ec;
	fs::create_symlink(outside, saves() / "slot.sav", ec);
	if (ec) {
		BOOST_TEST_MESSAGE("symlinks unavailable: " << ec.message());
		return;
	}

	// The link would give "second": the backup is read, the link is left where it is.
	const res::load_result with_backup = load("slot");
	BOOST_TEST(with_backup.status == res::load_status::ok_from_backup);
	BOOST_TEST(text_of(with_backup.bytes) == "first");
	BOOST_TEST(with_backup.set_aside == 0u);
	BOOST_TEST(fs::is_symlink(saves() / "slot.sav"));

	fs::remove(saves() / "slot.sav.bak");
	BOOST_TEST(load("slot").status == res::load_status::io_error);
	fs::remove(saves() / "slot.sav");
	fs::create_symlink(outside, saves() / "slot.sav.bak");
	BOOST_TEST(load("slot").status == res::load_status::io_error);
	BOOST_TEST(fs::is_symlink(saves() / "slot.sav.bak"));
}

BOOST_FIXTURE_TEST_CASE(AFileOverTheLimit_IsDamage_WithoutBeingRead, save_fixture)
{
	BOOST_REQUIRE(write_sealed("slot", "first").status == res::save_status::ok);
	BOOST_REQUIRE(write_sealed("slot", "second").status == res::save_status::ok);
	std::error_code ec;
	fs::resize_file(saves() / "slot.sav", res::save_service::k_max_bytes + 1, ec);
	if (ec) {
		BOOST_TEST_MESSAGE("no room for a big file: " << ec.message());
		return;
	}
	const res::load_result loaded = load("slot");
	BOOST_TEST(loaded.status == res::load_status::ok_from_backup);
	BOOST_TEST(text_of(loaded.bytes) == "first");
	BOOST_TEST(loaded.set_aside == 1u);
	BOOST_TEST(fs::file_size(saves() / "slot.sav.corrupt") == res::save_service::k_max_bytes + 1);
}

BOOST_FIXTURE_TEST_CASE(ADamagedFileIsNotSetAside_WhenWhatIsAtItsNewNameIsNotAFile_AndNothingIsLost, save_fixture)
{
	BOOST_REQUIRE(write_sealed("slot", "only").status == res::save_status::ok);
	change_byte(saves() / "slot.sav", res::k_save_header_bytes);
	const std::string damaged = read_file(saves() / "slot.sav");
	fs::create_directories(saves() / "slot.sav.corrupt");

	const res::load_result loaded = load("slot");
	BOOST_TEST(loaded.status == res::load_status::corrupt);
	BOOST_TEST(loaded.set_aside == 0u);
	BOOST_TEST(read_file(saves() / "slot.sav") == damaged);
	BOOST_TEST(fs::is_directory(saves() / "slot.sav.corrupt"));
}

BOOST_FIXTURE_TEST_CASE(AnEnvelopedWriteIsCheckedBeforeItIsSealed, save_fixture)
{
	auto bad_name = service.write_enveloped("Slot", bytes_of("x"), 1);
	pump();
	BOOST_REQUIRE(bad_name.status() == ds::task_status::ready);
	BOOST_TEST(bad_name.get().status == res::save_status::refused);

	// The header counts in what waits to be written: 6 bytes and the header are over a limit of 10.
	service.set_queue_limit_for_tests(10);
	auto too_much = service.write_enveloped("slot", bytes_of("123456"), 1);
	pump();
	BOOST_REQUIRE(too_much.status() == ds::task_status::ready);
	BOOST_TEST(too_much.get().status == res::save_status::busy);
	BOOST_TEST(!fs::exists(saves()));
}

BOOST_FIXTURE_TEST_CASE(AFolderAtTheSlot_IsNotRead_AndNotMoved, save_fixture)
{
	BOOST_REQUIRE(write_sealed("slot", "first").status == res::save_status::ok);
	BOOST_REQUIRE(write_sealed("slot", "second").status == res::save_status::ok);
	fs::remove(saves() / "slot.sav");
	fs::create_directories(saves() / "slot.sav");
	const res::load_result with_backup = load("slot");
	BOOST_TEST(with_backup.status == res::load_status::ok_from_backup);
	BOOST_TEST(text_of(with_backup.bytes) == "first");
	BOOST_TEST(with_backup.set_aside == 0u);
	BOOST_TEST(fs::is_directory(saves() / "slot.sav"));

	fs::remove(saves() / "slot.sav.bak");
	const res::load_result without = load("slot");
	BOOST_TEST(without.status == res::load_status::io_error);
	BOOST_TEST(fs::is_directory(saves() / "slot.sav"));
}

BOOST_FIXTURE_TEST_CASE(ARefusedRead_IsAValue, save_fixture)
{
	BOOST_TEST(load("../slot").status == res::load_status::refused);
	BOOST_TEST(load("Slot").status == res::load_status::refused);
	BOOST_TEST(!fs::exists(saves()));
}

BOOST_AUTO_TEST_CASE(WithoutUserMounted_AReadIsRefusedAsAValue)
{
	test_util::ram_res_env env;
	res::save_service service{ env.tasks, *env.rs };
	auto handle = service.read("slot");
	env.pump();
	BOOST_REQUIRE(handle.status() == ds::task_status::ready);
	BOOST_TEST(handle.get().status == res::load_status::refused);
}

BOOST_AUTO_TEST_CASE(WithoutUserMounted_AWriteIsRefusedAsAValue)
{
	test_util::ram_res_env env;
	res::save_service service{ env.tasks, *env.rs };
	auto handle = service.write("slot", bytes_of("x"));
	env.pump();
	BOOST_REQUIRE(handle.status() == ds::task_status::ready);
	BOOST_TEST(handle.get().status == res::save_status::refused);
}

BOOST_FIXTURE_TEST_CASE(AWriteCancelledBeforeItStartedWritesNothing_AndGivesItsShareOfTheQueueBack, save_fixture)
{
	service.set_queue_limit_for_tests(4);
	auto cancelled = service.write("slot", bytes_of("abcd"));
	cancelled.cancel();
	pump();
	BOOST_TEST(cancelled.status() == ds::task_status::cancelled);
	BOOST_TEST(!fs::exists(saves() / "slot.sav"));
	BOOST_TEST(write("slot", "abcd").status == res::save_status::ok);
}

BOOST_FIXTURE_TEST_CASE(TooManyBytesWaitingToBeWritten_IsBusy_UntilTheyAreWritten, save_fixture)
{
	service.set_queue_limit_for_tests(10);
	auto first = service.write("one", bytes_of("123456"));
	auto second = service.write("two", bytes_of("123456"));
	pump();
	BOOST_REQUIRE(first.status() == ds::task_status::ready);
	BOOST_REQUIRE(second.status() == ds::task_status::ready);
	BOOST_TEST(first.get().status == res::save_status::ok);
	BOOST_TEST(second.get().status == res::save_status::busy);
	BOOST_TEST(!fs::exists(saves() / "two.sav"));
	BOOST_TEST(write("two", "123456").status == res::save_status::ok);
}

BOOST_AUTO_TEST_CASE(TheServiceWaitsForTheWritesQueuedWhenItGoes)
{
	test_util::temp_dir dir{ "res_save_service_wait" };
	test_util::ram_res_env env;
	BOOST_REQUIRE(env.rs->add_mount(res::mount{ res::tag::user, { dir.path() }, res::mount_access::read_write }));
	{
		res::save_service service{ env.tasks, *env.rs };
		[[maybe_unused]] auto handle = service.write("slot", bytes_of("queued"));
	}
	BOOST_TEST(read_file(dir.path() / "saves" / "slot.sav") == "queued");
}

BOOST_FIXTURE_TEST_CASE(AWriteBeforeUserIsServedFromOtherFolders_IsFlushedFirst_AndNothingIsLostToTheNewFolder, save_fixture)
{
	test_util::temp_dir other{ "res_save_service_other" };

	auto before = service.write("slot", bytes_of("profile A"));
	service.flush();
	BOOST_TEST(before.status() == ds::task_status::ready);
	BOOST_TEST(read_file(saves() / "slot.sav") == "profile A");

	BOOST_REQUIRE(rs->remount(res::tag::user, { other.path() }));
	BOOST_TEST(write("slot", "profile B").status == res::save_status::ok);
	BOOST_TEST(read_file(other.path() / "saves" / "slot.sav") == "profile B");
	BOOST_TEST(read_file(saves() / "slot.sav") == "profile A");
	BOOST_TEST(!fs::exists(other.path() / "saves" / "slot.sav.bak"));
}

BOOST_FIXTURE_TEST_CASE(TheSameSlotInTwoUserFolders_IsTwoSlots_ForTheOrderOfWrites, save_fixture)
{
	test_util::temp_dir other{ "res_save_service_other_order" };

	// Queued under the first folder, the folder swapped, queued under the second: the older one is not "superseded" by
	// the newer one of another folder.
	auto in_first = service.write("slot", bytes_of("first folder"));
	BOOST_REQUIRE(rs->remount(res::tag::user, { other.path() }));
	auto in_second = service.write("slot", bytes_of("second folder"));
	pump();
	BOOST_REQUIRE(in_first.status() == ds::task_status::ready);
	BOOST_REQUIRE(in_second.status() == ds::task_status::ready);
	BOOST_TEST(in_first.get().status == res::save_status::ok);
	BOOST_TEST(in_second.get().status == res::save_status::ok);
	BOOST_TEST(read_file(saves() / "slot.sav") == "first folder");
	BOOST_TEST(read_file(other.path() / "saves" / "slot.sav") == "second folder");
}

// Writers on two io threads: the last call of a slot is the one that stays, whatever order the threads take them in.
BOOST_AUTO_TEST_CASE(WritesOfOneSlotFromThreads_LeaveTheNewestOne_AndTheOlderOnesAreOkOrSuperseded)
{
	test_util::temp_dir dir{ "res_save_service_threads" };
	ds::task_system_config config;
	config.mode = ds::policy::threaded;
	config.io_threads = 2;
	ds::task_system tasks{ config };
	std::filesystem::create_directories("./res");
	std::filesystem::create_directories("./sandbox");
	res::resource_system rs{ tasks };
	BOOST_REQUIRE(rs.add_mount(res::mount{ res::tag::user, { dir.path() }, res::mount_access::read_write }));
	res::save_service service{ tasks, rs };

	constexpr int k_writes = 60;
	std::vector<ds::task_handle<res::save_result>> handles;
	for (int i = 0; i < k_writes; ++i) handles.push_back(service.write("slot", bytes_of("v" + std::to_string(i))));
	service.flush();
	for (const auto& handle : handles) {
		BOOST_REQUIRE(handle.status() == ds::task_status::ready);
		const res::save_status status = handle.get().status;
		BOOST_TEST((status == res::save_status::ok || status == res::save_status::superseded));
	}
	BOOST_TEST(handles.back().get().status == res::save_status::ok);
	BOOST_TEST(read_file(dir.path() / "saves" / "slot.sav") == "v" + std::to_string(k_writes - 1));
	const names left = names_in(dir.path() / "saves");
	BOOST_TEST(std::ranges::all_of(left, [](const std::string& name) { return name == "slot.sav" || name == "slot.sav.bak"; }));
}

BOOST_FIXTURE_TEST_CASE(ASlotOfANewerBuild_ReportsItsReadableBackup_AndTheBackupIsReadAlone, save_fixture)
{
	BOOST_REQUIRE(write_sealed("slot", "first").status == res::save_status::ok);
	BOOST_REQUIRE(write_sealed("slot", "second").status == res::save_status::ok);
	std::string newer = read_file(saves() / "slot.sav");
	newer[4] = 2;
	std::ofstream(saves() / "slot.sav", std::ios::binary | std::ios::trunc) << newer;

	const res::load_result blocked = load("slot");
	BOOST_TEST(blocked.status == res::load_status::unsupported_version);
	BOOST_TEST(blocked.backup_readable);
	BOOST_TEST(blocked.bytes.empty());

	auto handle = service.read_backup("slot");
	pump();
	BOOST_REQUIRE(handle.status() == ds::task_status::ready);
	BOOST_TEST(handle.get().status == res::load_status::ok_from_backup);
	BOOST_TEST(handle.get().used_backup);
	BOOST_TEST(text_of(handle.get().bytes) == "first");
	BOOST_TEST(read_file(saves() / "slot.sav") == newer);
}

BOOST_FIXTURE_TEST_CASE(ASlotOfANewerBuildWithoutAReadableBackup_SaysSo, save_fixture)
{
	BOOST_REQUIRE(write_sealed("slot", "only").status == res::save_status::ok);
	std::string newer = read_file(saves() / "slot.sav");
	newer[4] = 2;
	std::ofstream(saves() / "slot.sav", std::ios::binary | std::ios::trunc) << newer;
	const res::load_result blocked = load("slot");
	BOOST_TEST(blocked.status == res::load_status::unsupported_version);
	BOOST_TEST(!blocked.backup_readable);
}

BOOST_FIXTURE_TEST_CASE(Discard_SetsTheSlotAndItsBackupAside_DeletesNothing_AndFreesTheSlot, save_fixture)
{
	BOOST_REQUIRE(write_sealed("slot", "first").status == res::save_status::ok);
	BOOST_REQUIRE(write_sealed("slot", "second").status == res::save_status::ok);
	const std::string slot_bytes = read_file(saves() / "slot.sav");
	const std::string backup_bytes = read_file(saves() / "slot.sav.bak");

	auto handle = service.discard("slot");
	pump();
	BOOST_REQUIRE(handle.status() == ds::task_status::ready);
	BOOST_TEST(handle.get().status == res::save_status::ok);
	BOOST_TEST(handle.get().bytes == 2u);
	const names aside = names_in(saves());
	BOOST_REQUIRE(aside.size() == 2u);
	BOOST_TEST(aside[0].starts_with("slot.sav.bak.discarded."));
	BOOST_TEST(aside[1].starts_with("slot.sav.discarded."));
	BOOST_TEST(read_file(saves() / aside[1]) == slot_bytes);
	BOOST_TEST(read_file(saves() / aside[0]) == backup_bytes);
	BOOST_TEST(load("slot").status == res::load_status::missing);

	BOOST_TEST(write_sealed("slot", "fresh").status == res::save_status::ok);
	BOOST_TEST(text_of(load("slot").bytes) == "fresh");

	auto second = service.discard("slot");
	pump();
	BOOST_REQUIRE(second.status() == ds::task_status::ready);
	BOOST_TEST(second.get().bytes == 1u);
	BOOST_TEST(std::ranges::count_if(names_in(saves()), [](const std::string& name) { return name.starts_with("slot.sav.discarded."); }) == 2);
	BOOST_TEST(read_file(saves() / aside[1]) == slot_bytes);
}

BOOST_FIXTURE_TEST_CASE(ADiscardAndAWriteOfOneSlot_AreOrderedByTheirCalls_TheLastWins, save_fixture)
{
	BOOST_REQUIRE(write_sealed("slot", "old").status == res::save_status::ok);
	{
		auto discarding = service.discard("slot");
		auto writing = service.write_enveloped("slot", bytes_of("new"), 1);
		pump();
		service.flush();
		BOOST_REQUIRE(discarding.status() == ds::task_status::ready && writing.status() == ds::task_status::ready);
		BOOST_TEST(writing.get().status == res::save_status::ok);
		BOOST_TEST(text_of(load("slot").bytes) == "new");
	}
	{
		auto writing = service.write_enveloped("slot", bytes_of("newer"), 1);
		auto discarding = service.discard("slot");
		pump();
		service.flush();
		BOOST_REQUIRE(discarding.status() == ds::task_status::ready && writing.status() == ds::task_status::ready);
		BOOST_TEST(discarding.get().status == res::save_status::ok);
		BOOST_TEST(load("slot").status == res::load_status::missing);
	}
}

BOOST_FIXTURE_TEST_CASE(DiscardOfAMissingSlot_IsOkWithNothingSetAside, save_fixture)
{
	auto handle = service.discard("nothing");
	pump();
	BOOST_REQUIRE(handle.status() == ds::task_status::ready);
	BOOST_TEST(handle.get().status == res::save_status::ok);
	BOOST_TEST(handle.get().bytes == 0u);
}

BOOST_FIXTURE_TEST_CASE(AFileOverTheLimitWithANewerHeader_IsUnsupported_AndNotReplaced, save_fixture)
{
	BOOST_REQUIRE(write_sealed("slot", "first").status == res::save_status::ok);
	std::string newer = read_file(saves() / "slot.sav");
	newer[4] = 2;
	std::ofstream(saves() / "slot.sav", std::ios::binary | std::ios::trunc) << newer;
	std::error_code ec;
	fs::resize_file(saves() / "slot.sav", res::save_service::k_max_bytes + 1, ec);
	if (ec) {
		BOOST_TEST_MESSAGE("no room for a big file: " << ec.message());
		return;
	}
	const res::load_result loaded = load("slot");
	BOOST_TEST(loaded.status == res::load_status::unsupported_version);
	BOOST_TEST(loaded.set_aside == 0u);

	const res::save_result refused = write_sealed("slot", "from the older build");
	BOOST_TEST(refused.status == res::save_status::refused);
	BOOST_TEST(fs::file_size(saves() / "slot.sav") == res::save_service::k_max_bytes + 1);
	BOOST_TEST(!fs::exists(saves() / "slot.sav.bak"));
}

BOOST_FIXTURE_TEST_CASE(AParkedFileACrashLeft_IsSweptWithTheTempFiles, save_fixture)
{
	BOOST_REQUIRE(write_sealed("slot", "first").status == res::save_status::ok);
	const std::string parked = "slot.sav.corrupt.0123456789abcdef.old";
	std::ofstream(saves() / parked, std::ios::binary) << "left";
	BOOST_REQUIRE(fs::exists(saves() / parked));
	res::save_service fresh{ tasks, *rs };
	auto handle = fresh.write_enveloped("slot", bytes_of("second"), 1);
	pump();
	BOOST_REQUIRE(handle.status() == ds::task_status::ready);
	BOOST_TEST(!fs::exists(saves() / parked));
	BOOST_TEST(fs::exists(saves() / "slot.sav"));
}

BOOST_FIXTURE_TEST_CASE(WhenTheDamagedFileCannotBeMovedAfterTheOldOneWasParked_TheOldOneIsPutBack, save_fixture)
{
	BOOST_REQUIRE(write_sealed("slot", "first").status == res::save_status::ok);
	BOOST_REQUIRE(write_sealed("slot", "second").status == res::save_status::ok);
	change_byte(saves() / "slot.sav", res::k_save_header_bytes);
	std::ofstream(saves() / "slot.sav.corrupt", std::ios::binary | std::ios::trunc) << "the older damaged one";

	service.set_stage_hook_for_tests([this](res::save_stage at) {
		if (at == res::save_stage::set_aside_parked) fs::remove(saves() / "slot.sav");
	});
	const res::load_result loaded = load("slot");
	service.set_stage_hook_for_tests({});

	BOOST_TEST(loaded.status == res::load_status::ok_from_backup);
	BOOST_TEST(read_file(saves() / "slot.sav.corrupt") == "the older damaged one");
	for (const std::string& name : names_in(saves())) BOOST_TEST(!name.ends_with(".old"));
}

// Two io threads, as in the engine (the other fixture runs its tasks by hand, one at a time, and proves nothing about order).
namespace {

struct threaded_save_fixture
{
	threaded_save_fixture()
	{
		BOOST_REQUIRE(rs.add_mount(res::mount{ res::tag::user, { dir.path() }, res::mount_access::read_write }));
	}

	static ds::task_system_config config()
	{
		ds::task_system_config result;
		result.mode = ds::policy::threaded;
		result.io_threads = 2;
		return result;
	}

	// The first discard or write to start is held up, the way a slow disk or a preempted thread would hold it.
	void slow_first_task_of(std::string_view what)
	{
		service.set_task_start_hook_for_tests([what = std::string(what), slowed = std::make_shared<std::atomic<bool>>(false)](std::string_view started) {
			if (started == what && !slowed->exchange(true)) std::this_thread::sleep_for(std::chrono::milliseconds(200));
		});
	}

	std::string loaded_text(std::string_view slot)
	{
		auto handle = service.read(slot);
		service.flush();
		BOOST_REQUIRE(handle.status() == ds::task_status::ready);
		const res::load_result& loaded = handle.get();
		return std::string(reinterpret_cast<const char*>(loaded.bytes.data()), loaded.bytes.size());
	}

	fs::path saves() const { return dir.path() / "saves"; }

	static bool make_folders()
	{
		std::filesystem::create_directories("./res");
		std::filesystem::create_directories("./sandbox");
		return true;
	}

	const bool folders_made = make_folders();
	test_util::temp_dir dir{ "res_save_service_order" };
	ds::task_system tasks{ config() };
	res::resource_system rs{ tasks };
	res::save_service service{ tasks, rs };
};

}

BOOST_FIXTURE_TEST_CASE(ASaveCalledAfterASlowDiscard_RunsAfterIt_ForASlotOfANewerBuild, threaded_save_fixture)
{
	auto first = service.write_enveloped("slot", bytes_of("old"), 1);
	service.flush();
	BOOST_REQUIRE(first.get().status == res::save_status::ok);
	std::string newer = read_file(saves() / "slot.sav");
	newer[4] = 2;
	std::ofstream(saves() / "slot.sav", std::ios::binary | std::ios::trunc) << newer;

	slow_first_task_of("discard");
	auto discarding = service.discard("slot");
	auto writing = service.write_enveloped("slot", bytes_of("new"), 1);
	service.flush();
	service.set_task_start_hook_for_tests({});

	BOOST_REQUIRE(discarding.status() == ds::task_status::ready && writing.status() == ds::task_status::ready);
	BOOST_TEST(discarding.get().status == res::save_status::ok);
	BOOST_TEST(writing.get().status == res::save_status::ok);
	BOOST_TEST(loaded_text("slot") == "new");
}

BOOST_FIXTURE_TEST_CASE(ASaveCalledAfterASlowDiscard_DoesNotMakeTheDiscardedFileItsBackup, threaded_save_fixture)
{
	auto first = service.write_enveloped("slot", bytes_of("old"), 1);
	service.flush();
	BOOST_REQUIRE(first.get().status == res::save_status::ok);

	slow_first_task_of("discard");
	auto discarding = service.discard("slot");
	auto writing = service.write_enveloped("slot", bytes_of("new"), 1);
	service.flush();
	service.set_task_start_hook_for_tests({});

	BOOST_REQUIRE(discarding.status() == ds::task_status::ready && writing.status() == ds::task_status::ready);
	BOOST_TEST(discarding.get().status == res::save_status::ok);
	BOOST_TEST(discarding.get().bytes == 1u);
	BOOST_TEST(writing.get().status == res::save_status::ok);
	BOOST_TEST(!writing.get().backup_made);
	BOOST_TEST(!fs::exists(saves() / "slot.sav.bak"));
	BOOST_TEST(loaded_text("slot") == "new");
}

BOOST_FIXTURE_TEST_CASE(ADiscardCalledAfterASlowSave_RunsAfterIt_AndLeavesTheSlotFree, threaded_save_fixture)
{
	slow_first_task_of("write");
	auto writing = service.write_enveloped("slot", bytes_of("new"), 1);
	auto discarding = service.discard("slot");
	service.flush();
	service.set_task_start_hook_for_tests({});

	BOOST_REQUIRE(discarding.status() == ds::task_status::ready && writing.status() == ds::task_status::ready);
	BOOST_TEST(writing.get().status == res::save_status::ok);
	BOOST_TEST(discarding.get().bytes == 1u);
	BOOST_TEST(!fs::exists(saves() / "slot.sav"));
}

BOOST_FIXTURE_TEST_CASE(TheStampOfADiscard_IsAboveEveryCopyThereIs_WhateverTheClockSays, save_fixture)
{
	const auto stamp_of = [](const std::string& name) { return name.substr(name.size() - res::save_service::k_discard_stamp_digits); };
	const auto copies = [&] {
		std::vector<std::string> found;
		for (const std::string& name : names_in(saves())) {
			if (name.starts_with("slot.sav.discarded.")) found.push_back(name);
		}
		return found;
	};
	for (const char* far_ahead : { "fffffffffff00", "fffffffffff01", "fffffffffff02" }) {
		BOOST_REQUIRE(write_sealed("slot", far_ahead).status == res::save_status::ok);
		fs::rename(saves() / "slot.sav", saves() / (std::string("slot.sav.discarded.") + far_ahead));
	}
	BOOST_REQUIRE(write_sealed("slot", "live").status == res::save_status::ok);
	auto handle = service.discard("slot");
	pump();
	BOOST_REQUIRE(handle.status() == ds::task_status::ready);
	BOOST_TEST(handle.get().bytes == 1u);

	const std::vector<std::string> kept = copies();
	BOOST_REQUIRE(kept.size() == 3u);
	BOOST_TEST(stamp_of(kept.back()) == "fffffffffff03");
	BOOST_TEST(stamp_of(kept.front()) == "fffffffffff01");
	BOOST_TEST(res::open_save(bytes_of(read_file(saves() / kept.back()))).status == res::envelope_status::ok);
}

BOOST_FIXTURE_TEST_CASE(ADiscardWithoutAFreeStamp_IsAnErrorAndMovesNothing, save_fixture)
{
	BOOST_REQUIRE(write_sealed("slot", "live").status == res::save_status::ok);
	std::ofstream(saves() / "slot.sav.discarded.fffffffffffff", std::ios::binary) << "last";
	auto handle = service.discard("slot");
	pump();
	BOOST_REQUIRE(handle.status() == ds::task_status::ready);
	BOOST_TEST(handle.get().status == res::save_status::io_error);
	BOOST_TEST(fs::exists(saves() / "slot.sav"));
	BOOST_TEST(read_file(saves() / "slot.sav.discarded.fffffffffffff") == "last");
}

BOOST_FIXTURE_TEST_CASE(OnlyAFileOfTheServiceCountsAsADiscardedCopy_NotASlotThatLooksLikeOne, save_fixture)
{
	BOOST_REQUIRE(write_sealed("a", "live a").status == res::save_status::ok);
	BOOST_REQUIRE(write_sealed("a.sav.discarded.000", "a lookalike").status == res::save_status::ok);
	for (int i = 0; i < 5; ++i) {
		BOOST_REQUIRE(write_sealed("a", "again").status == res::save_status::ok);
		auto handle = service.discard("a");
		pump();
		BOOST_REQUIRE(handle.status() == ds::task_status::ready);
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}
	BOOST_TEST(text_of(load("a.sav.discarded.000").bytes) == "a lookalike");
}

BOOST_FIXTURE_TEST_CASE(OnlyTheLastThreeDiscardedCopiesOfASlotAreKept, save_fixture)
{
	for (int i = 0; i < 5; ++i) {
		BOOST_REQUIRE(write_sealed("slot", "v" + std::to_string(i)).status == res::save_status::ok);
		BOOST_REQUIRE(write_sealed("slot", "w" + std::to_string(i)).status == res::save_status::ok);
		auto handle = service.discard("slot");
		pump();
		service.flush();
		BOOST_REQUIRE(handle.status() == ds::task_status::ready);
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	std::vector<std::string> kept;
	for (const std::string& name : names_in(saves())) {
		if (name.starts_with("slot.sav.discarded.")) kept.push_back(name);
	}
	BOOST_REQUIRE(kept.size() == 3u);
	const auto game_text = [&](const std::string& name) {
		const std::vector<std::byte> file = bytes_of(read_file(saves() / name));
		const res::opened_save opened = res::open_save(file);
		return std::string(reinterpret_cast<const char*>(opened.bytes.data()), opened.bytes.size());
	};
	BOOST_TEST(game_text(kept[0]) == "w2");
	BOOST_TEST(game_text(kept[2]) == "w4");
	const auto backups = std::ranges::count_if(names_in(saves()), [](const std::string& name) { return name.starts_with("slot.sav.bak.discarded."); });
	BOOST_TEST(backups == 3);
}

BOOST_AUTO_TEST_SUITE_END()
