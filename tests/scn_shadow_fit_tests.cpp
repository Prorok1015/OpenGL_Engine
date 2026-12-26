#include <boost/test/unit_test.hpp>
#include <snk/scene/level/scn_shadow_fit.h>

#include <glm/gtc/matrix_transform.hpp>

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
	const glm::vec3 treetop{ 0.f, 500.f, -5.f };
	BOOST_CHECK(!covers(fit->projection() * fit->view, treetop));
	const float highest = (fit->view * glm::vec4{ treetop, 1.f }).z;
	BOOST_CHECK(covers(fit->projection(highest + 0.5f) * fit->view, treetop));
}

BOOST_AUTO_TEST_CASE(ASmallMoveOfTheCamera_KeepsTheTexelsInPlace)
{
	const auto before = scn::detail::fit_shadow(k_view, k_projection, k_down, 20.f);
	const glm::mat4 moved = glm::lookAt(glm::vec3{ 0.003f, 2, 0 }, glm::vec3{ 0.003f, 2, -1 }, glm::vec3{ 0, 1, 0 });
	const auto after = scn::detail::fit_shadow(moved, k_projection, k_down, 20.f);
	BOOST_REQUIRE(before && after);
	BOOST_CHECK_EQUAL(before->radius, after->radius);
	const float texel = 2.f * before->radius / static_cast<float>(scn::detail::k_shadow_resolution);
	const float across = (after->centre.x - before->centre.x) / texel;
	BOOST_CHECK_SMALL(across - std::round(across), 1e-2f);
}

BOOST_AUTO_TEST_CASE(NoDirectionOrNoDistance_FitsNothing)
{
	BOOST_CHECK(!scn::detail::fit_shadow(k_view, k_projection, glm::vec3{ 0.f }, 20.f));
	BOOST_CHECK(!scn::detail::fit_shadow(k_view, k_projection, k_down, 0.05f));
}

BOOST_AUTO_TEST_SUITE_END()
