#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "controller/edt_desc_file_commands.h"
#include "localization/edt_strings_csv.h"
#include "localization/edt_strings_exchange.h"
#include "localization/edt_strings_exchange_commands.h"

#include <snk/command/cmd_registry.h>
#include <snk/editor/edt_action_registry.h>
#include <snk/editor/edt_dialog_service.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/resource/res_system.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>

#include <boost/json.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>

namespace
{
	using edt::strings_exchange::import_plan;
	using edt::strings_exchange::project_tables;
	namespace json = boost::json;

	std::string table(std::string_view language, std::string_view strings)
	{
		return std::string(R"({"__type": "string_table_desc", "__version": 1, "__guid": "g", "language": ")") + std::string(language)
			+ R"(", "strings": )" + std::string(strings) + "}";
	}

	project_tables project()
	{
		project_tables out;
		out.base = "en";
		out.languages = { "en", "ru" };
		out.tables.push_back({ "en", res::tag{ "res://locale/ui.en.strings.desc" }, table("en",
			R"({"cards": {"one": "{count} card", "other": "{count} cards"}, "play": "Play", "tip": "a,b; \"c\"\n{{x}} "})") });
		out.tables.push_back({ "en", res::tag{ "res://locale/menu.en.strings.desc" }, table("en", R"({"quit": "=Quit"})") });
		out.tables.push_back({ "ru", res::tag{ "res://locale/ui.ru.strings.desc" }, table("ru", R"({"play": "Играть"})") });
		out.tables.push_back({ "ru", res::tag{ "res://locale/menu.ru.strings.desc" }, table("ru", "{}") });
		return out;
	}

	std::string csv_of(edt::csv_rows rows)
	{
		rows.insert(rows.begin(), { "key", "form", "note", "en", "ru" });
		return edt::write_csv(rows);
	}

	std::vector<std::string> kinds(const import_plan& plan)
	{
		std::vector<std::string> out;
		for (const auto& found : plan.issues) out.push_back(found.what);
		return out;
	}

	json::object strings_of(const std::string& text)
	{
		return json::parse(text).as_object().at("strings").as_object();
	}

	std::string read_text(const std::filesystem::path& path)
	{
		std::ifstream in(path, std::ios::binary);
		return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	}

	void write_text(const std::filesystem::path& path, std::string_view text)
	{
		std::filesystem::create_directories(path.parent_path());
		std::ofstream(path, std::ios::binary).write(text.data(), static_cast<std::streamsize>(text.size()));
	}

	struct command_fixture : test_util::scene_env
	{
		command_fixture()
		{
			const project_tables tables = project();
			for (const auto& each : tables.tables) write_text(res_root / each.file.relative(), each.text);
			write_text(res_root / "locale" / "localization.desc", R"({"__type": "localization_desc", "base": "en", "languages": [
				{"code": "en", "name": "English", "tables": ["res://locale/ui.en.strings.desc", "res://locale/menu.en.strings.desc"]},
				{"code": "ru", "name": "Russian", "tables": ["res://locale/ui.ru.strings.desc", "res://locale/menu.ru.strings.desc"]}]})");
			mount({ "res://**" });
			registrations = edt::register_strings_exchange(actions, { .resources = *rs, .descs = *descs, .dialogs = dialogs,
				.events = events,
				.layout = [this] {
					edt::desc_file_layout layout;
					layout.top_layer = [this] { return res_root; };
					layout.layers = [this] { return std::vector<std::filesystem::path>{ res_root }; };
					return layout;
				},
				.project_root = [this] { return dir.path(); },
				.has_unsaved = [this](const res::tag& file) { return file == unsaved; } });
		}

		~command_fixture()
		{
			registrations.clear();
			rs->unregistrate_resolver(res::tag::default_protocol());
		}

		void mount(const std::vector<std::string>& writable)
		{
			rs->unregistrate_resolver(res::tag::default_protocol());
			rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<std::filesystem::path>{ res_root },
				res::mount_access::read_write, res::write_policy(res::tag::default_protocol(), writable));
		}

		cmd::result call(const std::string& id, json::value args)
		{
			return actions.commands().invoke(id, std::move(args), cmd::origin::agent("s1"));
		}

		std::string russian_table(const char* name) const
		{
			return read_text(res_root / "locale" / name);
		}

		void write_translations()
		{
			write_text(dir.path() / "ru.csv", csv_of({ { "play", "", "", "Play", "Пуск" }, { "quit", "", "", "=Quit", "Выход" } }));
		}

		cmd::result import_after_check()
		{
			const cmd::result dry = call("localization.import_check", json::object{ { "path", "ru.csv" } });
			BOOST_REQUIRE_MESSAGE(dry.ok, dry.error);
			return call("localization.import", json::object{ { "path", "ru.csv" }, { "version", dry.value.at("version") } });
		}

		test_util::temp_dir dir{ "edt_strings_exchange" };
		const std::filesystem::path res_root = dir.path() / "res";
		edt::action_registry actions;
		edt::dialog_service dialogs;
		edt::editor_events events;
		std::vector<edt::registration> registrations;
		res::tag unsaved;
	};
}

BOOST_AUTO_TEST_SUITE(EdtStringsExchangeTests)

BOOST_AUTO_TEST_CASE(ACsvComesBackAsItWasWritten_WithTheSeparatorsAndLineBreaksOfExcel)
{
	const edt::csv_rows rows{ { "key", " spaced ", "a,b;c\td" }, { "\"q\"", "two\nlines", "" } };
	const edt::parsed_csv read = edt::parse_csv(edt::write_csv(rows));
	BOOST_CHECK(read.error.empty());
	BOOST_CHECK(read.rows == rows);

	const edt::parsed_csv excel = edt::parse_csv("key;form\r\n a ;\"x\r\ny,z\"\r\n");
	BOOST_CHECK(excel.rows == (edt::csv_rows{ { "key", "form" }, { " a ", "x\ny,z" } }));

	BOOST_CHECK(!edt::parse_csv("key,\"open").error.empty());
	BOOST_CHECK(!edt::parse_csv("key,\xCF\xF0").error.empty());
	BOOST_CHECK(!edt::parse_csv(std::string(edt::k_max_csv_bytes + 1, 'a')).error.empty());
	BOOST_CHECK(!edt::parse_csv(std::string(edt::k_max_csv_rows + 2, '\n')).error.empty());
}

BOOST_AUTO_TEST_CASE(AnExportImportedAsItIsChangesNoFile)
{
	const auto made = edt::strings_exchange::export_csv(project(), "ru");
	BOOST_REQUIRE(made.error.empty());
	BOOST_CHECK(made.formula_keys == std::vector<std::string>{ "quit" });
	const edt::parsed_csv read = edt::parse_csv(made.csv);
	std::vector<std::string> card_forms;
	for (const auto& row : read.rows) {
		if (row[0] == "cards") card_forms.push_back(row[1]);
	}
	BOOST_CHECK(card_forms == (std::vector<std::string>{ "one", "few", "many", "other" }));

	const import_plan plan = edt::strings_exchange::plan_import(project(), made.csv);
	BOOST_CHECK(plan.error.empty());
	BOOST_CHECK(plan.files.empty());
	BOOST_CHECK_EQUAL(plan.changed_keys, 0u);
}

BOOST_AUTO_TEST_CASE(APartialFileWritesOnlyItsCells_IntoTheTableThatMatchesTheBaseOne)
{
	const import_plan plan = edt::strings_exchange::plan_import(project(), csv_of({
		{ "play", "", "", "Play", "" },
		{ "quit", "", "", "=Quit", "Выход" },
		{ "cards", "one", "", "{count} card", "{count} карта" },
		{ "cards", "other", "", "{count} cards", "{count} карты" },
	}));
	BOOST_REQUIRE(plan.error.empty());
	BOOST_CHECK_EQUAL(plan.changed_keys, 2u);
	BOOST_REQUIRE_EQUAL(plan.files.size(), 2u);
	const json::object ui = strings_of(plan.files[0].text);
	BOOST_CHECK_EQUAL(std::string_view(ui.at("play").as_string()), "Играть");
	BOOST_CHECK_EQUAL(std::string_view(ui.at("cards").as_object().at("one").as_string()), "{count} карта");
	BOOST_CHECK_EQUAL(plan.files[1].file.string(), "res://locale/menu.ru.strings.desc");
	BOOST_CHECK_EQUAL(std::string_view(strings_of(plan.files[1].text).at("quit").as_string()), "Выход");
	BOOST_CHECK_EQUAL(std::string_view(json::parse(plan.files[0].text).as_object().at("__guid").as_string()), "g");
}

BOOST_AUTO_TEST_CASE(WhatMustNotBecomeATranslationIsReportedAndLeftOut)
{
	const import_plan plan = edt::strings_exchange::plan_import(project(), csv_of({
		{ "play", "", "", "Play", "#ИМЯ?" },
		{ "quit", "", "", "=Quit", "Выход" },
		{ "quit", "", "", "=Quit", "Уйти" },
		{ "nothing", "", "", "", "x" },
		{ "cards", "lots", "", "", "x" },
		{ "cards", "few", "", "{count} cards", "{count} карты" },
		{ "tip", "", "", "an older text", "{name}" },
	}));
	BOOST_REQUIRE(plan.error.empty());
	const std::vector<std::string> found = kinds(plan);
	for (const char* kind : { "excel_error", "duplicate_row", "unknown_key", "bad_form", "needs_other", "base_changed", "placeholders" }) {
		BOOST_CHECK_MESSAGE(std::ranges::find(found, kind) != found.end(), kind);
	}
	BOOST_CHECK_EQUAL(plan.changed_keys, 2u);
	for (const auto& file : plan.files) {
		BOOST_CHECK(!strings_of(file.text).contains("cards"));
		BOOST_CHECK(!strings_of(file.text).contains("nothing"));
	}

	BOOST_CHECK(!edt::strings_exchange::plan_import(project(), "key,form,note,de,ru\n").error.empty());
	BOOST_CHECK(!edt::strings_exchange::plan_import(project(), "key,form,note,en,fr\n").error.empty());
	BOOST_CHECK(!edt::strings_exchange::export_csv(project(), "en").error.empty());
}

BOOST_AUTO_TEST_CASE(ATableThatCannotBeWrittenPutsTheOthersBack_OrSaysWhichHoldTheImport)
{
	const import_plan plan = edt::strings_exchange::plan_import(project(), csv_of({
		{ "play", "", "", "Play", "Пуск" }, { "quit", "", "", "=Quit", "Выход" } }));
	BOOST_REQUIRE_EQUAL(plan.files.size(), 2u);

	std::map<std::string, std::string> disk;
	const std::string undone = edt::strings_exchange::write_tables(plan.files, [&](const res::tag& file, const std::string& text) {
		if (file == plan.files[1].file) return false;
		disk[file.string()] = text;
		return true;
	});
	BOOST_CHECK(undone.find("nothing is changed") != std::string::npos);
	BOOST_CHECK(disk.at(plan.files[0].file.string()) == plan.files[0].previous);

	int writes = 0;
	const std::string stuck = edt::strings_exchange::write_tables(plan.files, [&](const res::tag&, const std::string&) { return ++writes == 1; });
	BOOST_CHECK(stuck.find(plan.files[0].file.string()) != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AnAgentsPathStaysInTheProject_APersonsMayLeaveIt)
{
	const std::filesystem::path root = std::filesystem::current_path() / "sandbox";
	std::filesystem::create_directories(root);
	std::string error;
	BOOST_CHECK(!edt::csv_path("out/ru.csv", root, true, error).empty());
	for (const char* refused : { "../ru.csv", "a/../../ru.csv", "/tmp/ru.csv", "ru.desc", "project.snkproj" }) {
		BOOST_CHECK_MESSAGE(edt::csv_path(refused, root, true, error).empty() && !error.empty(), refused);
	}
	BOOST_CHECK(edt::csv_path((root.parent_path() / "ru.CSV").string(), root, false, error) == root.parent_path() / "ru.CSV");
	BOOST_CHECK(edt::csv_path("ru.desc", root, false, error).empty());
}

BOOST_AUTO_TEST_CASE(ABrokenRowOrAWordAfterAQuoteIsNotTaken)
{
	BOOST_CHECK(edt::parse_csv("key,form\n\"go\" now,x\n").error.find("row 2") != std::string::npos);
	BOOST_CHECK(edt::parse_csv("sep=;\r\nkey;form\r\n").rows == (edt::csv_rows{ { "key", "form" } }));

	const import_plan plan = edt::strings_exchange::plan_import(project(), csv_of({
		{ "play", "", "", "Play", "Играть", " или нет" },
		{ "quit", "", "", "=Quit", "" },
		{ "quit", "", "", "=Quit", "Выход" },
		{ "tip", "", "", "", "#BEZUG!" },
		{ "cards", "other", "", "", "#ERROR!" },
	}));
	BOOST_REQUIRE(plan.error.empty());
	BOOST_CHECK(kinds(plan) == (std::vector<std::string>{ "extra_cells", "excel_error", "excel_error" }));
	BOOST_CHECK_EQUAL(plan.changed_keys, 1u);
	BOOST_CHECK(edt::import_report_text(plan, 10).find("row 2") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(ATableOfTwoLanguages_AnInheritingOne_AndATooLargeOneAreRefused)
{
	const std::string row = csv_of({ { "play", "", "", "Play", "Пуск" } });

	project_tables shared = project();
	shared.tables[2].file = shared.tables[0].file;
	BOOST_CHECK(!edt::strings_exchange::plan_import(shared, row).error.empty());

	project_tables inheriting = project();
	inheriting.tables[2].text = R"({"__type": "string_table_desc", "__parent": "res://p.desc", "language": "ru", "strings": {}})";
	BOOST_CHECK(!edt::strings_exchange::export_csv(inheriting, "ru").error.empty());

	const import_plan large = edt::strings_exchange::plan_import(project(),
		csv_of({ { "play", "", "", "Play", std::string(1100 * 1024, 'x') } }));
	BOOST_CHECK(!large.error.empty());
	BOOST_CHECK(large.files.empty());

	project_tables broken = project();
	broken.languages.push_back("de");
	broken.tables.push_back({ "de", res::tag{ "res://locale/ui.de.strings.desc" }, "{ broken" });
	BOOST_CHECK(edt::strings_exchange::plan_import(broken, row).error.empty());
}

BOOST_AUTO_TEST_CASE(WhatATableAlreadySaysIsNoError_AndARefusedRowLeavesItsKeyFree)
{
	project_tables tables = project();
	tables.tables[0].text = table("en", R"({"play": "#1!"})");
	const import_plan plan = edt::strings_exchange::plan_import(tables, csv_of({
		{ "play", "", "", "#1!", "#DEĞER!" },
		{ "play", "", "", "#1!", "#1!" },
	}));
	BOOST_REQUIRE(plan.error.empty());
	BOOST_CHECK(kinds(plan) == std::vector<std::string>{ "excel_error" });
	BOOST_CHECK_EQUAL(plan.changed_keys, 1u);

	tables.tables[2].error = "no file 'res://locale/ui.ru.strings.desc'";
	const import_plan unread = edt::strings_exchange::plan_import(tables, csv_of({}));
	BOOST_CHECK(unread.error.find("no file") != std::string::npos);
}

BOOST_FIXTURE_TEST_CASE(TheImportCommandWritesOnlyWhatTheDryRunSaw, command_fixture)
{
	write_translations();
	const std::string before = russian_table("ui.ru.strings.desc");

	const cmd::result dry = call("localization.import_check", json::object{ { "path", "ru.csv" } });
	BOOST_REQUIRE_MESSAGE(dry.ok, dry.error);
	BOOST_CHECK(russian_table("ui.ru.strings.desc") == before);
	BOOST_CHECK(!call("localization.import", json::object{ { "path", "ru.csv" } }).ok);

	write_text(dir.path() / "ru.csv", csv_of({ { "play", "", "", "Play", "Старт" } }));
	const cmd::result stale = call("localization.import", json::object{ { "path", "ru.csv" }, { "version", dry.value.at("version") } });
	BOOST_CHECK(stale.code == cmd::codes::stale);
	BOOST_CHECK(russian_table("ui.ru.strings.desc") == before);

	unsaved = res::tag{ "res://locale/ui.ru.strings.desc" };
	BOOST_CHECK(call("localization.import_check", json::object{ { "path", "ru.csv" } }).code == cmd::codes::busy);
	unsaved = res::tag{};
	BOOST_REQUIRE(import_after_check().ok);
	BOOST_CHECK(russian_table("ui.ru.strings.desc").find("Старт") != std::string::npos);
}

BOOST_FIXTURE_TEST_CASE(ASecondTableThatCannotBeWrittenLeavesBothAsTheyWere, command_fixture)
{
	write_translations();
	const std::string first = russian_table("ui.ru.strings.desc");
	mount({ "res://**", "!res://locale/menu.ru.strings.desc" });
	const cmd::result refused = import_after_check();
	BOOST_CHECK(!refused.ok);
	BOOST_CHECK(refused.error.find("nothing is changed") != std::string::npos);
	BOOST_CHECK(strings_of(russian_table("ui.ru.strings.desc")) == strings_of(first));
}

BOOST_FIXTURE_TEST_CASE(TheExportCommandDoesNotReplaceAFileUnasked_AndKeepsTheAgentInTheProject, command_fixture)
{
	const json::object wanted{ { "language", "ru" }, { "path", "ru.csv" } };
	const cmd::result made = call("localization.export", wanted);
	BOOST_REQUIRE_MESSAGE(made.ok, made.error);
	BOOST_CHECK(made.value.at("path") == "ru.csv");

	write_text(dir.path() / "ru.csv", "theirs");
	BOOST_CHECK(!call("localization.export", wanted).ok);
	BOOST_CHECK(read_text(dir.path() / "ru.csv") == "theirs");
	json::object over = wanted;
	over["overwrite"] = true;
	BOOST_CHECK(call("localization.export", over).ok);

	test_util::temp_dir outside{ "edt_strings_exchange_outside" };
	write_text(outside.path() / "theirs.csv", "theirs");
	std::error_code no_links;
	std::filesystem::create_symlink(outside.path() / "theirs.csv", dir.path() / "link.csv", no_links);
	if (!no_links) {
		BOOST_CHECK(!call("localization.export", json::object{ { "language", "ru" }, { "path", "link.csv" }, { "overwrite", true } }).ok);
		BOOST_CHECK(!call("localization.import_check", json::object{ { "path", "link.csv" } }).ok);
		BOOST_CHECK(read_text(outside.path() / "theirs.csv") == "theirs");
	}
}

BOOST_AUTO_TEST_SUITE_END()
