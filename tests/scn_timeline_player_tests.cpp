#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include <snk/common/logger/engine_log_sinks.h>
#include <snk/desc/desc_describe_ops.h>
#include <snk/ecs/ecs_event.hpp>
#include <snk/ecs/ecs_system.h>
#include <snk/ecs/ecs_system_plan.hpp>
#include <snk/render/rnd_render_service_init.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/scn_time.h>
#include <snk/scene/scn_animated_trs.h>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_material_params_override.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_timeline_binding.h>
#include <snk/scene/scn_timeline_desc.h>
#include <snk/scene/scn_timeline_fields.h>
#include <snk/scene/scn_timeline_player.h>
#include <snk/scene/scn_animation.h>
#include <snk/common/deprecated_use.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/level/scn_world_snapshot.h>
#include <snk/scene/scn_tween.h>
#include <boost/json.hpp>
#include <entt/entt.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The player of a timeline (#1472 PR 3a, EPIC-83 section 9): time and wrap, the events and when they fire, Edit and its
// preview, copies, the order of the players, the problems a player reports and the order of its systems.

namespace player_test
{
	struct gauge
	{
		float value = 0.0f;
	};
	BOOST_DESCRIBE_STRUCT(gauge, (), (value))

	struct late_gauge
	{
		float value = 0.0f;
	};
	BOOST_DESCRIBE_STRUCT(late_gauge, (), (value))

	struct flag
	{
		bool on = false;
		float level = 0.0f;
	};
	BOOST_DESCRIBE_STRUCT(flag, (), (on, level))
}

namespace
{
	namespace json = boost::json;
	using player_test::gauge;

	scn::timeline_desc markers(float duration, scn::timeline_wrap wrap, std::vector<float> times)
	{
		scn::timeline_desc timeline;
		timeline.duration = duration;
		timeline.wrap = wrap;
		for (const float time : times) {
			scn::timeline_marker marker;
			marker.time = time;
			marker.name = std::to_string(time);
			timeline.events.push_back(marker);
		}
		return timeline;
	}

	std::vector<std::size_t> fired(const scn::timeline_crossings& crossings)
	{
		std::vector<std::size_t> out;
		for (const auto& crossing : crossings.crossed) {
			out.push_back(crossing.marker);
		}
		return out;
	}

	constexpr std::string_view k_gauge_clip = R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "WRAP",
		"tracks": [ { "target": [], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0, 1.0], "values": [0.0, 10.0] } ],
		"events": [ { "time": 0.0, "name": "start" }, { "time": 0.5, "name": "half", "data": { "loud": true } }, { "time": 1.0, "name": "end" } ] })";

	std::string clip_text(std::string_view wrap)
	{
		std::string text{ k_gauge_clip };
		text.replace(text.find("WRAP"), 4, wrap);
		return text;
	}

	struct player_fixture : test_util::scene_env
	{
		player_fixture()
		{
			scn::register_engine_components(catalog);
			catalog.add<gauge>("ptest.gauge", desc::bind_described<gauge>("ptest.gauge", 1, desc::schema_kind::component));
			once = put("once.anim.desc", clip_text("once"));
			loop = put("loop.anim.desc", clip_text("loop"));
			ping_pong = put("ping_pong.anim.desc", clip_text("ping_pong"));
			// The cache lets go of a block nobody holds: the clips stay loaded for the whole test.
			held = { require_loaded<scn::timeline_desc>(once), require_loaded<scn::timeline_desc>(loop),
				require_loaded<scn::timeline_desc>(ping_pong) };
			prepare(reg);
		}

		void prepare(entt::registry& world)
		{
			scn::node_index::get(world);
			scn::attach_timeline_services(world, { &catalog, rs.get(), descs.get(), &problems });
		}

		entt::entity node(entt::registry& world, std::vector<std::uint64_t> path)
		{
			const entt::entity entity = world.create();
			world.emplace<scn::node_id_component>(entity, scn::node_id_component{ std::move(path) });
			world.emplace<gauge>(entity);
			return entity;
		}

		scn::timeline_frame_output step(float dt, bool editing = false, float unscaled_dt = -1.0f)
		{
			return step(reg, dt, editing, unscaled_dt);
		}

		scn::timeline_frame_output step(entt::registry& world, float dt, bool editing = false, float unscaled_dt = -1.0f)
		{
			scn::timeline_frame frame;
			frame.dt = dt;
			frame.unscaled_dt = unscaled_dt < 0.0f ? dt : unscaled_dt;
			frame.editing = editing;
			scn::timeline_frame_output out;
			scn::update_timeline_players(world, frame, out);
			return out;
		}

		// A frame of the world's Pause: delta_time is 0, an unscaled player moves.
		scn::timeline_frame_output paused_step(float unscaled_dt)
		{
			scn::timeline_frame frame;
			frame.unscaled_dt = unscaled_dt;
			frame.paused = true;
			scn::timeline_frame_output out;
			scn::update_timeline_players(reg, frame, out);
			return out;
		}

		std::uint64_t problems = 0;
		scn::component_catalog catalog;
		entt::registry reg;
		res::tag once;
		res::tag loop;
		res::tag ping_pong;
		std::vector<res::res_handle<scn::timeline_desc>> held;
	};

	bool same_matrix(const glm::mat4& a, const glm::mat4& b)
	{
		for (glm::length_t column = 0; column < 4; ++column) {
			for (glm::length_t row = 0; row < 4; ++row) {
				if (std::fabs(a[column][row] - b[column][row]) > 1e-4f) {
					return false;
				}
			}
		}
		return true;
	}

	std::vector<std::string> names_of(const scn::timeline_frame_output& out)
	{
		std::vector<std::string> names;
		for (const auto& event : out.events) {
			names.push_back(event.name);
		}
		return names;
	}
}

BOOST_AUTO_TEST_SUITE(ScnTimelineMarkers)

BOOST_AUTO_TEST_CASE(AMarkerFires_WhenTheTimeCrossesItForward_TheStartOnlyOnTheFirstStep)
{
	const scn::timeline_desc timeline = markers(1.0f, scn::timeline_wrap::once, { 0.0f, 0.5f, 1.0f });
	BOOST_TEST((fired(scn::crossed_markers(timeline, 0.0, 0.25, true)) == std::vector<std::size_t>{ 0 }));
	BOOST_TEST(fired(scn::crossed_markers(timeline, 0.0, 0.25, false)).empty());
	BOOST_TEST((fired(scn::crossed_markers(timeline, 0.25, 0.5, false)) == std::vector<std::size_t>{ 1 }));
	BOOST_TEST(fired(scn::crossed_markers(timeline, 0.5, 0.75, false)).empty());
	// Once clamps: the end fires once and nothing past it.
	BOOST_TEST((fired(scn::crossed_markers(timeline, 0.75, 3.0, false)) == std::vector<std::size_t>{ 2 }));
}

BOOST_AUTO_TEST_CASE(AtTheJointOfALoop_TheEndAndTheStartFireOnceEach_InOrder)
{
	const scn::timeline_desc timeline = markers(1.0f, scn::timeline_wrap::loop, { 0.0f, 1.0f });
	const scn::timeline_crossings crossings = scn::crossed_markers(timeline, 0.75, 1.25, false);
	BOOST_TEST((fired(crossings) == std::vector<std::size_t>{ 1, 0 }));
	BOOST_TEST(crossings.crossed[0].pass == 0);
	BOOST_TEST(crossings.crossed[1].pass == 1);
	// The next step goes on from the joint: nothing fires twice.
	BOOST_TEST(fired(scn::crossed_markers(timeline, 1.0, 1.25, false)).empty());
}

BOOST_AUTO_TEST_CASE(AtTheTurnOfAPingPong_TheMarkerThereFiresOnce)
{
	const scn::timeline_desc timeline = markers(1.0f, scn::timeline_wrap::ping_pong, { 0.25f, 1.0f });
	// Forward over 0.25 and the end, back over 0.25 (at 1.75 of time played).
	BOOST_TEST((fired(scn::crossed_markers(timeline, 0.0, 2.0, false)) == std::vector<std::size_t>{ 0, 1, 0 }));
}

BOOST_AUTO_TEST_CASE(Backwards_TheMarkersFireInTheOtherOrder)
{
	const scn::timeline_desc timeline = markers(1.0f, scn::timeline_wrap::once, { 0.0f, 0.5f, 1.0f });
	BOOST_TEST((fired(scn::crossed_markers(timeline, 1.0, 0.0, true)) == std::vector<std::size_t>{ 2, 1, 0 }));
	BOOST_TEST((fired(scn::crossed_markers(timeline, 0.75, 0.25, false)) == std::vector<std::size_t>{ 1 }));
}

BOOST_AUTO_TEST_CASE(ALongStep_GivesAtMostFourPasses_AndCountsTheRest)
{
	const scn::timeline_desc timeline = markers(1.0f, scn::timeline_wrap::loop, { 0.5f });
	const scn::timeline_crossings crossings = scn::crossed_markers(timeline, 0.0, 6.75, false);
	BOOST_TEST(crossings.crossed.size() == scn::k_timeline_max_passes);
	BOOST_TEST(crossings.skipped_passes == 3u);
	BOOST_TEST(crossings.crossed.back().pass == 3);
}

BOOST_AUTO_TEST_CASE(AtTheTurnOfAPingPong_TwoMarkersAtTheEndAndTwoAtTheStart_FireOnceEach)
{
	const scn::timeline_desc timeline = markers(1.0f, scn::timeline_wrap::ping_pong, { 1.0f, 1.0f, 0.0f, 0.0f });
	// Forward to the end (0 is the start, not crossed), back to 0, forward again a little.
	BOOST_TEST((fired(scn::crossed_markers(timeline, 0.0, 2.25, false)) == std::vector<std::size_t>{ 0, 1, 2, 3 }));
}

BOOST_AUTO_TEST_CASE(TheCap_CountsWholeRuns_ALoopOfThreeAndABitDropsNothing)
{
	const scn::timeline_desc timeline = markers(1.0f, scn::timeline_wrap::loop, { 0.5f });
	const scn::timeline_crossings crossings = scn::crossed_markers(timeline, 0.9, 4.1, false);
	BOOST_TEST(crossings.skipped_passes == 0u);
	BOOST_TEST(crossings.crossed.size() == 3u);
}

BOOST_AUTO_TEST_CASE(BeginFrame_WritesTheUnscaledTime_AndTheRunMode)
{
	scn::context_set set("play", nullptr);
	scn::world_context& world = set.create_context("w", 0, scn::context_kind::play);
	const auto& ctx = std::as_const(world.state()).ctx();
	set.set_mode(ecs::run_mode::play);
	set.set_time_scale(2.0f);
	world.begin_frame(std::chrono::duration<float>(0.1f));
	BOOST_TEST(ctx.get<scn::delta_time>().dt == 0.2f);
	BOOST_TEST(ctx.get<scn::unscaled_delta_time>().dt == 0.1f);
	BOOST_TEST((ctx.get<scn::world_run_mode>().mode == ecs::run_mode::play));

	world.set_mode(ecs::run_mode::pause);
	world.begin_frame(std::chrono::duration<float>(0.1f));
	BOOST_TEST(ctx.get<scn::delta_time>().dt == 0.0f);
	BOOST_TEST(ctx.get<scn::unscaled_delta_time>().dt == 0.1f);
	BOOST_TEST((ctx.get<scn::world_run_mode>().mode == ecs::run_mode::pause));

	world.set_mode(ecs::run_mode::edit);
	world.begin_frame(std::chrono::duration<float>(0.1f));
	BOOST_TEST((ctx.get<scn::world_run_mode>().mode == ecs::run_mode::edit));
	BOOST_TEST(ctx.get<scn::unscaled_delta_time>().dt == 0.1f);

	world.set_mode(ecs::run_mode::step);
	world.begin_frame(std::chrono::duration<float>(0.1f));
	BOOST_TEST((ctx.get<scn::world_run_mode>().mode == ecs::run_mode::step));
	BOOST_TEST(ctx.get<scn::unscaled_delta_time>().dt == ctx.get<scn::delta_time>().dt);
	BOOST_TEST(ctx.get<scn::delta_time>().dt > 0.0f);
}

BOOST_AUTO_TEST_CASE(TheLocalTime_ClampsLoopsAndGoesBack)
{
	BOOST_TEST(scn::timeline_local_time(scn::timeline_wrap::once, 2.0f, 2.5) == 2.0);
	BOOST_TEST(scn::timeline_local_time(scn::timeline_wrap::once, 2.0f, -1.0) == 0.0);
	BOOST_TEST(scn::timeline_local_time(scn::timeline_wrap::loop, 2.0f, 5.0) == 1.0);
	BOOST_TEST(scn::timeline_local_time(scn::timeline_wrap::loop, 2.0f, -0.5) == 1.5);
	BOOST_TEST(scn::timeline_local_time(scn::timeline_wrap::ping_pong, 2.0f, 2.5) == 1.5);
	BOOST_TEST(scn::timeline_local_time(scn::timeline_wrap::ping_pong, 2.0f, 4.5) == 0.5);
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_FIXTURE_TEST_SUITE(ScnTimelinePlayerTests, player_fixture)

BOOST_AUTO_TEST_CASE(AClipOnce_PlaysToItsEnd_SendsFinished_AndStops)
{
	const entt::entity card = node(reg, { 1 });
	BOOST_REQUIRE(scn::play_timeline(reg, card, once));

	const auto first = step(0.25f);
	BOOST_TEST((names_of(first) == std::vector<std::string>{ "start" }));
	BOOST_TEST(reg.get<gauge>(card).value == 2.5f);

	const auto second = step(0.5f);
	BOOST_TEST((names_of(second) == std::vector<std::string>{ "half" }));
	BOOST_TEST(second.events[0].data.as_object().at("loud").as_bool());

	const auto last = step(0.5f);
	BOOST_TEST((names_of(last) == std::vector<std::string>{ "end" }));
	BOOST_REQUIRE(last.finished.size() == 1u);
	BOOST_TEST((last.finished[0].entity == card));
	BOOST_TEST(reg.get<gauge>(card).value == 10.0f);
	const auto& player = reg.get<scn::timeline_player>(card);
	BOOST_TEST(!player.playing);
	BOOST_TEST(player.time == 1.0);
	BOOST_TEST(step(0.5f).events.empty());
}

BOOST_AUTO_TEST_CASE(ALoop_CarriesTheRest_AndTheSameHistoryOfTimeGivesTheSameValue)
{
	const entt::entity card = node(reg, { 1 });
	BOOST_REQUIRE(scn::play_timeline(reg, card, loop));
	step(0.75f);
	step(0.5f);
	BOOST_TEST(reg.get<scn::timeline_player>(card).time == 1.25);
	BOOST_TEST(reg.get<gauge>(card).value == 2.5f);

	// 0.375 s as three steps or as one: the sample depends on the time played, not on the steps.
	entt::registry other;
	prepare(other);
	const entt::entity copy = node(other, { 1 });
	BOOST_REQUIRE(scn::play_timeline(other, copy, loop));
	for (int i = 0; i < 3; ++i) {
		step(other, 0.125f);
	}
	entt::registry whole;
	prepare(whole);
	const entt::entity single = node(whole, { 1 });
	BOOST_REQUIRE(scn::play_timeline(whole, single, loop));
	step(whole, 0.375f);
	BOOST_TEST(other.get<gauge>(copy).value == whole.get<gauge>(single).value);
	BOOST_TEST(whole.get<gauge>(single).value == 3.75f);
}

BOOST_AUTO_TEST_CASE(ThePlayersOwnWrap_WinsOverTheClips_InTimeEventsAndEnd)
{
	const entt::entity looped = node(reg, { 1 });
	const entt::entity ended = node(reg, { 2 });
	const entt::entity turned = node(reg, { 3 });
	BOOST_REQUIRE(scn::play_timeline(reg, looped, once));
	BOOST_REQUIRE(scn::play_timeline(reg, ended, loop));
	BOOST_REQUIRE(scn::play_timeline(reg, turned, once));
	reg.get<scn::timeline_player>(looped).wrap = scn::timeline_player_wrap::loop;
	reg.get<scn::timeline_player>(ended).wrap = scn::timeline_player_wrap::once;
	reg.get<scn::timeline_player>(turned).wrap = scn::timeline_player_wrap::ping_pong;
	step(0.75f);
	const auto out = step(0.75f);

	BOOST_TEST(reg.get<gauge>(looped).value == 5.0f);
	BOOST_TEST(reg.get<scn::timeline_player>(looped).playing);
	BOOST_TEST(reg.get<gauge>(ended).value == 10.0f);
	BOOST_TEST(!reg.get<scn::timeline_player>(ended).playing);
	BOOST_TEST(reg.get<gauge>(turned).value == 5.0f);
	BOOST_REQUIRE(out.finished.size() == 1u);
	BOOST_TEST((out.finished[0].entity == ended));
	const auto names_from = [&out](entt::entity player) {
		std::vector<std::string> names;
		for (const auto& event : out.events) {
			if (event.entity == player) names.push_back(event.name);
		}
		return names;
	};
	BOOST_TEST((names_from(looped) == std::vector<std::string>{ "end", "start", "half" }));
	BOOST_TEST((names_from(ended) == std::vector<std::string>{ "end" }));
	BOOST_TEST((names_from(turned) == std::vector<std::string>{ "end", "half" }));
}

BOOST_AUTO_TEST_CASE(ALoopPastItsLengthThatBecomesOnce_GoesBackFromTheEnd_AtOnce)
{
	const entt::entity back = node(reg, { 1 });
	const entt::entity ahead = node(reg, { 2 });
	for (const entt::entity card : { back, ahead }) {
		BOOST_REQUIRE(scn::play_timeline(reg, card, loop));
		BOOST_REQUIRE(scn::seek_timeline(reg, card, 2.5));
		reg.get<scn::timeline_player>(card).wrap = scn::timeline_player_wrap::once;
	}
	BOOST_REQUIRE(scn::set_timeline_speed(reg, back, -1.0f));

	const auto out = step(0.5f);
	BOOST_TEST(reg.get<scn::timeline_player>(back).time == 0.5);
	BOOST_TEST(reg.get<gauge>(back).value == 5.0f);
	BOOST_TEST((names_of(out) == std::vector<std::string>{ "half" }));
	BOOST_TEST(reg.get<scn::timeline_player>(ahead).time == 1.0);
	BOOST_REQUIRE(out.finished.size() == 1u);
	BOOST_TEST((out.finished[0].entity == ahead));
}

BOOST_AUTO_TEST_CASE(ThePlayersOwnWrap_StaysInACopy_AndForTheNextClip)
{
	const entt::entity card = node(reg, { 1 });
	BOOST_REQUIRE(scn::play_timeline(reg, card, loop));
	reg.get<scn::timeline_player>(card).wrap = scn::timeline_player_wrap::once;
	const scn::timeline_player copy = reg.get<scn::timeline_player>(card);
	BOOST_TEST((copy.wrap == scn::timeline_player_wrap::once));
	scn::timeline_player assigned;
	assigned = copy;
	BOOST_TEST((assigned.wrap == scn::timeline_player_wrap::once));

	BOOST_REQUIRE(scn::play_timeline(reg, card, ping_pong));
	step(0.75f);
	step(0.5f);
	BOOST_TEST(reg.get<gauge>(card).value == 10.0f);
	BOOST_TEST(!reg.get<scn::timeline_player>(card).playing);
}

BOOST_AUTO_TEST_CASE(SeekSendsNoEvent_AndANegativeSpeedPlaysOnceFromTheEnd)
{
	const entt::entity card = node(reg, { 1 });
	BOOST_REQUIRE(scn::play_timeline(reg, card, once));
	step(0.125f);
	BOOST_REQUIRE(scn::seek_timeline(reg, card, 0.75));
	BOOST_TEST(step(0.125f).events.empty());

	const entt::entity back = node(reg, { 2 });
	BOOST_REQUIRE(scn::play_timeline(reg, back, once, -1.0f));
	const auto out = step(0.25f);
	// The other player goes over its end in the same step.
	std::vector<std::string> of_back;
	for (const auto& event : out.events) {
		if (event.entity == back) of_back.push_back(event.name);
	}
	BOOST_TEST((of_back == std::vector<std::string>{ "end" }));
	BOOST_TEST(reg.get<scn::timeline_player>(back).time == 0.75);
	BOOST_TEST(reg.get<gauge>(back).value == 7.5f);
}

BOOST_AUTO_TEST_CASE(AnUnscaledPlayer_MovesInAPause_APlainOneStands)
{
	const entt::entity ui = node(reg, { 1 });
	const entt::entity game = node(reg, { 2 });
	BOOST_REQUIRE(scn::play_timeline(reg, ui, loop));
	BOOST_REQUIRE(scn::play_timeline(reg, game, loop));
	reg.get<scn::timeline_player>(ui).unscaled = true;
	step(0.0f, false, 0.25f);
	BOOST_TEST(reg.get<gauge>(ui).value == 2.5f);
	BOOST_TEST(reg.get<gauge>(game).value == 0.0f);
	BOOST_TEST(reg.get<scn::timeline_player>(game).time == 0.0);
}

BOOST_AUTO_TEST_CASE(InEdit_OnlyAPreviewMoves_SendsNoEvent_AndItsStopTakesAnimatedTrsOff)
{
	put("trs.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0,
		"tracks": [ { "target": [], "component": "transform", "path": "/position", "type": "vec3", "times": [0.0, 1.0],
			"values": [0, 0, 0, 4, 0, 0] } ],
		"events": [ { "time": 0.0, "name": "start" } ] })");
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("trs.anim.desc")));
	const entt::entity plain = node(reg, { 1 });
	const entt::entity previewed = node(reg, { 2 });
	reg.emplace<scn::local_transform>(plain);
	reg.emplace<scn::local_transform>(previewed);
	BOOST_REQUIRE(scn::play_timeline(reg, plain, tag_of("trs.anim.desc")));
	BOOST_REQUIRE(scn::play_timeline(reg, previewed, tag_of("trs.anim.desc")));
	reg.get<scn::timeline_player>(previewed).preview = true;

	const auto out = step(0.25f, true);
	BOOST_TEST(out.events.empty());
	BOOST_TEST(!reg.all_of<scn::animated_trs>(plain));
	BOOST_TEST(reg.get<scn::timeline_player>(plain).time == 0.0);
	BOOST_TEST((reg.get<scn::local_transform>(plain).local == glm::mat4{ 1.0f }));
	BOOST_TEST(reg.all_of<scn::animated_trs>(previewed));
	BOOST_TEST(reg.get<scn::animated_trs>(previewed).position.x == 1.0f);

	reg.get<scn::timeline_player>(previewed).preview = false;
	step(0.25f, true);
	BOOST_TEST(!reg.all_of<scn::animated_trs>(previewed));
}

BOOST_AUTO_TEST_CASE(ACopyOfAPlayer_InAnotherRegistry_WritesOnlyItsOwnEntities)
{
	const entt::entity card = node(reg, { 1 });
	BOOST_REQUIRE(scn::play_timeline(reg, card, loop));
	step(0.25f);
	BOOST_TEST(reg.get<gauge>(card).value == 2.5f);

	entt::registry played;
	prepare(played);
	const entt::entity twin = node(played, { 1 });
	played.emplace<scn::timeline_player>(twin, reg.get<scn::timeline_player>(card));
	BOOST_TEST(!played.get<scn::timeline_player>(twin).runtime);
	step(played, 0.5f);
	BOOST_TEST(played.get<gauge>(twin).value == 7.5f);
	BOOST_TEST(reg.get<gauge>(card).value == 2.5f);
}

BOOST_AUTO_TEST_CASE(TwoPlayersOnOneField_TheLaterNodePathWins_WhateverTheOrderTheyWereMade)
{
	put("parent.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0,
		"tracks": [ { "target": ["0000000000000002"], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0, 1.0], "values": [100.0, 100.0] } ] })");
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("parent.anim.desc")));
	// The child's player is made first: its pool slot comes first.
	const entt::entity child = node(reg, { 1, 2 });
	BOOST_REQUIRE(scn::play_timeline(reg, child, loop));
	const entt::entity parent = node(reg, { 1 });
	BOOST_REQUIRE(scn::play_timeline(reg, parent, tag_of("parent.anim.desc")));
	step(0.25f);
	// [1] plays before [1, 2]: the child's own player writes last.
	BOOST_TEST(reg.get<gauge>(child).value == 2.5f);
}

BOOST_AUTO_TEST_CASE(AMaterialTrackInAWorldOfAModulesCompiler_IsAProblemOnItsFirstFrame)
{
	// #1473: the world points at the render system's state from its creation, so the first bind already sees it.
	rnd::material_params_state compiler;
	compiler.phong = false;
	reg.ctx().insert_or_assign(scn::material_params_layout{ &compiler });
	put("glow.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0,
		"tracks": [ { "target": [], "component": "material", "path": "/uniforms/emissive", "type": "color", "times": [0.0], "values": [1.0, 1.0, 1.0, 1.0] } ] })");
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("glow.anim.desc")));
	const entt::entity card = node(reg, { 1 });
	reg.emplace<scn::material_desc_component>(card);
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("glow.anim.desc")));

	step(0.01f);
	const auto problems = scn::timeline_player_problems(reg);
	BOOST_REQUIRE_EQUAL(problems.size(), 1u);
	BOOST_TEST(problems[0].pointer == "/tracks/0/component");
	BOOST_TEST(!problems[0].warning);
	BOOST_TEST(!reg.all_of<scn::material_params_override>(card));
}

BOOST_AUTO_TEST_CASE(AClipThatDoesNotLoad_AndATrackSwitchedOff_AreTheProblemsOfThePlayer)
{
	put("bad_track.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0,
		"tracks": [ { "target": [], "component": "ptest.nothing", "path": "/value", "type": "float", "times": [0.0], "values": [1.0] } ] })");
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("bad_track.anim.desc")));
	const entt::entity missing = node(reg, { 1 });
	const entt::entity broken = node(reg, { 2 });
	BOOST_REQUIRE(scn::play_timeline(reg, missing, tag_of("no_such.anim.desc")));
	BOOST_REQUIRE(scn::play_timeline(reg, broken, tag_of("bad_track.anim.desc")));

	const std::uint64_t before = problems;
	for (int i = 0; i < 50 && scn::timeline_player_problems(reg).size() < 2; ++i) {
		step(0.01f);
		pump();
	}
	BOOST_TEST(problems != before);
	const auto found = scn::timeline_player_problems(reg);
	BOOST_REQUIRE(found.size() == 2u);
	bool load_reported = false;
	bool track_reported = false;
	for (const auto& problem : found) {
		load_reported = load_reported || (problem.entity == missing && problem.pointer.empty() && !problem.reason.empty());
		track_reported = track_reported || (problem.entity == broken && problem.pointer.rfind("/tracks/0", 0) == 0);
	}
	BOOST_TEST(load_reported);
	BOOST_TEST(track_reported);

	const std::uint64_t reported = problems;
	reg.destroy(missing);
	reg.destroy(broken);
	BOOST_TEST(problems != reported);
	BOOST_TEST(scn::timeline_player_problems(reg).empty());
}

BOOST_AUTO_TEST_CASE(TwoPlayersOnOneNode_OneDestroyed_TheOtherKeepsItsAnimatedTrs)
{
	put("trs_child.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": ["0000000000000002"], "component": "transform", "path": "/position", "type": "vec3", "times": [0.0, 1.0],
			"values": [0, 0, 0, 4, 0, 0] } ] })");
	put("trs_own.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": [], "component": "transform", "path": "/scale", "type": "vec3", "times": [0.0, 1.0],
			"values": [1, 1, 1, 3, 3, 3] } ] })");
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("trs_child.anim.desc")));
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("trs_own.anim.desc")));
	const entt::entity parent = node(reg, { 1 });
	const entt::entity card = node(reg, { 1, 2 });
	reg.emplace<scn::local_transform>(card);
	BOOST_REQUIRE(scn::play_timeline(reg, parent, tag_of("trs_child.anim.desc")));
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("trs_own.anim.desc")));
	step(0.25f);
	BOOST_REQUIRE(reg.all_of<scn::animated_trs>(card));

	reg.destroy(parent);
	BOOST_TEST(reg.all_of<scn::animated_trs>(card));
	step(0.25f);
	BOOST_REQUIRE(reg.all_of<scn::animated_trs>(card));
	BOOST_TEST(reg.get<scn::animated_trs>(card).scale.x == 2.0f);

	reg.remove<scn::timeline_player>(card);
	BOOST_TEST(!reg.all_of<scn::animated_trs>(card));
}

BOOST_AUTO_TEST_CASE(AChangedClip_TakesTheOldClipsAnimatedTrsOff)
{
	put("trs_far.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0,
		"tracks": [ { "target": ["0000000000000002"], "component": "transform", "path": "/position", "type": "vec3", "times": [0.0, 1.0],
			"values": [0, 0, 0, 4, 0, 0] } ] })");
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("trs_far.anim.desc")));
	const entt::entity parent = node(reg, { 1 });
	const entt::entity card = node(reg, { 1, 2 });
	reg.emplace<scn::local_transform>(card);
	BOOST_REQUIRE(scn::play_timeline(reg, parent, tag_of("trs_far.anim.desc")));
	step(0.25f);
	BOOST_REQUIRE(reg.all_of<scn::animated_trs>(card));
	BOOST_REQUIRE(scn::play_timeline(reg, parent, loop));
	step(0.25f);
	BOOST_TEST(!reg.all_of<scn::animated_trs>(card));
}

BOOST_AUTO_TEST_CASE(InTheWorldsPause_AnUnscaledPlayerMoves_ButSendsNoEventAndNoEnd)
{
	const entt::entity card = node(reg, { 1 });
	BOOST_REQUIRE(scn::play_timeline(reg, card, once));
	reg.get<scn::timeline_player>(card).unscaled = true;
	const auto first = paused_step(0.25f);
	BOOST_TEST(first.events.empty());
	BOOST_TEST(reg.get<gauge>(card).value == 2.5f);
	const auto last = paused_step(1.0f);
	BOOST_TEST(last.events.empty());
	BOOST_TEST(last.finished.empty());
	BOOST_TEST(!reg.get<scn::timeline_player>(card).playing);
	BOOST_TEST(reg.get<gauge>(card).value == 10.0f);
}

BOOST_AUTO_TEST_CASE(ALoopPlayedBackwards_WrapsBelowZero)
{
	const entt::entity card = node(reg, { 1 });
	BOOST_REQUIRE(scn::play_timeline(reg, card, loop, -1.0f));
	step(0.25f);
	BOOST_TEST(reg.get<scn::timeline_player>(card).time == -0.25);
	BOOST_TEST(reg.get<gauge>(card).value == 7.5f);
	const auto out = step(0.5f);
	BOOST_TEST((names_of(out) == std::vector<std::string>{ "half" }));
}

BOOST_AUTO_TEST_CASE(PauseHoldsTheTime_ResumeGoesOn_AndASeekOfAStoppedPlayerShowsItsPose)
{
	const entt::entity card = node(reg, { 1 });
	BOOST_REQUIRE(scn::play_timeline(reg, card, loop));
	step(0.25f);
	BOOST_REQUIRE(scn::pause_timeline(reg, card));
	BOOST_TEST(step(0.5f).events.empty());
	BOOST_TEST(reg.get<scn::timeline_player>(card).time == 0.25);
	BOOST_REQUIRE(scn::resume_timeline(reg, card));
	const auto resumed = step(0.25f);
	BOOST_TEST((names_of(resumed) == std::vector<std::string>{ "half" }));
	BOOST_TEST(reg.get<gauge>(card).value == 5.0f);

	BOOST_REQUIRE(scn::stop_timeline(reg, card));
	BOOST_REQUIRE(scn::seek_timeline(reg, card, 0.75));
	BOOST_TEST(step(0.25f).events.empty());
	BOOST_TEST(reg.get<gauge>(card).value == 7.5f);
	BOOST_TEST(reg.get<scn::timeline_player>(card).time == 0.75);
	// Written once: the next frame leaves the field alone.
	reg.get<gauge>(card).value = 1.0f;
	step(0.25f);
	BOOST_TEST(reg.get<gauge>(card).value == 1.0f);
}

// The tracks write into the components in place: a camera drawn on request hears of it from the timeline (#1626).
BOOST_AUTO_TEST_CASE(APlayerThatWrites_AsksForARedraw_AStandingOneDoesNot)
{
	const entt::entity camera = reg.create();
	reg.emplace<scn::camera_pipeline>(camera);
	const auto asked = [&] { return std::exchange(reg.get<scn::camera_pipeline>(camera).redraw, false); };
	const entt::entity card = node(reg, { 1 });
	step(0.25f);
	BOOST_TEST(!asked());

	BOOST_REQUIRE(scn::play_timeline(reg, card, loop));
	step(0.25f);
	BOOST_TEST(asked());
	step(0.25f);
	BOOST_TEST(asked());
	BOOST_REQUIRE(scn::pause_timeline(reg, card));
	step(0.25f);
	(void)asked();
	step(0.25f);
	BOOST_TEST(!asked());

	BOOST_REQUIRE(scn::stop_timeline(reg, card));
	step(0.25f);
	(void)asked();
	reg.get<gauge>(card).value = 3.0f;
	BOOST_REQUIRE(scn::play_timeline(reg, card, loop));
	reg.get<scn::timeline_player>(card).preview = true;
	step(0.25f, true);
	BOOST_TEST(asked());
	BOOST_REQUIRE(scn::stop_timeline(reg, card));
	step(0.25f, true);
	BOOST_TEST(reg.get<gauge>(card).value == 3.0f);
	BOOST_TEST(asked());
	step(0.25f, true);
	BOOST_TEST(!asked());
}

BOOST_AUTO_TEST_CASE(AStoppedPreview_WritesBackWhatItChanged_EvenAfterTheTransformsWereBuilt)
{
	put("trs_preview.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": [], "component": "transform", "path": "/position", "type": "vec3", "times": [0.0, 1.0], "values": [0, 0, 0, 4, 0, 0] },
			{ "target": [], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0, 1.0], "values": [0.0, 10.0] } ] })");
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("trs_preview.anim.desc")));
	const entt::entity card = node(reg, { 1 });
	const glm::mat4 authored = glm::translate(glm::mat4{ 1.0f }, glm::vec3{ 0.0f, 7.0f, 0.0f });
	reg.emplace<scn::local_transform>(card).local = authored;
	reg.get<gauge>(card).value = 3.0f;
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("trs_preview.anim.desc")));
	reg.get<scn::timeline_player>(card).preview = true;
	step(0.25f, true);
	ecs::event<scn::transform_updated> updated;
	scn::finish_transforms(reg, updated);
	BOOST_TEST(reg.get<scn::local_transform>(card).local[3].x == 1.0f);
	BOOST_TEST(reg.get<gauge>(card).value == 2.5f);

	BOOST_REQUIRE(scn::stop_timeline(reg, card));
	step(0.25f, true);
	BOOST_TEST((reg.get<scn::local_transform>(card).local == authored));
	BOOST_TEST(reg.get<gauge>(card).value == 3.0f);
	BOOST_TEST(!reg.all_of<scn::animated_trs>(card));
}

BOOST_AUTO_TEST_CASE(APlayerOfPlay_IsReleasedWhenTheWorldGoesBackToEdit)
{
	put("trs_play.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": [], "component": "transform", "path": "/position", "type": "vec3", "times": [0.0, 1.0], "values": [0, 0, 0, 4, 0, 0] } ] })");
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("trs_play.anim.desc")));
	const entt::entity card = node(reg, { 1 });
	reg.emplace<scn::local_transform>(card);
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("trs_play.anim.desc")));
	step(0.25f);
	BOOST_REQUIRE(reg.all_of<scn::animated_trs>(card));
	step(0.25f, true);
	BOOST_TEST(!reg.all_of<scn::animated_trs>(card));
	BOOST_TEST(reg.get<scn::timeline_player>(card).playing);
	BOOST_TEST(reg.get<scn::timeline_player>(card).time == 0.25);
}

BOOST_AUTO_TEST_CASE(TwoPreviewsOnOneNode_OneStopped_TheOtherKeepsAnimatedTrs)
{
	put("trs_a.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": ["0000000000000002"], "component": "transform", "path": "/position", "type": "vec3", "times": [0.0, 1.0], "values": [0, 0, 0, 4, 0, 0] } ] })");
	put("trs_b.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": [], "component": "transform", "path": "/scale", "type": "vec3", "times": [0.0, 1.0], "values": [1, 1, 1, 3, 3, 3] } ] })");
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("trs_a.anim.desc")));
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("trs_b.anim.desc")));
	const entt::entity parent = node(reg, { 1 });
	const entt::entity card = node(reg, { 1, 2 });
	reg.emplace<scn::local_transform>(card);
	BOOST_REQUIRE(scn::play_timeline(reg, parent, tag_of("trs_a.anim.desc")));
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("trs_b.anim.desc")));
	reg.get<scn::timeline_player>(parent).preview = true;
	reg.get<scn::timeline_player>(card).preview = true;
	step(0.25f, true);
	BOOST_REQUIRE(reg.all_of<scn::animated_trs>(card));

	BOOST_REQUIRE(scn::stop_timeline(reg, parent));
	step(0.25f, true);
	BOOST_TEST(reg.all_of<scn::animated_trs>(card));
	BOOST_TEST(reg.get<scn::animated_trs>(card).scale.x == 2.0f);
}

BOOST_AUTO_TEST_CASE(ALongFrame_WarnsOncePerPlayer)
{
	const entt::entity first = node(reg, { 1 });
	const entt::entity second = node(reg, { 2 });
	BOOST_REQUIRE(scn::play_timeline(reg, first, loop));
	BOOST_REQUIRE(scn::play_timeline(reg, second, loop));
	int warnings = 0;
	const engine::log_sink_handle sink = engine::add_log_sink([&warnings](std::string_view category, engine::log_level level, std::string_view) {
		if (category == "timeline" && level == engine::log_level::warn) ++warnings;
	});
	const auto out = step(10.0f);
	step(10.0f);
	BOOST_TEST(warnings == 2);
	// Four runs of each: the start, every marker of four runs and the start of the fifth at the cap, per player.
	BOOST_TEST(names_of(out).size() == 2u * (1u + 3u * scn::k_timeline_max_passes));
}

BOOST_AUTO_TEST_CASE(AnotherErrorOfTheSameCount_AndAClipChange_MoveTheProblemsGeneration)
{
	put("late.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0,
		"tracks": [ { "target": [], "component": "ptest.late", "path": "/value", "type": "float", "times": [0.0], "values": [1.0] },
			{ "target": [], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0], "values": [1.0] } ] })");
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("late.anim.desc")));
	const entt::entity card = node(reg, { 1 });
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("late.anim.desc")));
	step(0.125f);
	const auto first = scn::timeline_player_problems(reg);
	BOOST_REQUIRE(first.size() == 1u);
	BOOST_TEST(first[0].pointer.rfind("/tracks/0", 0) == 0);

	const std::uint64_t one_error = problems;
	catalog.add<player_test::late_gauge>("ptest.late",
		desc::bind_described<player_test::late_gauge>("ptest.late", 1, desc::schema_kind::component));
	catalog.remove("ptest.gauge");
	step(0.125f);
	const auto second = scn::timeline_player_problems(reg);
	BOOST_REQUIRE(second.size() == 1u);
	BOOST_TEST(second[0].pointer.rfind("/tracks/1", 0) == 0);
	BOOST_TEST(problems != one_error);

	const std::uint64_t before_change = problems;
	BOOST_REQUIRE(scn::play_timeline(reg, card, loop));
	step(0.125f);
	BOOST_TEST(problems != before_change);
}

BOOST_AUTO_TEST_CASE(AClipReloadedDuringAPreview_PutsTheOldValuesBackBeforeItRebinds)
{
	const entt::entity card = node(reg, { 1 });
	reg.emplace<scn::local_transform>(card);
	reg.get<gauge>(card).value = 3.0f;
	const auto gauge_track = [] {
		scn::timeline_track track;
		track.component = "ptest.gauge";
		track.path = "/value";
		track.type = scn::timeline_value_type::float_;
		track.times = { 0.0f, 1.0f };
		track.values = { 0.0f, 10.0f };
		return track;
	};
	const auto position_track = [] {
		scn::timeline_track track;
		track.component = "transform";
		track.path = "/position";
		track.type = scn::timeline_value_type::vec3;
		track.times = { 0.0f, 1.0f };
		track.values = { 0, 0, 0, 4, 0, 0 };
		return track;
	};
	auto first = std::make_shared<scn::timeline_desc>();
	first->tracks = { gauge_track(), position_track() };
	// The reload swaps the tracks: index 0 is now a transform track, where the old snapshot was of a float field.
	auto reloaded = std::make_shared<scn::timeline_desc>();
	reloaded->tracks = { position_track(), gauge_track() };

	scn::timeline_bind_context ctx;
	ctx.registry = &reg;
	ctx.root = card;
	ctx.timeline = first;
	ctx.catalog = &catalog;
	auto bound = scn::bind_timeline(ctx);
	scn::keep_originals(*bound, true);
	scn::apply_timeline(*bound, ctx, 0.5f);
	BOOST_TEST(reg.get<gauge>(card).value == 5.0f);

	ctx.timeline = reloaded;
	scn::apply_timeline(*bound, ctx, 0.25f);
	BOOST_TEST(reg.get<gauge>(card).value == 2.5f);
	scn::restore_originals(*bound, reg);
	BOOST_TEST(reg.get<gauge>(card).value == 3.0f);
}

BOOST_AUTO_TEST_CASE(AStoppedPreviewOfARotation_KeepsAMoveMadeMeanwhile_AndARotationMadeMeanwhile)
{
	put("turn.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": [], "component": "transform", "path": "/rotation", "type": "quat", "times": [0.0, 1.0],
			"values": [1, 0, 0, 0, 0, 0, 1, 0], "interp": "slerp" } ] })");
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("turn.anim.desc")));
	const entt::entity moved = node(reg, { 1 });
	const entt::entity turned = node(reg, { 2 });
	const glm::mat4 authored = glm::translate(glm::mat4{ 1.0f }, glm::vec3{ 0.0f, 7.0f, 0.0f });
	reg.emplace<scn::local_transform>(moved).local = authored;
	reg.emplace<scn::local_transform>(turned).local = authored;
	for (const entt::entity card : { moved, turned }) {
		BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("turn.anim.desc")));
		reg.get<scn::timeline_player>(card).preview = true;
	}
	step(0.25f, true);
	ecs::event<scn::transform_updated> updated;
	scn::finish_transforms(reg, updated);

	// One is moved (its rotation is the preview's), the other moved and turned by hand.
	reg.get<scn::local_transform>(moved).local[3] = glm::vec4{ 5.0f, 0.0f, 0.0f, 1.0f };
	reg.get<scn::local_transform>(turned).local = glm::translate(glm::mat4{ 1.0f }, glm::vec3{ 5.0f, 0.0f, 0.0f })
		* glm::rotate(glm::mat4{ 1.0f }, glm::radians(90.0f), glm::vec3{ 1.0f, 0.0f, 0.0f });
	for (const entt::entity card : { moved, turned }) {
		BOOST_REQUIRE(scn::stop_timeline(reg, card));
	}
	step(0.25f, true);

	// The preview turned about y: the x and z axes show whether its rotation went back.
	const glm::mat4& kept_move = reg.get<scn::local_transform>(moved).local;
	BOOST_TEST(kept_move[3].x == 5.0f);
	BOOST_TEST(std::fabs(kept_move[0].x - 1.0f) < 1e-5f);
	BOOST_TEST(std::fabs(kept_move[2].z - 1.0f) < 1e-5f);
	const glm::mat4& kept_turn = reg.get<scn::local_transform>(turned).local;
	BOOST_TEST(kept_turn[3].x == 5.0f);
	BOOST_TEST(std::fabs(kept_turn[1].y) < 1e-5f);
}

BOOST_AUTO_TEST_CASE(AFieldEditedDuringAPreview_KeepsTheEdit_AReAddedComponentIsLeftAlone)
{
	const entt::entity edited = node(reg, { 1 });
	const entt::entity readded = node(reg, { 2 });
	for (const entt::entity card : { edited, readded }) {
		reg.get<gauge>(card).value = 3.0f;
		BOOST_REQUIRE(scn::play_timeline(reg, card, loop));
		reg.get<scn::timeline_player>(card).preview = true;
	}
	step(0.25f, true);
	BOOST_TEST(reg.get<gauge>(edited).value == 2.5f);

	reg.get<gauge>(edited).value = 42.0f;
	reg.remove<gauge>(readded);
	reg.emplace<gauge>(readded);
	for (const entt::entity card : { edited, readded }) {
		BOOST_REQUIRE(scn::stop_timeline(reg, card));
	}
	step(0.25f, true);
	BOOST_TEST(reg.get<gauge>(edited).value == 42.0f);
	BOOST_TEST(reg.get<gauge>(readded).value == 0.0f);
}

BOOST_AUTO_TEST_CASE(TwoPreviewsOfOneField_StoppedInEitherOrder_PutTheOriginalBack)
{
	put("far_gauge.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": ["0000000000000002"], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0, 1.0], "values": [20.0, 30.0] } ] })");
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("far_gauge.anim.desc")));
	for (const bool parent_first : { true, false }) {
		entt::registry world;
		prepare(world);
		const entt::entity parent = node(world, { 1 });
		const entt::entity card = node(world, { 1, 2 });
		world.get<gauge>(card).value = 3.0f;
		BOOST_REQUIRE(scn::play_timeline(world, parent, tag_of("far_gauge.anim.desc")));
		world.get<scn::timeline_player>(parent).preview = true;
		step(world, 0.25f, true);
		// The card's own preview starts a frame later on the same field.
		BOOST_REQUIRE(scn::play_timeline(world, card, loop));
		world.get<scn::timeline_player>(card).preview = true;
		step(world, 0.25f, true);

		BOOST_REQUIRE(scn::stop_timeline(world, parent_first ? parent : card));
		step(world, 0.25f, true);
		BOOST_REQUIRE(scn::stop_timeline(world, parent_first ? card : parent));
		step(world, 0.25f, true);
		BOOST_TEST(world.get<gauge>(card).value == 3.0f, (parent_first ? "parent stopped first" : "card stopped first"));
	}
}

BOOST_AUTO_TEST_CASE(AResumeBeforeTheFirstFrame_KeepsABackwardsPlayStartingAtTheEnd)
{
	const entt::entity card = node(reg, { 1 });
	BOOST_REQUIRE(scn::play_timeline(reg, card, once, -1.0f));
	BOOST_REQUIRE(scn::resume_timeline(reg, card));
	step(0.25f);
	BOOST_TEST(reg.get<scn::timeline_player>(card).time == 0.75);
}

BOOST_AUTO_TEST_CASE(TheTrsSystem_RunsRightAfterThePlayers_InPhaseUpdate)
{
	ecs::system_factory factory;
	scn::init_timeline_system(factory);
	const std::vector<std::string> listed{ "scn::timeline_trs", "scn::timeline" };
	const auto plan = ecs::build_system_plan(factory.registry(), listed, { .validate_access = false });
	BOOST_TEST(plan.diagnostics.empty());
	BOOST_TEST((plan.names_in(ecs::phase::update) == std::vector<std::string>{ "scn::timeline", "scn::timeline_trs" }));
}

BOOST_AUTO_TEST_CASE(AComponentReAddedDuringAPreview_KeepsItsOwnValue_AfterSeveralFrames)
{
	const entt::entity card = node(reg, { 1 });
	reg.get<gauge>(card).value = 3.0f;
	BOOST_REQUIRE(scn::play_timeline(reg, card, loop));
	reg.get<scn::timeline_player>(card).preview = true;
	step(0.25f, true);

	reg.remove<gauge>(card);
	reg.emplace<gauge>(card).value = 7.0f;
	step(0.25f, true);
	step(0.25f, true);
	BOOST_TEST(reg.get<gauge>(card).value == 7.5f);
	BOOST_REQUIRE(scn::stop_timeline(reg, card));
	step(0.25f, true);
	BOOST_TEST(reg.get<gauge>(card).value == 7.0f);
}

BOOST_AUTO_TEST_CASE(AFieldEditedToTheValueOfTheScrubStepBefore_KeepsTheEdit)
{
	const entt::entity card = node(reg, { 1 });
	reg.get<gauge>(card).value = 3.0f;
	BOOST_REQUIRE(scn::play_timeline(reg, card, loop));
	reg.get<scn::timeline_player>(card).preview = true;
	BOOST_REQUIRE(scn::pause_timeline(reg, card));
	BOOST_REQUIRE(scn::seek_timeline(reg, card, 0.25));
	step(0.0f, true);
	BOOST_REQUIRE(scn::seek_timeline(reg, card, 0.5));
	step(0.0f, true);
	BOOST_REQUIRE(reg.get<gauge>(card).value == 5.0f);

	reg.get<gauge>(card).value = 2.5f;
	BOOST_REQUIRE(scn::stop_timeline(reg, card));
	step(0.0f, true);
	BOOST_TEST(reg.get<gauge>(card).value == 2.5f);
}

BOOST_AUTO_TEST_CASE(AScaleThroughZero_KeepsTheRotation_AndAStopThereGivesTheWholeTransformBack)
{
	put("squash.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0,
		"tracks": [ { "target": [], "component": "transform", "path": "/scale", "type": "vec3", "times": [0.0, 0.25, 0.5, 0.75],
			"values": [1, 1, 1, 0, 0, 0, 0.5, 0.5, 0.5, 0, 0, 0] } ] })");
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("squash.anim.desc")));
	const entt::entity card = node(reg, { 1 });
	const glm::mat4 authored = glm::translate(glm::mat4{ 1.0f }, glm::vec3{ 1.0f, 2.0f, 3.0f })
		* glm::rotate(glm::mat4{ 1.0f }, glm::radians(60.0f), glm::vec3{ 0.0f, 0.0f, 1.0f });
	reg.emplace<scn::local_transform>(card).local = authored;
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("squash.anim.desc")));
	reg.get<scn::timeline_player>(card).preview = true;
	ecs::event<scn::transform_updated> updated;
	step(0.25f, true);
	scn::finish_transforms(reg, updated);
	BOOST_REQUIRE(reg.get<scn::local_transform>(card).local[0].x == 0.0f);
	step(0.25f, true);
	scn::finish_transforms(reg, updated);

	// Out of 0 the node turns as it did before.
	const glm::mat4& grown = reg.get<scn::local_transform>(card).local;
	BOOST_TEST(std::fabs(grown[0].x - 0.5f * 0.5f) < 1e-5f);
	BOOST_TEST(std::fabs(grown[0].y - 0.5f * std::sqrt(3.0f) / 2.0f) < 1e-5f);
	BOOST_TEST(grown[3].x == 1.0f);

	step(0.25f, true);
	scn::finish_transforms(reg, updated);
	BOOST_REQUIRE(reg.get<scn::local_transform>(card).local[0].x == 0.0f);
	BOOST_REQUIRE(scn::stop_timeline(reg, card));
	step(0.25f, true);
	BOOST_TEST(same_matrix(reg.get<scn::local_transform>(card).local, authored));
}

BOOST_AUTO_TEST_CASE(AMirroredNode_GetsItsMatrixBack_AfterAPreviewOfItsScaleAndPosition)
{
	put("mirror.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": [], "component": "transform", "path": "/scale", "type": "vec3", "times": [0.0, 1.0], "values": [1, 1, 1, 3, 3, 3] },
			{ "target": [], "component": "transform", "path": "/position", "type": "vec3", "times": [0.0, 1.0], "values": [0, 0, 0, 4, 0, 0] } ] })");
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("mirror.anim.desc")));
	const entt::entity card = node(reg, { 1 });
	const glm::mat4 authored = glm::translate(glm::mat4{ 1.0f }, glm::vec3{ 1.0f, 2.0f, 3.0f })
		* glm::rotate(glm::mat4{ 1.0f }, glm::radians(30.0f), glm::vec3{ 0.0f, 1.0f, 0.0f })
		* glm::scale(glm::mat4{ 1.0f }, glm::vec3{ 1.0f, -1.0f, 1.0f });
	reg.emplace<scn::local_transform>(card).local = authored;
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("mirror.anim.desc")));
	reg.get<scn::timeline_player>(card).preview = true;
	ecs::event<scn::transform_updated> updated;
	step(0.25f, true);
	scn::finish_transforms(reg, updated);
	BOOST_REQUIRE(!same_matrix(reg.get<scn::local_transform>(card).local, authored));

	BOOST_REQUIRE(scn::stop_timeline(reg, card));
	step(0.25f, true);
	BOOST_TEST(same_matrix(reg.get<scn::local_transform>(card).local, authored));
}

BOOST_AUTO_TEST_CASE(AShearedMatrixAtTheStop_IsLeftAsItIs_WithAWarningNamingTheNode)
{
	put("turn_y.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": [], "component": "transform", "path": "/rotation", "type": "quat", "times": [0.0, 1.0],
			"values": [1, 0, 0, 0, 0, 0, 1, 0], "interp": "slerp" } ] })");
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("turn_y.anim.desc")));
	const entt::entity card = node(reg, { 1 });
	reg.emplace<scn::name_component>(card, scn::name_component{ "skewed card" });
	reg.emplace<scn::local_transform>(card);
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("turn_y.anim.desc")));
	reg.get<scn::timeline_player>(card).preview = true;
	ecs::event<scn::transform_updated> updated;
	step(0.25f, true);
	scn::finish_transforms(reg, updated);

	glm::mat4 sheared{ 1.0f };
	sheared[1].x = 0.5f;
	reg.get<scn::local_transform>(card).local = sheared;
	bool warned = false;
	const engine::log_sink_handle sink = engine::add_log_sink([&warned](std::string_view category, engine::log_level level, std::string_view text) {
		warned = warned || (category == "timeline" && level == engine::log_level::warn && text.find("skewed card") != std::string_view::npos);
	});
	BOOST_REQUIRE(scn::stop_timeline(reg, card));
	step(0.25f, true);
	BOOST_TEST(warned);
	BOOST_TEST(same_matrix(reg.get<scn::local_transform>(card).local, sheared));
}

BOOST_AUTO_TEST_CASE(AClipSwappedDuringAPreview_PutsTheFieldAndThePositionBack)
{
	put("both.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": [], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0, 1.0], "values": [0.0, 10.0] },
			{ "target": [], "component": "transform", "path": "/position", "type": "vec3", "times": [0.0, 1.0], "values": [0, 0, 0, 4, 0, 0] } ] })");
	put("both_swapped.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": [], "component": "transform", "path": "/position", "type": "vec3", "times": [0.0, 1.0], "values": [0, 0, 0, 8, 0, 0] },
			{ "target": [], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0, 1.0], "values": [0.0, 20.0] } ] })");
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("both.anim.desc")));
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("both_swapped.anim.desc")));
	const entt::entity card = node(reg, { 1 });
	const glm::mat4 authored = glm::translate(glm::mat4{ 1.0f }, glm::vec3{ 0.0f, 7.0f, 0.0f });
	reg.emplace<scn::local_transform>(card).local = authored;
	reg.get<gauge>(card).value = 3.0f;
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("both.anim.desc")));
	reg.get<scn::timeline_player>(card).preview = true;
	ecs::event<scn::transform_updated> updated;
	step(0.25f, true);
	scn::finish_transforms(reg, updated);

	reg.get<scn::timeline_player>(card).clip = tag_of("both_swapped.anim.desc");
	step(0.25f, true);
	scn::finish_transforms(reg, updated);
	BOOST_TEST(reg.get<gauge>(card).value == 10.0f);
	BOOST_TEST(reg.get<scn::local_transform>(card).local[3].x == 4.0f);

	BOOST_REQUIRE(scn::stop_timeline(reg, card));
	step(0.25f, true);
	BOOST_TEST(reg.get<gauge>(card).value == 3.0f);
	BOOST_TEST(same_matrix(reg.get<scn::local_transform>(card).local, authored));
}

BOOST_AUTO_TEST_CASE(AWorldDestroyedDuringAPreview_WritesNothingAnywhere)
{
	put("trs_gone.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": [], "component": "transform", "path": "/position", "type": "vec3", "times": [0.0, 1.0], "values": [0, 0, 0, 4, 0, 0] },
			{ "target": [], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0, 1.0], "values": [0.0, 10.0] } ] })");
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("trs_gone.anim.desc")));
	const entt::entity survivor = node(reg, { 1 });
	reg.emplace<scn::local_transform>(survivor);
	reg.get<gauge>(survivor).value = 3.0f;
	BOOST_REQUIRE(scn::play_timeline(reg, survivor, tag_of("trs_gone.anim.desc")));
	reg.get<scn::timeline_player>(survivor).preview = true;
	step(0.25f, true);
	ecs::event<scn::transform_updated> updated;
	scn::finish_transforms(reg, updated);

	auto world = std::make_unique<entt::registry>();
	prepare(*world);
	const entt::entity doomed = node(*world, { 1 });
	world->emplace<scn::local_transform>(doomed);
	world->get<gauge>(doomed).value = 6.0f;
	BOOST_REQUIRE(scn::play_timeline(*world, doomed, tag_of("trs_gone.anim.desc")));
	world->get<scn::timeline_player>(doomed).preview = true;
	step(*world, 0.5f, true);
	scn::finish_transforms(*world, updated);
	BOOST_REQUIRE(world->get<gauge>(doomed).value == 5.0f);

	const glm::mat4 pose = reg.get<scn::local_transform>(survivor).local;
	world.reset();
	BOOST_TEST(reg.get<gauge>(survivor).value == 2.5f);
	BOOST_TEST((reg.get<scn::local_transform>(survivor).local == pose));
	BOOST_REQUIRE(scn::stop_timeline(reg, survivor));
	step(0.25f, true);
	BOOST_TEST(reg.get<gauge>(survivor).value == 3.0f);
	BOOST_TEST((reg.get<scn::local_transform>(survivor).local == glm::mat4{ 1.0f }));
}

BOOST_AUTO_TEST_CASE(ANodeDestroyedDuringAPreview_TakesItsKeptValue_ANewNodeThereIsKeptAfresh)
{
	put("far_gauge_2.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": ["0000000000000002"], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0, 1.0], "values": [20.0, 30.0] } ] })");
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("far_gauge_2.anim.desc")));
	const entt::entity parent = node(reg, { 1 });
	const entt::entity first = node(reg, { 1, 2 });
	reg.get<gauge>(first).value = 3.0f;
	BOOST_REQUIRE(scn::play_timeline(reg, parent, tag_of("far_gauge_2.anim.desc")));
	reg.get<scn::timeline_player>(parent).preview = true;
	step(0.25f, true);
	BOOST_REQUIRE(reg.get<gauge>(first).value == 22.5f);

	reg.destroy(first);
	step(0.25f, true);
	const entt::entity second = node(reg, { 1, 2 });
	reg.get<gauge>(second).value = 9.0f;
	step(0.25f, true);
	BOOST_REQUIRE(reg.get<gauge>(second).value == 27.5f);
	BOOST_REQUIRE(scn::stop_timeline(reg, parent));
	step(0.25f, true);
	BOOST_TEST(reg.get<gauge>(second).value == 9.0f);
}

BOOST_AUTO_TEST_CASE(AClearedWorldDuringAPreview_DropsItsKeptValues)
{
	put("trs_clear.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": [], "component": "transform", "path": "/position", "type": "vec3", "times": [0.0, 1.0], "values": [0, 0, 0, 4, 0, 0] },
			{ "target": [], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0, 1.0], "values": [0.0, 10.0] } ] })");
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("trs_clear.anim.desc")));
	const entt::entity card = node(reg, { 1 });
	reg.emplace<scn::local_transform>(card);
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("trs_clear.anim.desc")));
	reg.get<scn::timeline_player>(card).preview = true;
	step(0.25f, true);
	ecs::event<scn::transform_updated> updated;
	scn::finish_transforms(reg, updated);

	reg.clear();
	BOOST_TEST(reg.storage<gauge>().empty());
	const entt::entity again = node(reg, { 1 });
	reg.emplace<scn::local_transform>(again);
	reg.get<gauge>(again).value = 6.0f;
	BOOST_REQUIRE(scn::play_timeline(reg, again, tag_of("trs_clear.anim.desc")));
	reg.get<scn::timeline_player>(again).preview = true;
	step(0.25f, true);
	scn::finish_transforms(reg, updated);
	BOOST_REQUIRE(scn::stop_timeline(reg, again));
	step(0.25f, true);
	BOOST_TEST(reg.get<gauge>(again).value == 6.0f);
	BOOST_TEST((reg.get<scn::local_transform>(again).local == glm::mat4{ 1.0f }));
}

BOOST_AUTO_TEST_CASE(APositionTrack_KeepsTheShearOfItsNode)
{
	put("slide.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": [], "component": "transform", "path": "/position", "type": "vec3", "times": [0.0, 1.0], "values": [0, 0, 0, 4, 0, 0] } ] })");
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("slide.anim.desc")));
	const entt::entity card = node(reg, { 1 });
	glm::mat4 sheared = glm::translate(glm::mat4{ 1.0f }, glm::vec3{ 0.0f, 7.0f, 0.0f });
	sheared[1].x = 0.5f;
	reg.emplace<scn::local_transform>(card).local = sheared;
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("slide.anim.desc")));
	reg.get<scn::timeline_player>(card).preview = true;
	ecs::event<scn::transform_updated> updated;
	step(0.25f, true);
	scn::finish_transforms(reg, updated);
	const glm::mat4& moved = reg.get<scn::local_transform>(card).local;
	BOOST_TEST(moved[1].x == 0.5f);
	BOOST_TEST(moved[3].x == 1.0f);

	BOOST_REQUIRE(scn::stop_timeline(reg, card));
	step(0.25f, true);
	BOOST_TEST((reg.get<scn::local_transform>(card).local == sheared));
}

BOOST_AUTO_TEST_CASE(ASecondPreviewOfAnotherChannel_PutsBackTheScaleTheUserSetAfterTheFirstStarted)
{
	put("move_child.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": ["0000000000000002"], "component": "transform", "path": "/position", "type": "vec3", "times": [0.0, 1.0], "values": [0, 0, 0, 4, 0, 0] } ] })");
	put("grow_own.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": [], "component": "transform", "path": "/scale", "type": "vec3", "times": [0.0, 1.0], "values": [1, 1, 1, 3, 3, 3] } ] })");
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("move_child.anim.desc")));
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("grow_own.anim.desc")));
	const entt::entity parent = node(reg, { 1 });
	const entt::entity card = node(reg, { 1, 2 });
	reg.emplace<scn::local_transform>(card);
	ecs::event<scn::transform_updated> updated;
	BOOST_REQUIRE(scn::play_timeline(reg, parent, tag_of("move_child.anim.desc")));
	reg.get<scn::timeline_player>(parent).preview = true;
	step(0.25f, true);
	scn::finish_transforms(reg, updated);

	glm::mat4& local = reg.get<scn::local_transform>(card).local;
	local = glm::translate(glm::mat4{ 1.0f }, glm::vec3(local[3])) * glm::scale(glm::mat4{ 1.0f }, glm::vec3{ 2.0f });
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("grow_own.anim.desc")));
	reg.get<scn::timeline_player>(card).preview = true;
	step(0.25f, true);
	scn::finish_transforms(reg, updated);
	BOOST_REQUIRE(std::fabs(glm::length(glm::vec3(reg.get<scn::local_transform>(card).local[0])) - 1.5f) < 1e-5f);

	BOOST_REQUIRE(scn::stop_timeline(reg, card));
	step(0.25f, true);
	BOOST_TEST(std::fabs(glm::length(glm::vec3(reg.get<scn::local_transform>(card).local[0])) - 2.0f) < 1e-5f);
}

BOOST_AUTO_TEST_CASE(ATransition_BlendsAFieldBothClipsWrite_AndSwitchesAStepAtTheMiddle)
{
	catalog.add<player_test::flag>("ptest.flag", desc::bind_described<player_test::flag>("ptest.flag", 1, desc::schema_kind::component));
	put("low.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": [], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0], "values": [0.0] },
			{ "target": [], "component": "ptest.flag", "path": "/on", "type": "bool", "times": [0.0], "values": [0.0] } ],
		"events": [ { "time": 0.5, "name": "low" } ] })");
	put("high.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": [], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0], "values": [10.0] },
			{ "target": [], "component": "ptest.flag", "path": "/on", "type": "bool", "times": [0.0], "values": [1.0] } ] })");
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("low.anim.desc")));
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("high.anim.desc")));
	const entt::entity card = node(reg, { 1 });
	reg.emplace<player_test::flag>(card);
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("low.anim.desc")));
	step(0.125f);
	BOOST_REQUIRE(reg.get<gauge>(card).value == 0.0f);

	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("high.anim.desc"), 1.0f, 1.0f));
	const auto first = step(0.25f);
	BOOST_TEST(reg.get<gauge>(card).value == 2.5f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(!reg.get<player_test::flag>(card).on);
	// The clip left sends no event: its marker at 0.5 is crossed at 0.375 + 0.25.
	BOOST_TEST(first.events.empty());
	const auto second = step(0.5f);
	BOOST_TEST(second.events.empty());
	BOOST_TEST(reg.get<gauge>(card).value == 7.5f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(reg.get<player_test::flag>(card).on);
	step(0.5f);
	BOOST_TEST(reg.get<gauge>(card).value == 10.0f);
	BOOST_TEST(reg.get<player_test::flag>(card).on);
	BOOST_TEST((reg.get<scn::timeline_player>(card).clip == tag_of("high.anim.desc")));
}

BOOST_AUTO_TEST_CASE(APreviewTransition_PutsBackOnlyWhatTheNewClipDoesNotWrite)
{
	catalog.add<player_test::flag>("ptest.flag", desc::bind_described<player_test::flag>("ptest.flag", 1, desc::schema_kind::component));
	put("leave.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": [], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0], "values": [0.0] },
			{ "target": [], "component": "ptest.flag", "path": "/level", "type": "float", "times": [0.0], "values": [5.0] } ] })");
	put("enter.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": [], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0], "values": [10.0] } ] })");
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("leave.anim.desc")));
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("enter.anim.desc")));
	const entt::entity card = node(reg, { 1 });
	reg.get<gauge>(card).value = 3.0f;
	reg.emplace<player_test::flag>(card).level = 1.0f;
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("leave.anim.desc")));
	reg.get<scn::timeline_player>(card).preview = true;
	step(0.125f, true);
	BOOST_REQUIRE(reg.get<player_test::flag>(card).level == 5.0f);

	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("enter.anim.desc"), 1.0f, 0.5f));
	step(0.25f, true);
	BOOST_TEST(reg.get<gauge>(card).value == 5.0f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(reg.get<player_test::flag>(card).level == 5.0f);
	step(0.5f, true);
	// The clip left is let go: its own field goes back, the shared one stays the new clip's.
	BOOST_TEST(reg.get<player_test::flag>(card).level == 1.0f);
	BOOST_TEST(reg.get<gauge>(card).value == 10.0f);

	BOOST_REQUIRE(scn::stop_timeline(reg, card));
	step(0.25f, true);
	BOOST_TEST(reg.get<gauge>(card).value == 3.0f);
}

BOOST_AUTO_TEST_CASE(ATweenFromTheCurrentValue_ReachesItsTarget_ThenLeavesTheField)
{
	const entt::entity card = node(reg, { 1 });
	reg.get<gauge>(card).value = 2.0f;
	std::string error;
	const scn::tween_id id = scn::tween(reg, card, "ptest.gauge", "/value", 10.0f, 1.0f, scn::tween_ease::linear, {}, &error);
	BOOST_REQUIRE_MESSAGE(id, error);
	step(0.5f);
	BOOST_TEST(reg.get<gauge>(card).value == 6.0f, boost::test_tools::tolerance(1e-5f));
	// Not in Edit.
	step(0.25f, true);
	BOOST_TEST(reg.get<gauge>(card).value == 6.0f, boost::test_tools::tolerance(1e-5f));
	step(0.5f);
	BOOST_TEST(reg.get<gauge>(card).value == 10.0f);
	step(0.25f);
	reg.get<gauge>(card).value = 1.0f;
	step(0.25f);
	BOOST_TEST(reg.get<gauge>(card).value == 1.0f);
	BOOST_TEST(!reg.get<scn::timeline_player>(card).playing);
	BOOST_TEST(scn::timeline_player_problems(reg).empty());
}

BOOST_AUTO_TEST_CASE(ATweenOfAParameterItsMaterialDoesNotDrawWith_Starts_WithAWarning)
{
	put("no_test.mat.desc", R"({ "__type": "material_desc", "uniforms": { "alpha_cutoff": 0.0 } })");
	const entt::entity card = node(reg, { 1 });
	auto& drawn = reg.emplace<scn::material_desc_component>(card);
	drawn.mlt_desc = require_loaded<scn::material_desc>(tag_of("no_test.mat.desc"));
	BOOST_REQUIRE(drawn.mlt_desc.get());
	std::string error;
	const scn::tween_id id = scn::tween(reg, card, "material", "/uniforms/alpha_cutoff", 0.5f, 1.0f, scn::tween_ease::linear, {}, &error);
	BOOST_REQUIRE_MESSAGE(id, error);
	step(0.5f);
	BOOST_TEST(reg.get<scn::material_params_override>(card).values[2].y == 0.25f, boost::test_tools::tolerance(1e-5f));
}

// #1676: a tween takes its start from the material once that has loaded; one that ends before keeps its last value.
BOOST_AUTO_TEST_CASE(ATweenOfAMaterialThatLoads_StartsAtTheMaterialsValue_OnceItIsThere)
{
	// shader_desc is a render desc, which the scene environment does not register.
	struct render_descs
	{
		explicit render_descs(desc::desc_system& system) : descs(system) { engine::render::register_render_descs(descs); }
		~render_descs() { engine::render::unregister_render_descs(descs); }
		render_descs(const render_descs&) = delete;
		render_descs& operator=(const render_descs&) = delete;

		desc::desc_system& descs;
	} registered{ *descs };
	put("slow.shader.desc", R"({ "__type": "shader_desc", "vertex": "res://shaders/scene.vert", "fragment": "res://shaders/scene.frag",
		"parameters": [ { "name": "glow", "type": "float" } ] })");
	put("slow.mat.desc", R"({ "__type": "material_desc", "shader": "memory://t/slow.shader.desc", "uniforms": { "glow": 8.0 } })");
	const entt::entity card = node(reg, { 1 });
	const entt::entity quick = node(reg, { 2 });
	for (const entt::entity each : { card, quick }) {
		reg.emplace<scn::material_desc_component>(each).mlt_desc = rs->require<scn::material_desc>(tag_of("slow.mat.desc"));
	}
	BOOST_REQUIRE(!reg.get<scn::material_desc_component>(card).mlt_desc.get());
	std::string error;
	BOOST_REQUIRE_MESSAGE(scn::tween(reg, card, "material", "/uniforms/glow", 0.0f, 1.0f, scn::tween_ease::linear, {}, &error), error);
	BOOST_REQUIRE_MESSAGE(scn::tween(reg, quick, "material", "/uniforms/glow", 3.0f, 0.25f, scn::tween_ease::linear, {}, &error), error);
	step(0.25f);
	BOOST_TEST(!reg.all_of<scn::material_params_override>(card));
	BOOST_TEST(scn::timeline_material_now(reg, quick, "glow")[0] == 3.0f);

	pump();
	BOOST_REQUIRE(reg.get<scn::material_desc_component>(card).mlt_desc.get());
	step(0.25f);
	BOOST_TEST(scn::timeline_material_now(reg, card, "glow")[0] == 4.0f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(scn::timeline_material_now(reg, quick, "glow")[0] == 3.0f);
}

BOOST_AUTO_TEST_CASE(ATweensWarning_IsAProblemWhileItLives_AndGoesAtItsEnd)
{
	// #1537: no file, the field's path, the tween's component in the reason.
	put("no_test.mat.desc", R"({ "__type": "material_desc", "uniforms": { "alpha_cutoff": 0.0 } })");
	const entt::entity card = node(reg, { 1 });
	auto& drawn = reg.emplace<scn::material_desc_component>(card);
	drawn.mlt_desc = require_loaded<scn::material_desc>(tag_of("no_test.mat.desc"));
	BOOST_REQUIRE(drawn.mlt_desc.get());
	std::uint64_t before = problems;
	std::string error;
	const scn::tween_id id = scn::tween(reg, card, "material", "/uniforms/alpha_cutoff", 0.5f, 1.0f,
		scn::tween_ease::linear, {}, &error);
	BOOST_REQUIRE_MESSAGE(id, error);
	BOOST_TEST(problems != before);
	const auto found = scn::timeline_player_problems(reg);
	BOOST_REQUIRE_EQUAL(found.size(), 1u);
	BOOST_TEST((found[0].entity == card));
	BOOST_TEST(!found[0].clip.is_valid());
	BOOST_TEST(found[0].pointer == "/uniforms/alpha_cutoff");
	BOOST_TEST(found[0].warning);
	BOOST_TEST(found[0].reason.starts_with("tween of 'material': the material has no alpha test"));

	before = problems;
	step(0.5f);
	BOOST_TEST(problems == before);
	step(0.5f);
	step(0.25f);
	BOOST_TEST(scn::timeline_player_problems(reg).empty());
	BOOST_TEST(problems != before);
}

BOOST_AUTO_TEST_CASE(ATweensWarning_GoesWithACancel_AndWhenTheMaterialStartsDrawingTheParameter)
{
	put("no_test.mat.desc", R"({ "__type": "material_desc", "uniforms": { "alpha_cutoff": 0.0 } })");
	put("tested.mat.desc", R"({ "__type": "material_desc", "uniforms": { "alpha_cutoff": 0.5 } })");
	const entt::entity first = node(reg, { 1 });
	const entt::entity second = node(reg, { 2 });
	for (const entt::entity card : { first, second }) {
		reg.emplace<scn::material_desc_component>(card).mlt_desc =
			require_loaded<scn::material_desc>(tag_of("no_test.mat.desc"));
	}
	const scn::tween_id one = scn::tween(reg, first, "material", "/uniforms/alpha_cutoff", 0.5f, 1.0f);
	BOOST_REQUIRE(one);
	BOOST_REQUIRE(scn::tween(reg, second, "material", "/uniforms/alpha_cutoff", 0.5f, 1.0f));
	BOOST_REQUIRE_EQUAL(scn::timeline_player_problems(reg).size(), 2u);

	std::uint64_t before = problems;
	scn::cancel_tween(reg, first, one);
	BOOST_TEST(problems != before);
	BOOST_REQUIRE_EQUAL(scn::timeline_player_problems(reg).size(), 1u);

	// The material the object draws with now tests alpha: the warning goes on the next frame of the tween.
	reg.get<scn::material_desc_component>(second).mlt_desc =
		require_loaded<scn::material_desc>(tag_of("tested.mat.desc"));
	before = problems;
	step(0.25f);
	BOOST_TEST(scn::timeline_player_problems(reg).empty());
	BOOST_TEST(problems != before);

	reg.get<scn::material_desc_component>(second).mlt_desc =
		require_loaded<scn::material_desc>(tag_of("no_test.mat.desc"));
	step(0.25f);
	BOOST_REQUIRE_EQUAL(scn::timeline_player_problems(reg).size(), 1u);
	before = problems;
	scn::cancel_tweens(reg, second);
	BOOST_TEST(scn::timeline_player_problems(reg).empty());
	BOOST_TEST(problems != before);
}

BOOST_AUTO_TEST_CASE(ATweensWarning_ComesMidTween_StaysWithAReplacement_AndGoesWithThePlayerOrTheEntity)
{
	put("no_test.mat.desc", R"({ "__type": "material_desc", "uniforms": { "alpha_cutoff": 0.0 } })");
	put("tested.mat.desc", R"({ "__type": "material_desc", "uniforms": { "alpha_cutoff": 0.5 } })");
	const entt::entity first = node(reg, { 1 });
	const entt::entity second = node(reg, { 2 });
	for (const entt::entity card : { first, second }) {
		reg.emplace<scn::material_desc_component>(card).mlt_desc =
			require_loaded<scn::material_desc>(tag_of("tested.mat.desc"));
	}
	std::uint64_t before = problems;
	BOOST_REQUIRE(scn::tween(reg, first, "material", "/uniforms/alpha_cutoff", 0.25f, 1.0f));
	BOOST_REQUIRE(scn::tween(reg, second, "material", "/uniforms/alpha_cutoff", 0.25f, 1.0f));
	BOOST_TEST(problems == before);
	BOOST_TEST(scn::timeline_player_problems(reg).empty());

	// The material stops testing alpha while the tweens run: the warnings come on their next frame.
	for (const entt::entity card : { first, second }) {
		reg.get<scn::material_desc_component>(card).mlt_desc =
			require_loaded<scn::material_desc>(tag_of("no_test.mat.desc"));
	}
	step(0.25f);
	BOOST_TEST(problems != before);
	BOOST_REQUIRE_EQUAL(scn::timeline_player_problems(reg).size(), 2u);

	// A tween of the same field replaces the one that warned: one row for it still, and the readers are told.
	before = problems;
	BOOST_REQUIRE(scn::tween(reg, first, "material", "/uniforms/alpha_cutoff", 0.75f, 1.0f));
	BOOST_TEST(problems != before);
	BOOST_REQUIRE_EQUAL(scn::timeline_player_problems(reg).size(), 2u);

	before = problems;
	reg.remove<scn::timeline_player>(first);
	BOOST_TEST(problems != before);
	const auto left = scn::timeline_player_problems(reg);
	BOOST_REQUIRE_EQUAL(left.size(), 1u);
	BOOST_TEST((left[0].entity == second));

	before = problems;
	reg.destroy(second);
	BOOST_TEST(problems != before);
	BOOST_TEST(scn::timeline_player_problems(reg).empty());
}

BOOST_AUTO_TEST_CASE(ATweenWithoutWarnings_MovesNoProblemsGeneration)
{
	const entt::entity card = node(reg, { 1 });
	const std::uint64_t before = problems;
	const scn::tween_id id = scn::tween(reg, card, "ptest.gauge", "/value", 10.0f, 1.0f);
	BOOST_REQUIRE(id);
	step(0.5f);
	scn::cancel_tween(reg, card, id);
	BOOST_TEST(problems == before);
	BOOST_TEST(scn::timeline_player_problems(reg).empty());
}

BOOST_AUTO_TEST_CASE(ATweenThatCannotBind_SaysWhyAndStartsNothing)
{
	const entt::entity card = node(reg, { 1 });
	const entt::entity bare = reg.create();
	std::string error;
	BOOST_TEST(!scn::tween(reg, card, "ptest.nothing", "/value", 1.0f, 1.0f, scn::tween_ease::linear, {}, &error));
	BOOST_TEST(error.find("ptest.nothing") != std::string::npos);
	error.clear();
	BOOST_TEST(!scn::tween(reg, card, "ptest.gauge", "/value", glm::vec3{ 1.0f }, 1.0f, scn::tween_ease::linear, {}, &error));
	BOOST_TEST(!error.empty());
	error.clear();
	BOOST_TEST(!scn::tween(reg, card, "ptest.gauge", "/nope", 1.0f, 1.0f, scn::tween_ease::linear, {}, &error));
	BOOST_TEST(!error.empty());
	error.clear();
	BOOST_TEST(!scn::tween(reg, bare, "ptest.gauge", "/value", 1.0f, 1.0f, scn::tween_ease::linear, {}, &error));
	BOOST_TEST(error.find("no 'ptest.gauge'") != std::string::npos);
	BOOST_TEST(!reg.all_of<scn::timeline_player>(bare));
}

BOOST_AUTO_TEST_CASE(ASecondTweenOfAField_ReplacesTheFirst_ACancelEndsOneWhereItIs)
{
	const entt::entity card = node(reg, { 1 });
	BOOST_REQUIRE(scn::tween(reg, card, "ptest.gauge", "/value", 10.0f, 1.0f));
	step(0.5f);
	BOOST_REQUIRE(reg.get<gauge>(card).value == 5.0f);
	const scn::tween_id back = scn::tween(reg, card, "ptest.gauge", "/value", 0.0f, 1.0f);
	BOOST_REQUIRE(back);
	step(0.5f);
	BOOST_TEST(reg.get<gauge>(card).value == 2.5f, boost::test_tools::tolerance(1e-5f));
	scn::cancel_tween(reg, card, back);
	step(0.25f);
	BOOST_TEST(reg.get<gauge>(card).value == 2.5f, boost::test_tools::tolerance(1e-5f));
}

BOOST_AUTO_TEST_CASE(ATweenOfThePosition_FromAGivenStart_TakesAnimatedTrsOffWhenItGoes)
{
	const entt::entity card = node(reg, { 1 });
	reg.emplace<scn::local_transform>(card);
	ecs::event<scn::transform_updated> updated;
	BOOST_REQUIRE(scn::tween(reg, card, "transform", "/position", glm::vec3{ 4.0f, 0.0f, 0.0f }, 1.0f, scn::tween_ease::linear,
		scn::tween_value{ glm::vec3{ 2.0f, 0.0f, 0.0f } }));
	step(0.5f);
	scn::finish_transforms(reg, updated);
	BOOST_TEST(reg.get<scn::local_transform>(card).local[3].x == 3.0f, boost::test_tools::tolerance(1e-5f));
	step(0.5f);
	scn::finish_transforms(reg, updated);
	BOOST_TEST(reg.get<scn::local_transform>(card).local[3].x == 4.0f);
	BOOST_TEST(reg.all_of<scn::animated_trs>(card));
	step(0.25f);
	BOOST_TEST(!reg.all_of<scn::animated_trs>(card));
	BOOST_TEST(reg.get<scn::local_transform>(card).local[3].x == 4.0f);
}

BOOST_AUTO_TEST_CASE(TheLastStarted_ClipOrTween_WritesTheField)
{
	const entt::entity card = node(reg, { 1 });
	BOOST_REQUIRE(scn::play_timeline(reg, card, loop));
	BOOST_REQUIRE(scn::tween(reg, card, "ptest.gauge", "/value", 100.0f, 1.0f, scn::tween_ease::linear, scn::tween_value{ 0.0f }));
	step(0.5f);
	BOOST_TEST(reg.get<gauge>(card).value == 50.0f, boost::test_tools::tolerance(1e-4f));
	BOOST_REQUIRE(scn::play_timeline(reg, card, once));
	step(0.25f);
	BOOST_TEST(reg.get<gauge>(card).value == 2.5f, boost::test_tools::tolerance(1e-5f));
}

BOOST_AUTO_TEST_CASE(DestroyingTheEntity_EndsItsTweens_CancelTweensEndsThemAll)
{
	const entt::entity first = node(reg, { 1 });
	const entt::entity second = node(reg, { 2 });
	reg.emplace<scn::local_transform>(second);
	BOOST_REQUIRE(scn::tween(reg, first, "ptest.gauge", "/value", 10.0f, 1.0f));
	BOOST_REQUIRE(scn::tween(reg, second, "ptest.gauge", "/value", 10.0f, 1.0f));
	BOOST_REQUIRE(scn::tween(reg, second, "transform", "/scale", glm::vec3{ 2.0f }, 1.0f));
	step(0.25f);
	reg.destroy(first);
	step(0.25f);
	scn::cancel_tweens(reg, second);
	BOOST_TEST(!reg.all_of<scn::animated_trs>(second));
	const float held_value = reg.get<gauge>(second).value;
	step(0.25f);
	BOOST_TEST(reg.get<gauge>(second).value == held_value);
}

BOOST_AUTO_TEST_CASE(ATransition_GivesTheSameValuesHoweverTheFramesAreCut)
{
	catalog.add<player_test::flag>("ptest.flag", desc::bind_described<player_test::flag>("ptest.flag", 1, desc::schema_kind::component));
	put("before.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": [], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0, 1.0], "values": [20.0, 30.0] } ] })");
	put("after.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": [], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0, 1.0], "values": [0.0, 10.0] },
			{ "target": [], "component": "ptest.flag", "path": "/level", "type": "float", "times": [0.0, 1.0], "values": [0.0, 10.0] },
			{ "target": [], "component": "transform", "path": "/position", "type": "vec3", "times": [0.0, 1.0], "values": [0, 0, 0, 4, 0, 0] } ] })");
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("before.anim.desc")));
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("after.anim.desc")));

	struct sample
	{
		float gauge = 0.0f;
		float level = 0.0f;
		float x = 0.0f;
	};
	// Samples at every 1/30 s of a 0.5 s transition and a little after it, stepping by 1/30 / `cuts`.
	const auto run = [&](int cuts) {
		entt::registry world;
		prepare(world);
		const entt::entity card = node(world, { 1 });
		world.emplace<player_test::flag>(card).level = 7.0f;
		world.emplace<scn::local_transform>(card).local = glm::translate(glm::mat4{ 1.0f }, glm::vec3{ -2.0f, 0.0f, 0.0f });
		ecs::event<scn::transform_updated> updated;
		BOOST_REQUIRE(scn::play_timeline(world, card, tag_of("before.anim.desc")));
		step(world, 0.1f);
		BOOST_REQUIRE(scn::play_timeline(world, card, tag_of("after.anim.desc"), 1.0f, 0.5f));
		std::vector<sample> out;
		const float dt = (1.0f / 30.0f) / static_cast<float>(cuts);
		for (int frame = 0; frame < 20; ++frame) {
			for (int cut = 0; cut < cuts; ++cut) {
				step(world, dt);
				scn::finish_transforms(world, updated);
			}
			out.push_back({ world.get<gauge>(card).value, world.get<player_test::flag>(card).level,
				world.get<scn::local_transform>(card).local[3].x });
		}
		return out;
	};
	const std::vector<sample> coarse = run(1);
	const std::vector<sample> fine = run(4);
	BOOST_REQUIRE(coarse.size() == fine.size());
	for (std::size_t i = 0; i < coarse.size(); ++i) {
		BOOST_TEST_CONTEXT("at " << (i + 1) << "/30 s") {
			BOOST_TEST(std::fabs(coarse[i].gauge - fine[i].gauge) < 1e-3f);
			BOOST_TEST(std::fabs(coarse[i].level - fine[i].level) < 1e-3f);
			BOOST_TEST(std::fabs(coarse[i].x - fine[i].x) < 1e-3f);
		}
	}
	// 0.2 s in, weight 0.4: the level from its 7 at the start towards the new clip's 2, the position from -2 towards 0.8.
	BOOST_TEST(coarse[5].level == 0.6f * 7.0f + 0.4f * 2.0f, boost::test_tools::tolerance(1e-3f));
	BOOST_TEST(coarse[5].x == 0.6f * -2.0f + 0.4f * 0.8f, boost::test_tools::tolerance(1e-3f));
}

namespace
{
	// Clips of the transition tests: "flat" holds the gauge at 0 and ramps the flag's level 0 -> 10 (a field only it
	// writes); "high" holds the gauge at 10; "rise" ramps the gauge 0 -> 10; "top" holds it at 20; "short" holds it at 10 for
	// 0.2 s, once.
	void put_transition_clips(player_fixture& fixture)
	{
		if (!fixture.catalog.find("ptest.flag")) {
			fixture.catalog.add<player_test::flag>("ptest.flag", desc::bind_described<player_test::flag>("ptest.flag", 1, desc::schema_kind::component));
		}
		fixture.put("flat.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
			"tracks": [ { "target": [], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0], "values": [0.0] },
				{ "target": [], "component": "ptest.flag", "path": "/level", "type": "float", "times": [0.0, 1.0], "values": [0.0, 10.0] } ] })");
		fixture.put("high.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
			"tracks": [ { "target": [], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0], "values": [10.0] } ] })");
		fixture.put("rise.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
			"tracks": [ { "target": [], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0, 1.0], "values": [0.0, 10.0] } ] })");
		fixture.put("top.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
			"tracks": [ { "target": [], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0], "values": [20.0] } ] })");
		fixture.put("short.anim.desc", R"({ "__type": "timeline_desc", "duration": 0.2,
			"tracks": [ { "target": [], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0], "values": [10.0] } ] })");
		for (const char* name : { "flat.anim.desc", "high.anim.desc", "rise.anim.desc", "top.anim.desc", "short.anim.desc" }) {
			fixture.held.push_back(fixture.require_loaded<scn::timeline_desc>(fixture.tag_of(name)));
		}
	}
}

BOOST_AUTO_TEST_CASE(ATransitionIntoAClipShorterThanTheBlend_EndsOnTheBlendClock)
{
	put_transition_clips(*this);
	const entt::entity card = node(reg, { 1 });
	reg.emplace<player_test::flag>(card);
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("flat.anim.desc")));
	step(0.1f);
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("short.anim.desc"), 1.0f, 0.5f));
	step(0.1f);
	step(0.1f);
	BOOST_TEST(!reg.get<scn::timeline_player>(card).playing);
	// The new clip holds its end while the blend goes on: 0.3 s of 0.5.
	step(0.1f);
	BOOST_TEST(reg.get<gauge>(card).value == 6.0f, boost::test_tools::tolerance(1e-4f));
	step(0.2f);
	BOOST_TEST(reg.get<gauge>(card).value == 10.0f);
	// The clip left is let go: its own field moves no more.
	const float level = reg.get<player_test::flag>(card).level;
	step(0.2f);
	BOOST_TEST(reg.get<player_test::flag>(card).level == level);
	BOOST_TEST(reg.get<gauge>(card).value == 10.0f);
}

BOOST_AUTO_TEST_CASE(AStopDuringABlend_LetsTheOldClipGo_APauseHoldsTheBlend)
{
	put_transition_clips(*this);
	const entt::entity stopped = node(reg, { 1 });
	const entt::entity paused = node(reg, { 2 });
	for (const entt::entity card : { stopped, paused }) {
		reg.emplace<player_test::flag>(card);
		BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("flat.anim.desc")));
	}
	step(0.1f);
	for (const entt::entity card : { stopped, paused }) {
		BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("high.anim.desc"), 1.0f, 1.0f));
	}
	step(0.25f);
	BOOST_REQUIRE(reg.get<gauge>(paused).value == 2.5f);

	BOOST_REQUIRE(scn::stop_timeline(reg, stopped));
	BOOST_REQUIRE(scn::pause_timeline(reg, paused));
	const float level = reg.get<player_test::flag>(stopped).level;
	step(0.5f);
	BOOST_TEST(reg.get<player_test::flag>(stopped).level == level);
	BOOST_TEST(reg.get<gauge>(paused).value == 2.5f);
	BOOST_REQUIRE(scn::resume_timeline(reg, paused));
	step(0.25f);
	BOOST_TEST(reg.get<gauge>(paused).value == 5.0f, boost::test_tools::tolerance(1e-4f));
}

BOOST_AUTO_TEST_CASE(ASeekDuringABlend_MovesTheNewClip_TheBlendGoesOn)
{
	put_transition_clips(*this);
	const entt::entity card = node(reg, { 1 });
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("top.anim.desc")));
	step(0.1f);
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("rise.anim.desc"), 1.0f, 1.0f));
	step(0.25f);
	BOOST_TEST(reg.get<gauge>(card).value == 20.0f + (2.5f - 20.0f) * 0.25f, boost::test_tools::tolerance(1e-4f));
	BOOST_REQUIRE(scn::seek_timeline(reg, card, 0.5));
	step(0.25f);
	BOOST_TEST(reg.get<gauge>(card).value == 20.0f + (7.5f - 20.0f) * 0.5f, boost::test_tools::tolerance(1e-4f));
}

BOOST_AUTO_TEST_CASE(AnotherPlayInTheFrameOfABlend_GivesTheBlendUp_InPlayAndInAPreview)
{
	put_transition_clips(*this);
	for (const bool preview : { false, true }) {
		BOOST_TEST_CONTEXT((preview ? "preview" : "play")) {
			entt::registry world;
			prepare(world);
			const entt::entity back = node(world, { 1 });
			const entt::entity other = node(world, { 2 });
			const entt::entity plain_first = node(world, { 3 });
			for (const entt::entity card : { back, other, plain_first }) {
				world.get<gauge>(card).value = 3.0f;
				world.emplace<player_test::flag>(card);
				BOOST_REQUIRE(scn::play_timeline(world, card, tag_of("rise.anim.desc")));
				world.get<scn::timeline_player>(card).preview = preview;
			}
			step(world, 0.25f, preview);
			// A -> B (blend) -> A: A plays on as if nothing was asked.
			BOOST_REQUIRE(scn::play_timeline(world, back, tag_of("high.anim.desc"), 1.0f, 0.5f));
			BOOST_REQUIRE(scn::play_timeline(world, back, tag_of("rise.anim.desc")));
			// A -> B (blend) -> C (blend): the transition goes to C.
			BOOST_REQUIRE(scn::play_timeline(world, other, tag_of("high.anim.desc"), 1.0f, 0.5f));
			BOOST_REQUIRE(scn::play_timeline(world, other, tag_of("top.anim.desc"), 1.0f, 0.5f));
			// A -> B -> C (blend): B was never bound, so C starts plainly.
			BOOST_REQUIRE(scn::play_timeline(world, plain_first, tag_of("high.anim.desc")));
			BOOST_REQUIRE(scn::play_timeline(world, plain_first, tag_of("top.anim.desc"), 1.0f, 0.5f));
			step(world, 0.25f, preview);
			BOOST_TEST(world.get<gauge>(back).value == 5.0f, boost::test_tools::tolerance(1e-4f));
			// The clip left went on to 0.5 s (5) under the new one at half its share.
			BOOST_TEST(world.get<gauge>(other).value == 5.0f + (20.0f - 5.0f) * 0.5f, boost::test_tools::tolerance(1e-4f));
			BOOST_TEST(world.get<gauge>(plain_first).value == 20.0f);
			step(world, 0.25f, preview);
			BOOST_TEST(world.get<gauge>(back).value == 7.5f, boost::test_tools::tolerance(1e-4f));
			BOOST_TEST((world.get<scn::timeline_player>(back).clip == tag_of("rise.anim.desc")));
			BOOST_TEST((world.get<scn::timeline_player>(other).clip == tag_of("top.anim.desc")));
			BOOST_TEST(world.get<gauge>(other).value == 20.0f);
			if (preview) {
				for (const entt::entity card : { back, other, plain_first }) {
					BOOST_REQUIRE(scn::stop_timeline(world, card));
				}
				step(world, 0.25f, true);
				for (const entt::entity card : { back, other, plain_first }) {
					BOOST_TEST(world.get<gauge>(card).value == 3.0f);
				}
			}
		}
	}
}

BOOST_AUTO_TEST_CASE(ABlendToAClipThatDoesNotLoad_KeepsTheClipThatPlays_AndReportsIt)
{
	put_transition_clips(*this);
	const entt::entity card = node(reg, { 1 });
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("rise.anim.desc")));
	step(0.1f);
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("no_such.anim.desc"), 1.0f, 0.5f));
	bool reported = false;
	for (int i = 0; i < 50 && !reported; ++i) {
		step(0.01f);
		pump();
		for (const auto& problem : scn::timeline_player_problems(reg)) {
			reported = reported || (problem.entity == card && problem.clip == tag_of("no_such.anim.desc") && !problem.reason.empty());
		}
	}
	BOOST_TEST(reported);
	BOOST_TEST((reg.get<scn::timeline_player>(card).clip == tag_of("rise.anim.desc")));
	const double time = reg.get<scn::timeline_player>(card).time;
	step(0.1f);
	BOOST_TEST(reg.get<gauge>(card).value == static_cast<float>(10.0 * (time + 0.1)), boost::test_tools::tolerance(1e-3f));
	// Another play clears it.
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("rise.anim.desc")));
	BOOST_TEST(scn::timeline_player_problems(reg).empty());
}

BOOST_AUTO_TEST_CASE(ABlendThatInterruptsABlend_StartsFromTheValuesItLeft)
{
	put_transition_clips(*this);
	const entt::entity card = node(reg, { 1 });
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("flat.anim.desc")));
	step(0.1f);
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("high.anim.desc"), 1.0f, 1.0f));
	step(0.2f);
	BOOST_REQUIRE(std::fabs(reg.get<gauge>(card).value - 2.0f) < 1e-4f);
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("top.anim.desc"), 1.0f, 1.0f));
	step(0.01f);
	BOOST_TEST(reg.get<gauge>(card).value == 2.0f + 18.0f * 0.01f, boost::test_tools::tolerance(1e-4f));
	step(0.49f);
	BOOST_TEST(reg.get<gauge>(card).value == 2.0f + 18.0f * 0.5f, boost::test_tools::tolerance(1e-4f));
	step(0.5f);
	BOOST_TEST(reg.get<gauge>(card).value == 20.0f);
}

BOOST_AUTO_TEST_CASE(TheClipLeft_SendsNeitherEventsNorItsEnd)
{
	put("ends_soon.anim.desc", R"({ "__type": "timeline_desc", "duration": 0.4,
		"tracks": [ { "target": [], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0], "values": [0.0] } ],
		"events": [ { "time": 0.3, "name": "late" } ] })");
	put_transition_clips(*this);
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("ends_soon.anim.desc")));
	const entt::entity card = node(reg, { 1 });
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("ends_soon.anim.desc")));
	step(0.1f);
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("high.anim.desc"), 1.0f, 1.0f));
	for (int i = 0; i < 6; ++i) {
		const auto out = step(0.1f);
		BOOST_TEST(out.events.empty());
		BOOST_TEST(out.finished.empty());
	}
}

// #1475: `wrap` is the player's, so a loop left for a clip played once must keep its own.
BOOST_AUTO_TEST_CASE(ABlendIntoAClipPlayedOnce_LetsTheLoopItLeavesGoOnLooping)
{
	put_transition_clips(*this);
	const entt::entity card = node(reg, { 1 });
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("rise.anim.desc")));
	step(1.3f);
	BOOST_TEST_REQUIRE(reg.get<gauge>(card).value == 3.0f, boost::test_tools::tolerance(1e-4f));

	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("top.anim.desc"), 1.0f, 0.5f, scn::timeline_player_wrap::once));
	std::vector<res::tag> finished;
	const auto frame = [&] {
		for (const auto& end : step(0.1f).finished) finished.push_back(end.clip);
	};
	frame();
	// The loop is at 4 in its second round, the new clip has 0.1 s of 0.5: 4 + (20 - 4) * 0.2.
	BOOST_TEST(reg.get<gauge>(card).value == 7.2f, boost::test_tools::tolerance(1e-4f));
	for (int i = 0; i < 15; ++i) frame();
	BOOST_REQUIRE(finished.size() == 1u);
	BOOST_TEST((finished[0] == tag_of("top.anim.desc")));
	BOOST_TEST(!reg.get<scn::timeline_player>(card).playing);
	BOOST_TEST(reg.get<gauge>(card).value == 20.0f);
}

BOOST_AUTO_TEST_CASE(WhileAClipPlayedOnceLoads_TheLoopItWillLeaveDoesNotEnd)
{
	put_transition_clips(*this);
	put("late_jump.anim.desc", R"({ "__type": "timeline_desc", "duration": 0.2, "wrap": "loop",
		"tracks": [ { "target": [], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0], "values": [20.0] } ] })");
	const entt::entity card = node(reg, { 1 });
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("rise.anim.desc")));
	step(1.3f);
	const res::tag jump = tag_of("late_jump.anim.desc");
	BOOST_REQUIRE(scn::play_timeline(reg, card, jump, 1.0f, 0.1f, scn::timeline_player_wrap::once));
	BOOST_TEST(step(0.1f).finished.empty());
	BOOST_REQUIRE((reg.get<scn::timeline_player>(card).clip == tag_of("rise.anim.desc")));
	BOOST_TEST(reg.get<scn::timeline_player>(card).playing);
	BOOST_TEST(reg.get<gauge>(card).value == 4.0f, boost::test_tools::tolerance(1e-4f));

	std::vector<res::tag> finished;
	for (int i = 0; i < 80 && finished.empty(); ++i) {
		pump();
		for (const auto& end : step(0.01f).finished) finished.push_back(end.clip);
	}
	BOOST_REQUIRE(finished.size() == 1u);
	BOOST_TEST((finished[0] == jump));
}

BOOST_AUTO_TEST_CASE(FromAClipThatEndedByItself_TheBlendStartsFromThePoseItHolds_AndTheLoopIsBack)
{
	put_transition_clips(*this);
	const entt::entity card = node(reg, { 1 });
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("rise.anim.desc")));
	step(0.3f);
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("top.anim.desc"), 1.0f, 0.2f, scn::timeline_player_wrap::once));
	for (int i = 0; i < 20 && reg.get<scn::timeline_player>(card).playing; ++i) step(0.1f);
	BOOST_REQUIRE(!reg.get<scn::timeline_player>(card).playing);
	BOOST_REQUIRE(reg.get<gauge>(card).value == 20.0f);

	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("rise.anim.desc"), 1.0f, 0.5f, scn::timeline_player_wrap::loop));
	step(0.1f);
	// A fifth of the way from 20 to the start of the loop.
	BOOST_TEST(reg.get<gauge>(card).value > 15.0f);
	BOOST_TEST(reg.get<gauge>(card).value < 17.0f);
	for (int i = 0; i < 25; ++i) BOOST_TEST(step(0.1f).finished.empty());
	BOOST_TEST(reg.get<scn::timeline_player>(card).playing);
	BOOST_TEST(reg.get<gauge>(card).value < 10.0f);
}

BOOST_AUTO_TEST_CASE(AFieldTheGameSetAfterTheClipEnded_IsWhereTheNextBlendStarts)
{
	put_transition_clips(*this);
	const entt::entity card = node(reg, { 1 });
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("short.anim.desc")));
	step(0.1f);
	step(0.2f);
	BOOST_REQUIRE(!reg.get<scn::timeline_player>(card).playing);
	reg.get<gauge>(card).value = 40.0f;
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("top.anim.desc"), 1.0f, 0.5f));
	step(0.1f);
	BOOST_TEST(reg.get<gauge>(card).value == 36.0f, boost::test_tools::tolerance(1e-4f));
	step(0.4f);
	BOOST_TEST(reg.get<gauge>(card).value == 20.0f);
}

BOOST_AUTO_TEST_CASE(AfterAStop_ABlendIsAnOrdinaryPlay)
{
	put_transition_clips(*this);
	const entt::entity card = node(reg, { 1 });
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("short.anim.desc")));
	step(0.1f);
	step(0.2f);
	BOOST_REQUIRE(!reg.get<scn::timeline_player>(card).playing);
	BOOST_REQUIRE(scn::stop_timeline(reg, card));
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("top.anim.desc"), 1.0f, 0.5f, scn::timeline_player_wrap::loop));
	step(0.1f);
	BOOST_TEST(reg.get<gauge>(card).value == 20.0f);
}

BOOST_AUTO_TEST_CASE(TheClipThatPlays_ToldToPlayOnce_EndsItsRound)
{
	put_transition_clips(*this);
	const entt::entity card = node(reg, { 1 });
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("rise.anim.desc")));
	step(1.3f);
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("rise.anim.desc"), 1.0f, 0.0f, scn::timeline_player_wrap::once));
	BOOST_TEST(step(0.1f).finished.empty());
	BOOST_TEST(reg.get<gauge>(card).value == 4.0f, boost::test_tools::tolerance(1e-4f));
	std::size_t ends = 0;
	for (int i = 0; i < 10; ++i) ends += step(0.1f).finished.size();
	BOOST_TEST(ends == 1u);
	BOOST_TEST(reg.get<gauge>(card).value == 10.0f);
}

BOOST_AUTO_TEST_CASE(ATweenDuringATransition_WritesAfterTheClip_AndTheTransitionEnds)
{
	put_transition_clips(*this);
	const entt::entity card = node(reg, { 1 });
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("flat.anim.desc")));
	step(0.1f);
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("high.anim.desc"), 1.0f, 0.5f));
	BOOST_REQUIRE(scn::tween(reg, card, "ptest.gauge", "/value", 100.0f, 1.0f, scn::tween_ease::linear, scn::tween_value{ 0.0f }));
	step(0.25f);
	BOOST_TEST(reg.get<gauge>(card).value == 25.0f, boost::test_tools::tolerance(1e-4f));
	step(0.5f);
	BOOST_TEST(reg.get<gauge>(card).value == 75.0f, boost::test_tools::tolerance(1e-4f));
	BOOST_TEST((reg.get<scn::timeline_player>(card).clip == tag_of("high.anim.desc")));
}

BOOST_AUTO_TEST_CASE(ATweenInAnEditWorld_IsRefused_AndAddsNoPlayer)
{
	reg.ctx().emplace<scn::world_run_mode>(scn::world_run_mode{ ecs::run_mode::edit });
	const entt::entity card = node(reg, { 1 });
	std::string error;
	BOOST_TEST(!scn::tween(reg, card, "ptest.gauge", "/value", 1.0f, 1.0f, scn::tween_ease::linear, {}, &error));
	BOOST_TEST(error == "tweens run in Play only");
	BOOST_TEST(!reg.all_of<scn::timeline_player>(card));
}

BOOST_AUTO_TEST_CASE(ATransition_IsTheSameHoweverTheFramesAreCut_WithANodeSpawnedAndARebindInIt)
{
	put_transition_clips(*this);
	put("child_level.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": [], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0], "values": [10.0] },
			{ "target": ["0000000000000002"], "component": "ptest.flag", "path": "/level", "type": "float", "times": [0.0, 1.0], "values": [0.0, 10.0] } ] })");
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("child_level.anim.desc")));
	catalog.add<player_test::late_gauge>("ptest.late", desc::bind_described<player_test::late_gauge>("ptest.late", 1, desc::schema_kind::component));

	// The child appears 0.1 s into the transition with a level of 7; at 0.2 s the catalog changes (a rebind).
	const auto run = [&](int cuts) {
		entt::registry world;
		prepare(world);
		const entt::entity card = node(world, { 1 });
		BOOST_REQUIRE(scn::play_timeline(world, card, tag_of("flat.anim.desc")));
		step(world, 0.1f);
		BOOST_REQUIRE(scn::play_timeline(world, card, tag_of("child_level.anim.desc"), 1.0f, 0.5f));
		std::vector<float> levels;
		entt::entity child = entt::null;
		const float dt = (1.0f / 30.0f) / static_cast<float>(cuts);
		for (int frame = 0; frame < 15; ++frame) {
			if (frame == 3) {
				child = node(world, { 1, 2 });
				world.emplace<player_test::flag>(child).level = 7.0f;
			}
			if (frame == 6) {
				if (catalog.find("ptest.late")) {
					catalog.remove("ptest.late");
				} else {
					catalog.add<player_test::late_gauge>("ptest.late",
						desc::bind_described<player_test::late_gauge>("ptest.late", 1, desc::schema_kind::component));
				}
			}
			for (int cut = 0; cut < cuts; ++cut) {
				step(world, dt);
			}
			levels.push_back(child == entt::null ? -1.0f : world.get<player_test::flag>(child).level);
		}
		return levels;
	};
	const std::vector<float> coarse = run(1);
	const std::vector<float> fine = run(4);
	BOOST_REQUIRE(coarse.size() == fine.size());
	for (std::size_t i = 0; i < coarse.size(); ++i) {
		BOOST_TEST_CONTEXT("frame " << i) {
			BOOST_TEST(std::fabs(coarse[i] - fine[i]) < 1e-3f);
		}
	}
	// 0.1 s after the child came (5/30 s in, weight 1/3): from its 7 towards the clip's 10 * 5/30.
	const float t = 5.0f / 30.0f;
	const float weight = t / 0.5f;
	BOOST_TEST(coarse[4] == 7.0f + (10.0f * t - 7.0f) * weight, boost::test_tools::tolerance(1e-3f));
}

BOOST_AUTO_TEST_CASE(ABlendWhoseClipLoadsLate_StartsTheFrameItIsLoaded)
{
	put_transition_clips(*this);
	put("late_high.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": [], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0], "values": [10.0] } ] })");
	const entt::entity card = node(reg, { 1 });
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("top.anim.desc")));
	step(0.1f);
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("late_high.anim.desc"), 1.0f, 0.5f));
	for (int i = 0; i < 50 && !(reg.get<scn::timeline_player>(card).clip == tag_of("late_high.anim.desc")); ++i) {
		BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("late_high.anim.desc"), 1.0f, 0.5f));
		step(0.01f);
		pump();
	}
	BOOST_REQUIRE((reg.get<scn::timeline_player>(card).clip == tag_of("late_high.anim.desc")));
	step(0.5f);
	BOOST_TEST(reg.get<gauge>(card).value == 10.0f);
}

BOOST_AUTO_TEST_CASE(AClipThatEndsBeforeItsBlendLoads_StillHandsOver_OrReportsTheLoadError)
{
	put_transition_clips(*this);
	put("late_zero.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": [], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0], "values": [0.0] } ] })");
	const entt::entity loads = node(reg, { 1 });
	const entt::entity fails = node(reg, { 2 });
	for (const entt::entity card : { loads, fails }) {
		BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("short.anim.desc")));
	}
	step(0.1f);
	BOOST_REQUIRE(scn::play_timeline(reg, loads, tag_of("late_zero.anim.desc"), 1.0f, 0.5f));
	BOOST_REQUIRE(scn::play_timeline(reg, fails, tag_of("no_such.anim.desc"), 1.0f, 0.5f));
	step(0.15f);
	BOOST_REQUIRE(!reg.get<scn::timeline_player>(loads).playing);
	bool reported = false;
	for (int i = 0; i < 50 && (!reported || !(reg.get<scn::timeline_player>(loads).clip == tag_of("late_zero.anim.desc"))); ++i) {
		pump();
		step(0.0f);
		for (const auto& problem : scn::timeline_player_problems(reg)) {
			reported = reported || (problem.entity == fails && problem.clip == tag_of("no_such.anim.desc"));
		}
	}
	BOOST_TEST(reported);
	BOOST_REQUIRE((reg.get<scn::timeline_player>(loads).clip == tag_of("late_zero.anim.desc")));
	BOOST_TEST(reg.get<scn::timeline_player>(loads).playing);
	step(0.25f);
	BOOST_TEST(reg.get<gauge>(loads).value == 5.0f, boost::test_tools::tolerance(1e-4f));
	step(0.25f);
	BOOST_TEST(reg.get<gauge>(loads).value == 0.0f);
	BOOST_TEST(reg.get<gauge>(fails).value == 10.0f);
}

BOOST_AUTO_TEST_CASE(ASeekAndASpeedWhileTheBlendLoads_AreTheNewClips_AndAPauseStays)
{
	put_transition_clips(*this);
	const entt::entity card = node(reg, { 1 });
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("top.anim.desc")));
	step(0.1f);
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("rise.anim.desc"), 1.0f, 0.5f));
	BOOST_REQUIRE(scn::set_timeline_speed(reg, card, 2.0f));
	BOOST_REQUIRE(scn::pause_timeline(reg, card));
	BOOST_REQUIRE(scn::seek_timeline(reg, card, 0.4));
	BOOST_TEST_REQUIRE(reg.get<scn::timeline_player>(card).time == 0.1, boost::test_tools::tolerance(1e-6));
	step(0.1f);
	const scn::timeline_player& player = reg.get<scn::timeline_player>(card);
	BOOST_TEST((player.clip == tag_of("rise.anim.desc")));
	BOOST_TEST(player.paused);
	BOOST_TEST(player.time == 0.4);
	BOOST_TEST(player.speed == 2.0f);
	BOOST_REQUIRE(scn::resume_timeline(reg, card));
	step(0.25f);
	BOOST_TEST(reg.get<gauge>(card).value == 0.5f * 20.0f + 0.5f * 9.0f, boost::test_tools::tolerance(1e-4f));
}

BOOST_AUTO_TEST_CASE(PlayingSetFalseByHandDuringABlend_LetsTheOldClipGo)
{
	put_transition_clips(*this);
	const entt::entity card = node(reg, { 1 });
	reg.emplace<player_test::flag>(card);
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("flat.anim.desc")));
	step(0.1f);
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("high.anim.desc"), 1.0f, 1.0f));
	step(0.25f);
	reg.get<scn::timeline_player>(card).playing = false;
	step(0.25f);
	const float level = reg.get<player_test::flag>(card).level;
	const float value = reg.get<gauge>(card).value;
	step(0.25f);
	BOOST_TEST(reg.get<player_test::flag>(card).level == level);
	BOOST_TEST(reg.get<gauge>(card).value == value);
}

// Pins an accepted behaviour: after a blend that interrupts another in a preview, a step field the new clip has not yet
// written (before the middle) goes back to its kept value, and the new clip writes it from the middle on.
BOOST_AUTO_TEST_CASE(InAPreview_AStepFieldOfAnInterruptingBlend_GoesBackUntilTheMiddle)
{
	put_transition_clips(*this);
	put("on_low.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": [], "component": "ptest.flag", "path": "/on", "type": "bool", "times": [0.0], "values": [1.0] },
			{ "target": [], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0], "values": [0.0] } ] })");
	put("on_top.anim.desc", R"({ "__type": "timeline_desc", "duration": 1.0, "wrap": "loop",
		"tracks": [ { "target": [], "component": "ptest.flag", "path": "/on", "type": "bool", "times": [0.0], "values": [1.0] },
			{ "target": [], "component": "ptest.gauge", "path": "/value", "type": "float", "times": [0.0], "values": [20.0] } ] })");
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("on_low.anim.desc")));
	held.push_back(require_loaded<scn::timeline_desc>(tag_of("on_top.anim.desc")));
	const entt::entity card = node(reg, { 1 });
	reg.emplace<player_test::flag>(card);
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("on_low.anim.desc")));
	reg.get<scn::timeline_player>(card).preview = true;
	step(0.1f, true);
	BOOST_REQUIRE(reg.get<player_test::flag>(card).on);
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("high.anim.desc"), 1.0f, 1.0f));
	step(0.1f, true);
	BOOST_REQUIRE(reg.get<player_test::flag>(card).on);
	BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("on_top.anim.desc"), 1.0f, 1.0f));
	step(0.1f, true);
	BOOST_TEST(!reg.get<player_test::flag>(card).on);
	step(0.5f, true);
	BOOST_TEST(reg.get<player_test::flag>(card).on);
}

BOOST_AUTO_TEST_CASE(InTheWorldsPause_AScaledBlendHolds_AnUnscaledOneGoesOn)
{
	put_transition_clips(*this);
	const entt::entity scaled = node(reg, { 1 });
	const entt::entity unscaled = node(reg, { 2 });
	for (const entt::entity card : { scaled, unscaled }) {
		BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("flat.anim.desc")));
	}
	reg.get<scn::timeline_player>(unscaled).unscaled = true;
	step(0.1f);
	for (const entt::entity card : { scaled, unscaled }) {
		BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("high.anim.desc"), 1.0f, 1.0f));
	}
	step(0.1f);
	BOOST_REQUIRE(std::fabs(reg.get<gauge>(scaled).value - 1.0f) < 1e-4f);
	paused_step(0.25f);
	BOOST_TEST(reg.get<gauge>(scaled).value == 1.0f, boost::test_tools::tolerance(1e-4f));
	BOOST_TEST(reg.get<gauge>(unscaled).value == 3.5f, boost::test_tools::tolerance(1e-4f));
}

BOOST_AUTO_TEST_CASE(APlayerRemovedOrItsEntityDestroyedDuringABlend_LeavesNothingBehind)
{
	put_transition_clips(*this);
	const entt::entity removed = node(reg, { 1 });
	const entt::entity destroyed = node(reg, { 2 });
	for (const entt::entity card : { removed, destroyed }) {
		reg.get<gauge>(card).value = 3.0f;
		reg.emplace<player_test::flag>(card).level = 1.0f;
		BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("flat.anim.desc")));
		reg.get<scn::timeline_player>(card).preview = true;
	}
	step(0.1f, true);
	for (const entt::entity card : { removed, destroyed }) {
		BOOST_REQUIRE(scn::play_timeline(reg, card, tag_of("high.anim.desc"), 1.0f, 1.0f));
	}
	step(0.25f, true);
	reg.remove<scn::timeline_player>(removed);
	reg.destroy(destroyed);
	BOOST_TEST(reg.get<gauge>(removed).value == 3.0f);
	BOOST_TEST(reg.get<player_test::flag>(removed).level == 1.0f);
	step(0.25f, true);
	BOOST_TEST(reg.get<gauge>(removed).value == 3.0f);
}

// 0.3.0 kept what a model played in scn.animation_controller and its clips in the collection; a game may hold such a capture in
// its saves. Nothing of it plays by itself: the game asks with play_timeline.
BOOST_AUTO_TEST_CASE(AModelOfAWorldCapturedByEngine030_StandsStillUntilPlayTimeline)
{
	scn::world_context source{ 1, "main" };
	const entt::entity model = node(source.state(), { 1 });
	source.state().get<gauge>(model).value = 3.0f;
	scn::snapshot_report report;
	json::object snapshot = scn::capture_world(source, catalog, *descs, report);
	json::object& components = snapshot.at("entities").as_array().at(0).as_object().at("components").as_object();
	components["scn.animation_controller"] = json::parse(R"({"current_animation":"Run","current_time":0.5,"speed":1.0,
		"playing":true,"loop":true,"duration":1.0,"ticks_per_second":1.0})");
	components["scn.animation_collection"] = json::parse(R"({"clips":["res://models/robot.run.anim_clip.desc"]})");

	scn::world_context target{ 1, "main" };
	entt::registry& world = target.state();
	desc::read_context context;
	context.system = descs.get();
	scn::snapshot_report restored;
	BOOST_REQUIRE(scn::restore_world(target, snapshot, catalog, context, restored));
	prepare(world);
	const auto view = world.view<gauge>();
	BOOST_REQUIRE(view.size() == 1u);
	const entt::entity again = view.front();
	for (int frame = 0; frame < 3; ++frame) step(world, 0.25f);
	BOOST_TEST(world.get<gauge>(again).value == 3.0f);
	BOOST_TEST(!world.all_of<scn::timeline_player>(again));
	BOOST_TEST(restored.unknown.contains("scn.animation_controller"));
	SNK_DEPRECATED_USE_BEGIN
	BOOST_TEST(!scn::play_animation(world, again, "Run"));
	SNK_DEPRECATED_USE_END

	BOOST_REQUIRE(scn::play_timeline(world, again, once));
	step(world, 0.25f);
	BOOST_TEST(world.get<gauge>(again).value == 2.5f);
}

BOOST_AUTO_TEST_SUITE_END()
