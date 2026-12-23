#include <boost/test/unit_test.hpp>
#include <snk/render/text/rnd_text_effects.h>
#include <snk/render/text/rnd_text_geometry.h>

#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>

#include <cmath>
#include <memory_resource>
#include <vector>

namespace {

rnd::text_glyph glyph_at(float x, float y, std::uint32_t page = 0)
{
	rnd::text_glyph glyph;
	glyph.position = { x, y };
	glyph.ink_left = x;
	glyph.extent = { 10.0f, 20.0f };
	glyph.uv_rect = { 0.0f, 0.0f, 0.5f, 1.0f };
	glyph.page = page;
	glyph.baseline = y + 16.0f;
	return glyph;
}

struct built
{
	rnd::frame_stream stream{ std::pmr::get_default_resource() };
	std::pmr::vector<rnd::text_page_range> ranges;

	built(const std::vector<rnd::text_glyph>& glyphs, const rnd::text_geometry_style& style = {},
		const std::optional<rnd::pixel_grid>& grid = std::nullopt)
	{
		rnd::append_text_quads(stream, glyphs, style, grid, ranges);
	}
};

void check_corner(const rnd::stream_vertex& vertex, float x, float y, float u, float v)
{
	BOOST_TEST(vertex.position.x == x, boost::test_tools::tolerance(1e-4f));
	BOOST_TEST(vertex.position.y == y, boost::test_tools::tolerance(1e-4f));
	BOOST_TEST(vertex.position.z == 0.0f);
	BOOST_TEST(vertex.uv.x == u, boost::test_tools::tolerance(1e-4f));
	BOOST_TEST(vertex.uv.y == v, boost::test_tools::tolerance(1e-4f));
}

}

BOOST_AUTO_TEST_SUITE(TextGeometryTests)

BOOST_AUTO_TEST_CASE(AGlyph_IsAQuadFromItsBottomLeft_WithTheTopOfTheTextureOnTop)
{
	const built text({ glyph_at(2.0f, 3.0f) });
	BOOST_REQUIRE_EQUAL(text.stream.vertices().size(), 4u);
	check_corner(text.stream.vertices()[0], 2.0f, -23.0f, 0.0f, 1.0f);
	check_corner(text.stream.vertices()[1], 12.0f, -23.0f, 0.5f, 1.0f);
	check_corner(text.stream.vertices()[2], 12.0f, -3.0f, 0.5f, 0.0f);
	check_corner(text.stream.vertices()[3], 2.0f, -3.0f, 0.0f, 0.0f);
	BOOST_REQUIRE_EQUAL(text.ranges.size(), 1u);
	BOOST_TEST(text.ranges[0].range.ind_begin == 0u);
	BOOST_TEST(text.ranges[0].range.indices_count == 6u);
}

BOOST_AUTO_TEST_CASE(GlyphsOfTwoPages_AreTwoRanges_EachHoldingItsGlyphsTogether)
{
	const built text({ glyph_at(0.0f, 0.0f, 1), glyph_at(10.0f, 0.0f, 0), glyph_at(20.0f, 0.0f, 1) });
	BOOST_REQUIRE_EQUAL(text.ranges.size(), 2u);
	BOOST_TEST(text.ranges[0].page == 1u);
	BOOST_TEST(text.ranges[0].range.ind_begin == 0u);
	BOOST_TEST(text.ranges[0].range.indices_count == 12u);
	BOOST_TEST(text.ranges[1].page == 0u);
	BOOST_TEST(text.ranges[1].range.ind_begin == 12u);
	BOOST_TEST(text.ranges[1].range.indices_count == 6u);
	BOOST_TEST(text.stream.vertices()[4].position.x == 20.0f);
}

BOOST_AUTO_TEST_CASE(NoGlyphs_AddNothing)
{
	const built text({});
	BOOST_TEST(text.ranges.empty());
	BOOST_TEST(text.stream.vertices().empty());
}

BOOST_AUTO_TEST_CASE(TheVertexColour_IsPremultipliedForBlend_AndWholeUnderAFullAlphaForCutout)
{
	rnd::text_geometry_style style;
	style.color = { 1.0f, 0.5f, 0.0f, 0.5f };
	const built blend({ glyph_at(0.0f, 0.0f) }, style);
	// Red in the lowest byte: R 128, G 64, B 0, A 128.
	BOOST_TEST(blend.stream.vertices()[0].color == 0x80004080u);
	style.render_mode = rnd::text_render_mode::cutout;
	const built cutout({ glyph_at(0.0f, 0.0f) }, style);
	BOOST_TEST(cutout.stream.vertices()[0].color == 0xff0080ffu);
}

BOOST_AUTO_TEST_CASE(Clip_CutsTheQuadAndItsUvToTheBox)
{
	rnd::text_geometry_style style;
	style.clip_box = { 100.0f, 15.0f };
	const built part({ glyph_at(-5.0f, 0.0f) }, style);
	BOOST_REQUIRE_EQUAL(part.stream.vertices().size(), 4u);
	check_corner(part.stream.vertices()[0], 0.0f, -15.0f, 0.25f, 0.75f);
	check_corner(part.stream.vertices()[2], 5.0f, 0.0f, 0.5f, 0.0f);

	const built inside({ glyph_at(5.0f, -5.0f) }, { .clip_box = { 100.0f, 0.0f } });
	check_corner(inside.stream.vertices()[3], 5.0f, 5.0f, 0.0f, 0.0f);

	const built outside({ glyph_at(100.0f, 0.0f), glyph_at(0.0f, 15.0f), glyph_at(-10.0f, 0.0f) }, style);
	BOOST_TEST(outside.ranges.empty());
	BOOST_TEST(outside.stream.vertices().empty());
}

BOOST_AUTO_TEST_CASE(PixelSnap_MovesTheGlyphByAPixelShift_AndCutsTheSameTexelsWhereverTheCameraStands)
{
	rnd::text_geometry_style style;
	style.clip_box = { 0.0f, 12.0f };
	const rnd::pixel_grid first{ { 2.0f, 2.0f }, { 0.3f, 0.3f } };
	const rnd::pixel_grid second{ { 2.0f, 2.0f }, { 7.9f, 5.1f } };
	const built a({ glyph_at(1.1f, 0.0f) }, style, first);
	const built b({ glyph_at(1.1f, 0.0f) }, style, second);
	BOOST_REQUIRE_EQUAL(a.stream.vertices().size(), 4u);
	BOOST_REQUIRE_EQUAL(b.stream.vertices().size(), 4u);
	for (std::size_t i = 0; i < 4; ++i) {
		BOOST_TEST(a.stream.vertices()[i].uv.x == b.stream.vertices()[i].uv.x);
		BOOST_TEST(a.stream.vertices()[i].uv.y == b.stream.vertices()[i].uv.y);
	}
	for (const auto& [text, grid] : { std::pair{ &a, first }, std::pair{ &b, second } }) {
		const glm::vec3 top_left = text->stream.vertices()[3].position;
		const float pixel_x = top_left.x * grid.scale.x + grid.offset.x;
		// The baseline is 16 units under the glyph's top edge.
		const float pixel_baseline = (top_left.y - 16.0f) * grid.scale.y + grid.offset.y;
		BOOST_TEST(std::abs(pixel_x - std::round(pixel_x)) < 1e-3f);
		BOOST_TEST(std::abs(pixel_baseline - std::round(pixel_baseline)) < 1e-3f);
		const float height = top_left.y - text->stream.vertices()[0].position.y;
		BOOST_TEST(height == 12.0f, boost::test_tools::tolerance(1e-4f));
	}
}

BOOST_AUTO_TEST_CASE(PixelSnap_MovesGlyphsOfOneLineByOneVerticalShift)
{
	rnd::text_glyph tall = glyph_at(0.0f, 1.3f);
	tall.baseline = 17.7f;
	rnd::text_glyph small = glyph_at(12.4f, 8.9f);
	small.extent.y = 9.0f;
	small.baseline = 17.7f;
	const rnd::pixel_grid grid{ { 1.5f, 1.5f }, { 0.2f, 0.4f } };
	const built text({ tall, small }, {}, grid);
	BOOST_REQUIRE_EQUAL(text.stream.vertices().size(), 8u);
	const float tall_shift = text.stream.vertices()[3].position.y + tall.position.y;
	const float small_shift = text.stream.vertices()[7].position.y + small.position.y;
	BOOST_TEST(std::abs(tall_shift - small_shift) < 1e-4f);
	const float pixel_baseline = (-17.7f + tall_shift) * grid.scale.y + grid.offset.y;
	BOOST_TEST(std::abs(pixel_baseline - std::round(pixel_baseline)) < 1e-3f);
}

BOOST_AUTO_TEST_CASE(AShadow_MakesTheQuadLargerOnItsSide_TheLetterStaysWhereItWas)
{
	rnd::text_geometry_style style;
	style.shadow_offset = { 2.0f, 4.0f };
	const built down_right({ glyph_at(2.0f, 3.0f) }, style);
	BOOST_REQUIRE_EQUAL(down_right.stream.vertices().size(), 4u);
	check_corner(down_right.stream.vertices()[0], 2.0f, -27.0f, 0.0f, 1.2f);
	check_corner(down_right.stream.vertices()[2], 14.0f, -3.0f, 0.6f, 0.0f);

	style.shadow_offset = { -2.0f, -4.0f };
	const built up_left({ glyph_at(2.0f, 3.0f) }, style);
	BOOST_REQUIRE_EQUAL(up_left.stream.vertices().size(), 4u);
	check_corner(up_left.stream.vertices()[0], 0.0f, -23.0f, -0.1f, 1.0f);
	check_corner(up_left.stream.vertices()[2], 12.0f, 1.0f, 0.5f, -0.2f);
}

// #1787: the quad is the cell, so the shader's offset on the page and the quad's in the text are the same distance.
BOOST_AUTO_TEST_CASE(AShadow_ExtendsTheCellOfTheGlyph_ByItsOffsetOnThePage)
{
	rnd::glyph_quad quad;
	quad.position = { 2.0f, 3.0f };
	quad.extent = { 19.0f, 34.0f };
	rnd::glyph_cell cell;
	cell.position = { 100, 200 };
	cell.size = { 31, 46 };
	cell.offset = { -4, 40 };
	const rnd::glyph_atlas_options atlas;
	const float size = 96.0f;
	rnd::text_effects effects;
	effects.shadow_offset = { 0.0625f, 0.0625f };
	rnd::text_geometry_style style;
	style.shadow_offset = effects.shadow_offset * size;
	const built text({ rnd::glyph_over_cell(quad, cell, size, atlas) }, style);
	BOOST_REQUIRE_EQUAL(text.stream.vertices().size(), 4u);
	const rnd::stream_vertex& top_left = text.stream.vertices()[3];
	const rnd::stream_vertex& bottom_right = text.stream.vertices()[1];
	const glm::vec4 cell_uv = cell.uv_rect(atlas.page_size);
	const glm::vec4 shader_offset = rnd::effect_slice(effects, atlas.page_size);
	check_corner(top_left, -8.0f, 80.0f, cell_uv.x, cell_uv.y);
	check_corner(bottom_right, -8.0f + 62.0f + 6.0f, 80.0f - 92.0f - 6.0f, cell_uv.z + shader_offset.x, cell_uv.w + shader_offset.y);
}

BOOST_AUTO_TEST_CASE(AShadow_IsCutToTheBoxOfItsText)
{
	rnd::text_geometry_style style;
	style.shadow_offset = { 4.0f, -4.0f };
	style.clip_box = { 13.0f, 0.0f };
	const built text({ glyph_at(1.0f, 3.0f) }, style);
	BOOST_REQUIRE_EQUAL(text.stream.vertices().size(), 4u);
	check_corner(text.stream.vertices()[0], 1.0f, -23.0f, 0.0f, 1.0f);
	check_corner(text.stream.vertices()[2], 13.0f, 1.0f, 0.6f, -0.2f);
}

BOOST_AUTO_TEST_CASE(PixelGrid_IsThereOnlyForASquareOrthographicView)
{
	const glm::mat4 ortho = glm::ortho(0.0f, 100.0f, 0.0f, 50.0f, -1.0f, 1.0f);
	const std::optional<rnd::pixel_grid> grid = rnd::pixel_grid_of(ortho, { 200, 100 });
	BOOST_REQUIRE(grid.has_value());
	BOOST_TEST(grid->scale.x == 2.0f, boost::test_tools::tolerance(1e-4f));
	BOOST_TEST(grid->scale.y == 2.0f, boost::test_tools::tolerance(1e-4f));
	BOOST_TEST(std::abs(grid->offset.x) < 1e-3f);
	BOOST_TEST(std::abs(grid->offset.y) < 1e-3f);

	const glm::mat4 turned = ortho * glm::rotate(glm::mat4(1.0f), 0.3f, glm::vec3(0.0f, 0.0f, 1.0f));
	BOOST_TEST(!rnd::pixel_grid_of(turned, { 200, 100 }).has_value());
	const glm::mat4 perspective = glm::perspective(1.0f, 2.0f, 0.1f, 100.0f)
		* glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -5.0f));
	BOOST_TEST(!rnd::pixel_grid_of(perspective, { 200, 100 }).has_value());
}

BOOST_AUTO_TEST_SUITE_END()
