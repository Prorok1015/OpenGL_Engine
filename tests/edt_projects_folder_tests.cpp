#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "edt_data_protocol.h"
#include "edt_projects_folder.h"
#include "edt_settings.h"
#include <filesystem>

// Where File > New Project proposes to make a project (#2316).

namespace {
	namespace fs = std::filesystem;

	struct projects_folder_fixture : test_util::ram_res_env
	{
		projects_folder_fixture()
		{
			for (const fs::path& folder : { editor / "bin", editor / "projects", games, data }) fs::create_directories(folder);
			BOOST_REQUIRE(edt::register_data_protocol(*rs, data, dir.path() / "user"));
		}

		// Joins the vfs io thread before the scratch directory goes away.
		~projects_folder_fixture() { rs.reset(); }

		fs::path choose(const fs::path& last_used, const fs::path& beside_open_project) const
		{
			return edt::choose_projects_folder({ editor, last_used, beside_open_project, fallback });
		}

		test_util::temp_dir dir{ "edt_projects_folder" };
		fs::path editor = dir.path() / "Snake" / "v0.4.1";
		fs::path games = dir.path() / "games";
		fs::path data = dir.path() / "data";
		fs::path fallback = dir.path() / "Snake Projects";
	};
}

BOOST_FIXTURE_TEST_SUITE(EdtProjectsFolder, projects_folder_fixture)

BOOST_AUTO_TEST_CASE(TheEditorsFolder_IsThePackageOfItsProgram)
{
	BOOST_TEST((edt::editor_folder_of(editor / "bin" / "editor.exe") == editor));
	BOOST_TEST((edt::editor_folder_of(dir.path() / "build" / "Editor" / "editor") == dir.path() / "build" / "Editor"));
}

BOOST_AUTO_TEST_CASE(NothingInTheEditorsFolder_IsProposed)
{
	BOOST_TEST((choose({}, {}) == fallback));
	// The sandbox of the package is open.
	BOOST_TEST((choose({}, editor / "projects") == fallback));
	BOOST_TEST((choose(editor, {}) == fallback));
	BOOST_TEST((choose(editor / "projects", games) == games));
}

BOOST_AUTO_TEST_CASE(TheLastFolder_ComesBeforeTheOneOfTheOpenProject_WhileItExists)
{
	const fs::path other = dir.path() / "other";
	BOOST_TEST((choose(games, dir.path()) == games));
	BOOST_TEST((choose(other, games) == games));
	BOOST_TEST((choose(other, {}) == fallback));
}

BOOST_AUTO_TEST_CASE(AFolderIsInTheEditors_ByWholeNames_AndBeforeItExists)
{
	BOOST_TEST(edt::is_in_folder(editor, editor / "NewProject"));
	BOOST_TEST(edt::is_in_folder(editor, editor / "projects" / ".." / "NewProject"));
	BOOST_TEST(!edt::is_in_folder(editor, dir.path() / "Snake" / "v0.4.10" / "NewProject"));
	BOOST_TEST(!edt::is_in_folder(editor, editor / ".." / "NewProject"));
	BOOST_TEST(!edt::is_in_folder({}, games));
}

BOOST_AUTO_TEST_CASE(TheDefaultFolder_IsAbsolute)
{
	BOOST_TEST(edt::default_projects_folder().is_absolute());
}

BOOST_AUTO_TEST_CASE(OpenProject_StartsAtTheNearestFolderThatExists)
{
	BOOST_TEST((edt::existing_folder_at(games) == games));
	BOOST_TEST((edt::existing_folder_at(games / "a" / "b") == games));
}

BOOST_AUTO_TEST_CASE(TheLastFolder_IsKeptBetweenRuns)
{
	BOOST_TEST(edt::read_projects_folder(*rs).empty());
	const fs::path cyrillic = dir.path() / fs::path{ u8"\u0418\u0433\u0440\u044B" };
	edt::remember_projects_folder(*rs, cyrillic);
	BOOST_TEST((edt::read_projects_folder(*rs) == cyrillic));

	BOOST_REQUIRE(edt::write_setting(*rs, "new_project.json", "{ not json"));
	BOOST_TEST(edt::read_projects_folder(*rs).empty());
}

BOOST_AUTO_TEST_SUITE_END()
