#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include "pipeline/rnd_target_pool.h"
#include <snk/render/rnd_render_system.h>
#include <snk/render/texture/rnd_texture_manager.h>

#include <algorithm>
#include <cstdint>

// The pool of the pipelines' temporary targets (EPIC-85 section 3.2, #1621).

namespace {

using format = rnd::driver::texture_header::TYPE;
using usage = rnd::driver::texture_usage;

struct target_pool_fixture : test_util::null_engine_fixture
{
	rnd::texture_manager& textures() { return storage.require<rnd::render_system>().get_texture_manager(); }

	static rnd::target_pool::request depth(glm::ivec2 size)
	{
		return { .name = "depth", .format = format::D32, .usage = usage::depth_target, .size = size, .sampling = {}, .output = &res::tag::null, .rect = {} };
	}

	static rnd::target_pool::request color(glm::ivec2 size)
	{
		return { .name = "accum", .format = format::RGBA16F, .usage = usage::color_target | usage::sampled, .size = size, .sampling = {}, .output = &res::tag::null, .rect = {} };
	}
};

}

BOOST_FIXTURE_TEST_SUITE(RndTargetPoolTests, target_pool_fixture)

BOOST_AUTO_TEST_CASE(ATargetGivenBackIsTakenAgain_AndTwoTakenAtOnceDiffer)
{
	rnd::target_pool pool(textures());
	pool.begin_frame();
	const auto first = pool.take(depth({ 64, 32 }));
	BOOST_REQUIRE(first != rnd::target_pool::none);
	const auto handle = pool.texture(first);
	BOOST_REQUIRE(handle);
	const auto second = pool.take(depth({ 64, 32 }));
	BOOST_REQUIRE(second != rnd::target_pool::none);
	BOOST_CHECK(pool.texture(second) != handle);
	pool.give_back(first);
	pool.give_back(second);

	pool.begin_frame();
	const auto again = pool.take(depth({ 64, 32 }));
	BOOST_CHECK(pool.texture(again) == handle);
	pool.give_back(again);
	BOOST_TEST(pool.size() == 2u);
}

BOOST_AUTO_TEST_CASE(AnotherSizeFormatOrSampling_IsAnotherTarget)
{
	rnd::target_pool pool(textures());
	pool.begin_frame();
	pool.give_back(pool.take(depth({ 64, 32 })));
	pool.give_back(pool.take(depth({ 32, 64 })));
	pool.give_back(pool.take(color({ 64, 32 })));
	auto linear = color({ 64, 32 });
	linear.sampling.min = rnd::driver::texture_header::FILTERING::LINEAR;
	pool.give_back(pool.take(linear));
	BOOST_TEST(pool.size() == 4u);
}

BOOST_AUTO_TEST_CASE(ATargetNobodyTakes_IsFreedAfterTheGracePeriod_AndItsBytesAreCounted)
{
	const std::uint64_t before = textures().stats().bytes;
	rnd::target_pool pool(textures());
	pool.begin_frame();
	pool.give_back(pool.take(depth({ 64, 32 })));
	BOOST_TEST(textures().stats().bytes == before + 64u * 32u * 4u);
	for (std::uint64_t i = 0; i < rnd::target_pool::grace_frames; ++i) pool.begin_frame();
	BOOST_TEST(pool.size() == 1u);
	pool.begin_frame();
	BOOST_TEST(pool.size() == 0u);
	BOOST_TEST(textures().stats().bytes == before);
}

// A window being resized: another size in every frame leaves the last two, not one per frame of the grace period.
BOOST_AUTO_TEST_CASE(ASizeThatChangesEveryFrame_KeepsTwoTargetsAtMost)
{
	const std::uint64_t before = textures().stats().bytes;
	rnd::target_pool pool(textures());
	std::uint64_t most = 0;
	for (int width = 100; width < 130; ++width) {
		pool.begin_frame();
		pool.give_back(pool.take(depth({ width, 100 })));
		BOOST_TEST(pool.size() <= 2u);
		most = std::max(most, textures().stats().bytes - before);
	}
	BOOST_TEST(most <= 2u * 130u * 100u * 4u);
}

// Two views of other sizes in every frame are no resize: neither frees the other's target.
BOOST_AUTO_TEST_CASE(TwoSizesTakenInEveryFrame_BothStay)
{
	rnd::target_pool pool(textures());
	pool.begin_frame();
	pool.give_back(pool.take(depth({ 64, 32 })));
	pool.give_back(pool.take(depth({ 128, 128 })));
	const std::uint64_t generation = textures().generation();
	for (int i = 0; i < 20; ++i) {
		pool.begin_frame();
		pool.give_back(pool.take(depth({ 64, 32 })));
		pool.give_back(pool.take(depth({ 128, 128 })));
	}
	BOOST_TEST(pool.size() == 2u);
	BOOST_TEST(textures().generation() == generation);
}

BOOST_AUTO_TEST_CASE(ATargetHoldsALayerOfTheSameRectangleOfTheSameOutputInThisFrameOnly)
{
	const res::tag window = res::tag::null;
	const res::tag texture(res::tag::memory, "__some_output");
	const glm::ivec4 rect{ 0, 0, 64, 32 };
	rnd::target_pool pool(textures());
	pool.begin_frame();
	const auto first = pool.take(depth({ 64, 32 }));
	BOOST_TEST(!pool.holds_layer_of(first, window, rect));
	pool.give_back(first);
	const auto unwritten = pool.take(depth({ 64, 32 }));
	BOOST_TEST(!pool.holds_layer_of(unwritten, window, rect));
	pool.set_written(unwritten, window, rect);
	pool.give_back(unwritten);

	const auto second = pool.take(depth({ 64, 32 }));
	BOOST_TEST(pool.holds_layer_of(second, window, rect));
	BOOST_TEST(!pool.holds_layer_of(second, texture, rect));
	BOOST_TEST((!pool.holds_layer_of(second, window, { 64, 0, 64, 32 })));
	// Another picture took it in between: the window's depth is gone.
	pool.set_written(second, texture, rect);
	pool.give_back(second);
	const auto third = pool.take(depth({ 64, 32 }));
	BOOST_TEST(!pool.holds_layer_of(third, window, rect));
	pool.set_written(third, window, rect);
	pool.give_back(third);

	pool.begin_frame();
	const auto next_frame = pool.take(depth({ 64, 32 }));
	BOOST_TEST(!pool.holds_layer_of(next_frame, window, rect));
	pool.give_back(next_frame);
}

// Window, texture, window again: the last view draws over the first and finds its depth, whatever the texture's view took.
BOOST_AUTO_TEST_CASE(AKeptPicture_IsNotOverwrittenByAnotherOne_AndTheSpareTargetIsFreedLater)
{
	const res::tag window = res::tag::null;
	const res::tag texture(res::tag::memory, "__some_output");
	const glm::ivec4 rect{ 0, 0, 64, 32 };
	const auto of = [&](const res::tag& output) {
		auto wanted = depth({ 64, 32 });
		wanted.output = &output;
		wanted.rect = rect;
		return wanted;
	};
	rnd::target_pool pool(textures());
	const auto draw = [&](const res::tag& output) {
		const auto target = pool.take(of(output));
		const bool layer = pool.holds_layer_of(target, output, rect);
		pool.set_written(target, output, rect);
		pool.give_back(target);
		return layer;
	};
	for (int frame = 0; frame < 3; ++frame) {
		pool.begin_frame();
		pool.keep_depth_of(window, rect);
		BOOST_TEST(!draw(window));
		BOOST_TEST(!draw(texture));
		BOOST_TEST(draw(window));
		BOOST_TEST(pool.size() == 2u);
	}
	for (std::uint64_t i = 0; i <= rnd::target_pool::grace_frames; ++i) {
		pool.begin_frame();
		draw(window);
	}
	BOOST_TEST(pool.size() == 1u);
}

// Nobody asks for the depth again: one target serves every picture of the size.
BOOST_AUTO_TEST_CASE(PicturesNobodyDrawsOver_ShareOneTarget)
{
	const res::tag texture(res::tag::memory, "__some_output");
	rnd::target_pool pool(textures());
	pool.begin_frame();
	const auto first = pool.take(depth({ 64, 32 }));
	pool.set_written(first, res::tag::null, { 0, 0, 64, 32 });
	pool.give_back(first);
	auto wanted = depth({ 64, 32 });
	wanted.output = &texture;
	const auto second = pool.take(wanted);
	BOOST_TEST(second == first);
	pool.give_back(second);
	BOOST_TEST(pool.size() == 1u);
}

// Pools on one texture manager use the same names: a texture of another size there is not taken for this pool's.
BOOST_AUTO_TEST_CASE(ANameTakenByAnotherTexture_GivesNoTarget)
{
	rnd::target_pool one(textures());
	one.begin_frame();
	const auto made = one.take(depth({ 64, 32 }));
	BOOST_REQUIRE(made != rnd::target_pool::none);
	rnd::target_pool other(textures());
	other.begin_frame();
	BOOST_TEST(other.take(depth({ 128, 32 })) == rnd::target_pool::none);
	BOOST_TEST(other.size() == 0u);
	BOOST_CHECK(one.texture(made));
	one.give_back(made);
}

BOOST_AUTO_TEST_SUITE_END()
