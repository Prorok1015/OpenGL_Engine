#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include <snk/ecs/ecs_system.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_embedded_world.h>
#include <snk/scene/level/scn_display_source.h>
#include <snk/scene/level/scn_level_desc.h>
#include <snk/scene/level/scn_world_desc.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_time.h>
#include <algorithm>
#include <chrono>
#include <format>
#include <string>
#include <string_view>
#include <vector>

// #1630 US-67-B: a node with scn::embedded_world makes a runtime world of the set from a prefab or world_desc, at the
// frame boundary; problems (a taken name, a cycle, too deep) become rows instead of worlds.

namespace {

constexpr auto one_frame = std::chrono::duration<float>(0.016f);

std::string embed(std::string_view content, std::string_view extra = {})
{
	return std::format(R"("components":{{"embed":{{"__type":"embedded_world_desc","content":"memory://t/{}"{}}}}})", content, extra);
}

std::string level_with(std::string_view nodes)
{
	return std::format(R"({{"__type":"level_desc","__version":2,"name":"lv","worlds":[
		{{"__type":"world_desc","__version":5,"name":"w","children":[{}]}}]}})", nodes);
}

scn::embedded_world embedded_named(res::tag content, std::string name)
{
	scn::embedded_world world;
	world.content = std::move(content);
	world.name = std::move(name);
	return world;
}

// What a system asks for during update: an embedded world on a new entity of its world.
struct embed_request
{
	res::tag content;
	bool asked = false;
};

void embedder_system(entt::registry& reg)
{
	auto* request = reg.ctx().find<embed_request>();
	if (!request || request->asked) return;
	request->asked = true;
	reg.emplace<scn::embedded_world>(reg.create(), embedded_named(request->content, "from_update"));
}

constexpr const char* SCREEN = R"({"__type":"prefab_desc","__version":5,"children":[{"__id":"00000000000000b1","name":"panel"}]})";

struct embedded_fixture : test_util::scene_env
{
	embedded_fixture() : set("level", nullptr)
	{
		sf.register_system<&embedder_system>("test::embedder", { .phase = ecs::phase::update, .run_in_edit = true });
		set.set_base_services(sf, *assembler, *rs);
		put("screen.prefab.desc", SCREEN);
	}

	void load_level(const std::string& text)
	{
		level = load<scn::level_desc>(put("lv.desc", text));
		set.load_from_desc(*level, sf, *assembler);
	}

	// The content loads between frames: a request made in one frame is a world a few frames later.
	void frames(int count)
	{
		for (int i = 0; i < count; ++i) {
			set.update(one_frame);
			pump();
		}
	}

	entt::registry& host() { return set.get("w").state(); }

	entt::entity node(std::string_view name)
	{
		for (auto&& [e, named] : host().view<scn::name_component>().each()) {
			if (named.name == name) return e;
		}
		BOOST_FAIL(std::format("no node '{}'", name));
		return entt::null;
	}

	bool has_problem(std::string_view world, std::string_view part) const
	{
		return problem_in(set, world, part);
	}

	static bool problem_in(const scn::context_set& set, std::string_view world, std::string_view part)
	{
		return std::ranges::any_of(set.embedded_world_problems(), [&](const scn::embedded_world_problem& row) {
			return row.world == world && row.message.find(part) != std::string::npos;
		});
	}

	ecs::system_factory sf;
	scn::context_set set;
	std::shared_ptr<scn::level_desc> level;
};

}

BOOST_FIXTURE_TEST_SUITE(EmbeddedWorldTests, embedded_fixture)

BOOST_AUTO_TEST_CASE(made_at_the_frame_boundary_as_a_runtime_world)
{
	load_level(level_with(std::format(R"({{"name":"monitor",{}}})", embed("screen.prefab.desc"))));
	BOOST_TEST(!set.has("w/monitor"));

	frames(3);
	BOOST_REQUIRE(set.has("w/monitor"));
	BOOST_TEST(set.is_embedded("w/monitor"));
	BOOST_TEST((set.get("w/monitor").kind() == scn::context_kind::runtime));
	BOOST_TEST(std::ranges::count(set.desc_world_names(), std::string{ "w/monitor" }) == 0);
	BOOST_TEST(set.embedded_world_problems().empty());
}

// A world_display that names no world shows the embedded world of its own node (#1624).
BOOST_AUTO_TEST_CASE(a_display_without_a_world_finds_the_one_of_its_node)
{
	load_level(level_with(std::format(R"({{"name":"left",{0}}},{{"name":"right",{0}}})", embed("screen.prefab.desc"))));
	const scn::world_display display;
	BOOST_TEST(!scn::find_display_source(set, set.get("w"), node("left"), display).world);
	frames(3);
	for (const std::string_view name : { "left", "right" }) {
		BOOST_TEST_CONTEXT(name) {
			const scn::display_source source = scn::find_display_source(set, set.get("w"), node(name), display);
			BOOST_REQUIRE(source.world);
			BOOST_TEST(source.world->get_name() == std::format("w/{}", name));
			BOOST_REQUIRE(source.problem);
			BOOST_TEST(source.problem->find("no camera") != std::string::npos);
		}
	}
}

BOOST_AUTO_TEST_CASE(the_content_is_spawned_into_the_world)
{
	load_level(level_with(std::format(R"({{"name":"monitor",{}}})", embed("screen.prefab.desc"))));
	frames(3);
	BOOST_REQUIRE(set.has("w/monitor"));
	auto& inner = set.get("w/monitor").state();
	bool panel = false;
	for (auto&& [e, named] : inner.view<scn::name_component>().each()) panel = panel || named.name == "panel";
	BOOST_TEST(panel);
	BOOST_TEST(inner.view<scn::world_root_component>().size() == 1u);
}

BOOST_AUTO_TEST_CASE(two_nodes_make_two_worlds_named_by_their_path)
{
	load_level(level_with(std::format(R"({{"name":"a",{}}},{{"name":"b","children":[{{"name":"c",{}}}]}})",
		embed("screen.prefab.desc"), embed("screen.prefab.desc"))));
	frames(3);
	BOOST_TEST(set.has("w/a"));
	BOOST_TEST(set.has("w/b/c"));
}

BOOST_AUTO_TEST_CASE(removing_the_component_removes_the_world_at_the_boundary)
{
	load_level(level_with(std::format(R"({{"name":"monitor",{}}})", embed("screen.prefab.desc"))));
	frames(3);
	BOOST_REQUIRE(set.has("w/monitor"));

	host().remove<scn::embedded_world>(node("monitor"));
	BOOST_TEST(set.has("w/monitor"));
	frames(1);
	BOOST_TEST(!set.has("w/monitor"));
	BOOST_TEST(!set.is_embedded("w/monitor"));
}

BOOST_AUTO_TEST_CASE(a_respawn_in_the_same_frame_keeps_the_world)
{
	load_level(level_with(std::format(R"({{"name":"monitor",{}}},{{"name":"other"}})",
		embed("screen.prefab.desc", R"(,"name":"tv")"))));
	frames(3);
	BOOST_REQUIRE(set.has("tv"));
	scn::world_context* before = &set.get("tv");
	const entt::entity marker = before->state().create();

	const scn::embedded_world params = host().get<scn::embedded_world>(node("monitor"));
	host().remove<scn::embedded_world>(node("monitor"));
	host().emplace<scn::embedded_world>(node("other"), params);
	frames(1);
	BOOST_REQUIRE(set.has("tv"));
	BOOST_TEST(&set.get("tv") == before);
	BOOST_TEST(set.get("tv").state().valid(marker));

	host().remove<scn::embedded_world>(node("other"));
	frames(1);
	BOOST_TEST(!set.has("tv"));
}

BOOST_AUTO_TEST_CASE(other_fields_make_the_world_again)
{
	load_level(level_with(std::format(R"({{"name":"monitor",{}}})", embed("screen.prefab.desc"))));
	frames(3);
	BOOST_REQUIRE(set.has("w/monitor"));
	const entt::entity marker = set.get("w/monitor").state().create();

	host().patch<scn::embedded_world>(node("monitor"), [](scn::embedded_world& w) { w.input_layer = 3; });
	frames(3);
	BOOST_REQUIRE(set.has("w/monitor"));
	BOOST_TEST(!set.get("w/monitor").state().valid(marker));
	BOOST_TEST(set.get("w/monitor").input_layer() == 3);
}

BOOST_AUTO_TEST_CASE(a_taken_name_is_a_problem_row_naming_both_sources)
{
	load_level(level_with(std::format(R"({{"name":"a",{}}},{{"name":"b",{}}})",
		embed("screen.prefab.desc", R"(,"name":"tv")"), embed("screen.prefab.desc", R"(,"name":"tv")"))));
	frames(3);
	BOOST_TEST(set.has("tv"));
	BOOST_REQUIRE_EQUAL(set.embedded_world_problems().size(), 1u);
	const scn::embedded_world_problem& row = set.embedded_world_problems().front();
	BOOST_TEST(row.world == "tv");
	BOOST_TEST(row.source_world == "w");
	BOOST_TEST(!row.source_node.empty());
	BOOST_TEST(row.message.find("'a' in 'w'") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(the_loser_of_a_name_is_made_when_the_winner_goes)
{
	load_level(level_with(std::format(R"({{"name":"a",{}}},{{"name":"b",{}}})",
		embed("screen.prefab.desc", R"(,"name":"tv")"), embed("screen.prefab.desc", R"(,"name":"tv")"))));
	frames(3);
	BOOST_REQUIRE(has_problem("tv", "taken"));

	host().remove<scn::embedded_world>(node("a"));
	frames(4);
	BOOST_TEST(set.has("tv"));
	BOOST_TEST(set.embedded_world_problems().empty());

	host().remove<scn::embedded_world>(node("b"));
	frames(1);
	BOOST_TEST(!set.has("tv"));
}

BOOST_AUTO_TEST_CASE(a_source_waiting_for_a_level_world_name_is_made_when_that_world_goes)
{
	load_level(R"({"__type":"level_desc","__version":2,"name":"lv","worlds":[
		{"__type":"world_desc","__version":5,"name":"tv"},
		{"__type":"world_desc","__version":5,"name":"w","children":[{"name":"anchor"}]}]})");
	host().emplace<scn::embedded_world>(node("anchor"), embedded_named(tag_of("screen.prefab.desc"), "tv"));
	frames(3);
	BOOST_REQUIRE(has_problem("tv", "already has the name"));

	set.destroy_context("tv");
	frames(4);
	BOOST_TEST(set.is_embedded("tv"));
	BOOST_TEST(set.embedded_world_problems().empty());
}

BOOST_AUTO_TEST_CASE(the_name_of_a_level_world_is_a_problem_row)
{
	load_level(level_with(std::format(R"({{"name":"a",{}}})", embed("screen.prefab.desc", R"(,"name":"w")"))));
	frames(3);
	BOOST_TEST(!set.is_embedded("w"));
	BOOST_TEST(has_problem("w", "already has the name"));
}

BOOST_AUTO_TEST_CASE(no_content_and_a_missing_file_are_problem_rows)
{
	load_level(level_with(std::format(R"({{"name":"a",{}}},{{"name":"b",{}}})",
		R"("components":{"embed":{"__type":"embedded_world_desc"}})", embed("missing.prefab.desc"))));
	frames(3);
	BOOST_TEST(!set.has("w/a"));
	BOOST_TEST(!set.has("w/b"));
	BOOST_TEST(has_problem("w/a", "no content"));
	BOOST_TEST(has_problem("w/b", "did not load"));
}

BOOST_AUTO_TEST_CASE(a_content_that_did_not_load_is_made_once_its_file_appears)
{
	load_level(level_with(std::format(R"({{"name":"a",{}}})", embed("late.prefab.desc"))));
	const std::size_t watched = rs->watched_tag_count();
	frames(3);
	BOOST_REQUIRE(has_problem("w/a", "did not load"));
	BOOST_TEST(rs->watched_tag_count() == watched + 1);

	// The row stays while the file is still missing, without a new generation each frame.
	const auto generation = set.embedded_world_generation();
	frames(3);
	BOOST_TEST(set.embedded_world_generation() == generation);

	rs->signal_changed(put("late.prefab.desc", SCREEN));
	pump();
	frames(4);
	BOOST_TEST(set.has("w/a"));
	BOOST_TEST(set.embedded_world_problems().empty());
	BOOST_TEST(rs->watched_tag_count() == watched);
}

BOOST_AUTO_TEST_CASE(the_watch_on_a_content_that_did_not_load_goes_with_its_source)
{
	load_level(level_with(std::format(R"({{"name":"a",{}}})", embed("missing.prefab.desc"))));
	const std::size_t watched = rs->watched_tag_count();
	frames(3);
	BOOST_REQUIRE(has_problem("w/a", "did not load"));
	BOOST_REQUIRE(rs->watched_tag_count() == watched + 1);

	host().remove<scn::embedded_world>(node("a"));
	frames(1);
	BOOST_TEST(set.embedded_world_problems().empty());
	BOOST_TEST(rs->watched_tag_count() == watched);

	set.clear();
	load_level(level_with(std::format(R"({{"name":"b",{}}})", embed("missing.prefab.desc"))));
	frames(3);
	BOOST_REQUIRE(rs->watched_tag_count() == watched + 1);
	set.clear();
	BOOST_TEST(rs->watched_tag_count() == watched);
}

BOOST_AUTO_TEST_CASE(a_cycle_is_a_problem_row)
{
	put("ping.prefab.desc", std::format(R"({{"__type":"prefab_desc","__version":5,"children":[{{"name":"to_pong",{}}}]}})",
		embed("pong.prefab.desc")));
	put("pong.prefab.desc", std::format(R"({{"__type":"prefab_desc","__version":5,"children":[{{"name":"to_ping",{}}}]}})",
		embed("ping.prefab.desc")));
	load_level(level_with(std::format(R"({{"name":"m",{}}})", embed("ping.prefab.desc"))));
	frames(10);
	BOOST_TEST(set.has("w/m"));
	BOOST_TEST(set.has("w/m/to_pong"));
	BOOST_TEST(!set.has("w/m/to_pong/to_ping"));
	BOOST_TEST(has_problem("w/m/to_pong/to_ping", "embeds itself"));
}

BOOST_AUTO_TEST_CASE(nesting_deeper_than_the_limit_is_a_problem_row)
{
	static_assert(scn::embedded_world_max_depth == 4);
	for (int i = 1; i <= 4; ++i) {
		put(std::format("d{}.prefab.desc", i), std::format(R"({{"__type":"prefab_desc","__version":5,"children":[{{"name":"n",{}}}]}})",
			embed(std::format("d{}.prefab.desc", i + 1))));
	}
	put("d5.prefab.desc", SCREEN);
	load_level(level_with(std::format(R"({{"name":"n",{}}})", embed("d1.prefab.desc"))));
	frames(16);
	BOOST_TEST(set.has("w/n/n/n/n"));
	BOOST_TEST(!set.has("w/n/n/n/n/n"));
	BOOST_TEST(has_problem("w/n/n/n/n/n", "deep"));
}

BOOST_AUTO_TEST_CASE(a_problem_goes_when_its_source_goes)
{
	load_level(level_with(std::format(R"({{"name":"a",{}}})", embed("missing.prefab.desc"))));
	frames(3);
	BOOST_REQUIRE(!set.embedded_world_problems().empty());
	const auto generation = set.embedded_world_generation();

	host().remove<scn::embedded_world>(node("a"));
	frames(1);
	BOOST_TEST(set.embedded_world_problems().empty());
	BOOST_TEST(set.embedded_world_generation() > generation);
}

BOOST_AUTO_TEST_CASE(a_problem_goes_when_the_world_of_its_source_is_destroyed_or_reloaded)
{
	load_level(level_with(std::format(R"({{"name":"a",{}}})", embed("missing.prefab.desc"))));
	frames(3);
	BOOST_REQUIRE(has_problem("w/a", "did not load"));

	// Made again from a desc without the node: no on_destroy reached the set for the old entity.
	const auto bare = load<scn::world_desc>(put("bare.desc", R"({"__type":"world_desc","__version":5,"name":"w"})"));
	set.reload_context("w", *bare, sf, *assembler);
	frames(1);
	BOOST_TEST(set.embedded_world_problems().empty());

	set.clear();
	load_level(level_with(std::format(R"({{"name":"a",{}}})", embed("missing.prefab.desc"))));
	frames(3);
	BOOST_REQUIRE(!set.embedded_world_problems().empty());
	set.destroy_context("w");
	frames(1);
	BOOST_TEST(set.embedded_world_problems().empty());
}

BOOST_AUTO_TEST_CASE(a_reloaded_world_takes_its_embedded_worlds_back_through_its_new_entities)
{
	load_level(level_with(std::format(R"({{"name":"monitor",{}}})", embed("screen.prefab.desc"))));
	frames(3);
	BOOST_REQUIRE(set.has("w/monitor"));
	scn::world_context* inner = &set.get("w/monitor");

	set.reload_context("w", *level->get_worlds().front(), sf, *assembler);
	frames(3);
	BOOST_REQUIRE(set.has("w/monitor"));
	BOOST_TEST(&set.get("w/monitor") == inner);
	BOOST_TEST(set.embedded_world_problems().empty());

	// The source is the new world's entity: the old one, whatever the registry's address, is not found.
	host().remove<scn::embedded_world>(node("monitor"));
	frames(1);
	BOOST_TEST(!set.has("w/monitor"));
}

BOOST_AUTO_TEST_CASE(a_world_asked_for_during_update_is_made_at_the_next_boundary)
{
	load_level(R"({"__type":"level_desc","__version":2,"name":"lv","worlds":[
		{"__type":"world_desc","__version":5,"name":"w","systems":["test::embedder"]}]})");
	host().ctx().emplace<embed_request>(embed_request{ .content = tag_of("screen.prefab.desc") });
	set.update(one_frame);
	BOOST_REQUIRE(host().ctx().get<embed_request>().asked);
	BOOST_TEST(!set.has("from_update"));
	pump();
	frames(3);
	BOOST_TEST(set.has("from_update"));
}

BOOST_AUTO_TEST_CASE(destroying_the_entity_or_its_world_removes_the_embedded_world)
{
	load_level(level_with(std::format(R"({{"name":"a",{}}},{{"name":"b",{}}})",
		embed("screen.prefab.desc"), embed("screen.prefab.desc"))));
	frames(3);
	BOOST_REQUIRE(set.has("w/a"));
	BOOST_REQUIRE(set.has("w/b"));

	host().destroy(node("a"));
	frames(1);
	BOOST_TEST(!set.has("w/a"));
	BOOST_TEST(set.has("w/b"));

	set.destroy_context("w");
	frames(1);
	BOOST_TEST(!set.has("w/b"));
	BOOST_TEST(!set.is_embedded("w/b"));
}

BOOST_AUTO_TEST_CASE(two_instances_of_one_prefab_make_two_worlds)
{
	put("cam.prefab.desc", std::format(R"({{"__type":"prefab_desc","__version":5,"children":[{{"name":"screen",{}}}]}})",
		embed("screen.prefab.desc")));
	load_level(level_with(R"({"name":"left","components":{"ref":"memory://t/cam.prefab.desc"}},
		{"name":"right","components":{"ref":"memory://t/cam.prefab.desc"}})"));
	frames(4);
	BOOST_TEST(set.has("w/left/screen"));
	BOOST_TEST(set.has("w/right/screen"));
	BOOST_TEST(set.embedded_world_problems().empty());
}

BOOST_AUTO_TEST_CASE(dropping_an_embedded_world_drops_the_worlds_nested_in_it)
{
	put("outer.prefab.desc", std::format(R"({{"__type":"prefab_desc","__version":5,"children":[{{"name":"inner",{}}}]}})",
		embed("screen.prefab.desc")));
	load_level(level_with(std::format(R"({{"name":"m",{}}})", embed("outer.prefab.desc"))));
	frames(6);
	BOOST_REQUIRE(set.has("w/m"));
	BOOST_REQUIRE(set.has("w/m/inner"));

	host().remove<scn::embedded_world>(node("m"));
	frames(2);
	BOOST_TEST(!set.has("w/m"));
	BOOST_TEST(!set.has("w/m/inner"));
}

BOOST_AUTO_TEST_CASE(a_set_without_services_says_so_in_a_row)
{
	scn::context_set bare("bare", nullptr);
	const auto lv = load<scn::level_desc>(put("bare_lv.desc", level_with(std::format(R"({{"name":"a",{}}})", embed("screen.prefab.desc")))));
	bare.load_from_desc(*lv, sf, *assembler);
	bare.update(one_frame);
	BOOST_TEST(!bare.has("w/a"));
	BOOST_TEST(problem_in(bare, "w/a", "no system factory"));
}

BOOST_AUTO_TEST_CASE(a_set_with_embedded_worlds_ends_cleanly)
{
	{
		scn::context_set local("local", nullptr);
		local.set_base_services(sf, *assembler, *rs);
		const auto lv = load<scn::level_desc>(put("local_lv.desc", level_with(std::format(R"({{"name":"a",{}}})", embed("screen.prefab.desc")))));
		local.load_from_desc(*lv, sf, *assembler);
		for (int i = 0; i < 3; ++i) {
			local.update(one_frame);
			pump();
		}
		BOOST_REQUIRE(local.has("w/a"));
	}
	BOOST_TEST(true);
}

BOOST_AUTO_TEST_CASE(clear_drops_the_embedded_worlds_at_once)
{
	load_level(level_with(std::format(R"({{"name":"monitor",{}}})", embed("screen.prefab.desc"))));
	frames(3);
	BOOST_REQUIRE(set.has("w/monitor"));

	set.clear();
	BOOST_TEST(!set.has("w/monitor"));
	BOOST_TEST(!set.is_embedded("w/monitor"));
	frames(2);
	BOOST_TEST(!set.has("w/monitor"));
}

BOOST_AUTO_TEST_CASE(an_unscaled_world_runs_while_the_set_time_stands)
{
	load_level(level_with(std::format(R"({{"name":"menu",{}}},{{"name":"tv",{}}})",
		embed("screen.prefab.desc", R"(,"time":"unscaled")"), embed("screen.prefab.desc"))));
	frames(3);
	BOOST_REQUIRE(set.has("w/menu"));
	BOOST_REQUIRE(set.has("w/tv"));
	BOOST_TEST((set.get("w/menu").time_mode() == scn::world_time_scale::unscaled));

	const auto time_of = [this](std::string_view world) { return set.get(world).state().ctx().get<scn::world_time>().seconds; };
	const auto dt_of = [this](std::string_view world) { return set.get(world).state().ctx().get<scn::delta_time>().dt; };
	set.set_time_scale(0.0f);
	const double menu = time_of("w/menu");
	const double tv = time_of("w/tv");
	const double level = time_of("w");
	frames(2);
	BOOST_TEST(time_of("w/menu") == menu + 2.0 * one_frame.count(), boost::test_tools::tolerance(1e-5));
	BOOST_TEST(dt_of("w/menu") == one_frame.count(), boost::test_tools::tolerance(1e-6f));
	BOOST_TEST(time_of("w/tv") == tv);
	BOOST_TEST(dt_of("w/tv") == 0.0f);
	BOOST_TEST(time_of("w") == level);

	set.set_mode(ecs::run_mode::pause);
	const double paused = time_of("w/menu");
	frames(2);
	BOOST_TEST(time_of("w/menu") == paused);
	BOOST_TEST(dt_of("w/menu") == 0.0f);
}

BOOST_AUTO_TEST_CASE(a_step_moves_the_unscaled_and_the_scaled_worlds_by_one_fixed_step)
{
	load_level(level_with(std::format(R"({{"name":"menu",{}}},{{"name":"tv",{}}})",
		embed("screen.prefab.desc", R"(,"time":"unscaled")"), embed("screen.prefab.desc"))));
	frames(3);
	BOOST_REQUIRE(set.has("w/menu"));
	BOOST_REQUIRE(set.has("w/tv"));
	set.set_time_scale(0.0f);
	set.set_mode(ecs::run_mode::pause);
	const auto time_of = [this](std::string_view world) { return set.get(world).state().ctx().get<scn::world_time>().seconds; };
	const double menu = time_of("w/menu");
	const double tv = time_of("w/tv");

	set.step(1);
	frames(1);
	const double step = set.get("w").stepper().step();
	BOOST_TEST(time_of("w/menu") == menu + step, boost::test_tools::tolerance(1e-5));
	BOOST_TEST(time_of("w/tv") == tv + step, boost::test_tools::tolerance(1e-5));
	BOOST_TEST((set.mode() == ecs::run_mode::pause));
	frames(1);
	BOOST_TEST(time_of("w/menu") == menu + step, boost::test_tools::tolerance(1e-5));
}

BOOST_AUTO_TEST_CASE(a_new_world_joins_the_time_of_a_scaled_world_not_of_an_unscaled_one)
{
	load_level(R"({"__type":"level_desc","__version":2,"name":"lv","worlds":[
		{"__type":"world_desc","__version":5,"name":"menu","time":"unscaled"},
		{"__type":"world_desc","__version":5,"name":"w","children":[{"name":"anchor"}]}]})");
	set.set_time_scale(0.0f);
	frames(3);
	const auto time_of = [this](std::string_view world) { return set.get(world).state().ctx().get<scn::world_time>().seconds; };
	BOOST_REQUIRE(time_of("menu") > 0.0);

	host().emplace<scn::embedded_world>(node("anchor"), embedded_named(tag_of("screen.prefab.desc"), "tv"));
	frames(3);
	BOOST_REQUIRE(set.has("tv"));
	BOOST_TEST(time_of("tv") == time_of("w"));
}

BOOST_AUTO_TEST_CASE(world_desc_time_round_trips_and_scaled_is_not_written)
{
	const auto unscaled = load<scn::world_desc>(put("u.desc", R"({"__type":"world_desc","__version":5,"name":"u","time":"unscaled"})"));
	BOOST_TEST((unscaled->get_time() == scn::world_time_scale::unscaled));
	boost::json::object out;
	unscaled->serialize(out);
	BOOST_TEST(out.at("time").as_string() == "unscaled");

	const auto scaled = load<scn::world_desc>(put("s.desc", R"({"__type":"world_desc","__version":5,"name":"s"})"));
	BOOST_TEST((scaled->get_time() == scn::world_time_scale::scaled));
	boost::json::object plain;
	scaled->serialize(plain);
	BOOST_TEST(!plain.contains("time"));
}

BOOST_AUTO_TEST_CASE(a_level_world_desc_sets_its_time_mode)
{
	load_level(R"({"__type":"level_desc","__version":2,"name":"lv","worlds":[
		{"__type":"world_desc","__version":5,"name":"w","time":"unscaled"}]})");
	BOOST_TEST((set.get("w").time_mode() == scn::world_time_scale::unscaled));
}

BOOST_AUTO_TEST_SUITE_END()
