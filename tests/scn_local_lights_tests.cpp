#include <boost/test/unit_test.hpp>
#include <snk/scene/scn_light_picking.h>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace
{
	using scn::detail::placed_light;

	placed_light light_at(const glm::vec3& position, float range)
	{
		return *scn::detail::light_in_world(scn::point_light{ .range = range }, glm::translate(glm::mat4{ 1.f }, position));
	}

	// What the shader makes of the cone at `degrees` from the axis.
	float cone_at(const placed_light& light, float degrees)
	{
		const float part = std::clamp(std::cos(glm::radians(degrees)) * light.cone_scale + light.cone_offset, 0.f, 1.f);
		return part * part;
	}

	// Looks along -Z from the origin, 90 degrees wide, to 100.
	ds::frustum view()
	{
		return ds::frustum_from(glm::perspective(glm::radians(90.f), 1.f, 0.1f, 100.f));
	}
}

BOOST_AUTO_TEST_SUITE(ScnLocalLightsTests)

BOOST_AUTO_TEST_CASE(APointLight_IsWhereItsNodeIs_TimesItsIntensity_AndShinesAllAround)
{
	const glm::mat4 node = glm::scale(glm::translate(glm::mat4{ 1.f }, { 1.f, 2.f, 3.f }), glm::vec3{ 10.f });
	const auto placed = scn::detail::light_in_world(scn::point_light{ .color = { 1.f, 0.5f, 0.f, 0.f }, .intensity = 4.f, .range = 7.f }, node);
	BOOST_REQUIRE(placed);
	BOOST_TEST((placed->position == glm::vec3{ 1.f, 2.f, 3.f }));
	BOOST_TEST((placed->color == glm::vec3{ 1.f, 0.5f, 0.f }));
	BOOST_TEST(placed->intensity == 4.f);
	BOOST_TEST(placed->range == 7.f);
	for (const float degrees : { 0.f, 90.f, 180.f }) BOOST_TEST(cone_at(*placed, degrees) == 1.f);
}

BOOST_AUTO_TEST_CASE(ASpotLight_ShinesAlongTheMinusZOfItsNode_WholeToTheInnerAngle_NothingPastTheOuter)
{
	const glm::mat4 looks_down = glm::rotate(glm::mat4{ 1.f }, glm::radians(-90.f), glm::vec3{ 1.f, 0.f, 0.f });
	const auto placed = scn::detail::light_in_world(scn::spot_light{ .inner_angle = 20.f, .outer_angle = 40.f }, looks_down);
	BOOST_REQUIRE(placed);
	BOOST_TEST(glm::distance(placed->direction, glm::vec3{ 0.f, -1.f, 0.f }) < 1e-5f);
	BOOST_TEST(cone_at(*placed, 0.f) == 1.f);
	BOOST_TEST(cone_at(*placed, 19.9f) > 0.99f);
	BOOST_TEST(cone_at(*placed, 30.f) > 0.f);
	BOOST_TEST(cone_at(*placed, 30.f) < 1.f);
	BOOST_TEST(cone_at(*placed, 40.1f) == 0.f);
}

BOOST_AUTO_TEST_CASE(AnInnerAngleWiderThanTheOuter_IsASharpEdge)
{
	const auto placed = scn::detail::light_in_world(scn::spot_light{ .inner_angle = 60.f, .outer_angle = 30.f }, glm::mat4{ 1.f });
	BOOST_REQUIRE(placed);
	BOOST_TEST(cone_at(*placed, 29.f) == 1.f);
	BOOST_TEST(cone_at(*placed, 31.f) == 0.f);
}

BOOST_AUTO_TEST_CASE(ALightWithoutARangeOrAnIntensity_LightsNothing)
{
	const glm::mat4 node{ 1.f };
	for (const float bad : { 0.f, -1.f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN() }) {
		BOOST_TEST_CONTEXT(bad) {
			BOOST_TEST(!scn::detail::light_in_world(scn::point_light{ .range = bad }, node));
			BOOST_TEST(!scn::detail::light_in_world(scn::point_light{ .intensity = bad }, node));
			BOOST_TEST(!scn::detail::light_in_world(scn::spot_light{ .range = bad }, node));
		}
	}
	BOOST_TEST(!scn::detail::light_in_world(scn::spot_light{ .outer_angle = 0.f }, node));
}

BOOST_AUTO_TEST_CASE(ALightWithANumberThatIsNone_LightsNothing)
{
	const glm::mat4 node{ 1.f };
	for (const float bad : { std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN() }) {
		BOOST_TEST_CONTEXT(bad) {
			BOOST_TEST(!scn::detail::light_in_world(scn::point_light{ .color = { 1.f, bad, 1.f, 1.f } }, node));
			BOOST_TEST(!scn::detail::light_in_world(scn::point_light{}, glm::translate(node, { 0.f, bad, 0.f })));
			BOOST_TEST(!scn::detail::light_in_world(scn::spot_light{}, glm::translate(node, { 0.f, bad, 0.f })));
		}
	}
	// Each is a number, their product is not. Volatile: MSVC Release folds the overflow of constants and warns (C4756).
	const volatile float huge = 1e30f;
	BOOST_TEST(!scn::detail::light_in_world(scn::point_light{ .color = glm::vec4{ huge }, .intensity = huge }, node));
}

BOOST_AUTO_TEST_CASE(AVeryNarrowSpotLight_IsWholeOnItsAxis)
{
	for (const float outer : { 0.01f, 0.5f, 1.f }) {
		BOOST_TEST_CONTEXT(outer) {
			const auto placed = scn::detail::light_in_world(scn::spot_light{ .inner_angle = 0.f, .outer_angle = outer }, glm::mat4{ 1.f });
			BOOST_REQUIRE(placed);
			BOOST_TEST(cone_at(*placed, 0.f) > 0.99f);
			BOOST_TEST(cone_at(*placed, 1.1f) == 0.f);
		}
	}
}

BOOST_AUTO_TEST_CASE(ACamera_GetsTheLightsThatReachIntoItsView)
{
	const std::vector<placed_light> all{ light_at({ 0.f, 0.f, -5.f }, 1.f), light_at({ 0.f, 0.f, 5.f }, 1.f),
		// Behind the camera and beside its view, but they reach into it.
		light_at({ 0.f, 0.f, 5.f }, 6.f), light_at({ 12.f, 0.f, -10.f }, 3.f), light_at({ 20.f, 0.f, -10.f }, 3.f) };
	std::pmr::vector<placed_light> picked;
	BOOST_TEST(scn::detail::pick_lights(all, view(), glm::vec3{ 0.f }, picked) == 3u);
	BOOST_REQUIRE_EQUAL(picked.size(), 3u);
	BOOST_TEST(picked[0].range == 1.f);
	BOOST_TEST(picked[1].range == 6.f);
	BOOST_TEST(picked[2].position.x == 12.f);
}

BOOST_AUTO_TEST_CASE(PastTheLimit_ThoseThatReachNearestAreTaken_InTheirOwnOrder)
{
	constexpr std::size_t limit = rnd::lights_params::MAX_LIGHT_COUNT;
	std::vector<placed_light> all;
	for (std::size_t i = 0; i < limit + 3; ++i) all.push_back(light_at({ 0.f, 0.f, -50.f + static_cast<float>(i) }, 1.f));
	// The furthest, and the one whose light comes nearest.
	all.push_back(light_at({ 0.f, 0.f, -80.f }, 75.f));
	std::pmr::vector<placed_light> picked;
	BOOST_TEST(scn::detail::pick_lights(all, view(), glm::vec3{ 0.f }, picked) == all.size());
	BOOST_REQUIRE_EQUAL(picked.size(), limit);
	BOOST_TEST(picked.front().position.z == -46.f);
	BOOST_TEST(picked[limit - 2].position.z == -36.f);
	BOOST_TEST(picked.back().range == 75.f);
}

BOOST_AUTO_TEST_SUITE_END()
