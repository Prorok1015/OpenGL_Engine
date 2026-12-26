#include <boost/test/unit_test.hpp>

#include <snk/scene/scn_localization_checks.h>

#include <algorithm>

namespace
{
	using loc::finding_kind;

	loc::string_table_entries table(std::string_view strings)
	{
		loc::string_table_entries out;
		BOOST_REQUIRE(desc::json_codec<loc::string_table_entries>::from_json(out, json::parse(strings)));
		return out;
	}

	std::vector<std::string> keys_of(const std::vector<loc::finding>& found, finding_kind kind, std::string_view language)
	{
		const auto at = std::ranges::find_if(found, [&](const loc::finding& each) { return each.kind == kind && each.language == language; });
		return at == found.end() ? std::vector<std::string>{} : at->keys;
	}

	using keys = std::vector<std::string>;
}

BOOST_AUTO_TEST_SUITE(ScnLocalizationCheckTests)

BOOST_AUTO_TEST_CASE(ATranslationIsComparedWithTheBase_OneFindingATableAndKind)
{
	const loc::string_table_entries en = table(R"({ "a": "A {name}", "b": "B", "c": "C",
		"cards": { "one": "{count} card", "other": "{count} cards" }, "gone": "G" })");
	const loc::string_table_entries ru = table(R"({ "a": "A", "extra": "E",
		"cards": { "one": "{count} карта", "other": "{count} карты" } })");
	const loc::string_table_entries again = table(R"({ "a": "A {name}", "bad": 7 })");
	const std::vector<loc::checked_table> tables{ { "en", "en.strings", &en }, { "ru", "ru.strings", &ru },
		{ "ru", "ru2.strings", &again }, { "de", "de.strings", nullptr } };

	const std::vector<loc::finding> found = loc::check_tables("en", tables);
	BOOST_CHECK(keys_of(found, finding_kind::missing_key, "ru") == (keys{ "b", "c", "gone" }));
	BOOST_CHECK(keys_of(found, finding_kind::extra_key, "ru") == keys{ "extra" });
	BOOST_CHECK(keys_of(found, finding_kind::placeholders, "ru") == keys{ "a" });
	BOOST_CHECK(keys_of(found, finding_kind::missing_form, "ru") == keys{ "cards" });
	BOOST_CHECK(keys_of(found, finding_kind::duplicate_key, "ru") == keys{ "a" });
	BOOST_CHECK(keys_of(found, finding_kind::unreadable_entry, "ru") == keys{ "bad" });
	BOOST_CHECK(std::ranges::any_of(found, [](const loc::finding& each) {
		return each.kind == finding_kind::unreadable_table && each.file == "de.strings";
	}));
}

BOOST_AUTO_TEST_CASE(ALanguageTakesTheKeysOfItsPrimaryOne)
{
	const loc::string_table_entries en = table(R"({ "a": "A", "b": "B" })");
	const loc::string_table_entries pt = table(R"({ "a": "A" })");
	const loc::string_table_entries br = table(R"({ "b": "B" })");
	const std::vector<loc::checked_table> tables{ { "en", "en", &en }, { "pt", "pt", &pt }, { "pt-BR", "br", &br } };
	const std::vector<loc::finding> found = loc::check_tables("en", tables);
	BOOST_CHECK(keys_of(found, finding_kind::missing_key, "pt-BR").empty());
	BOOST_CHECK(keys_of(found, finding_kind::missing_key, "pt") == keys{ "b" });
}

BOOST_AUTO_TEST_CASE(AKeyNoTableHasIsFoundByItsFile_AndARowNamesTheFirstFew)
{
	const loc::string_table_entries en = table(R"({ "a": "A" })");
	const std::vector<loc::checked_table> tables{ { "en", "en", &en } };
	const std::vector<loc::named_key> named{ { "level", "a" }, { "level", "z" }, { "level", "y" }, { "level", "z" } };
	const std::vector<loc::finding> found = loc::check_keys(named, tables);
	BOOST_REQUIRE_EQUAL(found.size(), 1u);
	BOOST_CHECK_EQUAL(found.front().file, "level");
	BOOST_CHECK(found.front().keys == (keys{ "y", "z" }));
	BOOST_CHECK_EQUAL(loc::describe(found.front(), 1), "2 key(s) a text_key names are in no string table: y, ...");
}

BOOST_AUTO_TEST_CASE(ThePlaceholdersOfAStringAreTheNamesItReplaces)
{
	BOOST_CHECK(loc::placeholders_of("{b} {{c}} {a} {b} {") == (keys{ "a", "b" }));
}

BOOST_AUTO_TEST_SUITE_END()
