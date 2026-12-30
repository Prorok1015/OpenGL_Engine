#include <boost/test/unit_test.hpp>
#include <snk/launcher/lnc_install_store.h>
#include <snk/launcher/lnc_release_list.h>
#include <snk/launcher/lnc_version.h>
#include "test_temp_dir.hpp"
#include <filesystem>
#include <fstream>
#include <string>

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
		lnc::install_store store{ dir.path() };

		std::string install(const std::string& tag)
		{
			std::string error;
			const auto folder = store.begin_install(tag, error);
			if (!folder) return error;
			write(*folder / "Snake" / tag / "bin" / "editor.exe");
			return store.finish_install(tag);
		}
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
	write(store.download_file("v0.4.0"));

	BOOST_TEST(store.installed().size() == 1u);
	store.remove_leftovers();
	BOOST_TEST(!fs::exists(*folder));
	BOOST_TEST(!fs::exists(store.download_file("v0.4.0")));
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
	BOOST_TEST(store.remove("keep") != "");
	BOOST_TEST(store.remove("..") != "");
	store.remove_leftovers();
	BOOST_TEST(fs::exists(dir.path() / "keep" / "file"));
}

BOOST_AUTO_TEST_CASE(Remove_TakesOneVersion)
{
	BOOST_TEST(install("v0.3.0") == "");
	BOOST_TEST(install("v0.4.0") == "");
	BOOST_TEST(store.remove("v0.4.0") == "");
	BOOST_REQUIRE(store.installed().size() == 1u);
	BOOST_TEST(store.installed()[0].tag == "v0.3.0");
	BOOST_TEST(store.remove("v0.4.0") != "");
}

BOOST_AUTO_TEST_SUITE_END()
