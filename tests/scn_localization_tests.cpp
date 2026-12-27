#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"

#include <snk/scene/scn_strings.h>
#include <snk/scene/scn_strings_desc.h>

#include <limits>

namespace
{
	using loc::plural_form;

	loc::string_entry plain(std::string text)
	{
		loc::string_entry entry;
		entry.forms[static_cast<std::size_t>(plural_form::other)] = std::move(text);
		return entry;
	}

	std::string formatted(std::string_view pattern, std::vector<loc::argument> arguments, std::string_view language = "en")
	{
		std::string out;
		loc::format_into(out, pattern, arguments, language);
		return out;
	}

	std::string looked_up(const loc::string_catalog& catalog, std::string_view language, std::string_view key,
		std::vector<loc::argument> arguments = {})
	{
		std::string out;
		catalog.format(out, language, key, arguments);
		return out;
	}
}

BOOST_AUTO_TEST_SUITE(ScnLocalizationTests)

BOOST_AUTO_TEST_CASE(CountsTakeTheCldrFormOfTheirLanguage)
{
	for (const std::int64_t n : { 1, 21, 101, -1 }) BOOST_CHECK(loc::plural_form_of("ru", n) == plural_form::one);
	for (const std::int64_t n : { 2, 3, 4, 22, 104 }) BOOST_CHECK(loc::plural_form_of("uk", n) == plural_form::few);
	for (const std::int64_t n : { 0, 5, 11, 12, 14, 20, 111 }) BOOST_CHECK(loc::plural_form_of("ru", n) == plural_form::many);

	BOOST_CHECK(loc::plural_form_of("en", 1) == plural_form::one);
	BOOST_CHECK(loc::plural_form_of("en", 0) == plural_form::other);
	BOOST_CHECK(loc::plural_form_of("de", 21) == plural_form::other);
	BOOST_CHECK(loc::plural_form_of("fr", 0) == plural_form::one);
	BOOST_CHECK(loc::plural_form_of("pt-BR", 0) == plural_form::one);
	BOOST_CHECK(loc::plural_form_of("pt-PT", 0) == plural_form::other);
	BOOST_CHECK(loc::plural_form_of("ru-RU", 5) == plural_form::many);
	BOOST_CHECK(!loc::has_plural_rule("tlh"));
	BOOST_CHECK(loc::plural_form_of("tlh", 1) == plural_form::one);
}

BOOST_AUTO_TEST_CASE(NamesAreReplaced_BracesAreDoubled_AnUnknownNameStays)
{
	const std::vector<loc::argument> arguments{ { "name", std::string("Ann") }, { "count", std::int64_t{ 3 } } };
	BOOST_CHECK_EQUAL(formatted("{name}: {count} of {count}", arguments), "Ann: 3 of 3");
	BOOST_CHECK_EQUAL(formatted("{{name}} {who}", arguments), "{name} {who}");
	BOOST_CHECK_EQUAL(formatted("{} { } {name", arguments), "{} { } {name");

	std::string out;
	BOOST_CHECK(loc::format_into(out, "{name}", arguments, "en"));
	BOOST_CHECK(!loc::format_into(out, "{who}", arguments, "en"));
}

BOOST_AUTO_TEST_CASE(ThePseudoLocaleAccentsAndLengthensWhatIsSeen_NotThePlaceholders)
{
	BOOST_CHECK_EQUAL(loc::pseudo_localize("Hello {name}!\n{{x}}"), "[Ĥéļļö {name}!\n{{x}}~~~~]");
	BOOST_CHECK_EQUAL(loc::pseudo_localize("{a_very_long_argument_name}ab"), "[{a_very_long_argument_name}åƀ~]");
	BOOST_CHECK_EQUAL(loc::pseudo_localize("Да"), "[Дӓ~]");
	BOOST_CHECK_EQUAL(loc::pseudo_localize("€ 5"), "[€ 5~~]");
	BOOST_CHECK_EQUAL(loc::pseudo_localize(""), "[]");
}

BOOST_AUTO_TEST_CASE(NumbersTakeTheSeparatorsOfTheLanguage)
{
	const std::vector<loc::argument> arguments{ { "n", std::int64_t{ -1234567 } }, { "r", 1234.5 } };
	BOOST_CHECK_EQUAL(formatted("{n} {r}", arguments, "en"), "-1,234,567 1,234.5");
	BOOST_CHECK_EQUAL(formatted("{n} {r}", arguments, "de"), "-1.234.567 1.234,5");
	BOOST_CHECK_EQUAL(formatted("{n} {r}", arguments, "ru"), "-1\xC2\xA0""234\xC2\xA0""567 1\xC2\xA0""234,5");
	BOOST_CHECK_EQUAL(formatted("{r}", arguments, "es"), "1234,5");
	BOOST_CHECK_EQUAL(formatted("{n}", { { "n", std::int64_t{ 999 } } }, "ru"), "999");
}

BOOST_AUTO_TEST_CASE(ARealNumberHasAtMostSixDigitsOfAFraction)
{
	const auto written = [](double real) { return formatted("{r}", { { "r", real } }); };
	BOOST_CHECK_EQUAL(written(0.1), "0.1");
	BOOST_CHECK_EQUAL(written(2.0 / 3.0), "0.666667");
	BOOST_CHECK_EQUAL(written(100.0), "100");
	BOOST_CHECK_EQUAL(written(-0.0), "0");
	BOOST_CHECK_EQUAL(written(1e-320), "0");
	BOOST_CHECK_EQUAL(written(-1e-320), "0");
	BOOST_CHECK_EQUAL(written(std::numeric_limits<double>::quiet_NaN()), "nan");

	const std::string large = written(1e300);
	BOOST_CHECK_EQUAL(large.size(), 301u + 100u);
	BOOST_CHECK(large.starts_with("1,000,000,000,000,000,"));
	BOOST_CHECK(large.find_first_not_of("0123456789,") == std::string::npos);
}

BOOST_AUTO_TEST_CASE(AStringFoundInTheBaseTakesTheFormAndTheNumbersOfTheBase)
{
	loc::string_entry cards = plain("{count} cards");
	cards.plural = true;
	cards.forms[static_cast<std::size_t>(plural_form::one)] = "{count} card";

	loc::string_catalog catalog;
	catalog.set_base("en");
	catalog.add("en", { { "cards", cards } });
	catalog.add("ru", { { "menu.play", plain("play-ru") } });

	// In Russian 21 takes "one" and 1001 is grouped by a space.
	BOOST_CHECK_EQUAL(looked_up(catalog, "ru", "cards", { { "count", std::int64_t{ 21 } } }), "21 cards");
	BOOST_CHECK_EQUAL(looked_up(catalog, "ru", "cards", { { "count", std::int64_t{ 1001 } } }), "1,001 cards");
}

BOOST_AUTO_TEST_CASE(AMissingStringIsTakenFromThePrimaryLanguage_ThenTheBase_ElseTheKey)
{
	loc::string_catalog catalog;
	catalog.set_base("en");
	BOOST_CHECK(catalog.add("en", { { "a", plain("a-en") }, { "b", plain("b-en") }, { "c", plain("c-en") } }).empty());
	BOOST_CHECK(catalog.add("pt", { { "a", plain("a-pt") }, { "b", plain("b-pt") } }).empty());
	BOOST_CHECK(catalog.add("pt-BR", { { "a", plain("a-br") }, { "empty", plain("") } }).empty());

	BOOST_CHECK_EQUAL(looked_up(catalog, "pt-BR", "a"), "a-br");
	BOOST_CHECK_EQUAL(looked_up(catalog, "pt-BR", "b"), "b-pt");
	BOOST_CHECK_EQUAL(looked_up(catalog, "pt-BR", "c"), "c-en");
	BOOST_CHECK_EQUAL(looked_up(catalog, "pt-BR", "empty"), "");
	std::string out;
	BOOST_CHECK(catalog.format(out, "pt-BR", "menu.none") == loc::format_problem::missing_key);
	BOOST_CHECK_EQUAL(out, "menu.none");

	const loc::string_table repeated = catalog.add("en", { { "a", plain("again") }, { "d", plain("d-en") } });
	BOOST_CHECK(repeated.size() == 1 && repeated.contains("a"));
	BOOST_CHECK_EQUAL(looked_up(catalog, "en", "a"), "a-en");
	BOOST_CHECK_EQUAL(looked_up(catalog, "en", "d"), "d-en");
}

BOOST_AUTO_TEST_CASE(APluralStringTakesItsFormByCount_OfTheLanguageThatHasIt)
{
	loc::string_entry cards = plain("{count} cards");
	cards.plural = true;
	cards.forms[static_cast<std::size_t>(plural_form::one)] = "{count} card";

	loc::string_catalog catalog;
	catalog.set_base("en");
	catalog.add("en", { { "cards", cards } });

	BOOST_CHECK_EQUAL(looked_up(catalog, "en", "cards", { { "count", std::int64_t{ 1 } } }), "1 card");
	BOOST_CHECK_EQUAL(looked_up(catalog, "en", "cards", { { "count", 1.0 } }), "1 card");
	BOOST_CHECK_EQUAL(looked_up(catalog, "en", "cards", { { "count", 1.5 } }), "1.5 cards");
	std::string out;
	const std::vector<loc::argument> not_whole{ { "count", std::string("one") } };
	BOOST_CHECK(catalog.format(out, "en", "cards", not_whole) == loc::format_problem::no_count);
	BOOST_CHECK(catalog.format(out, "en", "cards") == loc::format_problem::missing_argument);
	BOOST_CHECK_EQUAL(looked_up(catalog, "en", "cards"), "{count} cards");
}

BOOST_AUTO_TEST_CASE(ATableKeepsItsStringsAndWhatItCannotRead_InKeyOrder)
{
	const json::value in = json::parse(R"({
		"b": { "one": "{count} card", "other": "{count} cards" },
		"a": "Play",
		"c": { "one": "no other" },
		"d": 7 })");

	loc::string_table_entries strings;
	BOOST_REQUIRE(desc::json_codec<loc::string_table_entries>::from_json(strings, in));
	BOOST_CHECK_EQUAL(strings.entries.size(), 2u);
	BOOST_CHECK_EQUAL(strings.unreadable.size(), 2u);

	const json::value out = desc::json_codec<loc::string_table_entries>::to_json(strings);
	BOOST_CHECK(out == in);
	BOOST_CHECK_EQUAL(std::string_view(out.as_object().begin()->key()), "a");
}

BOOST_FIXTURE_TEST_CASE(TheManifestSavesWhatItRead, test_util::scene_env)
{
	const json::object in = json::parse(R"({ "__type": "localization_desc", "base": "en", "languages": [
		{ "code": "ru", "name": "Russian", "tables": ["res://locale/ui.ru.strings.desc"], "fonts": [] } ] })").as_object();

	loc::localization_desc manifest;
	manifest.deserialize(*descs, in);
	BOOST_REQUIRE_EQUAL(manifest.languages.size(), 1u);
	BOOST_REQUIRE_EQUAL(manifest.languages.front().tables.size(), 1u);
	BOOST_CHECK_EQUAL(manifest.languages.front().code, "ru");

	json::object saved;
	manifest.serialize(saved);
	BOOST_CHECK(saved.at("base") == in.at("base"));
	BOOST_CHECK(saved.at("languages") == in.at("languages"));
}

BOOST_AUTO_TEST_SUITE_END()
