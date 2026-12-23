#include <boost/test/unit_test.hpp>
#include "edt_text_problems.h"
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_text_problems.h>
#include <snk/scene/scn_model.h>
#include <entt/entity/registry.hpp>
#include <string>
#include <string_view>
#include <vector>

// #1658: the rows of the Problems source "fonts.texts" and where they lead.

namespace
{
	struct text_world
	{
		text_world()
		{
			root = world.create();
			world.emplace<scn::world_root_component>(root);
		}

		entt::entity node(std::string name, std::vector<std::uint64_t> path)
		{
			const entt::entity e = world.create();
			world.emplace<scn::name_component>(e, scn::name_component{ std::move(name) });
			world.emplace<scn::parent_component>(e, scn::parent_component{ root });
			if (!path.empty()) world.emplace<scn::node_id_component>(e, scn::node_id_component{ std::move(path) });
			return e;
		}

		scn::text_problems& problems()
		{
			auto* known = world.ctx().find<scn::text_problems>();
			return known ? *known : world.ctx().emplace<scn::text_problems>();
		}

		edt::text_problem_world of_level() const { return { &world, "ui", "res://levels/a.desc", {} }; }
		edt::text_problem_world of_prefab() const { return { &world, "card", {}, "res://ui/card.prefab.desc" }; }

		entt::registry world;
		entt::entity root = entt::null;
	};
}

BOOST_FIXTURE_TEST_SUITE(EdtTextProblems, text_world)

BOOST_AUTO_TEST_CASE(EachReason_IsARow_ThatLeadsToTheNode)
{
	const entt::entity title = node("title", { 0xa1, 0xb2 });
	problems().rows.push_back({ .entity = title, .sticks_out = true, .missing_glyphs = 7, .missing_examples = { U'\u0416', 0x1F600, 0, 0 } });
	const auto rows = edt::text_problem_publisher::to_rows(of_level());
	BOOST_REQUIRE_EQUAL(rows.size(), 2u);
	BOOST_TEST(rows[0].item.code == "text_without_glyphs");
	BOOST_TEST(rows[0].item.message == "text 'title' of world 'ui': 7 character(s) have no glyph in the font or its fallbacks: U+0416, U+1F600");
	BOOST_TEST(rows[1].item.code == "text_overflows");
	for (const auto& row : rows) {
		BOOST_TEST((row.item.severity == edt::problem_severity::warning));
		BOOST_TEST(row.item.file == "res://levels/a.desc");
		BOOST_TEST(row.target.level == "res://levels/a.desc");
		BOOST_TEST(row.target.world == "ui");
		BOOST_TEST(row.target.resource.empty());
		BOOST_TEST(row.target.path == (std::vector<std::uint64_t>{ 0xa1, 0xb2 }), boost::test_tools::per_element());
	}
}

BOOST_AUTO_TEST_CASE(ATextOfAPrefab_LeadsToThePrefab)
{
	problems().rows.push_back({ .entity = node("title", { 0xb2 }), .font_missing = true });
	const auto rows = edt::text_problem_publisher::to_rows(of_prefab());
	BOOST_REQUIRE_EQUAL(rows.size(), 1u);
	BOOST_TEST(rows[0].item.code == "text_without_font");
	BOOST_TEST(rows[0].target.resource == "res://ui/card.prefab.desc");
	BOOST_TEST(rows[0].target.world.empty());
	BOOST_TEST(rows[0].target.path.size() == 1u);
}

BOOST_AUTO_TEST_CASE(TwoNodesOfOneName_LeadEachToItsOwn)
{
	problems().rows.push_back({ .entity = node("label", { 0x1 }), .sticks_out = true });
	problems().rows.push_back({ .entity = node("label", { 0x2 }), .sticks_out = true });
	edt::problem_list list;
	edt::text_problem_publisher publisher;
	publisher.publish(list, 1, { of_level() });
	const auto shown = list.list();
	BOOST_REQUIRE_EQUAL(shown.size(), 2u);
	for (std::size_t i = 0; i < shown.size(); ++i) {
		const auto target = publisher.target_of(shown[i].item);
		BOOST_REQUIRE(target);
		BOOST_REQUIRE_EQUAL(target->path.size(), 1u);
		BOOST_TEST(target->path[0] == i + 1);
	}
}

BOOST_AUTO_TEST_CASE(TheList_ChangesOnlyWithTheRows_AndEndsWithThem)
{
	const entt::entity label = node("label", { 0x1 });
	problems().rows.push_back({ .entity = label, .sticks_out = true });
	edt::problem_list list;
	edt::text_problem_publisher publisher;
	BOOST_TEST(publisher.moved(1));
	publisher.publish(list, 1, { of_level() });
	BOOST_TEST(!publisher.moved(1));
	const std::uint64_t shown = list.generation();
	publisher.publish(list, 2, { of_level() });
	BOOST_TEST(list.generation() == shown);

	// Went after the row was written.
	world.destroy(label);
	publisher.publish(list, 3, { of_level() });
	BOOST_TEST(list.size() == 0u);
	BOOST_TEST(list.sources().empty());
}

BOOST_AUTO_TEST_CASE(TextsPastTheLimit_AreOneRow_ThatLeadsNowhere)
{
	problems().rows.push_back({ .entity = node("label", {}), .sticks_out = true });
	problems().left_out = 12;
	edt::problem_list list;
	edt::text_problem_publisher publisher;
	publisher.publish(list, 1, { of_level() });
	const auto shown = list.list();
	BOOST_REQUIRE_EQUAL(shown.size(), 2u);
	BOOST_TEST(shown[1].item.message == "world 'ui': 12 more text(s) with a problem");
	BOOST_TEST(!publisher.target_of(shown[1].item));
	// An entity made by code has no node: its world.
	const auto target = publisher.target_of(shown[0].item);
	BOOST_REQUIRE(target);
	BOOST_TEST(target->world == "ui");
	BOOST_TEST(target->path.empty());
}

BOOST_AUTO_TEST_SUITE_END()
