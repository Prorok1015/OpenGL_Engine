#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "test_inspector_window.hpp"
#include "controller/edt_desc_file_commands.h"
#include "localization/edt_strings_autosave.h"
#include "localization/edt_strings_document.h"
#include "localization/edt_strings_panel.h"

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
	namespace json = boost::json;
	constexpr std::size_t k_one = 0;
	constexpr std::size_t k_few = 1;
	constexpr std::size_t k_other = 3;

	std::string table(std::string_view language, std::string_view strings)
	{
		return std::string(R"({"__type": "string_table_desc", "__version": 1, "language": ")") + std::string(language)
			+ R"(", "strings": )" + std::string(strings) + "}";
	}

	edt::strings_exchange::project_tables project()
	{
		edt::strings_exchange::project_tables out;
		out.base = "en";
		out.languages = { "ru", "en" };
		out.tables.push_back({ "en", res::tag{ "res://locale/ui.en.strings.desc" },
			table("en", R"({"cards": {"one": "{count} card", "other": "{count} cards"}, "play": "Play"})") });
		out.tables.push_back({ "ru", res::tag{ "res://locale/ui.ru.strings.desc" }, table("ru", "{}") });
		return out;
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

	struct document_fixture : test_util::scene_env
	{
		document_fixture()
		{
			for (const auto& each : project().tables) write_text(res_root / each.file.relative(), each.text);
			write_text(res_root / "locale" / "localization.desc", R"({"__type": "localization_desc", "base": "en", "languages": [
				{"code": "en", "name": "English", "tables": ["res://locale/ui.en.strings.desc"]},
				{"code": "ru", "name": "Russian", "tables": ["res://locale/ui.ru.strings.desc"]}]})");
			rs->unregistrate_resolver(res::tag::default_protocol());
			rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<std::filesystem::path>{ res_root },
				res::mount_access::read_write, res::write_policy::allow_all());
		}

		~document_fixture() { rs->unregistrate_resolver(res::tag::default_protocol()); }

		edt::strings_document::ports ports()
		{
			return { .resources = *rs, .descs = *descs, .layout = [this] {
					edt::desc_file_layout layout;
					layout.top_layer = [this] { return res_root; };
					layout.layers = [this] { return std::vector<std::filesystem::path>{ res_root }; };
					return layout;
				},
				.edited_elsewhere = [this](const res::tag& file) { return file == elsewhere; } };
		}

		test_util::temp_dir dir{ "edt_strings_table" };
		const std::filesystem::path res_root = dir.path() / "res";
		res::tag elsewhere;
	};

	const edt::strings_document::left_out_writer no_file = [](const std::vector<std::string>&) { return std::string{}; };

	// The window of a document, driven by a mouse and a keyboard at the places its cells report.
	struct panel_driver
	{
		explicit panel_driver(edt::strings_document& document)
			: panel({ .document = [&document] { return &document; }, .open = [] { return std::string{}; }, .save = [] {},
				.keep_edits = [] {}, .reload = [] {}, .close = [] {}, .show_manifest = [] {},
				.on_cell = [this](const std::string& cell, float x, float y) { cells[cell] = ImVec2(x, y); } })
		{
			frames(3);
		}

		explicit panel_driver(edt::strings_panel::ports ports)
			: panel([this, &ports] {
				ports.on_cell = [this](const std::string& cell, float x, float y) { cells[cell] = ImVec2(x, y); };
				return std::move(ports);
			}())
		{
			frames(3);
		}

		void frames(int count)
		{
			for (int i = 0; i < count; ++i) {
				imgui.frame([this] {
					ImGui::SetNextWindowPos(ImVec2(0.f, 0.f));
					ImGui::SetNextWindowSize(ImVec2(800.f, 600.f));
					panel.render();
				});
			}
		}

		void click(const std::string& cell)
		{
			BOOST_REQUIRE_MESSAGE(cells.contains(cell), cell);
			ImGuiIO& io = ImGui::GetIO();
			const ImVec2 at = cells.at(cell);
			io.AddMousePosEvent(at.x, at.y);
			frames(1);
			io.AddMouseButtonEvent(0, true);
			frames(1);
			io.AddMouseButtonEvent(0, false);
			frames(3);
		}

		void type(const char* text)
		{
			ImGui::GetIO().AddInputCharactersUTF8(text);
			frames(2);
		}

		void press(ImGuiKey key)
		{
			ImGui::GetIO().AddKeyEvent(key, true);
			frames(1);
			ImGui::GetIO().AddKeyEvent(key, false);
			frames(2);
		}

		test_util::imgui_ctx imgui;
		std::map<std::string, ImVec2> cells;
		edt::strings_panel panel;
	};
}

BOOST_AUTO_TEST_SUITE(EdtStringsTableTests)

BOOST_AUTO_TEST_CASE(TheFormsOfAKeyAreThoseItsLanguagesNeed_AndAnEditIsUndone)
{
	edt::strings_model model;
	model.load(project(), {});
	BOOST_CHECK(model.languages() == (std::vector<std::string>{ "en", "ru" }));
	BOOST_CHECK(model.keys() == (std::vector<std::string>{ "cards", "play" }));
	BOOST_CHECK_EQUAL(model.forms("cards").size(), 4u);
	BOOST_CHECK(!model.takes_form("en", "cards", k_few));
	BOOST_CHECK(model.takes_form("ru", "cards", k_few));
	BOOST_CHECK(model.missing("ru", "play"));
	BOOST_CHECK(!model.dirty());

	BOOST_CHECK(model.set("ru", "play", k_other, "Играть").empty());
	BOOST_CHECK(model.value("ru", "play", k_other) == "Играть");
	BOOST_CHECK(!model.missing("ru", "play"));
	BOOST_CHECK(model.dirty());
	BOOST_CHECK(model.undo());
	BOOST_CHECK(!model.value("ru", "play", k_other));
	BOOST_CHECK(!model.dirty());
	BOOST_CHECK(model.redo());
	BOOST_CHECK(model.set("ru", "play", k_other, "").empty());
	BOOST_CHECK(!model.value("ru", "play", k_other));
	BOOST_CHECK(!model.dirty());
}

BOOST_AUTO_TEST_CASE(APluralWithoutOtherIsNotWritten)
{
	edt::strings_model model;
	model.load(project(), {});
	BOOST_CHECK(model.set("ru", "cards", k_one, "{n} карта").empty());
	BOOST_CHECK(model.mismatched("ru", "cards", k_one));
	BOOST_CHECK(!model.changes().error.empty());
	BOOST_CHECK(model.set("ru", "cards", k_other, "{count} карты").empty());
	const auto plan = model.changes();
	BOOST_REQUIRE(plan.error.empty());
	BOOST_REQUIRE_EQUAL(plan.files.size(), 1u);
	const json::value written = json::parse(plan.files[0].text);
	BOOST_CHECK(written.at("strings").at("cards").at("one") == "{n} карта");
	model.mark_saved(plan.files);
	BOOST_CHECK(!model.dirty());
	BOOST_CHECK(model.undo());
	BOOST_CHECK(model.dirty());
}

BOOST_AUTO_TEST_CASE(ANewKeyGoesIntoABaseTable_AndATakenOneIsRefused)
{
	edt::strings_model model;
	model.load(project(), {});
	const res::tag into = model.base_tables().at(0);
	BOOST_CHECK(!model.add_key("play", "x", false, into).empty());
	BOOST_CHECK(!model.add_key("  ", "x", false, into).empty());
	BOOST_CHECK(model.add_key("menu.quit", "Quit", false, into).empty());
	BOOST_CHECK(model.value("en", "menu.quit", k_other) == "Quit");
	BOOST_CHECK(model.add_key("wins", "{count} wins", true, into).empty());
	BOOST_CHECK(model.plural("wins"));
	BOOST_CHECK(model.value("en", "wins", k_one) == "{count} wins");
	BOOST_CHECK(model.undo());
	BOOST_CHECK(model.undo());
	BOOST_CHECK(!model.dirty());
}

BOOST_AUTO_TEST_CASE(AFileThatIsNotTheProjectsToWriteIsReadOnly)
{
	edt::strings_model model;
	model.load(project(), { res::tag{ "res://locale/ui.ru.strings.desc" } });
	BOOST_CHECK(!model.read_only_reason("ru").empty());
	BOOST_CHECK(!model.set("ru", "play", k_other, "x").empty());
	BOOST_CHECK(model.read_only_reason("en").empty());
}

BOOST_FIXTURE_TEST_CASE(ASaveWritesTheChangedTable_AndNotOverAChangeOnDisk, document_fixture)
{
	edt::strings_document document(ports());
	BOOST_REQUIRE(document.reload().empty());
	const std::filesystem::path english = res_root / "locale" / "ui.en.strings.desc";
	const std::filesystem::path russian = res_root / "locale" / "ui.ru.strings.desc";
	const std::string english_before = read_text(english);

	BOOST_REQUIRE(document.set("ru", "play", k_other, "Играть").empty());
	elsewhere = res::tag{ "res://locale/ui.ru.strings.desc" };
	BOOST_CHECK(!document.save().saved);
	elsewhere = res::tag{};
	BOOST_REQUIRE(document.save().saved);
	BOOST_CHECK(read_text(russian).find("Играть") != std::string::npos);
	BOOST_CHECK(read_text(english) == english_before);

	pump();
	document.tick();
	BOOST_CHECK(document.undo());

	write_text(russian, table("ru", R"({"play": "Старт"})"));
	const edt::save_result refused = document.save();
	BOOST_CHECK(!refused.saved);
	BOOST_CHECK(document.conflicted());
	BOOST_CHECK(read_text(russian).find("Старт") != std::string::npos);

	const edt::strings_document::merged asked = document.keep_edits(std::nullopt, no_file);
	BOOST_CHECK(asked.error.empty());
	BOOST_CHECK_EQUAL(asked.clashes.size(), 1u);
	BOOST_CHECK(document.conflicted());
	BOOST_CHECK(document.keep_edits(edt::strings_document::answer{ true, asked.clashes }, no_file).error.empty());
	BOOST_CHECK(!document.conflicted());
	BOOST_REQUIRE(document.save().saved);
	BOOST_CHECK(read_text(russian).find("Старт") == std::string::npos);
}

BOOST_FIXTURE_TEST_CASE(KeepingTheEditsLeavesWhatChangedOnDiskInOtherKeys, document_fixture)
{
	edt::strings_document document(ports());
	BOOST_REQUIRE(document.reload().empty());
	const std::filesystem::path russian = res_root / "locale" / "ui.ru.strings.desc";

	BOOST_REQUIRE(document.set("ru", "play", k_other, "Играть").empty());
	write_text(russian, table("ru", R"({"pulled": "Чужая"})"));
	const edt::strings_document::merged done = document.keep_edits(std::nullopt, no_file);
	BOOST_CHECK(done.error.empty());
	BOOST_CHECK(done.clashes.empty());
	BOOST_CHECK(document.is_dirty());
	BOOST_REQUIRE(document.save().saved);
	BOOST_CHECK(read_text(russian).find("Чужая") != std::string::npos);
	BOOST_CHECK(read_text(russian).find("Играть") != std::string::npos);
}

BOOST_FIXTURE_TEST_CASE(ATableGoneFromDiskIsMadeAgainBySave, document_fixture)
{
	edt::strings_document document(ports());
	BOOST_REQUIRE(document.reload().empty());
	const std::filesystem::path russian = res_root / "locale" / "ui.ru.strings.desc";

	BOOST_REQUIRE(document.set("ru", "play", k_other, "Играть").empty());
	std::filesystem::remove(russian);
	BOOST_CHECK(document.keep_edits(std::nullopt, no_file).error.empty());
	const edt::save_result saved = document.save();
	BOOST_CHECK_MESSAGE(saved.saved, saved.error);
	BOOST_CHECK(read_text(russian).find("Играть") != std::string::npos);
}

BOOST_FIXTURE_TEST_CASE(ASaveWhoseSecondTableFailsPutsTheFirstBack_AndTakesAMadeOneAway, document_fixture)
{
	const std::filesystem::path english = res_root / "locale" / "ui.en.strings.desc";
	const std::filesystem::path russian = res_root / "locale" / "ru" / "ui.strings.desc";
	write_text(russian, read_text(res_root / "locale" / "ui.ru.strings.desc"));
	write_text(res_root / "locale" / "localization.desc", R"({"__type": "localization_desc", "base": "en", "languages": [
		{"code": "en", "name": "English", "tables": ["res://locale/ui.en.strings.desc"]},
		{"code": "ru", "name": "Russian", "tables": ["res://locale/ru/ui.strings.desc"]}]})");
	edt::strings_document document(ports());
	BOOST_REQUIRE(document.reload().empty());
	BOOST_REQUIRE(document.set("en", "play", k_other, "Go").empty());
	BOOST_REQUIRE(document.set("ru", "play", k_other, "Играть").empty());
	std::filesystem::remove(english);
	// A file where its folder was: the second table cannot be written.
	std::filesystem::remove_all(russian.parent_path());
	write_text(russian.parent_path(), "taken");

	BOOST_CHECK(!document.save().saved);
	BOOST_CHECK(!std::filesystem::exists(english));
	BOOST_CHECK(document.is_dirty());
}

BOOST_FIXTURE_TEST_CASE(WhatIsTypedInACellIsOfTheDocument_UntilEscTakesItBack, document_fixture)
{
	edt::strings_document document(ports());
	BOOST_REQUIRE(document.reload().empty());
	panel_driver driver(document);

	driver.click("play/ru/3");
	driver.type("Play it");
	BOOST_CHECK(document.is_dirty());
	BOOST_CHECK(document.has_unsaved(res::tag{ "res://locale/ui.ru.strings.desc" }));
	BOOST_CHECK(document.flush().empty());
	BOOST_CHECK(document.model().value("ru", "play", k_other) == "Play it");
	BOOST_CHECK(document.undo());
	BOOST_CHECK(!document.is_dirty());

	driver.frames(2);
	driver.click("play/ru/3");
	driver.type("Start");
	driver.press(ImGuiKey_Escape);
	BOOST_CHECK(!document.is_dirty());
	BOOST_CHECK(!document.model().value("ru", "play", k_other));
}

BOOST_FIXTURE_TEST_CASE(ASaveFromAnOpenCellWritesIt_AndAMoveToAnotherCellKeepsEachText, document_fixture)
{
	edt::strings_document document(ports());
	BOOST_REQUIRE(document.reload().empty());
	panel_driver driver(document);

	driver.click("play/ru/3");
	driver.type("One");
	driver.click("play/en/3");
	BOOST_CHECK(document.model().value("ru", "play", k_other) == "One");
	BOOST_CHECK(document.model().value("en", "play", k_other) == "Play");

	driver.click("play/ru/3");
	driver.press(ImGuiKey_End);
	driver.type(" two");
	BOOST_REQUIRE(document.save().saved);
	BOOST_CHECK(read_text(res_root / "locale" / "ui.ru.strings.desc").find("two") != std::string::npos);
	driver.frames(2);
	BOOST_CHECK(!document.is_dirty());
}

BOOST_AUTO_TEST_CASE(ARefusedBaseTableKeepsItsPlace_AndTheOthersStayEditable)
{
	edt::strings_exchange::project_tables tables;
	tables.base = "en";
	tables.languages = { "en", "ru" };
	tables.tables.push_back({ "en", res::tag{ "res://a.en.desc" },
		R"({"__type": "string_table_desc", "__parent": "res://p.desc", "language": "en", "strings": {"a": "A"}})" });
	tables.tables.push_back({ "en", res::tag{ "res://b.en.desc" }, table("en", R"({"b": "B", "broken": 5})") });
	tables.tables.push_back({ "ru", res::tag{ "res://a.ru.desc" }, table("ru", "{}") });
	tables.tables.push_back({ "ru", res::tag{ "res://b.ru.desc" }, table("ru", "{}") });
	edt::strings_model model;
	model.load(tables, {});

	BOOST_CHECK(model.value("en", "a", k_other) == "A");
	BOOST_CHECK(model.file_of("ru", "b") == res::tag{ "res://b.ru.desc" });
	BOOST_CHECK(model.read_only_reason("en").empty());
	BOOST_CHECK(!model.set("en", "a", k_other, "x").empty());
	BOOST_CHECK(model.set("en", "b", k_other, "x").empty());
	BOOST_CHECK(!model.read_only_reason("en", "broken").empty());
	BOOST_CHECK(model.base_tables() == std::vector<res::tag>{ res::tag{ "res://b.en.desc" } });
}

BOOST_AUTO_TEST_CASE(AKeyNobodyCouldTypeAgainIsRefused)
{
	edt::strings_model model;
	model.load(project(), {});
	const res::tag into = model.base_tables().at(0);
	for (const std::string& key : { std::string("x\ny"), std::string("\x01"), std::string("a\0b", 3), std::string("tail "),
			std::string(" head") }) {
		BOOST_CHECK(!model.add_key(key, "x", false, into).empty());
	}
	BOOST_CHECK(!model.dirty());
}

BOOST_FIXTURE_TEST_CASE(WhatIsTypedOutlivesAChangeOnDisk_AndAskingDoesNotRecordIt, document_fixture)
{
	edt::strings_document document(ports());
	BOOST_REQUIRE(document.reload().empty());
	const res::tag russian_tag{ "res://locale/ui.ru.strings.desc" };
	document.type("ru", "play", k_other, "Halfway");
	BOOST_CHECK(document.has_unsaved(russian_tag));
	BOOST_CHECK(!document.has_unsaved(res::tag{ "res://locale/ui.en.strings.desc" }));
	BOOST_CHECK(!document.model().dirty());

	write_text(res_root / "locale" / "ui.ru.strings.desc", table("ru", R"({"play": "Theirs"})"));
	rs->signal_changed(russian_tag);
	pump();
	document.tick();
	BOOST_CHECK(document.conflicted());
	BOOST_CHECK(document.model().value("ru", "play", k_other) == "Halfway");
	BOOST_CHECK(document.undo());
	document.tick();
	rs->signal_changed(russian_tag);
	pump();
	document.tick();
	// The redo keeps the banner: the person's Reload reads the file.
	BOOST_CHECK(document.conflicted());
	BOOST_REQUIRE(document.reload().empty());
	BOOST_CHECK(document.model().value("ru", "play", k_other) == "Theirs");
}

BOOST_FIXTURE_TEST_CASE(AnUndoUnderTheBannerKeepsItsRedo, document_fixture)
{
	edt::strings_document document(ports());
	BOOST_REQUIRE(document.reload().empty());
	BOOST_REQUIRE(document.set("ru", "play", k_other, "Mine").empty());
	write_text(res_root / "locale" / "ui.en.strings.desc", table("en", R"({"play": "Start"})"));
	rs->signal_changed(res::tag{ "res://locale/ui.en.strings.desc" });
	pump();
	document.tick();
	BOOST_REQUIRE(document.conflicted());
	BOOST_CHECK(document.undo());
	document.tick();
	BOOST_CHECK(document.redo());
	BOOST_CHECK(document.model().value("ru", "play", k_other) == "Mine");
}

BOOST_FIXTURE_TEST_CASE(AFailedReadingIsNotTriedAgainEveryFrame, document_fixture)
{
	edt::strings_document document(ports());
	BOOST_REQUIRE(document.reload().empty());
	const res::tag manifest{ "res://locale/localization.desc" };
	write_text(res_root / "locale" / "localization.desc", "{ broken");
	rs->signal_changed(manifest);
	pump();
	document.tick();
	BOOST_CHECK(!document.reload_error().empty());
	const std::uint64_t seen = document.generation();
	for (int frame = 0; frame < 5; ++frame) document.tick();
	BOOST_CHECK_EQUAL(document.generation(), seen);
	BOOST_CHECK(document.model().value("en", "play", k_other) == "Play");
}

BOOST_FIXTURE_TEST_CASE(AManifestChangedUnderEditsIsReadAfterTheSave, document_fixture)
{
	edt::strings_document document(ports());
	BOOST_REQUIRE(document.reload().empty());
	BOOST_REQUIRE(document.set("ru", "play", k_other, "Играть").empty());
	write_text(res_root / "locale" / "localization.desc", R"({"__type": "localization_desc", "base": "en", "languages": [
		{"code": "en", "name": "English", "tables": ["res://locale/ui.en.strings.desc"]},
		{"code": "ru", "name": "Russian", "tables": ["res://locale/ui.ru.strings.desc"]},
		{"code": "de", "name": "Deutsch", "tables": []}]})");
	rs->signal_changed(res::tag{ "res://locale/localization.desc" });
	pump();
	document.tick();
	BOOST_REQUIRE(document.save().saved);
	BOOST_CHECK_EQUAL(document.model().languages().size(), 3u);
}

BOOST_FIXTURE_TEST_CASE(ASavedCellStaysOpenForMoreTyping, document_fixture)
{
	edt::strings_document document(ports());
	BOOST_REQUIRE(document.reload().empty());
	panel_driver driver(document);
	driver.click("play/ru/3");
	driver.type("One");
	BOOST_REQUIRE(document.save().saved);
	driver.frames(2);
	driver.type(" more");
	BOOST_CHECK(document.is_dirty());
	BOOST_REQUIRE(document.save().saved);
	BOOST_CHECK(read_text(res_root / "locale" / "ui.ru.strings.desc").find("One more") != std::string::npos);
}

BOOST_FIXTURE_TEST_CASE(WhatWasNotSavedComesBackFromTheAutosave_TheOpenCellToo, document_fixture)
{
	std::vector<std::byte> record;
	{
		edt::strings_document before(ports());
		BOOST_REQUIRE(before.reload().empty());
		BOOST_REQUIRE(before.set("ru", "cards", k_one, "{count} карта").empty());
		before.type("ru", "play", k_other, "Играть");
		record = before.autosave_capture().bytes;
		BOOST_CHECK(!before.model().value("ru", "play", k_other));
	}
	edt::strings_document document(ports());
	BOOST_REQUIRE(document.reload().empty());
	const auto done = document.restore(record);
	BOOST_REQUIRE_MESSAGE(done.error.empty(), done.error);
	BOOST_CHECK(done.left_out.empty());
	BOOST_CHECK(document.model().value("ru", "play", k_other) == "Играть");
	BOOST_CHECK(document.model().value("ru", "cards", k_one) == "{count} карта");
	BOOST_CHECK(!document.model().value("ru", "cards", k_other));
	BOOST_CHECK(document.restore(record).error.empty());
	BOOST_CHECK(document.undo());
	BOOST_CHECK(!document.is_dirty());
}

BOOST_FIXTURE_TEST_CASE(AKeyChangedSinceTheAutosaveIsNotTakenOver_AndStaysInTheRecord, document_fixture)
{
	std::vector<std::byte> record;
	{
		edt::strings_document before(ports());
		BOOST_REQUIRE(before.reload().empty());
		BOOST_REQUIRE(before.set("ru", "play", k_other, "Mine").empty());
		BOOST_REQUIRE(before.set("en", "play", k_other, "Start").empty());
		record = before.autosave_capture().bytes;
	}
	write_text(res_root / "locale" / "ui.ru.strings.desc", table("ru", R"({"play": "Theirs"})"));
	edt::strings_document document(ports());
	BOOST_REQUIRE(document.reload().empty());
	const auto done = document.restore(record);
	BOOST_REQUIRE_MESSAGE(done.error.empty(), done.error);
	BOOST_REQUIRE_EQUAL(done.left_out.size(), 1u);
	BOOST_CHECK(done.left_out[0].find("Mine") != std::string::npos);
	BOOST_CHECK(document.model().value("ru", "play", k_other) == "Theirs");
	BOOST_CHECK(document.model().value("en", "play", k_other) == "Start");
	const auto kept = edt::read_strings_autosave(document.autosave_capture().bytes);
	BOOST_CHECK_EQUAL(kept.edits.size(), 2u);
}

BOOST_FIXTURE_TEST_CASE(ARestoreThatLeavesNoRoomForASnapshotIsRefused, document_fixture)
{
	const std::string half(5 * 1024 * 1024, 'x');
	std::vector<std::byte> record;
	{
		edt::strings_document before(ports());
		BOOST_REQUIRE(before.reload().empty());
		BOOST_REQUIRE(before.set("ru", "play", k_other, half).empty());
		record = before.autosave_capture().bytes;
	}
	edt::strings_document document(ports());
	BOOST_REQUIRE(document.reload().empty());
	BOOST_REQUIRE(document.set("en", "play", k_other, half).empty());
	const auto done = document.restore(record);
	BOOST_CHECK(!done.error.empty());
	BOOST_CHECK(done.content.empty());
}

BOOST_FIXTURE_TEST_CASE(ARecordThatIsNotOneChangesNothing, document_fixture)
{
	edt::strings_document document(ports());
	BOOST_REQUIRE(document.reload().empty());
	const auto restored = [&document](std::string_view text) {
		const std::byte* data = reinterpret_cast<const std::byte*>(text.data());
		return document.restore({ data, text.size() });
	};
	for (const std::string_view broken : { "{", "[]", R"({"format":2,"tables":[]})",
			R"({"format":1,"tables":[{"file":"res://locale/ui.en.strings.desc","keys":{"play":{"was":"Play","now":5}}}]})" }) {
		BOOST_CHECK(!restored(broken).error.empty());
	}
	const auto elsewhere_file = restored(
		R"({"format":1,"tables":[{"file":"res://other.desc","keys":{"x":{"was":null,"now":"y"}}}]})");
	BOOST_CHECK(!elsewhere_file.error.empty());
	const auto bad_key = restored(
		R"({"format":1,"tables":[{"file":"res://locale/ui.en.strings.desc","keys":{"a\nb":{"was":null,"now":"y"}}}]})");
	BOOST_CHECK(!bad_key.error.empty());
	BOOST_CHECK(!document.is_dirty());
}

BOOST_AUTO_TEST_CASE(TheQuestionToConnectATable_GoesWithTheCodeItWasAskedAbout)
{
	int calls = 0;
	edt::strings_panel::ports ports{ .document = [] { return static_cast<edt::strings_document*>(nullptr); },
		.open = [] { return std::string{}; }, .save = [] {}, .keep_edits = [] {}, .reload = [] {}, .close = [] {}, .show_manifest = [] {} };
	ports.missing = [] { return true; };
	ports.create = [&calls](const std::string&, const std::string&, bool) {
		++calls;
		return edt::strings_setup_result{ {}, res::tag{ "res://locale/ui.en.strings.desc" } };
	};
	panel_driver driver(std::move(ports));

	driver.click("language/apply");
	BOOST_REQUIRE_EQUAL(calls, 1);
	driver.cells.clear();
	driver.frames(1);
	BOOST_CHECK(driver.cells.contains("language/connect"));

	driver.click("language/code");
	driver.type("x");
	driver.cells.clear();
	driver.frames(1);
	BOOST_CHECK(!driver.cells.contains("language/connect"));
	BOOST_CHECK_EQUAL(calls, 1);
}

BOOST_FIXTURE_TEST_CASE(TheFilesStringIsTakenWhereItWasAskedAbout_AndANewClashIsAskedAgain, document_fixture)
{
	edt::strings_document document(ports());
	BOOST_REQUIRE(document.reload().empty());
	const std::filesystem::path russian = res_root / "locale" / "ui.ru.strings.desc";
	BOOST_REQUIRE(document.set("ru", "play", k_other, "Играть").empty());
	write_text(russian, table("ru", R"({"play": "Старт"})"));
	const edt::strings_document::merged asked = document.keep_edits(std::nullopt, no_file);
	BOOST_REQUIRE_EQUAL(asked.clashes.size(), 1u);

	write_text(russian, table("ru", R"({"play": "Пуск"})"));
	const edt::strings_document::merged again = document.keep_edits(edt::strings_document::answer{ false, asked.clashes }, no_file);
	BOOST_REQUIRE_EQUAL(again.clashes.size(), 1u);
	BOOST_CHECK(document.is_dirty());

	BOOST_CHECK(document.keep_edits(edt::strings_document::answer{ false, again.clashes }, no_file).clashes.empty());
	BOOST_CHECK(!document.is_dirty());
	BOOST_CHECK(document.model().value("ru", "play", k_other) == "Пуск");
}

BOOST_FIXTURE_TEST_CASE(ASaveOfATableTheManifestNoLongerNamesWritesNothing, document_fixture)
{
	const std::filesystem::path manifest = res_root / "locale" / "localization.desc";
	const std::filesystem::path russian = res_root / "locale" / "ui.ru.strings.desc";
	const std::filesystem::path renamed = res_root / "locale" / "ru.strings.desc";
	const std::string renamed_manifest = R"({"__type": "localization_desc", "base": "en", "languages": [
		{"code": "en", "name": "English", "tables": ["res://locale/ui.en.strings.desc"]},
		{"code": "ru", "name": "Russian", "tables": ["res://locale/ru.strings.desc"]}]})";
	const std::string removed_manifest = R"({"__type": "localization_desc", "base": "en", "languages": [
		{"code": "en", "name": "English", "tables": ["res://locale/ui.en.strings.desc"]}]})";

	for (const std::string& outside : { renamed_manifest, removed_manifest }) {
		edt::strings_document document(ports());
		write_text(russian, table("ru", "{}"));
		write_text(manifest, R"({"__type": "localization_desc", "base": "en", "languages": [
			{"code": "en", "name": "English", "tables": ["res://locale/ui.en.strings.desc"]},
			{"code": "ru", "name": "Russian", "tables": ["res://locale/ui.ru.strings.desc"]}]})");
		rs->signal_changed(res::tag{ "res://locale/localization.desc" });
		BOOST_REQUIRE(document.reload().empty());
		BOOST_REQUIRE(document.set("ru", "play", k_other, "Играть").empty());

		std::filesystem::rename(russian, renamed);
		write_text(manifest, outside);
		BOOST_CHECK(!document.save().saved);
		BOOST_CHECK(document.conflicted());
		BOOST_CHECK(!std::filesystem::exists(russian));
		BOOST_CHECK(document.is_dirty());

		std::vector<std::string> kept;
		const edt::strings_document::merged done = document.keep_edits(std::nullopt, [&kept](const std::vector<std::string>& texts) {
			kept = texts;
			return std::string{ "elsewhere.txt" };
		});
		BOOST_CHECK_EQUAL(done.error, "");
		BOOST_CHECK_EQUAL(done.left_out_file, "elsewhere.txt");
		BOOST_REQUIRE_EQUAL(kept.size(), 1u);
		BOOST_CHECK(kept.front().find("Играть") != std::string::npos);
		BOOST_CHECK(!document.conflicted());
	}
}

BOOST_FIXTURE_TEST_CASE(AnEditWithNowhereToGoKeepsTheOthers_OrNothingIsChanged, document_fixture)
{
	edt::strings_document document(ports());
	BOOST_REQUIRE(document.reload().empty());
	BOOST_REQUIRE(document.set("en", "play", k_other, "Go").empty());
	BOOST_REQUIRE(document.set("ru", "play", k_other, "Играть").empty());
	write_text(res_root / "locale" / "ui.ru.strings.desc", "<<<<<<< HEAD");

	BOOST_CHECK(!document.keep_edits(std::nullopt, no_file).error.empty());
	BOOST_CHECK(document.model().value("ru", "play", k_other) == "Играть");

	const edt::strings_document::merged done =
		document.keep_edits(std::nullopt, [](const std::vector<std::string>&) { return std::string{ "elsewhere.txt" }; });
	BOOST_CHECK_EQUAL(done.error, "");
	BOOST_CHECK(document.model().value("en", "play", k_other) == "Go");
	BOOST_CHECK(document.is_dirty());
}

BOOST_AUTO_TEST_SUITE_END()
