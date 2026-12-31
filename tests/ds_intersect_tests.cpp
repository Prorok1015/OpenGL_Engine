#include <boost/test/unit_test.hpp>
#include <snk/common/ds/ds_aabb3.hpp>
#include <snk/common/ds/ds_bvh.hpp>
#include <snk/common/ds/ds_intersect.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <random>
#include <vector>

namespace {
constexpr float k_eps = 1e-4f;

bool near(const glm::vec3& a, const glm::vec3& b) { return glm::length(a - b) <= k_eps; }
}

BOOST_AUTO_TEST_SUITE(DsAabb3Tests)

BOOST_AUTO_TEST_CASE(ADefaultBox_IsEmpty_AndChangesNothingItIsExpandedBy)
{
	ds::aabb3 box;
	BOOST_TEST(box.empty());
	ds::expand(box, ds::aabb3{});
	BOOST_TEST(box.empty());
	ds::expand(box, glm::vec3{ 1.f, 2.f, 3.f });
	BOOST_TEST(!box.empty());
	BOOST_TEST((box.min == glm::vec3{ 1.f, 2.f, 3.f }));
	BOOST_TEST((box.max == glm::vec3{ 1.f, 2.f, 3.f }));
	ds::expand(box, ds::aabb3{});
	BOOST_TEST((box.max == glm::vec3{ 1.f, 2.f, 3.f }));
}

BOOST_AUTO_TEST_CASE(ExpandByABox_TakesTheUnion)
{
	ds::aabb3 a{ { 0.f, 0.f, 0.f }, { 1.f, 1.f, 1.f } };
	ds::expand(a, ds::aabb3{ { -1.f, 0.5f, 0.f }, { 0.5f, 3.f, 0.5f } });
	BOOST_TEST((a.min == glm::vec3{ -1.f, 0.f, 0.f }));
	BOOST_TEST((a.max == glm::vec3{ 1.f, 3.f, 1.f }));
}

BOOST_AUTO_TEST_CASE(IntersectsAndContains_TouchingCounts_EmptyNeverIntersects)
{
	const ds::aabb3 a{ { 0.f, 0.f, 0.f }, { 1.f, 1.f, 1.f } };
	BOOST_TEST(ds::intersects(a, ds::aabb3{ { 1.f, 1.f, 1.f }, { 2.f, 2.f, 2.f } }));
	BOOST_TEST(!ds::intersects(a, ds::aabb3{ { 1.1f, 0.f, 0.f }, { 2.f, 1.f, 1.f } }));
	BOOST_TEST(!ds::intersects(a, ds::aabb3{}));
	BOOST_TEST(!ds::intersects(ds::aabb3{}, ds::aabb3{}));
	BOOST_TEST(ds::contains(a, glm::vec3{ 0.5f }));
	BOOST_TEST(ds::contains(a, glm::vec3{ 1.f }));
	BOOST_TEST(!ds::contains(a, glm::vec3{ 1.01f, 0.5f, 0.5f }));
}

BOOST_AUTO_TEST_CASE(SurfaceArea_OfABoxAndOfNothing)
{
	BOOST_TEST(ds::surface_area(ds::aabb3{ { 0.f, 0.f, 0.f }, { 1.f, 2.f, 3.f } }) == 2.f * (2.f + 6.f + 3.f));
	BOOST_TEST(ds::surface_area(ds::aabb3{}) == 0.f);
	BOOST_TEST(ds::surface_area(ds::aabb3{ { 1.f, 1.f, 1.f }, { 1.f, 1.f, 1.f } }) == 0.f);
}

BOOST_AUTO_TEST_CASE(Transformed_IsTheBoxOfTheTransformedCorners)
{
	const ds::aabb3 box{ { -1.f, -1.f, -1.f }, { 1.f, 1.f, 1.f } };
	const glm::mat4 turn = glm::rotate(glm::mat4{ 1.f }, glm::radians(45.f), glm::vec3{ 0.f, 0.f, 1.f });
	const ds::aabb3 turned = ds::transformed(box, turn);
	BOOST_TEST(turned.max.x == std::sqrt(2.f), boost::test_tools::tolerance(1e-4f));
	BOOST_TEST(turned.max.z == 1.f, boost::test_tools::tolerance(1e-4f));
	const ds::aabb3 moved = ds::transformed(box, glm::translate(glm::mat4{ 1.f }, glm::vec3{ 5.f, 0.f, 0.f }));
	BOOST_TEST((moved.min == glm::vec3{ 4.f, -1.f, -1.f }));
	BOOST_TEST(ds::transformed(ds::aabb3{}, turn).empty());
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_AUTO_TEST_SUITE(DsIntersectTests)

BOOST_AUTO_TEST_CASE(RayAabb_HitsInFront_ReturnsTheEntryDistance)
{
	const ds::aabb3 box{ { -1.f, -1.f, -1.f }, { 1.f, 1.f, 1.f } };
	const ds::ray3 ray{ { 0.f, 0.f, 5.f }, { 0.f, 0.f, -1.f } };
	const auto entry = ds::ray_aabb(ray, box);
	BOOST_REQUIRE(entry.has_value());
	BOOST_TEST(*entry == 4.f, boost::test_tools::tolerance(1e-5f));
}

BOOST_AUTO_TEST_CASE(RayAabb_OriginInside_EntersAtZero)
{
	const ds::aabb3 box{ { -1.f, -1.f, -1.f }, { 1.f, 1.f, 1.f } };
	const auto entry = ds::ray_aabb(ds::ray3{ { 0.f, 0.f, 0.f }, { 1.f, 0.f, 0.f } }, box);
	BOOST_REQUIRE(entry.has_value());
	BOOST_TEST(*entry == 0.f);
}

BOOST_AUTO_TEST_CASE(RayAabb_MissesBesideBehindAndBeyondTheMaxDistance)
{
	const ds::aabb3 box{ { -1.f, -1.f, -1.f }, { 1.f, 1.f, 1.f } };
	BOOST_TEST(!ds::ray_aabb(ds::ray3{ { 2.f, 0.f, 5.f }, { 0.f, 0.f, -1.f } }, box).has_value());
	BOOST_TEST(!ds::ray_aabb(ds::ray3{ { 0.f, 0.f, 5.f }, { 0.f, 0.f, 1.f } }, box).has_value());
	BOOST_TEST(!ds::ray_aabb(ds::ray3{ { 0.f, 0.f, 5.f }, { 0.f, 0.f, -1.f } }, box, 3.f).has_value());
	BOOST_TEST(ds::ray_aabb(ds::ray3{ { 0.f, 0.f, 5.f }, { 0.f, 0.f, -1.f } }, box, 4.f).has_value());
	BOOST_TEST(!ds::ray_aabb(ds::ray3{ { 0.f, 0.f, 5.f }, { 0.f, 0.f, -1.f } }, ds::aabb3{}).has_value());
}

BOOST_AUTO_TEST_CASE(RayAabb_AnAxisAlignedRayOnAFacePlane_CountsAsTouching_OneOffThePlaneMisses)
{
	const ds::aabb3 box{ { -1.f, -1.f, -1.f }, { 1.f, 1.f, 1.f } };
	// y == 1 is the top face's plane and the direction has no y: the slab test must not turn that into NaN and lose the hit.
	BOOST_TEST(ds::ray_aabb(ds::ray3{ { -5.f, 1.f, 0.f }, { 1.f, 0.f, 0.f } }, box).has_value());
	BOOST_TEST(!ds::ray_aabb(ds::ray3{ { -5.f, 1.0001f, 0.f }, { 1.f, 0.f, 0.f } }, box).has_value());
}

// #1350: an axis the direction does not move along keeps an infinite reciprocal with the sign of its zero, and an
// axis-aligned ray hits what it hit before.
BOOST_AUTO_TEST_CASE(Ray3_AnAxisAlignedDirection_HasSignedInfiniteReciprocals_AndTheSameHits)
{
	const float inf = std::numeric_limits<float>::infinity();
	const ds::ray3 down{ { 0.f, 0.f, 5.f }, { 0.f, -0.f, -2.f } };
	BOOST_TEST(down.inv_direction.x == inf);
	BOOST_TEST(down.inv_direction.y == -inf);
	BOOST_TEST(down.inv_direction.z == -0.5f);
	BOOST_TEST(ds::reciprocal(4.f) == 0.25f);
	BOOST_TEST(std::isnan(ds::reciprocal(std::numeric_limits<float>::quiet_NaN())));

	const ds::aabb3 box{ { -1.f, -1.f, -1.f }, { 1.f, 1.f, 1.f } };
	const auto entry = ds::ray_aabb(down, box);
	BOOST_REQUIRE(entry.has_value());
	BOOST_TEST(*entry == 2.f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(!ds::ray_aabb(ds::ray3{ { 1.5f, 0.f, 5.f }, { 0.f, 0.f, -1.f } }, box).has_value());

	const auto hit = ds::ray_triangle(down.origin, down.direction, { -1.f, -1.f, 0.f }, { 1.f, -1.f, 0.f },
		{ 0.f, 1.f, 0.f });
	BOOST_REQUIRE(hit.has_value());
	BOOST_TEST(hit->t == 2.5f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(!ds::ray_triangle(down.origin, down.direction, { 0.f, 0.f, 0.f }, { 1.f, 0.f, 0.f }, { 2.f, 0.f, 0.f })
		.has_value());
}

BOOST_AUTO_TEST_CASE(RayAabb_ADiagonalRayThroughACorner)
{
	const ds::aabb3 box{ { 0.f, 0.f, 0.f }, { 1.f, 1.f, 1.f } };
	BOOST_TEST(ds::ray_aabb(ds::ray3{ { -1.f, -1.f, -1.f }, glm::normalize(glm::vec3{ 1.f, 1.f, 1.f }) }, box).has_value());
}

BOOST_AUTO_TEST_CASE(RayTriangle_Hit_GivesDistanceAndBarycentrics)
{
	const glm::vec3 a{ 0.f, 0.f, 0.f };
	const glm::vec3 b{ 4.f, 0.f, 0.f };
	const glm::vec3 c{ 0.f, 4.f, 0.f };
	const glm::vec3 origin{ 1.f, 2.f, 3.f };
	const auto hit = ds::ray_triangle(origin, { 0.f, 0.f, -1.f }, a, b, c);
	BOOST_REQUIRE(hit.has_value());
	BOOST_TEST(hit->t == 3.f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(hit->u == 0.25f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(hit->v == 0.5f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(near((1.f - hit->u - hit->v) * a + hit->u * b + hit->v * c, glm::vec3{ 1.f, 2.f, 0.f }));
	BOOST_TEST(!hit->back_face);
}

BOOST_AUTO_TEST_CASE(RayTriangle_FromBehind_IsABackFace_AndCullingDropsIt)
{
	const glm::vec3 a{ 0.f, 0.f, 0.f };
	const glm::vec3 b{ 4.f, 0.f, 0.f };
	const glm::vec3 c{ 0.f, 4.f, 0.f };
	const auto behind = ds::ray_triangle({ 1.f, 1.f, -3.f }, { 0.f, 0.f, 1.f }, a, b, c);
	BOOST_REQUIRE(behind.has_value());
	BOOST_TEST(behind->back_face);
	BOOST_TEST(!ds::ray_triangle({ 1.f, 1.f, -3.f }, { 0.f, 0.f, 1.f }, a, b, c, true).has_value());
	BOOST_TEST(ds::ray_triangle({ 1.f, 1.f, 3.f }, { 0.f, 0.f, -1.f }, a, b, c, true).has_value());
}

BOOST_AUTO_TEST_CASE(RayTriangle_MissesOutsideParallelBehindAndBeyondTheMax)
{
	const glm::vec3 a{ 0.f, 0.f, 0.f };
	const glm::vec3 b{ 4.f, 0.f, 0.f };
	const glm::vec3 c{ 0.f, 4.f, 0.f };
	BOOST_TEST(!ds::ray_triangle({ 3.f, 3.f, 1.f }, { 0.f, 0.f, -1.f }, a, b, c).has_value());
	BOOST_TEST(!ds::ray_triangle({ 1.f, 1.f, 1.f }, { 1.f, 0.f, 0.f }, a, b, c).has_value());
	BOOST_TEST(!ds::ray_triangle({ 1.f, 1.f, 1.f }, { 0.f, 0.f, 1.f }, a, b, c).has_value());
	BOOST_TEST(!ds::ray_triangle({ 1.f, 1.f, 3.f }, { 0.f, 0.f, -1.f }, a, b, c, false, 2.f).has_value());
	BOOST_TEST(!ds::ray_triangle({ 1.f, 1.f, 3.f }, { 0.f, 0.f, -1.f }, a, a, a).has_value());
}

// Meshes for the rays at the seams, where two triangles decide about one ray.
struct seam_mesh
{
	using triangle = std::array<glm::vec3, 3>;
	std::vector<ds::bvh<triangle>::item> items;
	// The corners of the triangles and the middles of their edges.
	std::vector<glm::vec3> seams;

	void add(const glm::vec3& a, const glm::vec3& b, const glm::vec3& c)
	{
		if (a == b || b == c || c == a) return;
		ds::aabb3 box;
		for (const glm::vec3& point : { a, b, c }) ds::expand(box, point);
		// Each starts at another corner than its neighbour, as in a mesh of a person.
		const std::array<triangle, 3> turned{ triangle{ a, b, c }, triangle{ b, c, a }, triangle{ c, a, b } };
		items.push_back({ box, turned[items.size() % 3] });
		seams.insert(seams.end(), { a, (a + b) * 0.5f, (b + c) * 0.5f, (c + a) * 0.5f });
	}

	void add_quads(const std::vector<glm::vec3>& points, std::uint32_t rows, std::uint32_t row, bool closed)
	{
		for (std::uint32_t y = 0; y + 1 < rows; ++y) {
			for (std::uint32_t x = 0; x + (closed ? 0u : 1u) < row; ++x) {
				const std::uint32_t next = (x + 1) % row;
				add(points[y * row + x], points[y * row + next], points[(y + 1) * row + next]);
				add(points[y * row + x], points[(y + 1) * row + next], points[(y + 1) * row + x]);
			}
		}
	}
};

// A ball around the origin; `scale` with a negative side turns its triangles inside out.
seam_mesh seam_ball(const glm::vec3& scale)
{
	constexpr std::uint32_t rings = 14;
	constexpr std::uint32_t sides = 24;
	std::vector<glm::vec3> points;
	for (std::uint32_t ring = 0; ring < rings; ++ring) {
		const float down = glm::pi<float>() * static_cast<float>(ring) / static_cast<float>(rings - 1);
		for (std::uint32_t side = 0; side < sides; ++side) {
			const float around = glm::two_pi<float>() * static_cast<float>(side) / static_cast<float>(sides);
			const bool pole = ring == 0 || ring + 1 == rings;
			points.push_back(scale * (pole ? glm::vec3{ 0.f, ring == 0 ? 1.f : -1.f, 0.f }
				: glm::vec3{ std::sin(down) * std::cos(around), std::cos(down), std::sin(down) * std::sin(around) }));
		}
	}
	seam_mesh out;
	out.add_quads(points, rings, sides, true);
	return out;
}

std::optional<ds::triangle_hit> nearest_hit(const ds::bvh<seam_mesh::triangle>& tree, const ds::ray3& ray)
{
	std::optional<ds::triangle_hit> best;
	const float unlimited = std::numeric_limits<float>::infinity();
	tree.traverse_ray(ray, unlimited, [&](std::uint32_t, const seam_mesh::triangle& face, float) {
		if (const auto hit = ds::ray_triangle(ray.origin, ray.direction, face[0], face[1], face[2], false, best ? best->t : unlimited)) best = hit;
		return ds::bvh_ray_action{ best ? best->t : unlimited, false };
	});
	return best;
}

constexpr std::array k_tilts{ glm::vec3{ 0.f }, glm::vec3{ 0.3f, -0.2f, 0.25f }, glm::vec3{ -0.25f, 0.3f, 0.2f }, glm::vec3{ 0.2f, 0.25f, -0.3f } };

// None slips between two triangles and comes out at the far side. Compilers that fuse a multiplication and an addition round
// these numbers in their own way.
BOOST_AUTO_TEST_CASE(RayTriangle_AtTheSeamsOfAClosedMesh_NeverSlipsThrough)
{
	for (const glm::vec3& scale : { glm::vec3{ 0.5f }, glm::vec3{ -0.5f, 0.5f, 0.5f }, glm::vec3{ 3.f, -0.7f, 1.3f } }) {
		const bool inside_out = scale.x * scale.y * scale.z < 0.f;
		const seam_mesh ball = seam_ball(scale);
		const ds::bvh<seam_mesh::triangle> tree(ball.items);
		int from_outside = 0;
		int from_inside = 0;
		for (const glm::vec3& target : ball.seams) {
			for (const glm::vec3& tilt : k_tilts) {
				const glm::vec3 inwards = glm::normalize(tilt - glm::normalize(target / (scale * scale)));
				const auto outer = nearest_hit(tree, { target - inwards * 5.f, inwards });
				if (!outer || outer->back_face != inside_out) ++from_outside;
				const glm::vec3 within = tilt * scale;
				const auto inner = nearest_hit(tree, { within, glm::normalize(target - within) });
				if (!inner || inner->back_face == inside_out) ++from_inside;
			}
		}
		BOOST_TEST_CONTEXT("scale " << scale.x << ' ' << scale.y << ' ' << scale.z << ", " << ball.seams.size() << " seams") {
			BOOST_TEST(ball.seams.size() > 2000u);
			BOOST_TEST(from_outside == 0);
			BOOST_TEST(from_inside == 0);
		}
	}
}

// The t of a hit as the limit of the next ray finds that hit again: a search keeps the nearest one this way.
BOOST_AUTO_TEST_CASE(RayTriangle_WithItsOwnDistanceAsTheLimit_HitsAgain)
{
	const seam_mesh ball = seam_ball({ 3.f, 0.7f, 1.3f });
	int hits = 0;
	int lost = 0;
	for (const auto& [box, face] : ball.items) {
		const glm::vec3 middle = (face[0] + face[1] + face[2]) / 3.f;
		for (const glm::vec3& tilt : k_tilts) {
			const glm::vec3 direction = glm::normalize(tilt - glm::normalize(middle));
			const glm::vec3 origin = middle - direction * 5.f;
			const auto hit = ds::ray_triangle(origin, direction, face[0], face[1], face[2]);
			if (!hit) continue;
			++hits;
			if (!ds::ray_triangle(origin, direction, face[0], face[1], face[2], false, hit->t)) ++lost;
		}
	}
	BOOST_TEST(hits > 1000);
	BOOST_TEST(lost == 0);
}

BOOST_AUTO_TEST_CASE(RayTriangle_AtTheSeamsOfAGround_NeverFallsThrough)
{
	constexpr std::uint32_t side = 25;
	std::vector<glm::vec3> points;
	for (std::uint32_t z = 0; z < side; ++z) {
		for (std::uint32_t x = 0; x < side; ++x) {
			const glm::vec2 at{ 0.37f * static_cast<float>(x) - 4.44f, 0.37f * static_cast<float>(z) - 4.44f };
			points.push_back({ at.x, 0.3f * std::sin(at.x) * std::cos(1.7f * at.y), at.y });
		}
	}
	seam_mesh ground;
	ground.add_quads(points, side, side, false);
	const ds::bvh<seam_mesh::triangle> tree(ground.items);
	int fell = 0;
	for (const glm::vec3& target : ground.seams) {
		// Past the rim there is nothing to hit.
		if (std::max(std::abs(target.x), std::abs(target.z)) > 4.3f) continue;
		for (const glm::vec3& tilt : k_tilts) {
			const glm::vec3 down = glm::normalize(glm::vec3{ tilt.x, -1.f, tilt.z });
			const auto hit = nearest_hit(tree, { target - down * 7.f, down });
			if (!hit || std::abs(hit->t - 7.f) > 1e-3f) ++fell;
		}
	}
	BOOST_TEST(fell == 0);
}

BOOST_AUTO_TEST_CASE(RayTriangle_OnAnEdgeAndAVertex_Hits)
{
	const glm::vec3 a{ 0.f, 0.f, 0.f };
	const glm::vec3 b{ 4.f, 0.f, 0.f };
	const glm::vec3 c{ 0.f, 4.f, 0.f };
	BOOST_TEST(ds::ray_triangle({ 2.f, 0.f, 1.f }, { 0.f, 0.f, -1.f }, a, b, c).has_value());
	BOOST_TEST(ds::ray_triangle({ 0.f, 0.f, 1.f }, { 0.f, 0.f, -1.f }, a, b, c).has_value());
	BOOST_TEST(ds::ray_triangle({ 2.f, 2.f, 1.f }, { 0.f, 0.f, -1.f }, a, b, c).has_value());
}

BOOST_AUTO_TEST_CASE(RayTriangle_ATinyTriangle_IsHit_AndTheDirectionsLengthDoesNotMatter)
{
	const glm::vec3 a{ 0.f, 0.f, 0.f };
	const glm::vec3 b{ 1e-3f, 0.f, 0.f };
	const glm::vec3 c{ 0.f, 1e-3f, 0.f };
	const auto unit = ds::ray_triangle({ 2e-4f, 2e-4f, 1.f }, { 0.f, 0.f, -1.f }, a, b, c);
	BOOST_REQUIRE(unit);
	BOOST_TEST(unit->t == 1.f, boost::test_tools::tolerance(1e-4f));
	const auto stretched = ds::ray_triangle({ 2e-4f, 2e-4f, 1.f }, { 0.f, 0.f, -100.f }, a, b, c);
	BOOST_REQUIRE(stretched);
	BOOST_TEST(stretched->t == 0.01f, boost::test_tools::tolerance(1e-3f));
	const auto shrunk = ds::ray_triangle({ 2e-4f, 2e-4f, 1.f }, { 0.f, 0.f, -1e-3f }, a, b, c);
	BOOST_REQUIRE(shrunk);
	BOOST_TEST(shrunk->t == 1000.f, boost::test_tools::tolerance(1e-3f));
}

BOOST_AUTO_TEST_CASE(RayTriangle_AnOriginOnTheTriangle_HitsAtZero)
{
	const auto hit = ds::ray_triangle({ 0.25f, 0.25f, 0.f }, { 0.f, 0.f, -1.f }, { 0.f, 0.f, 0.f }, { 1.f, 0.f, 0.f }, { 0.f, 1.f, 0.f });
	BOOST_REQUIRE(hit);
	BOOST_TEST(hit->t == 0.f, boost::test_tools::tolerance(1e-6f));
}

BOOST_AUTO_TEST_CASE(RayTriangle_ADegenerateTriangle_IsNeverHit)
{
	BOOST_TEST(!ds::ray_triangle({ 0.f, 0.f, 1.f }, { 0.f, 0.f, -1.f }, { 0.f, 0.f, 0.f }, { 1.f, 0.f, 0.f }, { 2.f, 0.f, 0.f }));
}

BOOST_AUTO_TEST_CASE(Frustum_APointInsideTheViewIsNotOutside_AndOneOutsideIs)
{
	const glm::mat4 view = glm::lookAt(glm::vec3{ 3.f, 2.f, 20.f }, glm::vec3{ 0.f, 1.f, 0.f }, glm::vec3{ 0.f, 1.f, 0.f });
	const glm::mat4 view_projection = glm::perspective(glm::radians(55.f), 1.6f, 0.5f, 60.f) * view;
	const ds::frustum frustum = ds::frustum_from(view_projection);
	const glm::mat4 inverse = glm::inverse(view_projection);
	std::mt19937 random{ 99 };
	std::uniform_real_distribution<float> clip{ -1.4f, 1.4f };
	int inside = 0;
	for (int i = 0; i < 2000; ++i) {
		const glm::vec4 ndc{ clip(random), clip(random), clip(random), 1.f };
		glm::vec4 world = inverse * ndc;
		world /= world.w;
		const bool in_view = std::abs(ndc.x) < 0.999f && std::abs(ndc.y) < 0.999f && std::abs(ndc.z) < 0.999f;
		const bool out_of_view = std::abs(ndc.x) > 1.001f || std::abs(ndc.y) > 1.001f || std::abs(ndc.z) > 1.001f;
		const ds::aabb3 point{ glm::vec3(world), glm::vec3(world) };
		const ds::frustum_test test = ds::test_frustum(frustum, point);
		if (in_view) {
			++inside;
			BOOST_REQUIRE(test == ds::frustum_test::inside);
		}
		if (out_of_view) BOOST_REQUIRE(test == ds::frustum_test::outside);
	}
	BOOST_TEST(inside > 100);
}

BOOST_AUTO_TEST_CASE(Frustum_ClassifiesBoxesAgainstAPerspectiveView)
{
	const glm::mat4 view = glm::lookAt(glm::vec3{ 0.f, 0.f, 0.f }, glm::vec3{ 0.f, 0.f, -1.f }, glm::vec3{ 0.f, 1.f, 0.f });
	const glm::mat4 projection = glm::perspective(glm::radians(90.f), 1.f, 1.f, 100.f);
	const ds::frustum frustum = ds::frustum_from(projection * view);
	// In front, inside the 90 degree cone.
	BOOST_TEST((ds::test_frustum(frustum, ds::aabb3{ { -1.f, -1.f, -11.f }, { 1.f, 1.f, -9.f } }) == ds::frustum_test::inside));
	// Behind the camera, beside it, and past the far plane.
	BOOST_TEST((ds::test_frustum(frustum, ds::aabb3{ { -1.f, -1.f, 5.f }, { 1.f, 1.f, 7.f } }) == ds::frustum_test::outside));
	BOOST_TEST((ds::test_frustum(frustum, ds::aabb3{ { 50.f, -1.f, -10.f }, { 52.f, 1.f, -8.f } }) == ds::frustum_test::outside));
	BOOST_TEST((ds::test_frustum(frustum, ds::aabb3{ { -1.f, -1.f, -200.f }, { 1.f, 1.f, -150.f } }) == ds::frustum_test::outside));
	// Crossing the right side, and crossing the near plane.
	BOOST_TEST((ds::test_frustum(frustum, ds::aabb3{ { 5.f, -1.f, -10.f }, { 15.f, 1.f, -8.f } }) == ds::frustum_test::intersects));
	BOOST_TEST((ds::test_frustum(frustum, ds::aabb3{ { -0.1f, -0.1f, -2.f }, { 0.1f, 0.1f, 1.f } }) == ds::frustum_test::intersects));
	BOOST_TEST((ds::test_frustum(frustum, ds::aabb3{}) == ds::frustum_test::outside));
}

BOOST_AUTO_TEST_SUITE_END()
