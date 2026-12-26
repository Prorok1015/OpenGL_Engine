#include <boost/test/unit_test.hpp>
#include <snk/scene/scn_light_direction.h>

#include <glm/gtc/matrix_transform.hpp>

namespace
{
	const glm::vec4 k_down{ 0.f, -1.f, 0.f, 0.f };

	bool near_to(const glm::vec4& a, const glm::vec4& b) { return glm::length(a - b) < 1e-5f; }

	glm::mat4 quarter_turn_about_z() { return glm::rotate(glm::mat4{ 1.f }, glm::radians(90.f), glm::vec3{ 0.f, 0.f, 1.f }); }
}

BOOST_AUTO_TEST_SUITE(ScnLightDirection)

BOOST_AUTO_TEST_CASE(ANodeThatIsNotTurned_LeavesTheDirectionAsWritten)
{
	const glm::mat4 moved = glm::translate(glm::mat4{ 1.f }, glm::vec3{ 5.f, 2.f, 1.f });
	BOOST_CHECK(near_to(scn::light_direction_in_world(k_down, moved), k_down));
}

BOOST_AUTO_TEST_CASE(TheTurnOfTheNodeAndOfItsParents_TurnsTheLight_AndScaleDoesNot)
{
	const glm::vec4 turned{ 1.f, 0.f, 0.f, 0.f };
	BOOST_CHECK(near_to(scn::light_direction_in_world(k_down, quarter_turn_about_z()), turned));
	const glm::mat4 child = glm::scale(quarter_turn_about_z(), glm::vec3{ 3.f, 0.5f, 2.f });
	BOOST_CHECK(near_to(scn::light_direction_in_world(k_down, child), turned));
}

BOOST_AUTO_TEST_CASE(AMirroredNode_MirrorsItsLight)
{
	const glm::mat4 mirrored = glm::scale(glm::mat4{ 1.f }, glm::vec3{ 2.f, -3.f, 1.f });
	BOOST_CHECK(near_to(scn::light_direction_in_world(k_down, mirrored), -k_down));
}

BOOST_AUTO_TEST_CASE(AFlatNode_LeavesTheDirectionAsWritten)
{
	const glm::mat4 flat = glm::scale(quarter_turn_about_z(), glm::vec3{ 1.f, 0.f, 1.f });
	BOOST_CHECK(near_to(scn::light_direction_in_world(k_down, flat), k_down));
}

BOOST_AUTO_TEST_SUITE_END()
