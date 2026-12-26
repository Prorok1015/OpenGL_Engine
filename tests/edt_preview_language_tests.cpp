#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "controller/edt_preview_language.h"
#include "core/edt_settings.h"

#include <snk/command/cmd_registry.h>
#include <snk/editor/edt_action_registry.h>

#include <boost/json.hpp>

#include <snk/config/cfg_variables.h>
#include <snk/scene/scn_localization.h>

namespace
{
	struct preview_fixture : test_util::scene_env
	{
		preview_fixture()
		{
			loc::open_language_setting();
			rs->registrate_resolver<test_util::ram_resolver>("edt");
			put("ui.en.strings.desc", R"({ "__type": "string_table_desc", "language": "en", "strings": { "play": "Play" } })");
			service.emplace(*rs, put("localization.desc", R"({ "__type": "localization_desc", "base": "en", "languages": [
				{ "code": "en", "name": "English", "tables": ["memory://t/ui.en.strings.desc"] },
				{ "code": "ru", "name": "Russian", "tables": [] } ] })"), "en");
			settle();
		}

		~preview_fixture()
		{
			service.reset();
			cfg::clear_layer_value(cfg::value_layer::user, loc::k_language_setting);
			cfg::set_variable(loc::k_language_setting, "");
			cfg::clear_layer_value(cfg::value_layer::cli, loc::k_language_setting);
		}

		void settle()
		{
			for (int frame = 0; frame < 5; ++frame) {
				service->update();
				pump();
			}
		}

		edt::preview_language preview(bool persisted)
		{
			return edt::preview_language({ .resources = *rs, .localization = [this] { return &*service; }, .persisted = persisted });
		}

		std::optional<loc::localization> service;
	};
}

BOOST_AUTO_TEST_SUITE(EdtPreviewLanguageTests)

BOOST_FIXTURE_TEST_CASE(TheChoiceIsKeptWithTheSettingsOfTheEditor, preview_fixture)
{
	edt::preview_language first = preview(true);
	BOOST_CHECK(first.chosen().empty());
	BOOST_CHECK(!first.choose("tlh").empty());
	BOOST_CHECK(first.choose("ru").empty());
	settle();
	BOOST_CHECK_EQUAL(service->language(), "ru");

	service->set_preview("");
	edt::preview_language next = preview(true);
	BOOST_CHECK_EQUAL(next.chosen(), "ru");
	BOOST_CHECK_EQUAL(service->preview(), "ru");
}

BOOST_FIXTURE_TEST_CASE(TheCommandShowsALanguageWithoutKeepingIt, preview_fixture)
{
	edt::preview_language shown = preview(true);
	BOOST_REQUIRE(shown.choose("ru").empty());
	edt::action_registry actions;
	const edt::registration command = edt::register_preview_language_command(actions, shown);

	const cmd::result answer = actions.commands().invoke("viewport.preview_language",
		boost::json::parse(R"({"language":"qps"})"), cmd::origin::agent("s1"));
	BOOST_REQUIRE_MESSAGE(answer.ok, answer.error);
	settle();
	BOOST_CHECK_EQUAL(service->language(), "qps");
	BOOST_CHECK(edt::read_setting(*rs, "preview_language") == "ru");
}

BOOST_FIXTURE_TEST_CASE(AHeadlessRunNeitherReadsNorWritesTheChoice, preview_fixture)
{
	BOOST_REQUIRE(edt::write_setting(*rs, "preview_language", "ru"));
	edt::preview_language headless = preview(false);
	BOOST_CHECK(headless.chosen().empty());
	BOOST_CHECK(headless.choose(loc::k_pseudo_language).empty());
	BOOST_CHECK(edt::read_setting(*rs, "preview_language") == "ru");
}

BOOST_FIXTURE_TEST_CASE(StopGivesThePreviewBackAfterAGameChoseALanguage, preview_fixture)
{
	edt::preview_language chosen = preview(false);
	BOOST_REQUIRE(chosen.choose("ru").empty());
	settle();
	BOOST_REQUIRE(service->set_language("en"));
	settle();
	BOOST_CHECK_EQUAL(service->language(), "en");

	chosen.on_play_stopped();
	settle();
	BOOST_CHECK_EQUAL(service->language(), "ru");
	BOOST_CHECK_EQUAL(chosen.chosen(), "ru");
}

BOOST_AUTO_TEST_SUITE_END()
