#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include <snk/common/deprecated_use.h>
#include <snk/ecs/ecs_bus.hpp>
#include <snk/ecs/ecs_system.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/scn_animation.h>
#include <snk/scene/scn_animation_collection_desc.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_timeline_player.h>
#include <chrono>
#include <format>
#include <limits>
#include <memory>
#include <type_traits>
#include <string>
#include <vector>

// play_animation (#563): game code switches the clip of a model with one call. Deprecated, and tested until #1566 removes it.
SNK_DEPRECATED_USE_BEGIN

namespace {

struct play_fixture : test_util::scene_env
{
	play_fixture() : lvl("level", nullptr)
	{
		scn::register_engine_components(catalog);
		scn::init_timeline_system(sf);
		auto& world = lvl.create_context("w", 0);
		lvl.add_systems(world, { "scn::timeline", "scn::timeline_trs" }, sf);
		reg = &world.state();
		scn::attach_timeline_services(*reg, { &catalog, rs.get(), descs.get(), nullptr });

		model = reg->create();
		reg->emplace<scn::animation_collection_component>(model, scn::animation_collection_component{ { idle, walk, jump, { "unfiled", {} } } });
	}

	scn::timeline_player& player() { return reg->get<scn::timeline_player>(model); }
	bool plays(const scn::animation_clip_ref& one) { return player().playing && player().clip == one.timeline.get_tag(); }
	void frame(float seconds) { lvl.update(std::chrono::duration<float>(seconds)); }

	const scn::animation_clip_ref idle = clip("idle", 2.0f);
	const scn::animation_clip_ref walk = clip("walk", 0.5f);
	const scn::animation_clip_ref jump = clip("jump", 0.5f);
	scn::component_catalog catalog;
	ecs::system_factory sf;
	scn::context_set lvl;
	entt::registry* reg = nullptr;
	entt::entity model = entt::null;
};

}

BOOST_FIXTURE_TEST_SUITE(ScnPlayAnimationTests, play_fixture)

BOOST_AUTO_TEST_CASE(OneCallSwitchesIdleWalkAndJump)
{
	// No player on the model yet: the first call makes one.
	BOOST_REQUIRE(scn::play_animation(*reg, model, "idle"));
	BOOST_TEST(plays(idle));
	BOOST_TEST((player().wrap == scn::timeline_player_wrap::loop));
	BOOST_TEST(player().speed == 1.0f);
	frame(0.1f);
	BOOST_TEST(player().time > 0.0);

	BOOST_REQUIRE(scn::play_animation(*reg, model, "walk", true, 2.0f));
	BOOST_TEST(plays(walk));
	BOOST_TEST(player().time == 0.0);
	BOOST_TEST(player().speed == 2.0f);

	BOOST_REQUIRE(scn::play_animation(*reg, model, "jump", false));
	BOOST_TEST(plays(jump));
	BOOST_TEST(player().time == 0.0);
	BOOST_TEST((player().wrap == scn::timeline_player_wrap::once));
	BOOST_TEST(player().speed == 1.0f);
}

BOOST_AUTO_TEST_CASE(TheClipThatPlaysKeepsItsTimeAndTakesTheNewLoopAndSpeed)
{
	BOOST_REQUIRE(scn::play_animation(*reg, model, "idle"));
	frame(0.2f);
	const double time = player().time;
	BOOST_REQUIRE(time > 0.0);

	BOOST_REQUIRE(scn::play_animation(*reg, model, "idle", false, 0.5f));
	BOOST_TEST(player().time == time);
	BOOST_TEST((player().wrap == scn::timeline_player_wrap::once));
	BOOST_TEST(player().speed == 0.5f);
	BOOST_TEST(player().playing);
}

// The time played of a loop counts its rounds: played once from there, the clip still ends at the end of this round.
BOOST_AUTO_TEST_CASE(ALoopToldToPlayOnce_FinishesTheRoundItIsIn)
{
	BOOST_REQUIRE(scn::play_animation(*reg, model, "walk"));
	for (int i = 0; i < 8; ++i) frame(0.15f); // 1.2 s of a 0.5 s clip
	const double played = player().time;
	BOOST_REQUIRE(played > 1.0);

	BOOST_REQUIRE(scn::play_animation(*reg, model, "walk", false));
	BOOST_TEST(player().time == played - 1.0, boost::test_tools::tolerance(1e-4));
	frame(0.1f);
	BOOST_TEST(player().playing);
	for (int i = 0; i < 4; ++i) frame(0.15f);
	BOOST_TEST(!player().playing);
	BOOST_TEST(player().time == 0.5, boost::test_tools::tolerance(1e-5));
}

BOOST_AUTO_TEST_CASE(AClipWithoutLoopStopsAtItsEndAndTheNextCallPlaysItAgain)
{
	BOOST_REQUIRE(scn::play_animation(*reg, model, "jump", false));
	for (int i = 0; i < 4; ++i) frame(0.2f); // 0.8 s > 0.5 s of the clip
	BOOST_TEST(!player().playing);
	BOOST_TEST(player().time == 0.5, boost::test_tools::tolerance(1e-5));

	BOOST_REQUIRE(scn::play_animation(*reg, model, "jump", false));
	BOOST_TEST(player().playing);
	BOOST_TEST(player().time == 0.0);
}

BOOST_AUTO_TEST_CASE(SpeedZeroHoldsThePose)
{
	BOOST_REQUIRE(scn::play_animation(*reg, model, "walk", true, 0.0f));
	frame(0.1f);
	BOOST_TEST(player().time == 0.0);
	BOOST_TEST(player().playing);
}

BOOST_AUTO_TEST_CASE(AFailedCallLeavesThePlayerAsItWas)
{
	BOOST_REQUIRE(scn::play_animation(*reg, model, "walk", true, 1.5f));
	frame(0.1f);
	const scn::timeline_player before = player();
	const auto unchanged = [&] {
		const auto& now = player();
		return now.clip == before.clip && now.time == before.time && now.speed == before.speed && now.playing == before.playing
			&& now.wrap == before.wrap;
	};

	BOOST_TEST(!scn::play_animation(*reg, model, "run"));
	BOOST_TEST(unchanged());
	BOOST_TEST(!scn::play_animation(*reg, model, "unfiled")); // a clip that has no .anim.desc
	BOOST_TEST(unchanged());
	for (const float speed : { -1.0f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity() }) {
		BOOST_TEST(!scn::play_animation(*reg, model, "idle", true, speed));
		BOOST_TEST(unchanged());
	}
}

BOOST_AUTO_TEST_CASE(OnlyTheEntityThatHoldsTheClipsPlays)
{
	// a node under the model: no walk up to the root
	const entt::entity node = reg->create();
	reg->emplace<scn::parent_component>(node, model);
	BOOST_TEST(!scn::play_animation(*reg, node, "walk"));
	BOOST_TEST(!reg->all_of<scn::timeline_player>(node));
	BOOST_TEST(!scn::play_animation(*reg, entt::null, "walk"));
}

BOOST_AUTO_TEST_SUITE_END()

// The end of a clip without loop on the world bus (#563): scn::animation_finished.
namespace {

// The layout is part of the module API (#563): a field added, removed or retyped shows here.
struct animation_finished_layout
{
	entt::entity entity;
	std::string clip;
};
static_assert(std::is_aggregate_v<scn::animation_finished>);
static_assert(sizeof(scn::animation_finished) == sizeof(animation_finished_layout));
static_assert(alignof(scn::animation_finished) == alignof(animation_finished_layout));
static_assert(std::is_same_v<decltype(scn::animation_finished::entity), entt::entity>);
static_assert(std::is_same_v<decltype(scn::animation_finished::clip), std::string>);

struct heard_finish
{
	entt::entity entity = entt::null;
	std::string clip;
	bool alive = false;
};

std::vector<heard_finish> g_heard;

// After the delivery point: it gets the clip's end the frame it happens.
void hear_finished(const ecs::event_reader<scn::animation_finished>& in, entt::registry& reg)
{
	for (const auto& e : in.events()) g_heard.push_back({ e.payload.entity, e.payload.clip, reg.valid(e.payload.entity) });
}

// Destroys a model whose clip just stopped, in the frame it stops, before the delivery.
void destroy_stopped(entt::registry& reg, entt::view<entt::get_t<scn::timeline_player>> models)
{
	std::vector<entt::entity> stopped;
	for (auto [model, player] : models.each()) {
		if (!player.playing && player.clip.is_valid()) stopped.push_back(model);
	}
	for (const entt::entity model : stopped) reg.destroy(model);
}

struct finish_fixture : test_util::scene_env
{
	finish_fixture() : events(make_events()), set("play", nullptr, nullptr, {}, events)
	{
		g_heard.clear();
		scn::register_engine_components(catalog);
		scn::init_timeline_system(sf);
		sf.register_system<&hear_finished>("test::hear_finished", { .phase = ecs::phase::post_update });
		sf.register_system<&destroy_stopped>("test::destroy_stopped",
			{ .phase = ecs::phase::update, .after = { "scn::timeline_trs" } });
	}

	static std::shared_ptr<ecs::bus_registry> make_events()
	{
		auto out = std::make_shared<ecs::bus_registry>();
		out->add<scn::animation_finished>({}, &scn::animation_finished_json);
		return out;
	}

	entt::entity add_model(std::vector<std::string> systems)
	{
		auto& world = set.create_context("w", 0);
		set.add_systems(world, systems, sf);
		reg = &world.state();
		const entt::entity model = reg->create();
		scn::attach_timeline_services(*reg, { &catalog, rs.get(), descs.get(), nullptr });
		reg->emplace<scn::animation_collection_component>(model,
			scn::animation_collection_component{ { clip("walk", 0.5f), clip("jump", 0.5f) } });
		return model;
	}

	void frame(float seconds) { set.update(std::chrono::duration<float>(seconds)); }

	std::shared_ptr<ecs::bus_registry> events;
	scn::component_catalog catalog;
	ecs::system_factory sf;
	scn::context_set set;
	entt::registry* reg = nullptr;
};

const std::vector<std::string> k_hearing{ "scn::timeline", "scn::timeline_trs", "test::hear_finished" };

}

BOOST_FIXTURE_TEST_SUITE(ScnAnimationFinishedTests, finish_fixture)

BOOST_AUTO_TEST_CASE(AClipWithoutLoopTellsItsEndOnceTheFrameItEnds)
{
	const entt::entity model = add_model(k_hearing);
	BOOST_REQUIRE(scn::play_animation(*reg, model, "jump", false)); // 0.5 s
	frame(0.2f);
	frame(0.2f);
	BOOST_TEST(g_heard.empty());

	frame(0.2f);
	BOOST_REQUIRE(g_heard.size() == 1u);
	BOOST_TEST((g_heard[0].entity == model));
	BOOST_TEST(g_heard[0].clip == "jump");
	BOOST_TEST(g_heard[0].alive);
	BOOST_TEST(!reg->get<scn::timeline_player>(model).playing);

	frame(0.2f);
	frame(0.2f);
	BOOST_TEST(g_heard.size() == 1u);
}

BOOST_AUTO_TEST_CASE(TheSameClipPlayedAgainAfterItsEndTellsItsEndAgain)
{
	const entt::entity model = add_model(k_hearing);
	BOOST_REQUIRE(scn::play_animation(*reg, model, "jump", false));
	for (int i = 0; i < 3; ++i) frame(0.2f);
	BOOST_REQUIRE(g_heard.size() == 1u);

	BOOST_REQUIRE(scn::play_animation(*reg, model, "jump", false));
	frame(0.2f);
	frame(0.2f);
	BOOST_TEST(g_heard.size() == 1u);
	frame(0.2f);
	BOOST_REQUIRE(g_heard.size() == 2u);
	BOOST_TEST(g_heard[1].clip == "jump");
	BOOST_TEST((g_heard[1].entity == model));
}

// #605: world.events shows the end of a clip with the model and the clip's name.
BOOST_AUTO_TEST_CASE(TheBusJournalShowsTheModelAndTheClipThatEnded)
{
	const entt::entity model = add_model(k_hearing);
	auto* bus = reg->ctx().find<ecs::world_bus>();
	BOOST_REQUIRE((bus != nullptr));
	bus->enable_journal(8);
	BOOST_REQUIRE(scn::play_animation(*reg, model, "jump", false));
	for (int i = 0; i < 3; ++i) frame(0.2f);

	BOOST_REQUIRE((bus->journal() != nullptr));
	const auto& entries = bus->journal()->entries();
	BOOST_REQUIRE(entries.size() == 1u);
	BOOST_TEST(entries[0].payload == std::format(R"json({{"entity":{},"clip":"jump"}})json", entt::to_integral(model)));
	BOOST_TEST(entries[0].type.find("animation_finished") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(TheJournalPayloadEscapesTheClipAndWritesNoEntityAsNull)
{
	// Outside the macro: toolset 14.44 mis-stringizes an escaped quote and a raw string in one BOOST_TEST argument (#219).
	const std::string clip = "say \"hi\"";
	const std::string expected = R"json({"entity":null,"clip":"say \"hi\""})json";
	BOOST_TEST(scn::animation_finished_json({ entt::null, clip }) == expected);
}

BOOST_AUTO_TEST_CASE(ALoopGoingRoundTellsNothing)
{
	const entt::entity model = add_model(k_hearing);
	BOOST_REQUIRE(scn::play_animation(*reg, model, "walk")); // 0.5 s, loop
	for (int i = 0; i < 6; ++i) frame(0.2f);
	BOOST_TEST(g_heard.empty());
	BOOST_TEST(reg->get<scn::timeline_player>(model).playing);
}

BOOST_AUTO_TEST_CASE(AClipReplacedOrStoppedBeforeItsEndTellsNothing)
{
	const entt::entity model = add_model(k_hearing);
	BOOST_REQUIRE(scn::play_animation(*reg, model, "jump", false));
	frame(0.2f);
	BOOST_REQUIRE(scn::play_animation(*reg, model, "walk"));
	for (int i = 0; i < 4; ++i) frame(0.2f);
	BOOST_TEST(g_heard.empty());

	BOOST_REQUIRE(scn::play_animation(*reg, model, "jump", false));
	frame(0.2f);
	reg->get<scn::timeline_player>(model).playing = false;
	for (int i = 0; i < 4; ++i) frame(0.2f);
	BOOST_TEST(g_heard.empty());

	BOOST_REQUIRE(scn::play_animation(*reg, model, "jump", false, 0.0f));
	for (int i = 0; i < 4; ++i) frame(0.2f);
	BOOST_TEST(g_heard.empty());
}

BOOST_AUTO_TEST_CASE(AModelDestroyedInTheFrameItsClipEnds_IsHeardAsGone)
{
	const entt::entity model = add_model({ "scn::timeline", "scn::timeline_trs", "test::destroy_stopped", "test::hear_finished" });
	BOOST_REQUIRE(scn::play_animation(*reg, model, "jump", false));
	for (int i = 0; i < 3; ++i) frame(0.2f);

	BOOST_REQUIRE(g_heard.size() == 1u);
	BOOST_TEST(g_heard[0].clip == "jump");
	BOOST_TEST(!g_heard[0].alive);
	BOOST_TEST(!reg->valid(model));
}

// In Edit a model stands until the editor previews it: nothing ends there, and Play starts the clip from its beginning.
BOOST_AUTO_TEST_CASE(InEditTheClipDoesNotPlay)
{
	const entt::entity model = add_model(k_hearing);
	set.set_mode(ecs::run_mode::edit);
	BOOST_REQUIRE(scn::play_animation(*reg, model, "jump", false));
	for (int i = 0; i < 4; ++i) frame(0.2f);
	BOOST_TEST(reg->get<scn::timeline_player>(model).playing);
	BOOST_TEST(reg->get<scn::timeline_player>(model).time == 0.0);

	set.set_mode(ecs::run_mode::play);
	frame(0.2f);
	frame(0.2f);
	BOOST_TEST(g_heard.empty());
	frame(0.2f);
	BOOST_TEST(g_heard.size() == 1u);
}

// The event has the name of the clip in the collection: a timeline that is none of its clips ends without it.
BOOST_AUTO_TEST_CASE(ATimelineThatIsNoClipOfTheModel_TellsNothing)
{
	const entt::entity model = add_model(k_hearing);
	const scn::animation_clip_ref foreign = clip("foreign", 0.1f);
	BOOST_REQUIRE(scn::play_timeline(*reg, model, foreign.timeline.get_tag()));
	reg->get<scn::timeline_player>(model).wrap = scn::timeline_player_wrap::once;
	frame(0.2f);
	BOOST_TEST(!reg->get<scn::timeline_player>(model).playing);
	BOOST_TEST(g_heard.empty());
}

BOOST_AUTO_TEST_SUITE_END()
SNK_DEPRECATED_USE_END
