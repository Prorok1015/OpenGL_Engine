#include <boost/test/unit_test.hpp>
#include "edt_game_package.h"
#include "edt_package_archive.h"
#include "edt_game_package_ports.h"
#include <snk/resource/res_pack_writer.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <stop_token>
#include <string>
#include <system_error>
#include <vector>
#ifndef _WIN32
#include <stdlib.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {

#ifdef _WIN32
const std::string k_exe = "My Game.exe";
#else
const std::string k_exe = "My Game";
#endif

void write(const fs::path& file, const std::string& text)
{
	fs::create_directories(file.parent_path());
	std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
}

std::string read(const fs::path& file)
{
	std::ifstream in(file, std::ios::binary);
	return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::map<std::string, std::string> contents(const fs::path& root)
{
	std::map<std::string, std::string> files;
	std::error_code ec;
	if (!fs::exists(root, ec)) return files;
	for (const auto& entry : fs::recursive_directory_iterator(root)) {
		if (entry.is_regular_file()) files[fs::relative(entry.path(), root).generic_string()] = read(entry.path());
	}
	return files;
}

struct package_fixture
{
	package_fixture()
	{
		root = fs::temp_directory_path() / std::format("snk_package_{:08x}", std::random_device{}());
		request.root = root / "project";
		request.project_name = "My Game";
		request.runtime_modules = { "game" };
		request.output = root / "out";
		request.sdk_dir = root / "sdk";
		request.engine_resources = root / "engine_res";
		request.content_roots = { request.root / "res" };
		request.beside_exe = { root / "editor" / "THIRD_PARTY_NOTICES.md" };
		write(request.sdk_dir / "snake_sdk_staticTargets.cmake", "");
		write(request.beside_exe.front(), "notices");
		write(request.root / "code" / "src" / "game.cpp", "one");
		write(request.root / "code" / "CMakePresets.json",
			R"({"version":3,"configurePresets":[{"name":"shipping"}],"buildPresets":[{"name":"shipping","configurePreset":"shipping"}]})");
		write(root / "built" / "game", "executable 1");

		ports.build_module = [this](std::stop_token) {
			steps.emplace_back("module");
			return fail_at == "module" ? std::string("no module") : std::string{};
		};
		ports.build_host = [this](std::stop_token) -> std::variant<fs::path, std::string> {
			steps.emplace_back("host");
			if (fail_at == "host") return std::string("no host");
			return root / "built" / "game";
		};
		ports.cook = [this](const fs::path& pack, std::stop_token) {
			steps.emplace_back("cook");
			gck::cook_report report;
			if (fail_at == "cook") return report;
			res::pack_writer writer(pack);
			BOOST_REQUIRE_EQUAL(writer.finish("0.0.0", "{}"), "");
			report.status = gck::cook_status::ok;
			return report;
		};
		ports.trial_run = [this](const fs::path&, std::stop_token) {
			steps.emplace_back("run");
			return fail_at == "run" ? std::string("did not start") : std::string{};
		};
		ports.on_stage = [this](edt::package_stage stage) {
			if (cancel_at && *cancel_at == stage) stop.request_stop();
		};
	}

	~package_fixture()
	{
		std::error_code ec;
		fs::remove_all(root, ec);
	}

	edt::package_result package()
	{
		steps.clear();
		return edt::package_game(request, ports, stop.get_token());
	}

	fs::path folder() const { return request.output / "My Game"; }

	fs::path root;
	edt::package_request request;
	edt::package_ports ports;
	std::vector<std::string> steps;
	std::string fail_at;
	std::optional<edt::package_stage> cancel_at;
	std::stop_source stop;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtGamePackageTests, package_fixture)

BOOST_AUTO_TEST_CASE(APackageIsTheGameItsPackAndWhatGoesBesideIt)
{
	const edt::package_result result = package();
	BOOST_REQUIRE_MESSAGE(result.code == edt::k_package_done, result.message);
	BOOST_TEST((steps == std::vector<std::string>{ "module", "host", "cook", "run" }));
	BOOST_TEST(read(folder() / k_exe) == "executable 1");
	BOOST_TEST(fs::is_regular_file(folder() / "My Game.pak"));
	BOOST_TEST(read(folder() / "THIRD_PARTY_NOTICES.md") == "notices");
	BOOST_TEST(fs::is_regular_file(request.output / "report.json"));
	BOOST_TEST(!fs::exists(request.output / ".snk-package-staging"));

	// Again: the earlier package is replaced.
	write(root / "built" / "game", "executable 2");
	BOOST_TEST(package().code == edt::k_package_done);
	BOOST_TEST(read(folder() / k_exe) == "executable 2");
	BOOST_TEST(!fs::exists(request.output / ".previous-My Game"));
}

BOOST_AUTO_TEST_CASE(AFailureOrACancelAtAnyStepKeepsThePreviousPackage)
{
	BOOST_REQUIRE_EQUAL(package().code, edt::k_package_done);
	const auto before = contents(folder());
	write(root / "built" / "game", "executable 2");
	const std::map<std::string, int> codes{ { "module", edt::k_package_build }, { "host", edt::k_package_build },
		{ "cook", edt::k_package_data }, { "run", edt::k_package_run } };
	for (const auto& [step, code] : codes) {
		fail_at = step;
		const edt::package_result result = package();
		BOOST_TEST(result.code == code, step << ": " << result.message);
		BOOST_TEST((contents(folder()) == before), step);
		BOOST_TEST(!fs::exists(request.output / ".snk-package-staging"));
	}
	fail_at.clear();
	request.archive = true;
	for (const auto stage : { edt::package_stage::module_build, edt::package_stage::host_build, edt::package_stage::cook,
			edt::package_stage::assemble, edt::package_stage::trial_run, edt::package_stage::archive }) {
		cancel_at = stage;
		stop = std::stop_source{};
		const edt::package_result result = package();
		BOOST_TEST(result.cancelled, static_cast<int>(stage));
		BOOST_TEST((contents(folder()) == before));
	}
}

BOOST_AUTO_TEST_CASE(TheArchiveLiesBesideTheFolderAndOnlyItsOwnIsReplaced)
{
	request.archive = true;
	request.version = "1.2.3";
	const fs::path archive = request.output
		/ edt::package_archive_name("My Game", "1.2.3", edt::package_platform(), edt::platform_archive_format());

	edt::package_result result = package();
	BOOST_TEST_REQUIRE(result.code == edt::k_package_done, result.message);
	BOOST_TEST(result.archive == archive);
	BOOST_TEST(edt::is_package_archive(archive, "My Game"));
	BOOST_TEST(!edt::is_package_archive(archive, "Other"));
	BOOST_TEST(package().code == edt::k_package_done);

	write(archive, "a player's own file");
	result = package();
	BOOST_TEST(result.code == edt::k_package_refused, result.message);
	BOOST_TEST(steps.empty());
	BOOST_TEST(read(archive) == "a player's own file");
}

BOOST_AUTO_TEST_CASE(EachFormatNamesItsFilesBelowTheGamesFolder)
{
	const fs::path packed = root / "packed";
	write(packed / "Игра", "program");
	write(packed / "Игра.pak", "data");
	for (const auto format : { edt::archive_format::zip, edt::archive_format::tar_gz }) {
		const fs::path file = root / edt::package_archive_name("game", "", "any", format);
		BOOST_TEST(edt::write_package_archive(packed, "Игра", "Игра", file, format, {}) == "");
		BOOST_TEST(edt::is_package_archive(file, "Игра"));
	}
	BOOST_TEST(read(root / "game-any.zip").find("Игра/Игра.pak") != std::string::npos);
	fs::create_directories(packed / "folder");
	BOOST_TEST(edt::write_package_archive(packed, "Игра", "Игра", root / "no.zip", edt::archive_format::zip, {}) != "");
}

BOOST_AUTO_TEST_CASE(AFileOfSeveralPiecesIsWrittenAndACancelBetweenThemStops)
{
	const fs::path packed = root / "packed";
	write(packed / "Game.pak", std::string(10000, 'a'));
	for (const auto format : { edt::archive_format::zip, edt::archive_format::tar_gz }) {
		edt::archive_limits limits{ .chunk = 1024, .deflate_whole = 4096 };
		int pieces = 0;
		limits.on_piece = [&pieces] { ++pieces; };
		const fs::path file = root / edt::package_archive_name("game", "", "any", format);
		BOOST_TEST(edt::write_package_archive(packed, "Game", "Game", file, format, {}, limits) == "");
		BOOST_TEST(edt::is_package_archive(file, "Game"));
		BOOST_TEST(pieces >= 10);

		std::stop_source halfway;
		pieces = 0;
		limits.on_piece = [&] { if (++pieces == 5) halfway.request_stop(); };
		BOOST_TEST(edt::write_package_archive(packed, "Game", "Game", file, format, halfway.get_token(), limits) == "cancelled");
		BOOST_TEST(pieces == 5);
	}
}

BOOST_AUTO_TEST_CASE(TheCppRuntimeIsEveryReleaseDllOfItBesideTheEditor)
{
	const fs::path bin = root / "editor" / "bin";
	for (const char* name : { "msvcp140.dll", "msvcp140_1.dll", "MSVCP140_ATOMIC_WAIT.dll", "vcruntime140.dll", "concrt140.dll",
		"msvcp140d.dll", "msvcp140d_atomic_wait.dll", "vcruntime140_1d.dll", "msvcp140_1.pdb", "snk_engine.dll", "editor.exe" }) {
		write(bin / name, name);
	}
	std::vector<std::string> names;
	for (const fs::path& file : edt::cpp_runtime_files(bin)) names.push_back(file.filename().string());
	// vcruntime140_1.dll is not there: it is listed for the refusal that names it.
	const std::vector<std::string> expected{ "msvcp140.dll", "vcruntime140.dll", "vcruntime140_1.dll", "MSVCP140_ATOMIC_WAIT.dll",
		"concrt140.dll", "msvcp140_1.dll" };
	BOOST_TEST(names == expected, boost::test_tools::per_element());

	request.beside_exe = edt::cpp_runtime_files(bin);
	const edt::package_result refused = package();
	BOOST_TEST(refused.code == edt::k_package_refused);
	BOOST_TEST(refused.message.find("vcruntime140_1.dll") != std::string::npos, refused.message);
	BOOST_TEST(refused.message.find("release C++ runtime") != std::string::npos, refused.message);

	write(bin / "vcruntime140_1.dll", "one more");
	BOOST_REQUIRE_EQUAL(package().code, edt::k_package_done);
	BOOST_TEST(read(folder() / "MSVCP140_ATOMIC_WAIT.dll") == "MSVCP140_ATOMIC_WAIT.dll");
	const edt::package_result again = package();
	BOOST_TEST(again.code == edt::k_package_done, again.message);
}

BOOST_AUTO_TEST_CASE(AFolderThatIsNotAnEarlierPackageIsLeftAsItIs)
{
	write(folder() / "my notes.txt", "mine");
	edt::package_result result = package();
	BOOST_TEST(result.code == edt::k_package_refused);
	BOOST_TEST(steps.empty());
	BOOST_TEST(read(folder() / "my notes.txt") == "mine");

	// A package with a file of the person's in it is not ours to remove either.
	fs::remove_all(folder());
	BOOST_REQUIRE_EQUAL(package().code, edt::k_package_done);
	write(folder() / "save.dat", "mine");
	result = package();
	BOOST_TEST(result.code == edt::k_package_refused);
	BOOST_TEST(read(folder() / "save.dat") == "mine");

	// An empty folder is taken.
	fs::remove_all(folder());
	fs::create_directories(folder());
	BOOST_TEST(package().code == edt::k_package_done);
	// The output itself is never cleared.
	write(request.output / "other.txt", "mine");
	BOOST_TEST(package().code == edt::k_package_done);
	BOOST_TEST(read(request.output / "other.txt") == "mine");
}

BOOST_AUTO_TEST_CASE(APackageSetAsideByAnInterruptedRunIsPutBack)
{
	BOOST_REQUIRE_EQUAL(package().code, edt::k_package_done);
	const auto before = contents(folder());
	// As a process killed between the two renames leaves it.
	fs::rename(folder(), request.output / ".previous-My Game");
	fail_at = "module";
	BOOST_TEST(package().code == edt::k_package_build);
	BOOST_TEST((contents(folder()) == before));
	BOOST_TEST(!fs::exists(request.output / ".previous-My Game"));
}

BOOST_AUTO_TEST_CASE(RefusalsBeforeAnythingIsBuilt)
{
	const auto refused = [this](std::string_view named) {
		const edt::package_result result = package();
		BOOST_TEST(result.code == edt::k_package_refused, result.message);
		BOOST_TEST(result.message.find(named) != std::string::npos, result.message);
		BOOST_TEST(steps.empty());
	};
	request.platforms = { "amiga" };
	refused("platforms");
	request.platforms = { edt::package_platform() };
	request.runtime_modules = { "game", "other" };
	refused("runtime module");
	request.runtime_modules = { "game" };
	fs::remove(request.sdk_dir / "snake_sdk_staticTargets.cmake");
	refused("static engine");
	write(request.sdk_dir / "snake_sdk_staticTargets.cmake", "");
	request.version = "1.0";
	refused("package.version");
	request.version = "1.0.0";
	request.icon = root / "none.ico";
	refused("package.icon");
	request.icon.reset();
	request.output = request.root / "res" / "out";
	refused("res");
	request.output = root / "out";
	ports.is_running = [](const fs::path&) { return true; };
	fs::create_directories(folder());
	refused("running");
}

BOOST_AUTO_TEST_CASE(AProjectWithoutTheShippingPresetIsRefusedBeforeItsBuild)
{
	const fs::path presets = request.root / "code" / "CMakePresets.json";
	const fs::path user_presets = request.root / "code" / "CMakeUserPresets.json";
	const std::string with_shipping = read(presets);

	write(presets, R"({"version":3,"configurePresets":[{"name":"release"}],"buildPresets":[{"name":"release"}]})");
	edt::package_result result = package();
	BOOST_TEST(result.code == edt::k_package_refused, result.message);
	BOOST_TEST(result.message.find("shipping") != std::string::npos, result.message);
	BOOST_TEST(steps.empty());

	write(presets, R"({"version":3,"configurePresets":[{"name":"shipping"}]})");
	BOOST_TEST(package().code == edt::k_package_refused);

	write(user_presets, with_shipping);
	BOOST_TEST(package().code == edt::k_package_done);
	fs::remove(user_presets);

	write(presets, R"({"version":4,"include":["team.json"]})");
	BOOST_TEST(package().code == edt::k_package_done);

	fs::remove(presets);
	BOOST_TEST(package().code == edt::k_package_refused);
}

BOOST_AUTO_TEST_CASE(WhatIsNotThisCommandsOwnInTheOutputIsNeverTouched)
{
	const auto refused_keeping = [this](const fs::path& file) {
		write(file, "mine");
		const edt::package_result result = package();
		BOOST_TEST(result.code == edt::k_package_refused, result.message);
		BOOST_TEST(steps.empty());
		BOOST_TEST(read(file) == "mine");
		fs::remove_all(file);
	};
	refused_keeping(request.output / ".snk-package-staging" / "notes.txt");
	refused_keeping(request.output / "report.md");
	refused_keeping(request.output / "report.json");
	// Its own reports of an earlier run are replaced.
	BOOST_TEST(package().code == edt::k_package_done);
	BOOST_TEST(package().code == edt::k_package_done);

	for (const char* name : { "report.json", "Report.MD" }) {
		request.project_name = name;
		BOOST_TEST(package().code == edt::k_package_refused, name);
	}

	// A leading dot is cut from the name, so such a project cannot reach the folders this command keeps for itself.
	const auto earlier = contents(folder());
	write(request.output / ".previous" / "notes.txt", "mine");
	request.project_name = ".previous";
	const edt::package_result dotted = package();
	BOOST_TEST(dotted.code == edt::k_package_done, dotted.message);
	BOOST_TEST((dotted.folder == request.output / "previous"));
	BOOST_TEST(read(request.output / ".previous" / "notes.txt") == "mine");
	BOOST_TEST((contents(request.output / "My Game") == earlier));
}

BOOST_AUTO_TEST_CASE(WhatAnInterruptedRemovalLeftDoesNotBlockTheNextRun)
{
	BOOST_REQUIRE_EQUAL(package().code, edt::k_package_done);
	// Some files of the earlier package, without its executable or pack.
	write(request.output / ".previous-My Game" / "THIRD_PARTY_NOTICES.md", "old");
	const edt::package_result result = package();
	BOOST_TEST(result.code == edt::k_package_done, result.message);
	BOOST_TEST(!fs::exists(request.output / ".previous-My Game"));

	// An empty folder beside the package that was set aside: the package comes back.
	const auto before = contents(folder());
	fs::rename(folder(), request.output / ".previous-My Game");
	fs::create_directories(folder());
	fail_at = "module";
	BOOST_TEST(package().code == edt::k_package_build);
	BOOST_TEST((contents(folder()) == before));

	// A file of the person's in what was set aside stays.
	fail_at.clear();
	write(request.output / ".previous-My Game" / "mine.txt", "mine");
	BOOST_TEST(package().code == edt::k_package_refused);
	BOOST_TEST(read(request.output / ".previous-My Game" / "mine.txt") == "mine");
}

BOOST_AUTO_TEST_CASE(AStagingFolderLeftByAKilledRunIsFinishedOff)
{
	const fs::path staging = request.output / ".snk-package-staging";
	write(staging / "made-by-package-game", "");
	write(staging / "My Game" / "half.pak", "half");
	const edt::package_result result = package();
	BOOST_TEST(result.code == edt::k_package_done, result.message);
	BOOST_TEST(!fs::exists(staging));

#ifndef _WIN32
	// A removal that stops half way: the folder stays known as ours, and the run after it goes through.
	if (::getuid() == 0) return;
	write(staging / "made-by-package-game", "");
	write(staging / "held" / "file", "x");
	fs::permissions(staging / "held", fs::perms::owner_read | fs::perms::owner_exec);
	BOOST_TEST(package().code == edt::k_package_refused);
	BOOST_TEST(fs::is_regular_file(staging / "made-by-package-game"));
	fs::permissions(staging / "held", fs::perms::owner_all);
	BOOST_TEST(package().code == edt::k_package_done);
#endif
}

BOOST_AUTO_TEST_CASE(ARefusedCookKeepsItsOwnExitCode)
{
	ports.cook = [](const fs::path&, std::stop_token) {
		gck::cook_report report;
		report.problems.push_back({ gck::severity::error, gck::problem_kind::project, "", "", "no project", {} });
		return report;
	};
	BOOST_TEST(package().code == edt::k_package_refused);
}

BOOST_AUTO_TEST_CASE(OnePackagingOfAProjectAtATime)
{
	fs::create_directories(request.root);
	std::string why;
	{
		const auto first = edt::lock_packaging(request.root, why);
		BOOST_REQUIRE_MESSAGE(first.has_value(), why);
		BOOST_TEST(!edt::lock_packaging(request.root, why).has_value());
		BOOST_TEST(!why.empty());
	}
	BOOST_TEST(edt::lock_packaging(request.root, why).has_value());
}

#ifndef _WIN32
// A shell script stands for the packaged game: a real process with its real limit and environment.
BOOST_AUTO_TEST_CASE(TheTrialRunHasALimitAndNoSdkVariable)
{
	const auto game = [this](const std::string& body) {
		const fs::path script = root / "staged" / "game" / "game.sh";
		write(script, "#!/bin/sh\n" + body + "\n");
		fs::permissions(script, fs::perms::owner_all);
		return script;
	};
	BOOST_TEST(edt::trial_run_game(game("test \"$1\" = --headless"), {}) == "");
	::setenv("SNAKE_SDK_DIR", "/somewhere", 1);
	BOOST_TEST(edt::trial_run_game(game("test -z \"$SNAKE_SDK_DIR\""), {}) == "");
	::unsetenv("SNAKE_SDK_DIR");
	const std::string slow = edt::trial_run_game(game("sleep 30"), {}, std::chrono::seconds(1));
	BOOST_TEST(slow.find("within 1 s") != std::string::npos, slow);
	const std::string failed = edt::trial_run_game(game("echo broken; exit 3"), {});
	BOOST_TEST(failed.find("exited with 3") != std::string::npos, failed);
	BOOST_TEST(failed.find("broken") != std::string::npos, failed);
}
#endif

BOOST_AUTO_TEST_CASE(SourcesThatMovedWhileTheGameWasBuiltAreRefused)
{
	ports.build_host = [this](std::stop_token) -> std::variant<fs::path, std::string> {
		write(request.root / "code" / "src" / "game.cpp", "another one");
		return root / "built" / "game";
	};
	const edt::package_result result = package();
	BOOST_TEST(result.code == edt::k_package_refused);
	BOOST_TEST(result.message.find("sources") != std::string::npos);
	BOOST_TEST(!fs::exists(folder()));
}

BOOST_AUTO_TEST_SUITE_END()
