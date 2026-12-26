#include <boost/test/unit_test.hpp>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/scene/level/scn_shadow_fit.h>

#include <glm/gtc/matrix_transform.hpp>

#include <cmath>

namespace
{
	const glm::mat4 k_projection = glm::perspective(glm::radians(60.f), 1.f, 0.1f, 1000.f);
	const glm::mat4 k_view = glm::lookAt(glm::vec3{ 0, 2, 0 }, glm::vec3{ 0, 2, -1 }, glm::vec3{ 0, 1, 0 });
	const glm::vec3 k_down{ 0.f, -1.f, 0.f };

	bool covers(const glm::mat4& clip, const glm::vec3& point)
	{
		const glm::vec4 at = clip * glm::vec4{ point, 1.f };
		const glm::vec3 ndc = glm::vec3{ at } / at.w;
		return std::abs(ndc.x) <= 1.f && std::abs(ndc.y) <= 1.f && std::abs(ndc.z) <= 1.f;
	}
}

BOOST_AUTO_TEST_SUITE(ScnShadowFit)

BOOST_AUTO_TEST_CASE(TheCameraViewUpToTheDistance_IsInTheMap)
{
	const auto fit = scn::detail::fit_shadow(k_view, k_projection, k_down, 20.f);
	BOOST_REQUIRE(fit.has_value());
	const glm::mat4 clip = fit->projection() * fit->view;
	BOOST_CHECK(covers(clip, { 0, 2, -0.2f }));
	BOOST_CHECK(covers(clip, { 10, 2, -19 }));
	BOOST_CHECK(covers(clip, { -10, -8, -19 }));
}

BOOST_AUTO_TEST_CASE(ATreeAboveAndBehindTheCamera_CastsOnceTheNearPlaneIsPulledBack)
{
	const auto fit = scn::detail::fit_shadow(k_view, k_projection, k_down, 20.f);
	BOOST_REQUIRE(fit.has_value());
	const glm::vec3 treetop{ 0.f, 100.f, -5.f };
	BOOST_CHECK(!covers(fit->projection() * fit->view, treetop));
	const float highest = (fit->view * glm::vec4{ treetop, 1.f }).z;
	BOOST_CHECK(covers(fit->projection(highest + 0.5f) * fit->view, treetop));
}

BOOST_AUTO_TEST_CASE(ACasterPastThePullLimit_IsLeftOutOfTheMap)
{
	const auto fit = scn::detail::fit_shadow(k_view, k_projection, k_down, 20.f);
	BOOST_REQUIRE(fit.has_value());
	const glm::vec3 far_up{ 0.f, 500.f, -5.f };
	const float highest = (fit->view * glm::vec4{ far_up, 1.f }).z;
	BOOST_CHECK(!covers(fit->projection(highest + 0.5f) * fit->view, far_up));
}

BOOST_AUTO_TEST_CASE(WalkingAndTurningFarFromTheOrigin_KeepsTheSizeOfTheMap)
{
	for (const float near_distance : { 0.1f, 0.0001f }) {
		const glm::mat4 projection = glm::perspective(glm::radians(60.f), 16.f / 9.f, near_distance, 1000.f);
		const auto first = scn::detail::fit_shadow(k_view, projection, k_down, 20.f);
		BOOST_REQUIRE(first.has_value());
		int changed = 0;
		for (int step = 0; step < 200; ++step) {
			const glm::vec3 eye{ 2000.f + 0.37f * step, 2.f, -1500.f - 0.11f * step };
			const glm::vec3 ahead{ std::sin(0.031f * step), -0.2f, -std::cos(0.031f * step) };
			const auto fit = scn::detail::fit_shadow(glm::lookAt(eye, eye + ahead, glm::vec3{ 0, 1, 0 }), projection, k_down, 20.f);
			changed += !fit || fit->radius != first->radius ? 1 : 0;
		}
		BOOST_TEST(changed == 0);
	}
}

BOOST_AUTO_TEST_CASE(ASmallMoveOfTheCamera_KeepsTheTexelsInPlace)
{
	const std::uint32_t side = 1024;
	const auto texel_of_origin = [side](const glm::mat4& camera) {
		const auto fit = scn::detail::fit_shadow(camera, k_projection, k_down, 20.f);
		BOOST_REQUIRE(fit.has_value());
		const rnd::shadow_view_t shadow{ fit->view, fit->projection() };
		const glm::vec4 origin = shadow.projection_on(side) * shadow.view * glm::vec4{ 0, 0, 0, 1 };
		return glm::vec2{ origin } * (0.5f * static_cast<float>(side));
	};
	const glm::mat4 moved = glm::lookAt(glm::vec3{ 0.003f, 2, 0 }, glm::vec3{ 0.003f, 2, -1 }, glm::vec3{ 0, 1, 0 });
	for (const glm::vec2 at : { texel_of_origin(k_view), texel_of_origin(moved) }) {
		BOOST_CHECK_SMALL(at.x - std::round(at.x), 1e-2f);
		BOOST_CHECK_SMALL(at.y - std::round(at.y), 1e-2f);
	}
}

BOOST_AUTO_TEST_CASE(AFarPlaneAtInfinity_CoversUpToTheDistance)
{
	const glm::mat4 endless = glm::infinitePerspective(glm::radians(60.f), 1.f, 0.1f);
	const auto fit = scn::detail::fit_shadow(k_view, endless, k_down, 20.f);
	BOOST_REQUIRE(fit.has_value());
	BOOST_CHECK_GT(fit->radius, 10.f);
	BOOST_CHECK(covers(fit->projection() * fit->view, { 10, 2, -19 }));
}

BOOST_AUTO_TEST_CASE(AFarAwayCaster_PullsTheNearPlaneNoFartherThanTenDistances)
{
	const auto fit = scn::detail::fit_shadow(k_view, k_projection, k_down, 20.f);
	BOOST_REQUIRE(fit.has_value());
	BOOST_CHECK(fit->projection(1.0e6f) == fit->projection(fit->centre.z + fit->radius + 200.f));
}

BOOST_AUTO_TEST_CASE(NoDirectionOrNoDistance_FitsNothing)
{
	BOOST_CHECK(!scn::detail::fit_shadow(k_view, k_projection, glm::vec3{ 0.f }, 20.f));
	BOOST_CHECK(!scn::detail::fit_shadow(k_view, k_projection, k_down, 0.05f));
}

BOOST_AUTO_TEST_SUITE_END()
