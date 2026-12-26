#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "controller/edt_desc_file_commands.h"
#include "localization/edt_strings_document.h"

#include <snk/resource/res_system.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>

#include <boost/json.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>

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
	BOOST_CHECK(document.overwrite().saved);
	BOOST_CHECK(read_text(russian).find("Старт") == std::string::npos);
}

BOOST_AUTO_TEST_SUITE_END()
