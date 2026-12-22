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
		return { .name = "depth", .format = format::D32, .usage = usage::depth_target, .size = size, .sampling = {} };
	}

	static rnd::target_pool::request color(glm::ivec2 size)
	{
		return { .name = "accum", .format = format::RGBA16F, .usage = usage::color_target | usage::sampled, .size = size, .sampling = {} };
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
	pool.give_back(first, true);
	pool.give_back(second, true);

	pool.begin_frame();
	const auto again = pool.take(depth({ 64, 32 }));
	BOOST_CHECK(pool.texture(again) == handle);
	pool.give_back(again, true);
	BOOST_TEST(pool.size() == 2u);
}

BOOST_AUTO_TEST_CASE(AnotherSizeFormatOrSampling_IsAnotherTarget)
{
	rnd::target_pool pool(textures());
	pool.begin_frame();
	pool.give_back(pool.take(depth({ 64, 32 })), true);
	pool.give_back(pool.take(depth({ 32, 64 })), true);
	pool.give_back(pool.take(color({ 64, 32 })), true);
	auto linear = color({ 64, 32 });
	linear.sampling.min = rnd::driver::texture_header::FILTERING::LINEAR;
	pool.give_back(pool.take(linear), true);
	BOOST_TEST(pool.size() == 4u);
}

BOOST_AUTO_TEST_CASE(ATargetNobodyTakes_IsFreedAfterTheGracePeriod_AndItsBytesAreCounted)
{
	const std::uint64_t before = textures().stats().bytes;
	rnd::target_pool pool(textures());
	pool.begin_frame();
	pool.give_back(pool.take(depth({ 64, 32 })), true);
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
		pool.give_back(pool.take(depth({ width, 100 })), true);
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
	pool.give_back(pool.take(depth({ 64, 32 })), true);
	pool.give_back(pool.take(depth({ 128, 128 })), true);
	const std::uint64_t generation = textures().generation();
	for (int i = 0; i < 20; ++i) {
		pool.begin_frame();
		pool.give_back(pool.take(depth({ 64, 32 })), true);
		pool.give_back(pool.take(depth({ 128, 128 })), true);
	}
	BOOST_TEST(pool.size() == 2u);
	BOOST_TEST(textures().generation() == generation);
}

BOOST_AUTO_TEST_CASE(ATargetHoldsWhatAViewWroteInThisFrameOnly)
{
	rnd::target_pool pool(textures());
	pool.begin_frame();
	const auto first = pool.take(depth({ 64, 32 }));
	BOOST_TEST(!pool.holds_this_frame(first));
	pool.give_back(first, false);
	const auto second = pool.take(depth({ 64, 32 }));
	BOOST_TEST(!pool.holds_this_frame(second));
	pool.give_back(second, true);
	const auto third = pool.take(depth({ 64, 32 }));
	BOOST_TEST(pool.holds_this_frame(third));
	pool.give_back(third, true);

	pool.begin_frame();
	const auto next_frame = pool.take(depth({ 64, 32 }));
	BOOST_TEST(!pool.holds_this_frame(next_frame));
	pool.give_back(next_frame, true);
}

BOOST_AUTO_TEST_SUITE_END()
