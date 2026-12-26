#include <boost/test/unit_test.hpp>
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/render/geom/rnd_geometry_desc.h>
#include <snk/scene/level/scn_mesh_culling.h>

#include <glm/gtc/matrix_transform.hpp>

#include <cstring>
#include <memory>
#include <vector>

namespace
{
	// A triangle of the unit square at the origin, and a second one ten to the right.
	std::shared_ptr<rnd::geometry_desc> two_triangles()
	{
		auto out = std::make_shared<rnd::geometry_desc>();
		out->layout = { { rnd::driver::SHADER_DATA_TYPE::VEC3_F, "position" } };
		const std::vector<glm::vec3> points{ { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 10, 0, 0 }, { 11, 0, 0 }, { 10, 1, 0 } };
		out->vertices.resize(points.size() * sizeof(glm::vec3));
		std::memcpy(out->vertices.data(), points.data(), out->vertices.size());
		out->indices = { 0, 1, 2, 0, 1, 2 };
		return out;
	}

	const scn::mesh_view k_first{ .vx_begin = 0, .ind_begin = 0, .ind_end = 3 };
	const scn::mesh_view k_second{ .vx_begin = 3, .ind_begin = 3, .ind_end = 6 };

	// Sees x and y in [-2, 2] in front of the origin.
	glm::mat4 small_view()
	{
		return glm::ortho(-2.f, 2.f, -2.f, 2.f, 0.1f, 100.f) * glm::lookAt(glm::vec3{ 0, 0, 5 }, glm::vec3{ 0 }, glm::vec3{ 0, 1, 0 });
	}

	glm::mat4 moved(float x) { return glm::translate(glm::mat4{ 1.f }, glm::vec3{ x, 0, 0 }); }
}

BOOST_AUTO_TEST_SUITE(ScnMeshCulling)

BOOST_AUTO_TEST_CASE(ARangeIsOutsideByItsOwnVertices)
{
	const auto geometry = two_triangles();
	scn::detail::mesh_culler culler;
	culler.set_view(small_view());
	BOOST_CHECK(!culler.outside(geometry, k_first, glm::mat4{ 1.f }));
	BOOST_CHECK(culler.outside(geometry, k_second, glm::mat4{ 1.f }));
	BOOST_CHECK(!culler.outside(geometry, k_second, moved(-10.f)));
	BOOST_CHECK(culler.outside(geometry, k_first, moved(10.f)));
}

BOOST_AUTO_TEST_CASE(ALargeMeshIsBoxedByATask_AndDrawnUntilThen)
{
	const auto geometry = two_triangles();
	geometry->indices.clear();
	for (std::size_t i = 0; i <= scn::detail::mesh_culler::k_boxed_at_once; i += 3) {
		geometry->indices.insert(geometry->indices.end(), { 0, 1, 2 });
	}
	const scn::mesh_view all{ .vx_begin = 3, .ind_begin = 0, .ind_end = geometry->indices.size() };
	ds::task_system_config config;
	config.mode = ds::policy::manual;
	ds::task_system tasks(config);
	scn::detail::mesh_culler culler(&tasks);
	culler.set_view(small_view());

	BOOST_CHECK(!culler.outside(geometry, all, glm::mat4{ 1.f }));
	BOOST_TEST(tasks.run_one(ds::lane::compute));
	BOOST_CHECK(culler.outside(geometry, all, glm::mat4{ 1.f }));
}

BOOST_AUTO_TEST_CASE(ATinyNearDistanceAgainstAFarOne_LeavesOutNothingInView)
{
	const auto geometry = two_triangles();
	const glm::mat4 projection = glm::perspective(glm::radians(60.f), 16.f / 9.f, 0.0001f, 1000.f);
	scn::detail::mesh_culler culler;
	for (float away = 10.f; away < 1000.f; away += 10.f) {
		culler.set_view(projection * glm::lookAt(glm::vec3{ 0, 0, away }, glm::vec3{ 0 }, glm::vec3{ 0, 1, 0 }));
		BOOST_CHECK(!culler.outside(geometry, k_first, glm::mat4{ 1.f }));
	}
}

BOOST_AUTO_TEST_CASE(AMirroredOrStretchedNode_MovesTheBoxWithIt)
{
	const auto geometry = two_triangles();
	scn::detail::mesh_culler culler;
	culler.set_view(small_view());
	BOOST_CHECK(!culler.outside(geometry, k_second, glm::scale(glm::mat4{ 1.f }, glm::vec3{ 0.1f, 3.f, 1.f })));
	BOOST_CHECK(culler.outside(geometry, k_second, glm::scale(glm::mat4{ 1.f }, glm::vec3{ -1.f, 1.f, 1.f })));
}

BOOST_AUTO_TEST_CASE(WhatHasNoBox_OrNoView_IsNeverOutside)
{
	const auto geometry = two_triangles();
	scn::detail::mesh_culler culler;
	BOOST_CHECK(!culler.outside(geometry, k_second, glm::mat4{ 1.f }));
	culler.set_view(glm::mat4{ 0.f });
	BOOST_CHECK(!culler.outside(geometry, k_second, glm::mat4{ 1.f }));
	culler.set_view(small_view());
	BOOST_CHECK(!culler.outside(nullptr, k_second, glm::mat4{ 1.f }));
	BOOST_CHECK(!culler.outside(geometry, scn::mesh_view{ .vx_begin = 100, .ind_begin = 0, .ind_end = 3 }, moved(10.f)));
	auto flat = two_triangles();
	flat->layout = { { rnd::driver::SHADER_DATA_TYPE::VEC2_F, "position" } };
	BOOST_CHECK(!culler.outside(flat, k_first, moved(10.f)));
}

BOOST_AUTO_TEST_SUITE_END()
