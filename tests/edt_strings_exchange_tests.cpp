#include <boost/test/unit_test.hpp>
#include "localization/edt_strings_csv.h"
#include "localization/edt_strings_exchange.h"
#include "localization/edt_strings_exchange_commands.h"

#include <boost/json.hpp>

#include <algorithm>
#include <filesystem>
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
	const std::string undone = edt::strings_exchange::write_tables(plan, [&](const res::tag& file, const std::string& text) {
		if (file == plan.files[1].file) return false;
		disk[file.string()] = text;
		return true;
	});
	BOOST_CHECK(undone.find("nothing is changed") != std::string::npos);
	BOOST_CHECK(disk.at(plan.files[0].file.string()) == plan.files[0].previous);

	int writes = 0;
	const std::string stuck = edt::strings_exchange::write_tables(plan, [&](const res::tag&, const std::string&) { return ++writes == 1; });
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

BOOST_AUTO_TEST_SUITE_END()
