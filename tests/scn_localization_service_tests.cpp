#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"

#include <snk/common/logger/engine_log_sinks.h>
#include <snk/config/cfg_variables.h>
#include <snk/scene/scn_localization.h>

namespace
{
	struct localization_fixture : test_util::scene_env
	{
		// Opened first, so that nothing a test sets is left in a layer that opening it later would apply.
		localization_fixture()
		{
			loc::open_language_setting();
		}

		~localization_fixture()
		{
			cfg::clear_layer_value(cfg::value_layer::user, loc::k_language_setting);
			cfg::set_variable(loc::k_language_setting, "");
			cfg::clear_layer_value(cfg::value_layer::cli, loc::k_language_setting);
		}

		void put_table(std::string_view name, std::string_view language, std::string_view strings)
		{
			std::string text = R"({ "__type": "string_table_desc", "language": ")";
			text.append(language).append(R"(", "strings": )").append(strings).append(" }");
			put(name, text);
		}

		res::tag put_project()
		{
			put_table("ui.en.strings.desc", "en", R"({ "play": "Play", "quit": "Quit" })");
			put_table("ui.ru.strings.desc", "ru", R"({ "play": "Играть" })");
			return put("localization.desc", R"({ "__type": "localization_desc", "base": "en", "languages": [
				{ "code": "en", "name": "English", "tables": ["memory://t/ui.en.strings.desc"] },
				{ "code": "ru", "name": "Русский", "tables": ["memory://t/ui.ru.strings.desc"] } ] })");
		}

		void settle(loc::localization& service)
		{
			for (int frame = 0; frame < 5; ++frame) {
				service.update();
				pump();
			}
		}

		static std::string text_of(const loc::localization& service, std::string_view key)
		{
			std::string out;
			service.format(out, key);
			return out;
		}
	};
}

BOOST_AUTO_TEST_SUITE(ScnLocalizationServiceTests)

BOOST_AUTO_TEST_CASE(ASystemLocaleIsReadAsACode_AndMatchedWithTheLanguagesOfTheProject)
{
	BOOST_CHECK_EQUAL(loc::language_of_posix_locale("ru_RU.UTF-8"), "ru-RU");
	BOOST_CHECK_EQUAL(loc::language_of_posix_locale("de_DE@euro"), "de-DE");
	BOOST_CHECK_EQUAL(loc::language_of_posix_locale("C.UTF-8"), "");
	BOOST_CHECK_EQUAL(loc::language_of_posix_locale("POSIX"), "");

	const std::vector<std::string> available{ "en", "pt-BR", "ru" };
	BOOST_CHECK(loc::match_language("ru-RU", available) == "ru");
	BOOST_CHECK(loc::match_language("PT-br", available) == "pt-BR");
	BOOST_CHECK(!loc::match_language("fr-FR", available));
	BOOST_CHECK(!loc::match_language("", available));
}

BOOST_FIXTURE_TEST_CASE(TheSystemLanguageIsShown_AndALanguageThatWasSetTakesItsPlace, localization_fixture)
{
	loc::localization service(*rs, put_project(), "ru-RU");
	settle(service);
	BOOST_CHECK_EQUAL(service.language(), "ru");
	BOOST_CHECK_EQUAL(service.languages().size(), 2u);
	BOOST_CHECK_EQUAL(text_of(service, "play"), "Играть");
	BOOST_CHECK_EQUAL(text_of(service, "quit"), "Quit");

	const std::uint64_t shown = service.generation();
	settle(service);
	BOOST_CHECK_EQUAL(service.generation(), shown);

	int saves = 0;
	service.set_save([&saves] { ++saves; });
	BOOST_CHECK(!service.set_language("tlh"));
	BOOST_CHECK_EQUAL(saves, 0);
	BOOST_REQUIRE(service.set_language("en"));
	BOOST_CHECK_EQUAL(saves, 1);
	BOOST_CHECK_EQUAL(service.language(), "ru");
	settle(service);
	BOOST_CHECK_EQUAL(service.language(), "en");
	BOOST_CHECK_EQUAL(text_of(service, "play"), "Play");
	BOOST_CHECK_GT(service.generation(), shown);
}

BOOST_FIXTURE_TEST_CASE(ALanguageTheProjectDoesNotHave_ShowsTheBase, localization_fixture)
{
	BOOST_REQUIRE_EQUAL(cfg::find_variable(std::string{ loc::k_language_setting })->text(), "");
	loc::localization service(*rs, put_project(), "fr-FR");
	settle(service);
	BOOST_CHECK_EQUAL(service.language(), "en");
}

BOOST_FIXTURE_TEST_CASE(AReplayedLanguageIsShownUntilItEnds, localization_fixture)
{
	loc::localization service(*rs, put_project(), "en");
	settle(service);
	int saves = 0;
	service.set_save([&saves] { ++saves; });
	service.override_language("ru");
	BOOST_CHECK(!service.settled());
	settle(service);
	BOOST_CHECK(service.settled());
	BOOST_CHECK_EQUAL(service.language(), "ru");
	BOOST_REQUIRE(service.set_language("en"));
	settle(service);
	BOOST_CHECK_EQUAL(service.language(), "en");
	BOOST_CHECK_EQUAL(saves, 0);
	BOOST_CHECK_EQUAL(cfg::find_variable(std::string{ loc::k_language_setting })->text(), "");
	service.end_override();
	settle(service);
	BOOST_CHECK_EQUAL(service.language(), "en");
}

BOOST_FIXTURE_TEST_CASE(AChangedTableIsReadAgain, localization_fixture)
{
	loc::localization service(*rs, put_project(), "en");
	settle(service);
	const std::uint64_t shown = service.generation();

	put_table("ui.en.strings.desc", "en", R"({ "play": "Start" })");
	rs->signal_changed(tag_of("ui.en.strings.desc"));
	settle(service);
	BOOST_CHECK_EQUAL(text_of(service, "play"), "Start");
	BOOST_CHECK_GT(service.generation(), shown);
}

BOOST_FIXTURE_TEST_CASE(ATableThatDidNotLoadLeavesTheOthersShown_AndAppearsOnceItIsFixed, localization_fixture)
{
	const res::tag manifest = put_project();
	put("ui.ru.strings.desc", "{ broken");
	loc::localization service(*rs, manifest, "ru");
	settle(service);
	BOOST_CHECK_EQUAL(service.language(), "ru");
	BOOST_CHECK_EQUAL(text_of(service, "play"), "Play");

	put_table("ui.ru.strings.desc", "ru", R"({ "play": "Играть" })");
	rs->signal_changed(tag_of("ui.ru.strings.desc"));
	settle(service);
	BOOST_CHECK_EQUAL(text_of(service, "play"), "Играть");
}

BOOST_FIXTURE_TEST_CASE(AManifestMadeWhileTheServiceRunsIsTakenWithoutARestart, localization_fixture)
{
	loc::localization service(*rs, tag_of("localization.desc"), "ru");
	settle(service);
	BOOST_REQUIRE(service.languages().empty());

	rs->signal_changed(put_project());
	settle(service);
	BOOST_CHECK_EQUAL(service.language(), "ru");
	BOOST_CHECK_EQUAL(text_of(service, "play"), "Играть");
}

BOOST_FIXTURE_TEST_CASE(AProblemOfAKeyIsLoggedOnceAGeneration_AndEachKindApart, localization_fixture)
{
	std::atomic<int> warnings{ 0 };
	loc::localization service(*rs, put_project(), "en");
	settle(service);
	const auto sink = engine::add_log_sink([&warnings](std::string_view category, engine::log_level level, std::string_view) {
		if (level == engine::log_level::warn && category == "loc") ++warnings;
	});
	std::string out;
	service.format(out, "menu.none");
	service.format(out, "menu.none");
	BOOST_CHECK_EQUAL(warnings.load(), 1);

	for (int i = 0; i < 300; ++i) service.format(out, "menu." + std::to_string(i));
	BOOST_CHECK_EQUAL(warnings.load(), 257);
}

BOOST_FIXTURE_TEST_CASE(AManifestWithoutABaseShowsNothingAndIsNotWaitedFor, localization_fixture)
{
	const res::tag manifest = put("localization.desc",
		R"({ "__type": "localization_desc", "base": "", "languages": [] })");
	loc::localization service(*rs, manifest, "en");
	settle(service);
	BOOST_CHECK(service.language().empty());
	BOOST_CHECK(!service.first_language_pending());
	BOOST_CHECK(service.settled());
}

BOOST_FIXTURE_TEST_CASE(UnderAnOverrideNoLanguageIsTheSystems_NotThePlayersSetting, localization_fixture)
{
	const res::tag manifest = put_project();
	cfg::set_variable(loc::k_language_setting, "ru");
	loc::localization service(*rs, manifest, "");
	service.override_language("ru");
	settle(service);
	BOOST_REQUIRE_EQUAL(service.language(), "ru");
	BOOST_REQUIRE(service.set_language(""));
	settle(service);
	BOOST_CHECK_EQUAL(service.language(), "en");
}

BOOST_FIXTURE_TEST_CASE(AChangeIsToldOnce_AndSaysWhetherTheLanguageIsAnother, localization_fixture)
{
	loc::localization service(*rs, put_project(), "en");
	loc::strings_changed change{};
	BOOST_CHECK(!service.take_change(change));
	settle(service);
	BOOST_REQUIRE(service.take_change(change));
	BOOST_CHECK_EQUAL(std::string_view(change.language), "en");
	BOOST_CHECK(change.language_changed);
	BOOST_CHECK(!service.take_change(change));

	rs->signal_changed(tag_of("ui.en.strings.desc"));
	settle(service);
	BOOST_REQUIRE(service.take_change(change));
	BOOST_CHECK(!change.language_changed);
}

BOOST_FIXTURE_TEST_CASE(ALanguageCodeTooLongForTheEventRefusesTheManifest, localization_fixture)
{
	const res::tag manifest = put("localization.desc", R"({ "__type": "localization_desc", "base": "en", "languages": [
		{ "code": "zh-Hant-TW-x-private", "name": "Long", "tables": [] } ] })");
	loc::localization service(*rs, manifest, "en");
	settle(service);
	BOOST_CHECK(service.language().empty());
	BOOST_CHECK(service.languages().empty());
}

BOOST_FIXTURE_TEST_CASE(APreviewIsShownOverTheSetting_AndUnderAReplay_AndStaysOutOfThePlayersSettings, localization_fixture)
{
	loc::localization service(*rs, put_project(), "en");
	settle(service);
	int saves = 0;
	service.set_save([&saves] { ++saves; });
	service.set_preview("ru");
	settle(service);
	BOOST_CHECK_EQUAL(service.language(), "ru");
	BOOST_CHECK_EQUAL(saves, 0);
	BOOST_CHECK_EQUAL(cfg::find_variable(std::string{ loc::k_language_setting })->text(), "");

	service.override_language("en");
	settle(service);
	BOOST_CHECK_EQUAL(service.language(), "en");
	service.end_override();
	settle(service);
	BOOST_CHECK_EQUAL(service.language(), "ru");

	service.set_preview("");
	settle(service);
	BOOST_CHECK_EQUAL(service.language(), "en");
}

BOOST_FIXTURE_TEST_CASE(TheChoiceOfAGameSuspendsThePreview_AndIsKeptAsWithoutOne, localization_fixture)
{
	const res::tag manifest = put_project();
	loc::localization service(*rs, manifest, "en");
	settle(service);
	int saves = 0;
	service.set_save([&saves] { ++saves; });
	service.set_preview("ru");
	settle(service);

	BOOST_CHECK(!service.set_language("tlh"));
	BOOST_CHECK(!service.preview_suspended());
	BOOST_REQUIRE(service.set_language("en"));
	settle(service);
	BOOST_CHECK(service.preview_suspended());
	BOOST_CHECK_EQUAL(service.language(), "en");
	BOOST_CHECK_EQUAL(saves, 1);
	BOOST_CHECK_EQUAL(cfg::find_variable(std::string{ loc::k_language_setting })->text(), "en");

	service.resume_preview();
	settle(service);
	BOOST_CHECK(!service.preview_suspended());
	BOOST_CHECK_EQUAL(service.preview(), "ru");
	BOOST_CHECK_EQUAL(service.language(), "ru");
	BOOST_CHECK_EQUAL(cfg::find_variable(std::string{ loc::k_language_setting })->text(), "en");
}

BOOST_FIXTURE_TEST_CASE(ThePseudoLocaleIsMadeFromTheBase_WithItsPlurals_AndIsNoLanguageOfTheProject, localization_fixture)
{
	const res::tag manifest = put_project();
	put_table("ui.en.strings.desc", "en",
		R"({ "play": "Play", "cards": { "one": "{count} card", "other": "{count} cards" } })");
	loc::localization service(*rs, manifest, "ru");
	settle(service);
	BOOST_CHECK(!service.set_language(loc::k_pseudo_language));
	service.set_preview(loc::k_pseudo_language);
	settle(service);
	BOOST_CHECK_EQUAL(service.language(), "qps");
	BOOST_CHECK_EQUAL(service.languages().size(), 2u);
	BOOST_CHECK_EQUAL(text_of(service, "play"), "[Þļåý~~]");

	const auto cards = [&service](std::int64_t count) {
		// Not a vector: GCC 15 at -O1 with TSan reports the copy out of its initializer list as maybe-uninitialized.
		const loc::argument arguments[]{ { "count", count } };
		std::string out;
		service.format(out, "cards", arguments);
		return out;
	};
	BOOST_CHECK_EQUAL(cards(1), "[1 çåŕð~~]");
	BOOST_CHECK_EQUAL(cards(1000), "[1,000 çåŕðš~~~]");
}

BOOST_FIXTURE_TEST_CASE(HeldStringsAreShownOnlyWhenAsked, localization_fixture)
{
	loc::localization service(*rs, put_project(), "en");
	settle(service);
	const std::uint64_t shown = service.generation();
	service.hold_strings(true);
	BOOST_REQUIRE(service.set_language("ru"));
	settle(service);
	BOOST_CHECK_EQUAL(service.generation(), shown);
	BOOST_CHECK(service.strings_pending());
	BOOST_CHECK(service.strings_ready());
	BOOST_CHECK_EQUAL(service.coming_language(), "ru");
	service.show_held_strings();
	service.update();
	BOOST_CHECK_EQUAL(service.language(), "ru");
	BOOST_CHECK(!service.strings_pending());
}

BOOST_AUTO_TEST_CASE(TheEventIsJsonWhateverTheCodeHolds)
{
	loc::strings_changed change{ "a\"b\\c", true };
	const boost::json::value read = boost::json::parse(loc::strings_changed_json(change));
	BOOST_CHECK_EQUAL(std::string_view(read.as_object().at("language").as_string()), "a\"b\\c");
	BOOST_CHECK(read.as_object().at("language_changed").as_bool());
}

BOOST_FIXTURE_TEST_CASE(AProjectWithoutAManifestHasNoLanguage, localization_fixture)
{
	loc::localization service(*rs, tag_of("localization.desc"), "en");
	settle(service);
	BOOST_CHECK(service.language().empty());
	BOOST_CHECK(service.languages().empty());
	BOOST_CHECK_EQUAL(text_of(service, "play"), "play");
}

BOOST_AUTO_TEST_SUITE_END()
