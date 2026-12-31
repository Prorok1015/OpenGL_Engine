#include <boost/test/unit_test.hpp>
#include "edt_file_menu.h"
#include "edt_save_all.h"
#include <snk/project/prj_create.h>
#include <snk/project/prj_project.h>
#include "test_temp_dir.hpp"
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <algorithm>
#include <filesystem>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifndef SNK_EDITOR_DATA_DIR
#error "SNK_EDITOR_DATA_DIR must point at Editor/data"
#endif

// File > New Project / Open Project (EPIC-42 #158): checked here, then handed to a new editor while this one exits.

namespace {
	namespace fs = std::filesystem;
	namespace json = boost::json;

	const fs::path k_empty_template = fs::path{ SNK_EDITOR_DATA_DIR } / "templates" / "projects" / "empty";

	std::string utf8_of(const fs::path& path)
	{
		const std::u8string text = path.u8string();
		return std::string(text.begin(), text.end());
	}

	struct project_menu_fixture
	{
		project_menu_fixture()
		{
			// Nothing is drawn: dialogs are answered through dialog_service::answer, as a script or an agent does.
			dialogs.set_registrar([](std::string_view, std::function<bool()>) {});
			make_menu();
		}

		// The editor builds the menu once, with the recent projects it read at startup.
		void make_menu(std::vector<fs::path> recent = {})
		{
			menu.reset();
			edt::file_menu_hooks hooks;
			hooks.has_scene = [] { return true; };
			hooks.is_dirty = [this] { return dirty; };
			hooks.level_path = [] { return std::string{}; };
			hooks.new_level = [] {};
			hooks.quick_save = [] { return true; };
			hooks.save_level_as = [](const std::string&) { return true; };
			hooks.discard_changes = [this] { dirty = false; discarded = true; };
			hooks.other_documents_dirty = [this] { return other_dirty; };
			hooks.save_other_documents = [this] {
				++other_saves;
				if (other_save_ok) other_dirty = false;
				return other_save_ok;
			};
			hooks.discard_other_documents = [this] { other_dirty = false; other_discarded = true; };
			hooks.save_all = [this] {
				++save_all_runs;
				return save_all_result;
			};
			hooks.ask_unsaved = [this](const edt::save_all_ask& ask, std::function<void(bool)> resolved) {
				asked_about.push_back(ask.item.title);
				if (hold_answers) {
					held_answers.push_back(std::move(resolved));
					return;
				}
				resolved(answer_resolves);
			};
			hooks.load_level = [](const fs::path&) {};
			hooks.exit = [this] { ++exits; };
			hooks.open_project = [this](const fs::path& manifest, bool allow, bool migration) -> std::optional<std::string> {
				started.push_back(manifest);
				allowed_mismatch = allow;
				open_migration = migration;
				return start_error;
			};
			hooks.create_project = [](const fs::path& folder, const std::string& name) {
				return prj::create_project(k_empty_template, folder, name);
			};
			hooks.projects_path = dir.path();
			hooks.editor_folder = dir.path() / "editor";
			hooks.remember_projects_folder = [this](const fs::path& folder) { remembered.push_back(folder); };
			hooks.recent_projects = std::move(recent);
			hooks.exit_blocker = [this] { return exit_blocked; };
			menu = std::make_unique<edt::file_menu>(dialogs, actions, std::move(hooks));
			menu->register_actions();
		}

		fs::path make_project(std::string_view folder)
		{
			const auto created = prj::create_project(k_empty_template, dir.path() / folder, std::string{ folder });
			BOOST_REQUIRE_MESSAGE(created.error.empty(), created.error);
			return created.manifest_file;
		}

		edt::action_result invoke(std::string_view id, std::string_view args)
		{
			return actions.invoke(id, json::parse(args));
		}

		test_util::temp_dir dir{ "edt project menu" };
		edt::dialog_service dialogs;
		edt::action_registry actions;
		std::unique_ptr<edt::file_menu> menu;
		bool dirty = false;
		bool discarded = false;
		bool other_dirty = false;
		bool other_save_ok = true;
		bool other_discarded = false;
		int other_saves = 0;
		int save_all_runs = 0;
		edt::save_all_report save_all_result;
		bool answer_resolves = false;
		bool hold_answers = false;
		std::vector<std::function<void(bool)>> held_answers;
		std::vector<std::string> asked_about;
		int exits = 0;
		std::vector<fs::path> started;
		std::vector<fs::path> remembered;
		bool allowed_mismatch = false;
		bool open_migration = false;
		std::optional<std::string> start_error;
		std::optional<std::string> exit_blocked;
	};

	edt::unsaved_item item_of(edt::document_id id, std::string kind, std::string title)
	{
		return edt::unsaved_item{ id, std::move(kind), std::move(title) };
	}

	std::string path_args(const fs::path& path, std::string_view more = {})
	{
		return std::string{ R"({"path":)" } + json::serialize(json::value(utf8_of(path))) + std::string{ more } + "}";
	}
}

BOOST_FIXTURE_TEST_SUITE(EdtProjectMenuTests, project_menu_fixture)

BOOST_AUTO_TEST_CASE(OpenProject_StartsAnEditorOnTheManifestAndExits)
{
	const fs::path manifest = make_project("game");

	// The folder is enough: the manifest in it is what the new editor gets.
	const auto result = invoke("file.open_project", path_args(dir.path() / "game"));

	BOOST_REQUIRE_MESSAGE(result.ok, result.error);
	BOOST_REQUIRE(started.size() == 1u);
	BOOST_TEST(fs::equivalent(started[0], manifest));
	BOOST_TEST(!allowed_mismatch);
	BOOST_TEST(exits == 1);
}

BOOST_AUTO_TEST_CASE(OpenProject_ThatDoesNotOpen_KeepsThisEditor)
{
	dir.write("broken/project.snkproj", "{ not json");

	const auto result = invoke("file.open_project", path_args(dir.path() / "broken"));

	BOOST_TEST(!result.ok);
	BOOST_TEST(started.empty());
	BOOST_TEST(exits == 0);
}

BOOST_AUTO_TEST_CASE(OpenProject_ThatCannotStart_KeepsThisEditor)
{
	make_project("game");
	start_error = "no such program";

	const auto result = invoke("file.open_project", path_args(dir.path() / "game"));

	BOOST_TEST(!result.ok);
	BOOST_TEST(result.error == "no such program");
	BOOST_TEST(exits == 0);
}

BOOST_AUTO_TEST_CASE(OpenProject_WithUnsavedChanges_NeedsTheirFate)
{
	make_project("game");
	dirty = true;

	BOOST_TEST(invoke("file.open_project", path_args(dir.path() / "game")).code == "needs_input");
	BOOST_TEST(started.empty());

	BOOST_TEST(invoke("file.open_project", path_args(dir.path() / "game", R"(,"discard_unsaved":true)")).ok);
	BOOST_TEST(discarded);
	BOOST_TEST(exits == 1);
}

BOOST_AUTO_TEST_CASE(Exit_WithAnUnsavedDataDocument_AsksAndSavesItBeforeExiting)
{
	other_dirty = true;
	menu->exit();
	BOOST_REQUIRE(dialogs.list().size() == 1u);
	BOOST_TEST(exits == 0);

	BOOST_TEST(dialogs.answer(dialogs.list().front().id, json::object{ { "choice", "save" } }).ok);
	BOOST_TEST(other_saves == 1);
	BOOST_TEST(!other_dirty);
	BOOST_TEST(exits == 1);
}

BOOST_AUTO_TEST_CASE(Exit_WhenADataDocumentCannotBeSaved_StaysOpen)
{
	other_dirty = true;
	other_save_ok = false;
	menu->exit();
	BOOST_REQUIRE(dialogs.list().size() == 1u);

	dialogs.answer(dialogs.list().front().id, json::object{ { "choice", "save" } });
	BOOST_TEST(other_saves == 1);
	BOOST_TEST(other_dirty);
	BOOST_TEST(exits == 0);
}

BOOST_AUTO_TEST_CASE(Exit_Discard_DropsTheDataDocumentsToo_AndCancelKeepsEverything)
{
	other_dirty = true;
	menu->exit();
	BOOST_REQUIRE(dialogs.list().size() == 1u);
	dialogs.answer(dialogs.list().front().id, json::object{ { "choice", "cancel" } });
	BOOST_TEST(other_dirty);
	BOOST_TEST(!other_discarded);
	BOOST_TEST(exits == 0);

	menu->exit();
	BOOST_REQUIRE(dialogs.list().size() == 1u);
	dialogs.answer(dialogs.list().front().id, json::object{ { "choice", "discard" } });
	BOOST_TEST(other_discarded);
	BOOST_TEST(other_saves == 0);
	BOOST_TEST(exits == 1);
}

BOOST_AUTO_TEST_CASE(OpenProject_WithOnlyADataDocumentUnsaved_NeedsItsFate)
{
	make_project("game");
	other_dirty = true;

	BOOST_TEST(invoke("file.open_project", path_args(dir.path() / "game")).code == "needs_input");
	BOOST_TEST(started.empty());
	BOOST_TEST(other_dirty);
}

BOOST_AUTO_TEST_CASE(OpenProject_PassesTheMismatchFlagOn)
{
	make_project("game");

	BOOST_TEST(invoke("file.open_project", path_args(dir.path() / "game", R"(,"allow_engine_version_mismatch":true)")).ok);
	BOOST_TEST(allowed_mismatch);
	BOOST_TEST(!open_migration);
}

BOOST_AUTO_TEST_CASE(OpenProject_PassesTheMigrationWindowFlagOn)
{
	make_project("game");

	BOOST_TEST(invoke("file.open_project", path_args(dir.path() / "game", R"(,"allow_engine_version_mismatch":true,"open_migration":true)")).ok);
	BOOST_TEST(allowed_mismatch);
	BOOST_TEST(open_migration);
}

BOOST_AUTO_TEST_CASE(NewProject_IsMadeFromTheTemplateAndOpened)
{
	const auto result = invoke("file.new_project", path_args(dir.path() / "fresh"));

	BOOST_REQUIRE_MESSAGE(result.ok, result.error);
	BOOST_REQUIRE(started.size() == 1u);
	BOOST_TEST(fs::equivalent(started[0], dir.path() / "fresh" / "project.snkproj"));
	const auto opened = prj::open_project(started[0]);
	BOOST_REQUIRE(opened.context.has_value());
	BOOST_TEST(opened.context->data.name == "fresh"); // the folder's name when none is given
	BOOST_TEST(exits == 1);
}

// #761: while a migration writes the project the editor may not leave it, and no folder is made for a project it could not
// switch to.
BOOST_AUTO_TEST_CASE(WhileTheEditorMayNotExit_NoProjectIsMadeOrOpened_AndExitIsBusy)
{
	make_project("game");
	exit_blocked = "a project migration is running";

	const auto made = invoke("file.new_project", path_args(dir.path() / "fresh"));
	BOOST_TEST(made.code == cmd::codes::busy);
	BOOST_TEST(!fs::exists(dir.path() / "fresh"));
	BOOST_TEST(invoke("file.open_project", path_args(dir.path() / "game")).code == cmd::codes::busy);
	BOOST_TEST(invoke("file.exit", "{}").code == cmd::codes::busy);
	BOOST_TEST(started.empty());
	BOOST_TEST(exits == 0);

	// File > Exit and the window's close request show why instead of asking about unsaved changes.
	menu->exit();
	const auto shown = dialogs.list();
	BOOST_REQUIRE(shown.size() == 1u);
	BOOST_TEST(shown[0].kind == "message");
	BOOST_TEST(exits == 0);
}

BOOST_AUTO_TEST_CASE(NewProject_IntoATakenFolder_KeepsThisEditor)
{
	dir.write("taken/keep.txt", "keep");

	const auto result = invoke("file.new_project", path_args(dir.path() / "taken", R"(,"name":"Taken")"));

	BOOST_TEST(!result.ok);
	BOOST_TEST(started.empty());
	BOOST_TEST(exits == 0);
}

BOOST_AUTO_TEST_CASE(NewProject_FromTheMenu_AsksForTheFolder)
{
	menu->new_project();
	const auto shown = dialogs.list();
	BOOST_REQUIRE(shown.size() == 1u);
	BOOST_TEST(shown[0].kind == "path");

	BOOST_TEST(dialogs.answer(shown[0].id, json::parse(path_args(dir.path() / "from_menu"))).ok);

	BOOST_REQUIRE(started.size() == 1u);
	BOOST_TEST(fs::is_regular_file(dir.path() / "from_menu" / "project.snkproj"));
	BOOST_REQUIRE(remembered.size() == 1u);
	BOOST_TEST(fs::equivalent(remembered[0], dir.path()));
}

// #2316: the folder of the editor is deleted with that version of it.
BOOST_AUTO_TEST_CASE(NewProject_FromTheMenu_InTheFolderOfTheEditor_WarnsFirst)
{
	const fs::path inside = dir.path() / "editor" / "game";
	menu->new_project();
	BOOST_TEST(dialogs.answer(dialogs.list()[0].id, json::parse(path_args(inside))).ok);
	auto shown = dialogs.list();
	BOOST_REQUIRE(shown.size() == 1u);
	BOOST_TEST(shown[0].kind == "choice");
	BOOST_TEST(!fs::exists(inside));

	BOOST_TEST(dialogs.answer(shown[0].id, json::object{ { "index", 0 } }).ok);
	shown = dialogs.list();
	BOOST_REQUIRE(shown.size() == 1u);
	BOOST_TEST(shown[0].kind == "path");
	BOOST_TEST(started.empty());

	BOOST_TEST(dialogs.answer(shown[0].id, json::parse(path_args(inside))).ok);
	BOOST_TEST(dialogs.answer(dialogs.list()[0].id, json::object{ { "index", 1 } }).ok);
	BOOST_TEST(started.size() == 1u);
	BOOST_TEST(fs::is_regular_file(inside / "project.snkproj"));
}

BOOST_AUTO_TEST_CASE(NewProject_OfAnAgent_IsNotRememberedForThePerson)
{
	BOOST_TEST(invoke("file.new_project", path_args(dir.path() / "of_agent")).ok);
	BOOST_TEST(remembered.empty());
}

BOOST_AUTO_TEST_CASE(NewProject_FromTheMenu_AFailureIsShown)
{
	dir.write("taken/keep.txt", "keep");
	menu->new_project();

	BOOST_TEST(dialogs.answer(dialogs.list()[0].id, json::parse(path_args(dir.path() / "taken"))).ok);

	const auto shown = dialogs.list();
	BOOST_REQUIRE(shown.size() == 1u);
	BOOST_TEST(shown[0].kind == "message");
	BOOST_TEST(exits == 0);
	BOOST_TEST(remembered.empty());
}

BOOST_AUTO_TEST_CASE(RecentProjects_AreItemsOfTheFileMenuInTheirOrder)
{
	const fs::path first = make_project("first");
	const fs::path second = make_project("second");
	make_menu({ first, second });

	const auto items = actions.items("File");
	std::vector<const edt::menu_item_info*> recent;
	for (const auto& item : items) {
		if (item.id.starts_with("file.recent_project.")) recent.push_back(&item);
	}
	BOOST_REQUIRE(recent.size() == 2u);
	BOOST_TEST(recent[0]->id == "file.recent_project.0");
	BOOST_TEST(recent[0]->label.starts_with("1. first"));
	BOOST_TEST(recent[0]->separator_before);
	BOOST_TEST(recent[1]->id == "file.recent_project.1");
	BOOST_TEST(recent[1]->label.starts_with("2. second"));
	BOOST_TEST(!recent[1]->separator_before);
	BOOST_TEST(items.back().id == "file.exit");
	// file.open_project is the one agents call.
	for (const auto* tool : actions.tools()) BOOST_TEST(!tool->id.starts_with("file.recent_project."));
}

BOOST_AUTO_TEST_CASE(RecentProject_StartsAnEditorOnItAndExits)
{
	const fs::path manifest = make_project("game");
	make_menu({ manifest });

	const auto result = invoke("file.recent_project.0", "{}");

	BOOST_REQUIRE_MESSAGE(result.ok, result.error);
	BOOST_REQUIRE(started.size() == 1u);
	BOOST_TEST(fs::equivalent(started[0], manifest));
	BOOST_TEST(!allowed_mismatch);
	BOOST_TEST(exits == 1);
}

BOOST_AUTO_TEST_CASE(RecentProject_WithUnsavedChanges_AsksFirst)
{
	make_menu({ make_project("game") });
	dirty = true;

	BOOST_TEST(invoke("file.recent_project.0", "{}").code == "needs_input");
	BOOST_TEST(started.empty());
	BOOST_TEST(invoke("file.recent_project.0", R"({"discard_unsaved":true})").ok);
	BOOST_TEST(started.size() == 1u);
}

BOOST_AUTO_TEST_CASE(RecentProject_ThatIsGone_IsDisabled)
{
	make_menu({ dir.path() / "gone" / "project.snkproj" });

	BOOST_TEST(!actions.is_enabled("file.recent_project.0"));
	BOOST_TEST(!invoke("file.recent_project.0", "{}").ok);
	BOOST_TEST(started.empty());
	BOOST_TEST(exits == 0);
}

BOOST_AUTO_TEST_CASE(SaveAll_SavesTheLevelAndTheOtherDocuments)
{
	dirty = true;
	other_dirty = true;
	save_all_result.saved = { item_of(1, "scene", "level"), item_of(2, "data", "config") };

	BOOST_TEST(actions.is_enabled("file.save_all"));
	const auto result = invoke("file.save_all", "{}");

	BOOST_REQUIRE_MESSAGE(result.ok, result.error);
	BOOST_TEST(save_all_runs == 1);
	BOOST_TEST(result.value.as_object().at("saved").as_array().size() == 2u);
	BOOST_TEST(result.value.as_object().at("failed").as_array().empty());
	BOOST_TEST(dialogs.pending() == 0u);
}

BOOST_AUTO_TEST_CASE(SaveAll_FromTheMenu_AsksAboutEachConflictAfterTheWriteAndSaysItOnce)
{
	dirty = true;
	save_all_result.saved = { item_of(1, "scene", "level") };
	save_all_result.asked = { { item_of(2, "data", "a"), edt::save_all_question::disk_changed },
		{ item_of(3, "prefab", "b"), edt::save_all_question::disk_changed } };
	save_all_result.failed = { { item_of(4, "data", "c"), "no space" } };

	BOOST_TEST(actions.activate("file.save_all"));

	BOOST_TEST(save_all_runs == 1);
	BOOST_TEST((asked_about == std::vector<std::string>{ "a", "b" }));
	// One message after the last answer; both were cancelled, so they stay listed as unsaved.
	const auto shown = dialogs.list();
	BOOST_REQUIRE(shown.size() == 1u);
	BOOST_TEST(shown[0].kind == "message");
	BOOST_TEST(shown[0].text.find("no space") != std::string::npos);
	BOOST_TEST(shown[0].text.find("Still unsaved") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(SaveAll_AnAgentIsAskedToConfirmAndNeverOverwrites)
{
	dirty = true;
	save_all_result.saved = { item_of(1, "scene", "level") };
	save_all_result.asked = { { item_of(2, "data", "config"), edt::save_all_question::disk_changed } };

	const cmd::command_desc* desc = actions.commands().find("file.save_all");
	BOOST_REQUIRE(desc != nullptr);
	BOOST_TEST((desc->risk == cmd::danger::confirm));
	BOOST_TEST((desc->category == cmd::agent_category::scene_edit));

	cmd::call request;
	request.args = json::object{};
	request.from = cmd::origin::agent("session-1");
	const auto result = actions.invoke("file.save_all", request);

	BOOST_TEST(!result.ok);
	BOOST_TEST(result.code == "needs_input");
	BOOST_TEST(result.error.find("config") != std::string::npos);
	BOOST_TEST(asked_about.empty());
	BOOST_TEST(dialogs.pending() == 0u);
	BOOST_TEST(result.value.as_object().at("saved").as_array().size() == 1u);
	BOOST_TEST(result.value.as_object().at("needs_input").as_array().size() == 1u);
}

BOOST_AUTO_TEST_CASE(SaveAll_WhileItsQuestionsWait_AnotherRunQueuesNothing_AndEndsWithTheLastAnswer)
{
	dirty = true;
	hold_answers = true;
	save_all_result.asked = { { item_of(2, "data", "a"), edt::save_all_question::disk_changed } };

	BOOST_TEST(actions.activate("file.save_all"));
	BOOST_REQUIRE(held_answers.size() == 1u);
	BOOST_TEST(!actions.is_enabled("file.save_all"));

	BOOST_TEST(!actions.activate("file.save_all"));
	cmd::call agent_call;
	agent_call.args = json::object{};
	agent_call.from = cmd::origin::agent("session-1");
	BOOST_TEST(!actions.invoke("file.save_all", agent_call).ok);
	BOOST_TEST(save_all_runs == 1);
	BOOST_TEST(held_answers.size() == 1u);

	held_answers.front()(false);

	BOOST_TEST(actions.is_enabled("file.save_all"));
	BOOST_TEST(actions.activate("file.save_all"));
	BOOST_TEST(save_all_runs == 2);
}

BOOST_AUTO_TEST_CASE(SaveAll_WhenNothingIsDirty_IsDisabledAndWritesNothing)
{
	BOOST_TEST(!actions.is_enabled("file.save_all"));
	BOOST_TEST(!actions.invoke("file.save_all", json::object{}).ok);
	BOOST_TEST(save_all_runs == 0);
}

BOOST_AUTO_TEST_CASE(SaveAll_HasTheChordOfSaveAs_RightAfterSaveLevelAs_WhichHasNone)
{
	const auto parsed = edt::shortcut::parse(edt::k_save_all_shortcut);
	BOOST_REQUIRE(parsed.has_value());
	BOOST_TEST((parsed->ctrl && parsed->shift && !parsed->alt));
	BOOST_TEST(parsed->key == "S");

	dirty = true;
	BOOST_TEST(actions.dispatch(*parsed));
	BOOST_TEST(save_all_runs == 1);

	std::vector<std::string> ids;
	for (const auto& item : actions.items("File")) {
		ids.push_back(item.id);
		if (item.id == "file.save_as") {
			BOOST_TEST(item.shortcut_text.empty());
		}
		if (item.id == "file.save_all") {
			BOOST_TEST(item.shortcut_text == "Ctrl+Shift+S");
		}
	}
	const auto save_as = std::ranges::find(ids, std::string{ "file.save_as" });
	BOOST_REQUIRE(save_as != ids.end());
	BOOST_REQUIRE(std::next(save_as) != ids.end());
	BOOST_TEST(*std::next(save_as) == "file.save_all");
}

BOOST_AUTO_TEST_CASE(SaveAll_TheUnsavedList_IsGroupedByKindWithItsReasons_AndIsTheMessageAfterTheRun)
{
	const std::vector<edt::unsaved_item> dirty_now{ item_of(3, "data", "b"), item_of(1, "scene", "level"), item_of(2, "data", "a") };
	const std::vector<edt::unsaved_group> groups = edt::unsaved_groups(dirty_now);
	BOOST_REQUIRE(groups.size() == 2u);
	BOOST_TEST(groups[0].kind == "scene");
	BOOST_TEST(groups[0].heading == "Level");
	BOOST_REQUIRE(groups[1].rows.size() == 2u);
	BOOST_TEST(groups[1].rows[0].title == "b");
	BOOST_TEST(groups[1].rows[1].id == 2u);
	BOOST_TEST(groups[1].rows[0].note.empty());

	edt::save_all_report report;
	report.saved = { item_of(1, "scene", "level") };
	report.failed = { { item_of(4, "data", "c"), "no space" } };
	report.asked = { { item_of(5, "prefab", "p"), edt::save_all_question::disk_changed } };
	report.skipped = { { item_of(6, "scene", "untitled"), "untitled: use Save Level As" } };
	const std::vector<edt::unsaved_group> left = edt::unsaved_groups(report);
	BOOST_REQUIRE(left.size() == 3u);
	BOOST_TEST(left[0].kind == "scene");
	BOOST_TEST(left[1].kind == "prefab");
	BOOST_TEST(left[2].kind == "data");
	BOOST_TEST(left[2].rows[0].note == "not saved: no space");
	BOOST_TEST(left[1].rows[0].note == "still unsaved: changed on disk");

	const std::string summary = edt::save_all_summary(report);
	BOOST_TEST(summary.find("Still unsaved:") != std::string::npos);
	BOOST_TEST(summary.find("Prefab\n  p: still unsaved: changed on disk") != std::string::npos);
	BOOST_TEST(summary.find("Data\n  c: not saved: no space") != std::string::npos);
	BOOST_TEST(summary.find("untitled: use Save Level As") != std::string::npos);
	BOOST_TEST(edt::unsaved_groups_text(groups, "Unsaved:") == "Unsaved:\nLevel\n  level\nData\n  b\n  a");
}

BOOST_AUTO_TEST_CASE(TheRestartedEditorGetsNoSetOptionOfTheOldProject)
{
	for (const char* name : { "project/file", "project/trust", "project/allow_engine_version_mismatch", "project/required",
			"editor/project_dir", "editor/startup_level", "editor/game_level", "game/start_level", "editor/replay_file",
			"editor/open_migration", "editor/start_mode", "editor/exit_after_level_loaded", "game/exit_after_level_loaded",
			"app/exit_after_frames", "app/freeze_after_frames", "capture/on_settled", "package/command", "migration/command" }) {
		const std::vector<std::pair<std::string, std::string>> sets{ { name, "x" } };
		BOOST_TEST(edt::restart_arguments("", "p", false, false, sets).size() == 2u, name);
	}
	for (const char* name : { "import/decoder_sandbox", "editor/agent_policy_file", "editor/user_data_path", "logger/level" }) {
		const std::vector<std::pair<std::string, std::string>> sets{ { name, "x" } };
		BOOST_TEST(edt::restart_arguments("", "p", false, false, sets).size() == 5u, name);
	}
}

BOOST_AUTO_TEST_CASE(TheRestartedEditorGetsTheSetOptionsOfThisOne)
{
	const std::vector<std::pair<std::string, std::string>> sets{ { "import/decoder_sandbox", "required" },
		{ "logger/file", "" } };
	const std::vector<std::string> expected{ "--config", "editor.cfg", "--project", "new/project.snkproj", "--open-migration",
		"--set", "import/decoder_sandbox", "required", "--set", "logger/file", "" };
	BOOST_TEST(edt::restart_arguments("editor.cfg", "new/project.snkproj", false, true, sets) == expected,
		boost::test_tools::per_element());
}

BOOST_AUTO_TEST_SUITE_END()
