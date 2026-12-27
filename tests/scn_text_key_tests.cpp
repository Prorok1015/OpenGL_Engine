#include <boost/test/unit_test.hpp>
#include "heap_allocation_counter.hpp"
#include "test_scene_env.hpp"

#include <snk/common/mem_allocator.h>
#include <snk/config/cfg_variables.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/ecs/ecs_system.h>
#include <snk/ecs/ecs_system_plan.hpp>
#include <snk/scene/scn_localization.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/scn_text_key.h>

#include <entt/entt.hpp>
#include <algorithm>

namespace
{
	void count_write(int& writes, entt::registry&, entt::entity) { ++writes; }

	struct text_key_fixture : test_util::scene_env
	{
		text_key_fixture()
		{
			// Opened first, so that nothing a test sets is left in a layer that opening it later would apply.
			loc::open_language_setting();
			put_table("ui.en.strings.desc", "en", R"({ "cards": { "one": "{count} card", "other": "{count} cards" } })");
			put_table("ui.ru.strings.desc", "ru", R"({ "cards": { "one": "{count} карта", "few": "{count} карты", "many": "{count} карт", "other": "{count} карты" } })");
			const res::tag manifest = put("localization.desc", R"({ "__type": "localization_desc", "base": "en", "languages": [
				{ "code": "en", "name": "English", "tables": ["memory://t/ui.en.strings.desc"] },
				{ "code": "ru", "name": "Русский", "tables": ["memory://t/ui.ru.strings.desc"] } ] })");
			service.emplace(*rs, manifest, "en");
			for (int frame = 0; frame < 5; ++frame) {
				service->update();
				pump();
			}
		}

		~text_key_fixture()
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

		scn::text_key cards(std::int64_t count) const
		{
			scn::text_key key;
			key.key = "cards";
			key.args.values.push_back({ "count", count });
			return key;
		}

		std::optional<loc::localization> service;
	};
}

BOOST_AUTO_TEST_SUITE(ScnTextKeyTests)

BOOST_FIXTURE_TEST_CASE(TheStringFollowsItsArgumentsAndTheLanguage, text_key_fixture)
{
	ecs::system_factory systems;
	scn::init_localize_text_system(systems, *service);
	entt::registry reg;
	const std::vector<std::string> names{ "scn::localize_text" };
	const ecs::system_plan plan = ecs::build_system_plan(systems.registry(), names, { .validate_access = false });
	const auto run = [&plan](entt::registry& world) {
		ecs::runtime_context context{ .current_registry = world };
		for (const auto& phase : plan.phases) {
			for (const auto& node : phase.nodes) node(context);
		}
	};

	const entt::entity label = reg.create();
	reg.emplace<scn::text_key>(label, cards(1));
	run(reg);
	BOOST_CHECK_EQUAL(reg.get<scn::localized_text>(label).text, "1 card");

	reg.get<scn::text_key>(label).args.values.front().value = std::int64_t{ 3 };
	run(reg);
	BOOST_CHECK_EQUAL(reg.get<scn::localized_text>(label).text, "3 cards");

	BOOST_REQUIRE(service->set_language("ru"));
	for (int frame = 0; frame < 5; ++frame) {
		service->update();
		pump();
	}
	run(reg);
	BOOST_CHECK_EQUAL(reg.get<scn::localized_text>(label).text, "3 карты");

	reg.remove<scn::text_key>(label);
	run(reg);
	BOOST_CHECK(!reg.all_of<scn::localized_text>(label));
}

#if SNK_TEST_COUNTS_HEAP
BOOST_FIXTURE_TEST_CASE(AWarmFrameAllocatesNothing_NeitherDoesANewNumberOfTheSameLength, text_key_fixture)
{
	ecs::system_factory systems;
	scn::init_localize_text_system(systems, *service);
	const std::vector<std::string> names{ "scn::localize_text" };
	const ecs::system_plan plan = ecs::build_system_plan(systems.registry(), names, { .validate_access = false });
	entt::registry reg;
	ecs::runtime_context context{ .current_registry = reg };

	const entt::entity label = reg.create();
	reg.emplace<scn::text_key>(label, cards(1000000000000000001));
	std::size_t allocations = 0;
	std::string report;
	const auto counted_frame = [&] {
		ds::frame_allocator_reset();
		test_util::heap_allocation_counter heap;
		for (const auto& phase : plan.phases) {
			for (const auto& node : phase.nodes) node(context);
		}
		heap.stop();
		allocations = heap.count();
		if (allocations != 0) report = test_util::heap_allocation_report();
	};

	for (int frame = 0; frame < 3; ++frame) counted_frame();
	counted_frame();
	BOOST_TEST(allocations == 0u, report);

	reg.get<scn::text_key>(label).args.values.front().value = std::int64_t{ 2000000000000000001 };
	counted_frame();
	BOOST_TEST(allocations == 0u, report);
	BOOST_CHECK_EQUAL(reg.get<scn::localized_text>(label).text, "2,000,000,000,000,000,001 cards");
}
#endif

BOOST_FIXTURE_TEST_CASE(AnUnchangedTextIsNotWrittenAgain_AndAProjectThatLosesItsLanguagesDropsIt, text_key_fixture)
{
	ecs::system_factory systems;
	scn::init_localize_text_system(systems, *service);
	const std::vector<std::string> names{ "scn::localize_text" };
	const ecs::system_plan plan = ecs::build_system_plan(systems.registry(), names, { .validate_access = false });
	entt::registry reg;
	ecs::runtime_context context{ .current_registry = reg };
	const auto run = [&] {
		for (const auto& phase : plan.phases) {
			for (const auto& node : phase.nodes) node(context);
		}
	};
	const entt::entity label = reg.create();
	reg.emplace<scn::text_key>(label, cards(2));
	run();

	int writes = 0;
	reg.on_update<scn::localized_text>().connect<&count_write>(writes);
	run();
	run();
	BOOST_CHECK_EQUAL(writes, 0);

	const res::tag manifest = tag_of("localization.desc");
	rs->erase(manifest);
	rs->signal_changed(manifest);
	for (int frame = 0; frame < 5; ++frame) {
		service->update();
		pump();
	}
	run();
	BOOST_CHECK(!reg.all_of<scn::localized_text>(label));
}

BOOST_FIXTURE_TEST_CASE(AnOverrideOfOneArgument_ThroughNestedPrefabs_LeavesTheOthers, text_key_fixture)
{
	put("inner.prefab.desc", R"({"__type":"prefab_desc","__version":5,"children":[
		{"__id":"00000000000000b1","name":"label","components":{
			"key":{"__type":"text_key_desc","key":"cards","args":{"count":1,"name":"Ann"}}}}]})");
	put("middle.prefab.desc", R"({"__type":"prefab_desc","__version":5,"children":[
		{"__id":"00000000000000c1","name":"card","components":{"ref":"memory://t/inner.prefab.desc"},
		 "overrides":[{"target":["00000000000000b1"],"component":"key","path":"/args/count","value":2}]}]})");
	const res::tag outer = put("outer.prefab.desc", R"({"__type":"prefab_desc","__version":5,"children":[
		{"__id":"00000000000000d1","name":"hand","components":{"ref":"memory://t/middle.prefab.desc"},
		 "overrides":[{"target":["00000000000000c1","00000000000000b1"],"component":"key","path":"/args/count","value":5}]}]})");

	entt::registry reg;
	const auto loaded = require_loaded<scn::prefab_desc>(outer);
	scn::assemble_prefab(*assembler, reg, reg.create(), *loaded.get(), "level", outer);

	std::size_t keys = 0;
	for (const auto [entity, key] : reg.view<scn::text_key>().each()) {
		++keys;
		BOOST_REQUIRE_EQUAL(key.args.values.size(), 2u);
		BOOST_CHECK(key.args.values[0] == (loc::argument{ "count", std::int64_t{ 5 } }));
		BOOST_CHECK(key.args.values[1] == (loc::argument{ "name", std::string("Ann") }));
	}
	BOOST_CHECK_EQUAL(keys, 1u);
}

BOOST_FIXTURE_TEST_CASE(AnInstanceOverridesTheKey_OfANodeThatHasOneAndOfOneThatHasNone, text_key_fixture)
{
	put("inner.prefab.desc", R"({"__type":"prefab_desc","__version":5,"children":[
		{"__id":"00000000000000b1","name":"keyed","components":{
			"key":{"__type":"text_key_desc","key":"cards","args":{"count":3}}}},
		{"__id":"00000000000000b2","name":"plain"}]})");
	const res::tag outer = put("outer.prefab.desc", R"({"__type":"prefab_desc","__version":5,"children":[
		{"__id":"00000000000000c1","name":"card","components":{"ref":"memory://t/inner.prefab.desc"},
		 "overrides":[{"target":["00000000000000b1"],"component":"key","path":"/key","value":"play"},
			{"target":["00000000000000b2"],"component":"key","path":"","value":{"__type":"text_key_desc","__version":1,"key":"quit"}}]}]})");

	entt::registry reg;
	const auto loaded = require_loaded<scn::prefab_desc>(outer);
	scn::assemble_prefab(*assembler, reg, reg.create(), *loaded.get(), "level", outer);

	std::vector<std::string> keys;
	for (const auto [entity, key] : reg.view<scn::text_key>().each()) {
		keys.push_back(key.key);
		if (key.key == "play") {
			BOOST_REQUIRE_EQUAL(key.args.values.size(), 1u);
			BOOST_CHECK(key.args.values[0] == (loc::argument{ "count", std::int64_t{ 3 } }));
		}
	}
	std::ranges::sort(keys);
	BOOST_CHECK((keys == std::vector<std::string>{ "play", "quit" }));
}

BOOST_FIXTURE_TEST_CASE(ATextWithAKeyIsBlankWhileTheFirstTablesLoad, text_key_fixture)
{
	const res::tag table = tag_of("ui.en.strings.desc");
	ram->hold(table);
	rs->signal_changed(table);
	loc::localization late(*rs, tag_of("localization.desc"), "en");
	ecs::system_factory systems;
	scn::init_localize_text_system(systems, late);
	const std::vector<std::string> names{ "scn::localize_text" };
	const ecs::system_plan plan = ecs::build_system_plan(systems.registry(), names, { .validate_access = false });
	entt::registry reg;
	ecs::runtime_context context{ .current_registry = reg };
	const entt::entity label = reg.create();
	reg.emplace<scn::text_key>(label, cards(1));

	for (int frame = 0; frame < 3; ++frame) {
		late.update();
		pump();
	}
	BOOST_REQUIRE(late.first_language_pending());
	for (const auto& phase : plan.phases) {
		for (const auto& node : phase.nodes) node(context);
	}
	BOOST_REQUIRE(reg.all_of<scn::localized_text>(label));
	BOOST_CHECK(reg.get<scn::localized_text>(label).text.empty());
	ram->release(table);
}

BOOST_FIXTURE_TEST_CASE(AnEditOfOneArgumentIsAChangeOfThatArgumentAlone, text_key_fixture)
{
	const desc::type_schema* schema = descs->find_schema("text_key_desc");
	BOOST_REQUIRE(schema);
	const json::value before = json::parse(R"({ "key": "cards", "args": { "count": 1, "name": "Ann" } })");
	const json::value after = json::parse(R"({ "key": "cards", "args": { "count": 2, "name": "Ann" } })");
	const std::vector<desc::json_change> changes = desc::diff(*schema, before, after, &descs->schemas());
	BOOST_REQUIRE_EQUAL(changes.size(), 1u);
	BOOST_CHECK_EQUAL(changes.front().pointer, "/args/count");
}

BOOST_AUTO_TEST_CASE(TheArgumentsAreReadInTheOrderOfTheirNames_AndSavedWithWhatTheyCannotRead)
{
	const json::value in = json::parse(R"({ "name": "Ann", "count": 3, "ratio": 0.5, "list": [1] })");
	loc::text_arguments arguments;
	BOOST_REQUIRE(desc::json_codec<loc::text_arguments>::from_json(arguments, in));
	BOOST_REQUIRE_EQUAL(arguments.values.size(), 3u);
	BOOST_CHECK_EQUAL(arguments.values.front().name, "count");
	BOOST_CHECK_EQUAL(arguments.unreadable.size(), 1u);
	BOOST_CHECK(desc::json_codec<loc::text_arguments>::to_json(arguments) == in);

	const json::value large = json::parse(R"({ "count": 18446744073709551615 })");
	BOOST_REQUIRE(desc::json_codec<loc::text_arguments>::from_json(arguments, large));
	BOOST_CHECK(arguments.values.empty());
	BOOST_CHECK_EQUAL(arguments.unreadable.size(), 1u);
}

BOOST_AUTO_TEST_SUITE_END()
