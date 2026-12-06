#include <boost/test/unit_test.hpp>
#include <snk/render/text/rnd_font_metrics.h>
#include <snk/render/text/rnd_glyph_atlas.h>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

// The shared SDF glyph atlas (US-68-B #1653, EPIC-68 section 4.2) over a fake rasterizer and recording ports: no GL,
// no FreeType.

namespace {

constexpr int k_page = 64;
constexpr int k_padding = 2;
constexpr std::uint64_t k_page_bytes = static_cast<std::uint64_t>(k_page) * k_page;
constexpr std::uint64_t k_font = 7;
// 10x10 glyphs with padding 2: 5 a shelf, 5 shelves, 25 a page.
constexpr int k_glyph = 10;
constexpr std::uint32_t k_per_page = 25;

struct upload_record
{
	std::uint32_t page = 0;
	rnd::atlas_region region;
	std::vector<std::uint8_t> pixels;
};

struct recorder
{
	std::vector<std::uint32_t> made_pages;
	std::vector<upload_record> uploads;

	rnd::glyph_atlas_ports ports()
	{
		return rnd::glyph_atlas_ports{
			.make_page = [this](std::uint32_t page, int page_size) {
				BOOST_TEST(page_size == k_page);
				made_pages.push_back(page);
			},
			.upload = [this](std::uint32_t page, const rnd::atlas_region& region, std::span<const std::uint8_t> pixels) {
				uploads.push_back(upload_record{ page, region, { pixels.begin(), pixels.end() } });
			},
		};
	}
};

rnd::glyph_atlas_options small_options(std::uint32_t max_pages)
{
	return rnd::glyph_atlas_options{ .page_size = k_page, .padding = k_padding, .max_bytes = max_pages * k_page_bytes,
		.upload_bytes_per_frame = 1u << 20 };
}

rnd::glyph_raster fake_raster(rnd::glyph_key key, std::uint64_t generation, int width, int height, std::uint8_t fill)
{
	rnd::glyph_raster raster;
	raster.key = key;
	raster.font_generation = generation;
	raster.size = { width, height };
	raster.offset = { 1, -2 };
	raster.pixels.assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), fill);
	return raster;
}

rnd::glyph_insert insert_glyph(rnd::glyph_atlas& atlas, std::uint32_t glyph, std::uint64_t generation = 1,
	std::uint64_t font = k_font)
{
	return atlas.insert(fake_raster({ font, glyph }, generation, k_glyph, k_glyph, static_cast<std::uint8_t>(glyph)));
}

bool overlap_with_padding(const rnd::glyph_cell& a, const rnd::glyph_cell& b)
{
	return a.page == b.page && a.position.x < b.position.x + b.size.x + k_padding
		&& b.position.x < a.position.x + a.size.x + k_padding && a.position.y < b.position.y + b.size.y + k_padding
		&& b.position.y < a.position.y + a.size.y + k_padding;
}

rnd::font_metrics_table metrics_with(std::vector<rnd::cmap_entry> cmap)
{
	rnd::font_metrics_table table;
	table.units_per_em = 1000;
	table.glyphs.resize(16);
	table.cmap = std::move(cmap);
	return table;
}

}

BOOST_AUTO_TEST_SUITE(GlyphAtlasTests)

BOOST_AUTO_TEST_CASE(FullPage_AddsTheNextPageOnce_PagesAreNeverMadeAgain)
{
	recorder rec;
	rnd::glyph_atlas atlas(small_options(4), rec.ports());
	atlas.note_font(k_font, 1);
	BOOST_TEST(atlas.pages() == 0u);

	std::uint32_t previous_pages = 0;
	for (std::uint32_t glyph = 1; glyph <= 2 * k_per_page; ++glyph) {
		BOOST_TEST((insert_glyph(atlas, glyph) == rnd::glyph_insert::placed));
		BOOST_TEST(atlas.pages() - previous_pages <= 1u);
		previous_pages = atlas.pages();
		BOOST_TEST(atlas.bytes() == atlas.pages() * k_page_bytes);
		if (glyph == k_per_page) {
			BOOST_TEST(atlas.pages() == 1u);
		}
	}
	BOOST_TEST(atlas.pages() == 2u);
	BOOST_TEST(rec.made_pages == (std::vector<std::uint32_t>{ 0, 1 }), boost::test_tools::per_element());
	BOOST_TEST(atlas.find({ k_font, k_per_page })->page == 0u);
	BOOST_TEST(atlas.find({ k_font, k_per_page + 1 })->page == 1u);
}

BOOST_AUTO_TEST_CASE(FontReload_ClearsTheAtlas_ReusesItsPages_SpendsNoMoreBytes)
{
	recorder rec;
	rnd::glyph_atlas atlas(small_options(2), rec.ports());
	atlas.note_font(k_font, 1);
	atlas.note_font(k_font + 1, 1);
	for (std::uint32_t glyph = 1; glyph <= 2 * k_per_page; ++glyph) {
		BOOST_TEST((insert_glyph(atlas, glyph) == rnd::glyph_insert::placed));
	}
	BOOST_TEST(atlas.pages() == 2u);
	atlas.note_font(k_font, 1);
	BOOST_TEST(atlas.generation() == 0u);

	for (std::uint64_t reload = 2; reload <= 6; ++reload) {
		const std::uint64_t before = atlas.generation();
		// Another font's reload clears the atlas as well.
		atlas.note_font(reload % 2 == 0 ? k_font : k_font + 1, reload);
		BOOST_TEST(atlas.generation() == before + 1);
		BOOST_TEST(atlas.find({ k_font, 1 }) == nullptr);
		BOOST_TEST(atlas.pending_uploads() == 0u);
		BOOST_TEST(atlas.pages() == 2u);

		const std::uint64_t font_generation = reload % 2 == 0 ? reload : reload - 1;
		for (std::uint32_t glyph = 1; glyph <= 2 * k_per_page; ++glyph) {
			BOOST_TEST((insert_glyph(atlas, glyph, font_generation) == rnd::glyph_insert::placed));
		}
		BOOST_TEST(atlas.pages() == 2u);
		BOOST_TEST(atlas.bytes() == 2 * k_page_bytes);
		BOOST_TEST(atlas.bytes() <= atlas.options().max_bytes);
		BOOST_TEST(atlas.find({ k_font, 1 })->page == 0u);
		BOOST_TEST((atlas.find({ k_font, 1 })->position == glm::ivec2(0, 0)));
	}
	BOOST_TEST(rec.made_pages.size() == 2u);
	BOOST_TEST(atlas.take_problems().empty());
}

BOOST_AUTO_TEST_CASE(StaleRaster_AfterAReload_IsIgnored)
{
	recorder rec;
	rnd::glyph_atlas atlas(small_options(2), rec.ports());
	atlas.note_font(k_font, 1);
	BOOST_TEST(atlas.request({ k_font, 5 }));
	const auto batch = atlas.take_requests();
	atlas.note_font(k_font, 2);

	BOOST_TEST((insert_glyph(atlas, batch.front().glyph, 1) == rnd::glyph_insert::stale));
	BOOST_TEST(atlas.find({ k_font, 5 }) == nullptr);
	BOOST_TEST(atlas.pages() == 0u);
	BOOST_TEST(atlas.request({ k_font, 5 }));
	BOOST_TEST((insert_glyph(atlas, 5, 2) == rnd::glyph_insert::placed));
	// A font the atlas was never told about.
	BOOST_TEST((insert_glyph(atlas, 5, 1, 99) == rnd::glyph_insert::stale));
	BOOST_TEST(!atlas.request({ 99, 5 }));
}

BOOST_AUTO_TEST_CASE(MaxBytes_RefusesNewGlyphs_ReportsOncePerFont_DoesNotRequestThemAgain)
{
	recorder rec;
	rnd::glyph_atlas atlas(small_options(1), rec.ports());
	atlas.note_font(k_font, 1);
	atlas.note_font(k_font + 1, 1);
	for (std::uint32_t glyph = 1; glyph <= k_per_page; ++glyph) {
		BOOST_TEST((insert_glyph(atlas, glyph) == rnd::glyph_insert::placed));
	}
	BOOST_TEST((insert_glyph(atlas, 100) == rnd::glyph_insert::refused));
	BOOST_TEST((insert_glyph(atlas, 101) == rnd::glyph_insert::refused));
	BOOST_TEST((insert_glyph(atlas, 100, 1, k_font + 1) == rnd::glyph_insert::refused));
	BOOST_TEST(atlas.pages() == 1u);
	BOOST_TEST(rec.made_pages.size() == 1u);
	BOOST_TEST(atlas.bytes() <= atlas.options().max_bytes);

	const auto problems = atlas.take_problems();
	BOOST_TEST_REQUIRE(problems.size() == 2u);
	BOOST_TEST(problems[0].font == k_font);
	BOOST_TEST(problems[1].font == k_font + 1);
	BOOST_TEST(!problems[0].message.empty());

	BOOST_TEST(!atlas.request({ k_font, 100 }));
	BOOST_TEST(atlas.take_requests().empty());
	BOOST_TEST((insert_glyph(atlas, 102) == rnd::glyph_insert::refused));
	BOOST_TEST(atlas.take_problems().empty());
}

BOOST_AUTO_TEST_CASE(RefusedGlyph_AfterAReload_IsRequestedAgain_AndTheProblemIsReportedAgainOnce)
{
	recorder rec;
	rnd::glyph_atlas atlas(small_options(1), rec.ports());
	atlas.note_font(k_font, 1);
	for (std::uint32_t glyph = 1; glyph <= k_per_page; ++glyph) {
		insert_glyph(atlas, glyph);
	}
	const rnd::glyph_key over{ k_font, 100 };
	BOOST_TEST(atlas.request(over));
	BOOST_TEST(atlas.take_requests().size() == 1u);
	BOOST_TEST((insert_glyph(atlas, over.glyph) == rnd::glyph_insert::refused));
	BOOST_TEST(atlas.take_problems().size() == 1u);
	BOOST_TEST(!atlas.request(over));

	atlas.note_font(k_font, 2);
	BOOST_TEST(atlas.request(over));
	const auto batch = atlas.take_requests();
	BOOST_TEST_REQUIRE(batch.size() == 1u);
	BOOST_TEST((batch.front() == over));
	BOOST_TEST((insert_glyph(atlas, over.glyph, 2) == rnd::glyph_insert::placed));
	BOOST_TEST(atlas.find(over) != nullptr);

	for (std::uint32_t glyph = 1; glyph < k_per_page; ++glyph) {
		BOOST_TEST((insert_glyph(atlas, glyph, 2) == rnd::glyph_insert::placed));
	}
	BOOST_TEST((insert_glyph(atlas, 200, 2) == rnd::glyph_insert::refused));
	BOOST_TEST((insert_glyph(atlas, 201, 2) == rnd::glyph_insert::refused));
	const auto problems = atlas.take_problems();
	BOOST_TEST_REQUIRE(problems.size() == 1u);
	BOOST_TEST(problems.front().font == k_font);
	BOOST_TEST(rec.made_pages.size() == 1u);
}

BOOST_AUTO_TEST_CASE(GlyphLargerThanAPage_IsRefused)
{
	recorder rec;
	rnd::glyph_atlas atlas(small_options(4), rec.ports());
	atlas.note_font(k_font, 1);
	BOOST_TEST((atlas.insert(fake_raster({ k_font, 3 }, 1, k_page + 1, 4, 9)) == rnd::glyph_insert::refused));
	BOOST_TEST(atlas.pages() == 0u);
	BOOST_TEST(atlas.take_problems().size() == 1u);
	BOOST_TEST(!atlas.request({ k_font, 3 }));
}

BOOST_AUTO_TEST_CASE(Uploads_SplitByTheFrameBudget_ACellIsReadyOnlyOnceUploaded)
{
	recorder rec;
	auto options = small_options(2);
	options.upload_bytes_per_frame = 250;
	rnd::glyph_atlas atlas(options, rec.ports());
	atlas.note_font(k_font, 1);
	for (std::uint32_t glyph = 1; glyph <= 5; ++glyph) {
		insert_glyph(atlas, glyph);
		BOOST_TEST(!atlas.find({ k_font, glyph })->ready);
	}
	BOOST_TEST(atlas.pending_uploads() == 5u);

	BOOST_TEST(atlas.flush_uploads() == 2u);
	BOOST_TEST(atlas.find({ k_font, 2 })->ready);
	BOOST_TEST(!atlas.find({ k_font, 3 })->ready);
	BOOST_TEST(atlas.flush_uploads() == 2u);
	BOOST_TEST(atlas.flush_uploads() == 1u);
	BOOST_TEST(atlas.flush_uploads() == 0u);
	BOOST_TEST(atlas.find({ k_font, 5 })->ready);

	BOOST_TEST_REQUIRE(rec.uploads.size() == 5u);
	for (std::uint32_t glyph = 1; glyph <= 5; ++glyph) {
		const upload_record& up = rec.uploads[glyph - 1];
		const rnd::glyph_cell& cell = *atlas.find({ k_font, glyph });
		BOOST_TEST(up.page == cell.page);
		BOOST_TEST(up.region.x == cell.position.x);
		BOOST_TEST(up.region.y == cell.position.y);
		BOOST_TEST(up.region.width == cell.size.x);
		BOOST_TEST(up.region.height == cell.size.y);
		BOOST_TEST(up.pixels == fake_raster({ k_font, glyph }, 1, k_glyph, k_glyph,
			static_cast<std::uint8_t>(glyph)).pixels, boost::test_tools::per_element());
	}

	// One region over the budget still goes in one call.
	atlas.insert(fake_raster({ k_font, 50 }, 1, 20, 20, 3));
	atlas.insert(fake_raster({ k_font, 51 }, 1, 4, 4, 3));
	BOOST_TEST(atlas.flush_uploads() == 1u);
	BOOST_TEST(atlas.find({ k_font, 50 })->ready);
	BOOST_TEST(rec.uploads.back().pixels.size() == 400u);
	BOOST_TEST(atlas.flush_uploads() == 1u);
}

BOOST_AUTO_TEST_CASE(ShelfPacking_CellsDoNotOverlap_AndStayInsideTheirPage)
{
	recorder rec;
	rnd::glyph_atlas atlas(small_options(3), rec.ports());
	atlas.note_font(k_font, 1);
	std::vector<rnd::glyph_key> placed;
	for (std::uint32_t glyph = 1; glyph <= 80; ++glyph) {
		const int width = 3 + static_cast<int>(glyph * 7 % 13);
		const int height = 2 + static_cast<int>(glyph * 5 % 11);
		const rnd::glyph_key key{ k_font, glyph };
		if (atlas.insert(fake_raster(key, 1, width, height, 1)) == rnd::glyph_insert::placed) {
			placed.push_back(key);
			const rnd::glyph_cell& cell = *atlas.find(key);
			BOOST_TEST((cell.size == glm::ivec2(width, height)));
		}
	}
	BOOST_TEST(placed.size() > static_cast<std::size_t>(k_per_page));
	for (std::size_t i = 0; i < placed.size(); ++i) {
		const rnd::glyph_cell& a = *atlas.find(placed[i]);
		BOOST_TEST(a.page < atlas.pages());
		BOOST_TEST(a.position.x >= 0);
		BOOST_TEST(a.position.y >= 0);
		BOOST_TEST(a.position.x + a.size.x <= k_page);
		BOOST_TEST(a.position.y + a.size.y <= k_page);
		for (std::size_t j = i + 1; j < placed.size(); ++j) {
			BOOST_TEST(!overlap_with_padding(a, *atlas.find(placed[j])), "glyph " << placed[i].glyph << " and "
				<< placed[j].glyph);
		}
	}
}

BOOST_AUTO_TEST_CASE(EmptyGlyph_GetsAReadyCell_WithoutAnUpload)
{
	recorder rec;
	rnd::glyph_atlas atlas(small_options(1), rec.ports());
	atlas.note_font(k_font, 1);
	BOOST_TEST((atlas.insert(fake_raster({ k_font, 32 }, 1, 0, 0, 0)) == rnd::glyph_insert::placed));
	const rnd::glyph_cell* cell = atlas.find({ k_font, 32 });
	BOOST_TEST_REQUIRE(cell != nullptr);
	BOOST_TEST(cell->ready);
	BOOST_TEST((cell->size == glm::ivec2(0, 0)));
	BOOST_TEST(atlas.pending_uploads() == 0u);
	BOOST_TEST(atlas.pages() == 0u);
	BOOST_TEST(atlas.flush_uploads() == 0u);
	BOOST_TEST(rec.uploads.empty());
	BOOST_TEST((atlas.insert(fake_raster({ k_font, 32 }, 1, 0, 0, 0)) == rnd::glyph_insert::present));
}

BOOST_AUTO_TEST_CASE(Request_Dedupes_AndSkipsGlyphsAlreadyInTheAtlas)
{
	recorder rec;
	rnd::glyph_atlas atlas(small_options(1), rec.ports());
	atlas.note_font(k_font, 1);
	insert_glyph(atlas, 1);

	BOOST_TEST(!atlas.request({ k_font, 1 }));
	BOOST_TEST(atlas.request({ k_font, 2 }));
	BOOST_TEST(!atlas.request({ k_font, 2 }));
	BOOST_TEST(atlas.request({ k_font, 3 }));
	const auto batch = atlas.take_requests();
	BOOST_TEST_REQUIRE(batch.size() == 2u);
	BOOST_TEST((batch[0] == rnd::glyph_key{ k_font, 2 }));
	BOOST_TEST((batch[1] == rnd::glyph_key{ k_font, 3 }));
	BOOST_TEST(atlas.take_requests().empty());
	// Still being rasterized.
	BOOST_TEST(!atlas.request({ k_font, 2 }));
	insert_glyph(atlas, 2);
	BOOST_TEST(!atlas.request({ k_font, 2 }));
	BOOST_TEST(atlas.take_requests().empty());
}

BOOST_AUTO_TEST_CASE(UvRect_IsTheCellInPageCoordinates)
{
	const rnd::glyph_cell cell{ .page = 0, .position = { 16, 32 }, .size = { 8, 16 }, .offset = {}, .ready = true };
	const glm::vec4 uv = cell.uv_rect(64);
	BOOST_TEST(uv.x == 0.25f);
	BOOST_TEST(uv.y == 0.5f);
	BOOST_TEST(uv.z == 0.375f);
	BOOST_TEST(uv.w == 0.75f);
}

BOOST_AUTO_TEST_CASE(ResolveGlyph_FirstFontThenFallbackThenNotdefOfTheFirstFont)
{
	const auto regular = metrics_with({ { U'A', 3 }, { U'B', 4 } });
	const auto symbols = metrics_with({ { U'B', 9 }, { char32_t{ 0x2116 }, 5 } });
	const std::pair<std::uint64_t, const rnd::font_metrics_table*> chain[] = { { 10, &regular }, { 20, &symbols } };

	BOOST_TEST((rnd::resolve_glyph(chain, U'A') == rnd::glyph_key{ 10, 3 }));
	BOOST_TEST((rnd::resolve_glyph(chain, U'B') == rnd::glyph_key{ 10, 4 }));
	BOOST_TEST((rnd::resolve_glyph(chain, char32_t{ 0x2116 }) == rnd::glyph_key{ 20, 5 }));
	BOOST_TEST((rnd::resolve_glyph(chain, U'Z') == rnd::glyph_key{ 10, 0 }));
	BOOST_TEST((rnd::resolve_glyph({}, U'A') == rnd::glyph_key{ 0, 0 }));
}

BOOST_AUTO_TEST_SUITE_END()
