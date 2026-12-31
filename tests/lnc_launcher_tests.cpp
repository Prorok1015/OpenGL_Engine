#include <boost/test/unit_test.hpp>
#include <snk/launcher/lnc_install_store.h>
#include <snk/launcher/lnc_release_list.h>
#include <snk/launcher/lnc_version.h>
#include "test_temp_dir.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

namespace {
	namespace fs = std::filesystem;

	const std::string k_hash(64, 'a');

	std::string asset(const std::string& tag, const std::string& name, const std::string& extra = {})
	{
		return R"({"name":")" + name + R"(","size":7,"browser_download_url":"https://github.com/Prorok1015/OpenGL_Engine/releases/download/)"
			+ tag + "/" + name + "\"" + extra + "}";
	}

	std::string release(const std::string& tag, const std::string& assets, const std::string& extra = {})
	{
		return R"({"tag_name":")" + tag + R"(","body":"notes","published_at":"2027-01-01T00:00:00Z","assets":[)" + assets + "]" + extra + "}";
	}

	std::string package(const std::string& tag, const std::string& extra = {})
	{
		return asset(tag, "Snake-" + tag + "-windows-x64.zip", extra);
	}

	void write(const fs::path& file)
	{
		fs::create_directories(file.parent_path());
		std::ofstream(file) << "x";
	}

	struct store_fixture
	{
		test_util::temp_dir dir{ "lnc_store" };
		test_util::temp_dir bin{ "lnc_bin" };
		lnc::install_store store{ dir.path() };

		std::string install(const std::string& tag)
		{
			std::string error;
			const auto folder = store.begin_install(tag, error);
			if (!folder) return error;
			const fs::path version = *folder / "Snake" / tag;
			write(version / "bin" / "editor.exe");
			write(version / "projects" / "sandbox" / "project.snkproj");
			write(version / "projects" / "sandbox" / "main.desc");
			write(version / "data" / "templates" / "projects" / "empty" / "project.snkproj");
			return store.finish_install(tag);
		}

		lnc::removal remove(const std::string& tag)
		{
			return store.remove(tag, [this](const fs::path& folder) {
				std::error_code error;
				fs::rename(folder, bin.path() / folder.filename(), error);
				return error ? error.message() : std::string{};
			});
		}

		fs::path in_version(const std::string& path) const { return dir.path() / "v0.4.0" / path; }
	};
}

BOOST_AUTO_TEST_SUITE(LauncherVersionTests)

BOOST_AUTO_TEST_CASE(Tag_TakesReleasesAndCandidatesOnly)
{
	BOOST_TEST(lnc::parse_tag("v0.4.0").has_value());
	BOOST_REQUIRE(lnc::parse_tag("v0.5.0-rc.2").has_value());
	BOOST_TEST(lnc::parse_tag("v0.5.0-rc.2")->candidate.value() == 2);
	for (const char* bad : { "", "v", "0.4.0", "v0.4", "v0.4.0.1", "v0.4.0-", "v0.4.0-rc.", "v0.4.0-rc.1x", "v0.4.0-beta.1", "v00.4.0",
			 "v0.4.-1", "v0.4.0/..", "v99999999999.0.0" }) {
		BOOST_TEST(!lnc::parse_tag(bad).has_value(), bad);
	}
}

BOOST_AUTO_TEST_CASE(Order_PutsACandidateBeforeItsRelease)
{
	const auto at = [](const char* tag) { return lnc::parse_tag(tag).value(); };
	BOOST_TEST((at("v0.5.0-rc.1") < at("v0.5.0-rc.2")));
	BOOST_TEST((at("v0.5.0-rc.2") < at("v0.5.0")));
	BOOST_TEST((at("v0.4.9") < at("v0.5.0-rc.1")));
	BOOST_TEST((at("v0.9.0") < at("v0.10.0")));
}

BOOST_AUTO_TEST_CASE(Project_IsComparedByMajorAndMinor)
{
	const auto editor = lnc::parse_tag("v0.4.1").value();
	const auto fit = [&](const char* engine) {
		return lnc::compare_project(lnc::project_version(std::string(R"({"engine_version":")") + engine + "\"}").value(), editor);
	};
	BOOST_TEST((fit("0.4.0") == lnc::project_fit::same));
	BOOST_TEST((fit("0.4.7") == lnc::project_fit::same));
	BOOST_TEST((fit("0.3.9") == lnc::project_fit::project_older));
	BOOST_TEST((fit("0.5.0") == lnc::project_fit::project_newer));
}

BOOST_AUTO_TEST_CASE(Project_WithoutAVersionIsNotGuessed)
{
	for (const char* bad : { "", "[]", "{}", R"({"engine_version":4})", R"({"engine_version":"0.4"})", "{" }) {
		BOOST_TEST(!lnc::project_version(bad).has_value(), bad);
	}
}

BOOST_AUTO_TEST_CASE(VersionForAProject_IsTheInstalledOneFirst)
{
	const auto known = [](const char* tag, bool installed) {
		const auto version = lnc::parse_tag(tag).value();
		return lnc::known_version{ tag, version, installed, version.candidate.has_value() };
	};
	const std::vector<lnc::known_version> all{ known("v0.5.0", true), known("v0.4.2", false), known("v0.4.1", true), known("v0.4.0", true),
		known("v0.3.1-rc.1", false), known("v0.3.0", false) };
	const auto tag_for = [&](lnc::release_version project) {
		const auto found = lnc::version_for(project, all);
		return found ? found->tag : std::string("none");
	};
	BOOST_TEST(tag_for({ 0, 4, 0, {} }) == "v0.4.1");
	BOOST_TEST(tag_for({ 0, 3, 0, {} }) == "v0.3.0");
	BOOST_TEST(tag_for({ 0, 6, 0, {} }) == "none");
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_AUTO_TEST_SUITE(LauncherReleaseListTests)

BOOST_AUTO_TEST_CASE(List_IsSortedNewestFirst)
{
	const auto list = lnc::parse_release_list("[" + release("v0.3.0", package("v0.3.0")) + "," + release("v0.10.0", package("v0.10.0")) + ","
		+ release("v0.4.0", package("v0.4.0")) + "]");
	BOOST_TEST(list.error == "");
	BOOST_REQUIRE(list.releases.size() == 3u);
	BOOST_TEST(list.releases[0].tag == "v0.10.0");
	BOOST_TEST(list.releases[1].tag == "v0.4.0");
	BOOST_TEST(list.releases[2].tag == "v0.3.0");
}

BOOST_AUTO_TEST_CASE(List_LeavesOutWhatCannotBeInstalled)
{
	const std::string elsewhere = R"({"name":"Snake-v0.7.0-windows-x64.zip","size":7,"browser_download_url":"https://example.com/a.zip"})";
	const auto list = lnc::parse_release_list("[1," + release("nightly", package("nightly")) + "," + release("v0.5.0", "") + ","
		+ release("v0.6.0", package("v0.6.0"), R"(,"draft":true)") + "," + release("v0.7.0", elsewhere) + "]");
	BOOST_TEST(list.error == "");
	BOOST_TEST(list.releases.empty());
}

BOOST_AUTO_TEST_CASE(List_TakesTheDigestAndTheSums)
{
	const auto list = lnc::parse_release_list("[" + release("v0.4.0", package("v0.4.0", R"(,"digest":"sha256:)" + k_hash + "\"") + ","
		+ asset("v0.4.0", "SHA256SUMS.txt")) + "," + release("v0.3.0", package("v0.3.0", R"(,"digest":null)")) + ","
		+ release("v0.2.0", package("v0.2.0", R"(,"digest":"sha256:short")")) + "]");
	BOOST_REQUIRE(list.releases.size() == 3u);
	BOOST_TEST(list.releases[0].package_sha256 == k_hash);
	BOOST_TEST(list.releases[0].package_size == 7u);
	BOOST_TEST(!list.releases[0].sums_url.empty());
	BOOST_TEST(list.releases[1].package_sha256 == "");
	BOOST_TEST(list.releases[1].sums_url == "");
	BOOST_TEST(list.releases[2].package_sha256 == "");
}

BOOST_AUTO_TEST_CASE(List_MarksCandidates)
{
	const auto list = lnc::parse_release_list("[" + release("v0.5.0-rc.1", package("v0.5.0-rc.1")) + ","
		+ release("v0.4.0", package("v0.4.0"), R"(,"prerelease":true)") + "," + release("v0.3.0", package("v0.3.0")) + "]");
	BOOST_REQUIRE(list.releases.size() == 3u);
	BOOST_TEST(list.releases[0].prerelease);
	BOOST_TEST(list.releases[1].prerelease);
	BOOST_TEST(!list.releases[2].prerelease);
}

BOOST_AUTO_TEST_CASE(List_SaysWhyThereIsNone)
{
	BOOST_TEST(lnc::parse_release_list(R"({"message":"API rate limit exceeded"})").error == "GitHub: API rate limit exceeded");
	BOOST_TEST(!lnc::parse_release_list("<html>").error.empty());
	BOOST_TEST(!lnc::parse_release_list("3").error.empty());
}

BOOST_AUTO_TEST_CASE(Answer_OfAnotherStatusIsNamed)
{
	BOOST_TEST(lnc::parse_release_answer(200, "[" + release("v0.4.0", package("v0.4.0")) + "]").releases.size() == 1u);
	BOOST_TEST(lnc::parse_release_answer(403, R"({"message":"API rate limit exceeded"})").error == "GitHub: API rate limit exceeded (403)");
	const auto proxy = lnc::parse_release_answer(407, "<html>");
	BOOST_TEST(proxy.releases.empty());
	BOOST_TEST(proxy.error.find("407") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(PackageSum_NeedsBothSourcesToAgree)
{
	const std::string other(64, 'b');
	const auto sum_of = [](const std::string& digest, const std::optional<std::string>& sums) {
		lnc::release_entry entry;
		entry.package_name = "a.zip";
		entry.package_sha256 = digest;
		std::string error;
		const std::string sum = lnc::package_sum(entry, sums, error);
		BOOST_TEST(sum.empty() != error.empty());
		return sum;
	};
	BOOST_TEST(sum_of(k_hash, std::nullopt) == k_hash);
	BOOST_TEST(sum_of(k_hash, "# commit 1\n" + k_hash + "  a.zip\n") == k_hash);
	BOOST_TEST(sum_of("", k_hash + "  a.zip\n") == k_hash);
	BOOST_TEST(sum_of("", std::nullopt) == "");
	BOOST_TEST(sum_of(other, k_hash + "  a.zip\n") == "");
	BOOST_TEST(sum_of(k_hash, k_hash + "  b.zip\n") == "");
}

BOOST_AUTO_TEST_CASE(Sums_FindTheNamedFileOnly)
{
	const std::string other(64, 'b');
	const std::string sums = other + "  Snake-v0.4.0-windows-x64-debug.zip\r\n" + std::string(64, 'A') + " *Snake-v0.4.0-windows-x64.zip\r\n";
	BOOST_TEST(lnc::find_sum(sums, "Snake-v0.4.0-windows-x64.zip").value_or("none") == k_hash);
	BOOST_TEST(!lnc::find_sum(sums, "Snake-v0.3.0-windows-x64.zip").has_value());
	BOOST_TEST(!lnc::find_sum("short  Snake-v0.4.0-windows-x64.zip", "Snake-v0.4.0-windows-x64.zip").has_value());
	BOOST_TEST(!lnc::find_sum("", "a").has_value());
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_FIXTURE_TEST_SUITE(LauncherInstallStoreTests, store_fixture)

BOOST_AUTO_TEST_CASE(Install_PutsVersionsSideBySide)
{
	BOOST_TEST(install("v0.3.0") == "");
	BOOST_TEST(install("v0.4.0") == "");
	const auto versions = store.installed();
	BOOST_REQUIRE(versions.size() == 2u);
	BOOST_TEST(versions[0].tag == "v0.4.0");
	BOOST_TEST(fs::is_regular_file(versions[0].editor));
	BOOST_TEST(versions[1].tag == "v0.3.0");
}

BOOST_AUTO_TEST_CASE(Install_InterruptedIsNotInstalledAndLeavesNothing)
{
	BOOST_TEST(install("v0.3.0") == "");
	std::string error;
	const auto folder = store.begin_install("v0.4.0", error);
	BOOST_REQUIRE(folder.has_value());
	write(*folder / "Snake" / "v0.4.0" / "bin" / "editor.exe");
	write(store.partial_download("v0.4.0"));
	write(store.ready_download("v0.4.0"));

	BOOST_TEST(store.installed().size() == 1u);
	store.remove_leftovers();
	BOOST_TEST(!fs::exists(*folder));
	BOOST_TEST(!fs::exists(store.partial_download("v0.4.0")));
	// Whole and with the right checksum: the next try takes it.
	BOOST_TEST(fs::exists(store.ready_download("v0.4.0")));
	fs::last_write_time(store.ready_download("v0.4.0"), fs::file_time_type::clock::now() - std::chrono::days(8));
	store.remove_leftovers();
	BOOST_TEST(!fs::exists(store.ready_download("v0.4.0")));
	BOOST_TEST(store.installed().size() == 1u);
}

BOOST_AUTO_TEST_CASE(Install_RefusesAPackageOfAnotherVersion)
{
	std::string error;
	const auto folder = store.begin_install("v0.4.0", error);
	BOOST_REQUIRE(folder.has_value());
	write(*folder / "Snake" / "v0.3.0" / "bin" / "editor.exe");
	BOOST_TEST(store.finish_install("v0.4.0") != "");
	BOOST_TEST(store.installed().empty());
}

BOOST_AUTO_TEST_CASE(Install_KeepsTheInstalledVersion)
{
	BOOST_TEST(install("v0.4.0") == "");
	BOOST_TEST(install("v0.4.0") != "");
	BOOST_TEST(store.installed().size() == 1u);
}

BOOST_AUTO_TEST_CASE(NamesThatAreNotVersions_AreRefused)
{
	write(dir.path() / "keep" / "file");
	std::string error;
	BOOST_TEST(!store.begin_install("../v0.4.0", error).has_value());
	BOOST_TEST(error != "");
	BOOST_TEST(remove("keep").error != "");
	BOOST_TEST(remove("..").error != "");
	store.remove_leftovers();
	BOOST_TEST(fs::exists(dir.path() / "keep" / "file"));
}

BOOST_AUTO_TEST_CASE(Remove_TakesOneVersion)
{
	BOOST_TEST(install("v0.3.0") == "");
	BOOST_TEST(install("v0.4.0") == "");
	BOOST_TEST(remove("v0.4.0").error == "");
	BOOST_REQUIRE(store.installed().size() == 1u);
	BOOST_TEST(store.installed()[0].tag == "v0.3.0");
	BOOST_TEST(fs::exists(bin.path() / "v0.4.0" / "bin" / "editor.exe"));
	BOOST_TEST(remove("v0.4.0").error != "");
}

BOOST_AUTO_TEST_CASE(Remove_LeavesAVersionWithAProjectOfThePerson)
{
	for (const char* place : { "NewProject/project.snkproj", "projects/mine/project.snkproj", "bin/deep/er/Game.SNKPROJ" }) {
		BOOST_TEST_INFO(place);
		BOOST_REQUIRE(install("v0.4.0") == "");
		write(in_version(place));
		const lnc::removal outcome = remove("v0.4.0");
		BOOST_TEST(outcome.error != "");
		BOOST_REQUIRE(outcome.persons.size() == 1u);
		BOOST_TEST((outcome.persons[0] == in_version(place)));
		BOOST_TEST(fs::exists(in_version(place)));

		fs::remove(in_version(place));
		BOOST_TEST(remove("v0.4.0").error == "");
		fs::remove_all(bin.path() / "v0.4.0");
	}
}

BOOST_AUTO_TEST_CASE(Remove_LeavesAChangedSandbox)
{
	BOOST_REQUIRE(install("v0.4.0") == "");
	write(in_version("projects/sandbox/.cache/logs/editor.log"));
	write(in_version("projects/sandbox/code/build/game.dll"));
	write(in_version("projects/sandbox/build/bin/game.dll"));
	write(in_version("projects/sandbox/.snk/mcp.json"));
	write(in_version("projects/sandbox/res/build/house.desc"));
	std::ofstream(in_version("projects/sandbox/main.desc"), std::ios::app) << "more";
	const lnc::removal outcome = remove("v0.4.0");
	BOOST_TEST(outcome.error != "");
	BOOST_TEST(outcome.persons.size() == 2u);

	// The same size, another time.
	fs::remove(in_version("projects/sandbox/res/build/house.desc"));
	std::ofstream(in_version("projects/sandbox/main.desc"), std::ios::trunc) << "y";
	fs::last_write_time(in_version("projects/sandbox/main.desc"), fs::file_time_type::clock::now() + std::chrono::hours(1));
	BOOST_TEST(remove("v0.4.0").persons.size() == 1u);

	fs::remove(in_version("projects/sandbox/main.desc"));
	BOOST_TEST(remove("v0.4.0").error == "");
}

BOOST_AUTO_TEST_CASE(Remove_LeavesAVersionItDidNotInstall)
{
	write(in_version("bin/editor.exe"));
	const lnc::removal outcome = remove("v0.4.0");
	BOOST_TEST(outcome.error != "");
	BOOST_REQUIRE(outcome.persons.size() == 1u);
	BOOST_TEST((outcome.persons[0] == dir.path() / "v0.4.0"));
	BOOST_TEST(fs::exists(in_version("bin/editor.exe")));
}

BOOST_AUTO_TEST_CASE(Remove_ThatFailsAtTheBinLeavesTheVersion)
{
	BOOST_REQUIRE(install("v0.4.0") == "");
	BOOST_TEST(store.remove("v0.4.0", [](const fs::path&) { return std::string("no bin"); }).error != "");
	BOOST_REQUIRE(store.installed().size() == 1u);
	BOOST_TEST(!store.installed()[0].damaged);
}

BOOST_AUTO_TEST_CASE(Remove_CutShortIsPutBack)
{
	BOOST_REQUIRE(install("v0.4.0") == "");
	fs::rename(dir.path() / "v0.4.0", dir.path() / ".checked-v0.4.0");
	store.remove_leftovers();
	BOOST_REQUIRE(store.installed().size() == 1u);
	BOOST_TEST(fs::exists(in_version("projects/sandbox/main.desc")));
}

BOOST_AUTO_TEST_CASE(ADamagedVersion_IsShownRemovedAndInstalledAgain)
{
	BOOST_REQUIRE(install("v0.4.0") == "");
	fs::remove(in_version("bin/editor.exe"));
	BOOST_REQUIRE(store.installed().size() == 1u);
	BOOST_TEST(store.installed()[0].damaged);
	BOOST_TEST(store.place_problem("v0.4.0") != "");
	BOOST_TEST(install("v0.4.0") != "");

	BOOST_TEST(remove("v0.4.0").error == "");
	BOOST_TEST(store.place_problem("v0.4.0") == "");
	BOOST_TEST(install("v0.4.0") == "");
	BOOST_TEST(!store.installed()[0].damaged);
}

BOOST_AUTO_TEST_CASE(MoveFolder_TriesAsLongAsItIsTold)
{
	const fs::path from = dir.path() / "from";
	const fs::path to = dir.path() / "to";
	write(from / "file");
	// A folder that is not empty is no place to move to, as one whose files are in use is none to move from.
	write(to / "in_the_way");
	int asked = 0;
	BOOST_TEST(static_cast<bool>(lnc::move_folder(from, to, [&] { return ++asked < 2; })));
	BOOST_TEST(asked == 2);
	BOOST_TEST(fs::exists(from / "file"));

	asked = 0;
	const auto frees = [&] {
		if (++asked == 3) fs::remove_all(to);
		return true;
	};
	BOOST_TEST(!lnc::move_folder(from, to, frees));
	BOOST_TEST(asked == 3);
	BOOST_TEST(fs::exists(to / "file"));
}

BOOST_AUTO_TEST_SUITE_END()
