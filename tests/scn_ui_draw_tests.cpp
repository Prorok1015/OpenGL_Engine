#include <boost/test/unit_test.hpp>
#include "scn_ui_draw.h"
#include <glm/gtc/matrix_transform.hpp>
#include <cmath>
#include <limits>

// #1636: the per-draw block of a ui_image and the pixels of a clip rect.

namespace {

bool near(const glm::vec4& a, const glm::vec4& b)
{
	const glm::vec4 d = glm::abs(a - b);
	return d.x < 1e-5f && d.y < 1e-5f && d.z < 1e-5f && d.w < 1e-5f;
}

// The UI camera: covers {0, 0}..size of the layout, y down, in a world with y up.
glm::mat4 ui_camera(glm::vec2 size)
{
	return glm::ortho(0.f, size.x, -size.y, 0.f, -1.f, 1.f);
}

constexpr glm::ivec4 k_viewport{ 30, 70, 200, 100 };

}

BOOST_AUTO_TEST_SUITE(UiDrawTests)

BOOST_AUTO_TEST_CASE(borders_are_fractions_of_the_element)
{
	scn::ui_image image;
	image.border = { 10.f, 20.f, 30.f, 5.f };
	image.uv_border = { 0.1f, 0.2f, 0.3f, 0.4f };
	image.uv_rect = { 0.5f, 0.f, 0.5f, 1.f };
	image.color = { 1.f, 0.5f, 0.25f, 0.75f };
	const auto params = scn::ui_draw::image_params(image, { 100.f, 50.f });
	BOOST_REQUIRE(params);
	BOOST_TEST(near(params->slice, { 0.1f, 0.4f, 0.3f, 0.1f }));
	BOOST_TEST(near(params->slice_uv, image.uv_border));
	BOOST_TEST(near(params->uv_rect, image.uv_rect));
	BOOST_TEST(near(params->tint, image.color));
	BOOST_TEST(params->clipped == 0u);
	BOOST_TEST(!params->texture.is_valid());
}

BOOST_AUTO_TEST_CASE(borders_wider_than_the_element_shrink_on_their_axis)
{
	scn::ui_image image;
	image.border = { 30.f, 5.f, 10.f, -5.f };
	const auto params = scn::ui_draw::image_params(image, { 20.f, 50.f });
	BOOST_REQUIRE(params);
	BOOST_TEST(near(params->slice, { 0.75f, 0.1f, 0.25f, 0.f }));
}

BOOST_AUTO_TEST_CASE(bad_numbers_draw_nothing)
{
	const float nan = std::numeric_limits<float>::quiet_NaN();
	const float infinity = std::numeric_limits<float>::infinity();
	for (const glm::vec2 size : { glm::vec2{ 0.f, 10.f }, glm::vec2{ 10.f, -1.f }, glm::vec2{ nan, 10.f }, glm::vec2{ 10.f, infinity } }) {
		BOOST_TEST(!scn::ui_draw::image_params(scn::ui_image{}, size));
	}
	scn::ui_image image;
	image.border.y = nan;
	BOOST_TEST(!scn::ui_draw::image_params(image, { 10.f, 10.f }));
}

BOOST_AUTO_TEST_CASE(a_clip_counts_from_the_bottom_of_the_viewport)
{
	// Two pixels a unit; the clip is in the upper part, 5 units below the top and 10 high.
	const auto pixels = scn::ui_draw::clip_pixels({ { 10.f, 5.f }, { 40.f, 15.f } }, ui_camera({ 100.f, 50.f }), k_viewport);
	BOOST_REQUIRE(pixels);
	BOOST_TEST((*pixels == glm::ivec4{ 30 + 20, 70 + 70, 60, 20 }));
	BOOST_TEST((*pixels == rnd::clip_rect_from_top_left({ 20, 10, 60, 20 }, k_viewport)));
}

BOOST_AUTO_TEST_CASE(neighbouring_clips_share_an_edge)
{
	const glm::mat4 camera = ui_camera({ 200.f, 100.f });
	for (const float edge : { 10.f, 10.3f, 10.7f, 33.4f }) {
		const auto left = scn::ui_draw::clip_pixels({ { 0.f, 0.f }, { edge, 100.f } }, camera, k_viewport);
		const auto right = scn::ui_draw::clip_pixels({ { edge, 0.f }, { 200.f, 100.f } }, camera, k_viewport);
		BOOST_REQUIRE(left);
		BOOST_REQUIRE(right);
		BOOST_TEST(left->x + left->z == right->x);
		// The pixels whose centres are left of the edge, as a quad that ends there fills.
		BOOST_TEST(left->z == static_cast<int>(std::ceil(edge - 0.5f)));
	}
}

BOOST_AUTO_TEST_CASE(another_camera_sees_the_clip_elsewhere)
{
	const scn::ui_clip_rect clip{ { 10.f, 5.f }, { 40.f, 15.f } };
	const glm::mat4 moved = ui_camera({ 100.f, 50.f }) * glm::translate(glm::mat4{ 1.f }, glm::vec3{ 5.f, 0.f, 0.f });
	const auto pixels = scn::ui_draw::clip_pixels(clip, moved, k_viewport);
	BOOST_REQUIRE(pixels);
	BOOST_TEST((*pixels == glm::ivec4{ 30 + 30, 70 + 70, 60, 20 }));

	const glm::mat4 turned = ui_camera({ 100.f, 50.f }) * glm::rotate(glm::mat4{ 1.f }, 0.3f, glm::vec3{ 0.f, 0.f, 1.f });
	const auto around = scn::ui_draw::clip_pixels(clip, turned, k_viewport);
	BOOST_REQUIRE(around);
	BOOST_TEST(around->w > 20);
}

BOOST_AUTO_TEST_CASE(a_clip_partly_behind_the_camera_is_no_limit)
{
	const glm::mat4 projection = glm::perspective(glm::radians(60.f), 2.f, 0.1f, 1000.f);
	// The camera stands over the clip and looks along the UI plane.
	const glm::mat4 view = glm::lookAt(glm::vec3{ 50.f, -20.f, 5.f }, glm::vec3{ 60.f, -20.f, 5.f }, glm::vec3{ 0.f, 0.f, 1.f });
	BOOST_TEST(!scn::ui_draw::clip_pixels({ { 0.f, 0.f }, { 100.f, 40.f } }, projection * view, k_viewport));
}

BOOST_AUTO_TEST_CASE(an_empty_clip_is_an_empty_rect)
{
	const auto pixels = scn::ui_draw::clip_pixels({ { 10.f, 30.f }, { 40.f, 30.f } }, ui_camera({ 100.f, 50.f }), k_viewport);
	BOOST_REQUIRE(pixels);
	BOOST_TEST(pixels->z * pixels->w == 0);
}

BOOST_AUTO_TEST_SUITE_END()
