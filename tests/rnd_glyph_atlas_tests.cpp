#include <boost/test/unit_test.hpp>
#include <snk/render/text/rnd_font_metrics.h>
#include <snk/render/text/rnd_glyph_atlas.h>
#include <algorithm>
#include <cstdint>
#include <span>
#include <string>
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
				return true;
			},
			.upload = [this](std::uint32_t page, const rnd::atlas_region& region, std::span<const std::uint8_t> pixels) {
				uploads.push_back(upload_record{ page, region, { pixels.begin(), pixels.end() } });
			},
		};
	}
};

rnd::glyph_atlas_options options_bytes(std::uint64_t max_bytes)
{
	return rnd::glyph_atlas_options{ .page_size = k_page, .spread = k_padding, .padding = k_padding,
		.max_bytes = max_bytes, .upload_bytes_per_frame = 1u << 20 };
}

rnd::glyph_atlas_options small_options(std::uint32_t max_pages)
{
	return options_bytes(max_pages * k_page_bytes);
}

// What the atlas would have handed out for the key right now.
rnd::glyph_request ticket(const rnd::glyph_atlas& atlas, rnd::glyph_key key, std::uint64_t font_generation = 1)
{
	return rnd::glyph_request{ .key = key, .font_generation = font_generation, .atlas_generation = atlas.generation() };
}

rnd::glyph_raster fake_raster(const rnd::glyph_request& request, int width, int height, std::uint8_t fill)
{
	rnd::glyph_raster raster;
	raster.request = request;
	raster.size = { width, height };
	raster.offset = { 1, -2 };
	raster.pixels.assign(static_cast<std::size_t>(std::max(width, 0)) * static_cast<std::size_t>(std::max(height, 0)),
		fill);
	return raster;
}

rnd::glyph_insert insert_sized(rnd::glyph_atlas& atlas, std::uint32_t glyph, int width, int height,
	std::uint64_t generation = 1, std::uint64_t font = k_font)
{
	return atlas.insert(fake_raster(ticket(atlas, { font, glyph }, generation), width, height,
		static_cast<std::uint8_t>(glyph)));
}

rnd::glyph_insert insert_glyph(rnd::glyph_atlas& atlas, std::uint32_t glyph, std::uint64_t generation = 1,
	std::uint64_t font = k_font)
{
	return insert_sized(atlas, glyph, k_glyph, k_glyph, generation, font);
}

bool overlap(glm::ivec4 a, glm::ivec4 b)
{
	return a.x < b.x + b.z && b.x < a.x + a.z && a.y < b.y + b.w && b.y < a.y + a.w;
}

glm::ivec4 rect_of(const rnd::glyph_cell& cell, int grow = 0)
{
	return { cell.position.x - grow, cell.position.y - grow, cell.size.x + 2 * grow, cell.size.y + 2 * grow };
}

glm::ivec4 rect_of(const rnd::atlas_region& region)
{
	return { region.x, region.y, region.width, region.height };
}

// The region is the cell grown by the padding and clamped to the page; the cell's texels are the raster's, the rest 0.
void check_upload(const upload_record& up, const rnd::glyph_cell& cell, std::uint8_t fill)
{
	BOOST_TEST(up.page == cell.page);
	BOOST_TEST(up.region.x == std::max(0, cell.position.x - k_padding));
	BOOST_TEST(up.region.y == std::max(0, cell.position.y - k_padding));
	BOOST_TEST(up.region.x + up.region.width == std::min(k_page, cell.position.x + cell.size.x + k_padding));
	BOOST_TEST(up.region.y + up.region.height == std::min(k_page, cell.position.y + cell.size.y + k_padding));
	BOOST_TEST_REQUIRE(up.pixels.size() == static_cast<std::size_t>(up.region.width * up.region.height));
	bool glyph_ok = true;
	bool border_ok = true;
	for (int y = 0; y < up.region.height; ++y) {
		for (int x = 0; x < up.region.width; ++x) {
			const int page_x = up.region.x + x;
			const int page_y = up.region.y + y;
			const bool inside = page_x >= cell.position.x && page_x < cell.position.x + cell.size.x
				&& page_y >= cell.position.y && page_y < cell.position.y + cell.size.y;
			const std::uint8_t texel = up.pixels[static_cast<std::size_t>(y * up.region.width + x)];
			if (inside) {
				glyph_ok = glyph_ok && texel == fill;
			} else {
				border_ok = border_ok && texel == 0;
			}
		}
	}
	BOOST_TEST(glyph_ok);
	BOOST_TEST(border_ok);
}

bool has_message(const std::vector<rnd::atlas_problem>& problems, const std::string& part)
{
	return std::ranges::any_of(problems,
		[&](const rnd::atlas_problem& p) { return p.message.find(part) != std::string::npos; });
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

BOOST_AUTO_TEST_CASE(StaleRaster_AfterItsFontReloads_IsIgnored)
{
	recorder rec;
	rnd::glyph_atlas atlas(small_options(2), rec.ports());
	atlas.note_font(k_font, 1);
	BOOST_TEST(atlas.request({ k_font, 5 }));
	std::vector<rnd::glyph_request> batch;
	atlas.take_requests(batch);
	BOOST_TEST_REQUIRE(batch.size() == 1u);
	BOOST_TEST(batch.front().font_generation == 1u);
	BOOST_TEST(batch.front().atlas_generation == atlas.generation());
	atlas.note_font(k_font, 2);

	BOOST_TEST((atlas.insert(fake_raster(batch.front(), k_glyph, k_glyph, 1)) == rnd::glyph_insert::stale));
	BOOST_TEST(atlas.find({ k_font, 5 }) == nullptr);
	BOOST_TEST(atlas.pages() == 0u);
	BOOST_TEST(atlas.request({ k_font, 5 }));
	atlas.take_requests(batch);
	BOOST_TEST_REQUIRE(batch.size() == 1u);
	BOOST_TEST(batch.front().font_generation == 2u);
	BOOST_TEST((atlas.insert(fake_raster(batch.front(), k_glyph, k_glyph, 1)) == rnd::glyph_insert::placed));
	// A font the atlas was never told about.
	BOOST_TEST((insert_glyph(atlas, 5, 1, 99) == rnd::glyph_insert::stale));
	BOOST_TEST(!atlas.request({ 99, 5 }));
}

BOOST_AUTO_TEST_CASE(StaleRaster_AfterAnotherFontReloads_IsIgnored_TheNewRequestIsPlaced)
{
	recorder rec;
	rnd::glyph_atlas atlas(small_options(2), rec.ports());
	const std::uint64_t font_a = 1;
	const std::uint64_t font_b = 2;
	atlas.note_font(font_a, 1);
	atlas.note_font(font_b, 1);
	BOOST_TEST(atlas.request({ font_a, 5 }));
	std::vector<rnd::glyph_request> before_clear;
	atlas.take_requests(before_clear);
	BOOST_TEST_REQUIRE(before_clear.size() == 1u);

	atlas.note_font(font_b, 2);
	BOOST_TEST(atlas.request({ font_a, 5 }));
	std::vector<rnd::glyph_request> after_clear;
	atlas.take_requests(after_clear);
	BOOST_TEST_REQUIRE(after_clear.size() == 1u);
	BOOST_TEST(after_clear.front().font_generation == before_clear.front().font_generation);
	BOOST_TEST(!(after_clear.front() == before_clear.front()));

	BOOST_TEST((atlas.insert(fake_raster(before_clear.front(), k_glyph, k_glyph, 1)) == rnd::glyph_insert::stale));
	BOOST_TEST(atlas.find({ font_a, 5 }) == nullptr);
	BOOST_TEST((atlas.insert(fake_raster(after_clear.front(), k_glyph, k_glyph, 2)) == rnd::glyph_insert::placed));
	BOOST_TEST(atlas.find({ font_a, 5 }) != nullptr);
	BOOST_TEST(atlas.pending_uploads() == 1u);
}

BOOST_AUTO_TEST_CASE(MaxBytes_RefusesNewGlyphs_ReportsOncePerFontAndReason_DoesNotRequestThemAgain)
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

	auto problems = atlas.take_problems();
	BOOST_TEST_REQUIRE(problems.size() == 2u);
	BOOST_TEST(problems[0].font == k_font);
	BOOST_TEST(problems[1].font == k_font + 1);
	BOOST_TEST(has_message(problems, "full"));

	BOOST_TEST(!atlas.request({ k_font, 100 }));
	std::vector<rnd::glyph_request> batch;
	atlas.take_requests(batch);
	BOOST_TEST(batch.empty());
	BOOST_TEST((insert_glyph(atlas, 102) == rnd::glyph_insert::refused));
	BOOST_TEST(atlas.take_problems().empty());

	// Another reason for the same font is another row.
	BOOST_TEST((insert_sized(atlas, 103, k_page + 1, 4) == rnd::glyph_insert::refused));
	problems = atlas.take_problems();
	BOOST_TEST_REQUIRE(problems.size() == 1u);
	BOOST_TEST(problems[0].font == k_font);
	BOOST_TEST(has_message(problems, "larger than an atlas page"));
}

BOOST_AUTO_TEST_CASE(MaxBytes_NotAMultipleOfAPage_HoldsTheWholePagesThatFit)
{
	recorder rec;
	rnd::glyph_atlas atlas(options_bytes(2 * k_page_bytes + k_page_bytes / 2), rec.ports());
	atlas.note_font(k_font, 1);
	for (std::uint32_t glyph = 1; glyph <= 2 * k_per_page; ++glyph) {
		BOOST_TEST((insert_glyph(atlas, glyph) == rnd::glyph_insert::placed));
	}
	BOOST_TEST((insert_glyph(atlas, 1000) == rnd::glyph_insert::refused));
	BOOST_TEST(atlas.pages() == 2u);
	BOOST_TEST(rec.made_pages.size() == 2u);
	BOOST_TEST(atlas.bytes() <= atlas.options().max_bytes);
	BOOST_TEST(has_message(atlas.take_problems(), "full"));
}

BOOST_AUTO_TEST_CASE(MaxBytes_SmallerThanOnePage_AddsNoPage_AndSaysSo)
{
	recorder rec;
	rnd::glyph_atlas atlas(options_bytes(k_page_bytes - 1), rec.ports());
	atlas.note_font(k_font, 1);
	BOOST_TEST((insert_glyph(atlas, 1) == rnd::glyph_insert::refused));
	BOOST_TEST((insert_glyph(atlas, 2) == rnd::glyph_insert::refused));
	BOOST_TEST(atlas.pages() == 0u);
	BOOST_TEST(rec.made_pages.empty());
	const auto problems = atlas.take_problems();
	BOOST_TEST_REQUIRE(problems.size() == 1u);
	BOOST_TEST(has_message(problems, "smaller than one page"));
	BOOST_TEST(!has_message(problems, "full"));
	// An empty glyph needs no page.
	BOOST_TEST((insert_sized(atlas, 32, 0, 0) == rnd::glyph_insert::placed));
}

BOOST_AUTO_TEST_CASE(MakePageWithoutStorage_RefusesTheGlyph_OpensNoPage_AndSaysSo)
{
	std::vector<std::uint32_t> asked;
	rnd::glyph_atlas_ports ports;
	ports.make_page = [&asked](std::uint32_t page, int) {
		asked.push_back(page);
		return false;
	};
	rnd::glyph_atlas atlas(small_options(4), std::move(ports));
	atlas.note_font(k_font, 1);
	BOOST_TEST_REQUIRE(atlas.request({ k_font, 1 }));
	std::vector<rnd::glyph_request> batch;
	atlas.take_requests(batch);
	BOOST_TEST_REQUIRE(batch.size() == 1u);
	BOOST_TEST((atlas.insert(fake_raster(batch[0], k_glyph, k_glyph, 1)) == rnd::glyph_insert::refused));
	BOOST_TEST((insert_glyph(atlas, 2) == rnd::glyph_insert::refused));
	BOOST_TEST(atlas.pages() == 0u);
	BOOST_TEST(atlas.bytes() == 0u);
	BOOST_TEST(asked == (std::vector<std::uint32_t>{ 0 }), boost::test_tools::per_element());
	BOOST_TEST(atlas.find({ k_font, 1 }) == nullptr);
	BOOST_TEST(atlas.pending_uploads() == 0u);
	BOOST_TEST(!atlas.request({ k_font, 1 }));

	const auto problems = atlas.take_problems();
	BOOST_TEST_REQUIRE(problems.size() == 1u);
	BOOST_TEST(problems[0].font == k_font);
	BOOST_TEST(has_message(problems, "glyph atlas page has no texture"));
	BOOST_TEST(!has_message(problems, "full"));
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
	std::vector<rnd::glyph_request> batch;
	BOOST_TEST(atlas.request(over));
	atlas.take_requests(batch);
	BOOST_TEST_REQUIRE(batch.size() == 1u);
	BOOST_TEST((atlas.insert(fake_raster(batch.front(), k_glyph, k_glyph, 1)) == rnd::glyph_insert::refused));
	BOOST_TEST(atlas.take_problems().size() == 1u);
	BOOST_TEST(!atlas.request(over));

	atlas.note_font(k_font, 2);
	BOOST_TEST(atlas.request(over));
	atlas.take_requests(batch);
	BOOST_TEST_REQUIRE(batch.size() == 1u);
	BOOST_TEST((batch.front().key == over));
	BOOST_TEST((atlas.insert(fake_raster(batch.front(), k_glyph, k_glyph, 1)) == rnd::glyph_insert::placed));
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

BOOST_AUTO_TEST_CASE(Fail_EndsTheRequest_RefusesTheGlyph_ReportsOncePerReason)
{
	recorder rec;
	rnd::glyph_atlas atlas(small_options(1), rec.ports());
	atlas.note_font(k_font, 1);
	for (std::uint32_t glyph = 1; glyph <= 3; ++glyph) {
		BOOST_TEST(atlas.request({ k_font, glyph }));
	}
	std::vector<rnd::glyph_request> batch;
	atlas.take_requests(batch);
	BOOST_TEST_REQUIRE(batch.size() == 3u);

	atlas.fail(batch[0], "FreeType error 6");
	atlas.fail(batch[1], "FreeType error 6");
	atlas.fail(batch[2], "FreeType error 20");
	for (const rnd::glyph_request& each : batch) {
		BOOST_TEST(atlas.find(each.key) == nullptr);
		BOOST_TEST(!atlas.request(each.key));
	}
	const auto problems = atlas.take_problems();
	BOOST_TEST_REQUIRE(problems.size() == 2u);
	BOOST_TEST(has_message(problems, "FreeType error 6"));
	BOOST_TEST(has_message(problems, "FreeType error 20"));

	// A failure of a batch of before a clear changes nothing after it.
	atlas.note_font(k_font, 2);
	atlas.fail(batch[0], "FreeType error 6");
	BOOST_TEST(atlas.take_problems().empty());
	BOOST_TEST(atlas.request(batch[0].key));
}

BOOST_AUTO_TEST_CASE(FontReload_DropsTheProblemsNotTakenYet_TheyWereOfTheOldFile)
{
	recorder rec;
	rnd::glyph_atlas atlas(small_options(1), rec.ports());
	atlas.note_font(k_font, 1);
	BOOST_TEST(atlas.request({ k_font, 1 }));
	std::vector<rnd::glyph_request> batch;
	atlas.take_requests(batch);
	BOOST_TEST_REQUIRE(batch.size() == 1u);
	atlas.fail(batch.front(), "FreeType error 6");

	atlas.note_font(k_font, 2);
	BOOST_TEST(atlas.take_problems().empty());
	// The glyph of the new file is asked for again and may fail again: that one is reported.
	BOOST_TEST(atlas.request({ k_font, 1 }));
	atlas.take_requests(batch);
	BOOST_TEST_REQUIRE(batch.size() == 1u);
	atlas.fail(batch.front(), "FreeType error 6");
	BOOST_TEST(atlas.take_problems().size() == 1u);
}

BOOST_AUTO_TEST_CASE(MalformedRaster_GoesThroughTheFailPath)
{
	recorder rec;
	rnd::glyph_atlas atlas(small_options(1), rec.ports());
	atlas.note_font(k_font, 1);
	BOOST_TEST(atlas.request({ k_font, 4 }));
	BOOST_TEST(atlas.request({ k_font, 5 }));
	std::vector<rnd::glyph_request> batch;
	atlas.take_requests(batch);
	BOOST_TEST_REQUIRE(batch.size() == 2u);

	BOOST_TEST((atlas.insert(fake_raster(batch[0], -3, 4, 1)) == rnd::glyph_insert::refused));
	auto short_pixels = fake_raster(batch[1], 4, 4, 1);
	short_pixels.pixels.pop_back();
	BOOST_TEST((atlas.insert(std::move(short_pixels)) == rnd::glyph_insert::refused));

	BOOST_TEST(atlas.find({ k_font, 4 }) == nullptr);
	BOOST_TEST(!atlas.request({ k_font, 4 }));
	BOOST_TEST(!atlas.request({ k_font, 5 }));
	BOOST_TEST(atlas.pages() == 0u);
	const auto problems = atlas.take_problems();
	BOOST_TEST_REQUIRE(problems.size() == 1u);
	BOOST_TEST(has_message(problems, "do not match"));
}

BOOST_AUTO_TEST_CASE(ForgetFont_ClearsOnlyWhenTheFontIsInTheAtlas)
{
	recorder rec;
	rnd::glyph_atlas atlas(small_options(1), rec.ports());
	atlas.note_font(k_font, 1);
	atlas.note_font(k_font + 1, 1);
	atlas.note_font(k_font + 2, 1);
	insert_glyph(atlas, 1, 1, k_font + 1);

	atlas.forget_font(k_font + 2);
	BOOST_TEST(atlas.generation() == 0u);
	BOOST_TEST(!atlas.request({ k_font + 2, 1 }));

	BOOST_TEST(atlas.request({ k_font, 9 }));
	atlas.forget_font(k_font);
	BOOST_TEST(atlas.generation() == 1u);
	BOOST_TEST(atlas.find({ k_font + 1, 1 }) == nullptr);
	std::vector<rnd::glyph_request> batch;
	atlas.take_requests(batch);
	BOOST_TEST(batch.empty());
	BOOST_TEST(!atlas.request({ k_font, 9 }));

	atlas.forget_font(12345);
	BOOST_TEST(atlas.generation() == 1u);
	BOOST_TEST(atlas.pages() == 1u);
}

BOOST_AUTO_TEST_CASE(GlyphLargerThanAPage_IsRefused)
{
	recorder rec;
	rnd::glyph_atlas atlas(small_options(4), rec.ports());
	atlas.note_font(k_font, 1);
	BOOST_TEST((insert_sized(atlas, 3, k_page + 1, 4) == rnd::glyph_insert::refused));
	BOOST_TEST(atlas.pages() == 0u);
	BOOST_TEST(atlas.take_problems().size() == 1u);
	BOOST_TEST(!atlas.request({ k_font, 3 }));
}

BOOST_AUTO_TEST_CASE(Uploads_SplitByTheFrameBudget_ACellIsReadyOnlyOnceUploaded)
{
	recorder rec;
	auto options = small_options(2);
	// The first shelf's regions: 12x12 at the page edge, then 14x12.
	options.upload_bytes_per_frame = 144 + 168 + 30;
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
	BOOST_TEST(atlas.pending_uploads() == 3u);
	BOOST_TEST(atlas.flush_uploads() == 2u);
	BOOST_TEST(atlas.flush_uploads() == 1u);
	BOOST_TEST(atlas.flush_uploads() == 0u);
	BOOST_TEST(atlas.find({ k_font, 5 })->ready);

	BOOST_TEST_REQUIRE(rec.uploads.size() == 5u);
	for (std::uint32_t glyph = 1; glyph <= 5; ++glyph) {
		check_upload(rec.uploads[glyph - 1], *atlas.find({ k_font, glyph }), static_cast<std::uint8_t>(glyph));
	}

	// One region over the budget still goes in one call.
	BOOST_TEST((insert_sized(atlas, 50, 20, 20) == rnd::glyph_insert::placed));
	BOOST_TEST((insert_sized(atlas, 51, 4, 4) == rnd::glyph_insert::placed));
	BOOST_TEST(atlas.flush_uploads() == 1u);
	BOOST_TEST(atlas.find({ k_font, 50 })->ready);
	check_upload(rec.uploads.back(), *atlas.find({ k_font, 50 }), 50);
	BOOST_TEST(atlas.flush_uploads() == 1u);
	check_upload(rec.uploads.back(), *atlas.find({ k_font, 51 }), 51);
}

BOOST_AUTO_TEST_CASE(ShelfPacking_CellsDoNotOverlap_BordersTouchNoOtherCell)
{
	recorder rec;
	rnd::glyph_atlas atlas(small_options(3), rec.ports());
	atlas.note_font(k_font, 1);
	std::vector<rnd::glyph_key> placed;
	for (std::uint32_t glyph = 1; glyph <= 80; ++glyph) {
		const int width = 3 + static_cast<int>(glyph * 7 % 13);
		const int height = 2 + static_cast<int>(glyph * 5 % 11);
		if (insert_sized(atlas, glyph, width, height) == rnd::glyph_insert::placed) {
			placed.push_back({ k_font, glyph });
			BOOST_TEST((atlas.find(placed.back())->size == glm::ivec2(width, height)));
		}
	}
	BOOST_TEST(placed.size() > static_cast<std::size_t>(k_per_page));
	while (atlas.flush_uploads() > 0) {
	}
	BOOST_TEST_REQUIRE(rec.uploads.size() == placed.size());

	for (std::size_t i = 0; i < placed.size(); ++i) {
		const rnd::glyph_cell& a = *atlas.find(placed[i]);
		BOOST_TEST(a.page < atlas.pages());
		BOOST_TEST(a.position.x >= 0);
		BOOST_TEST(a.position.y >= 0);
		BOOST_TEST(a.position.x + a.size.x <= k_page);
		BOOST_TEST(a.position.y + a.size.y <= k_page);
		check_upload(rec.uploads[i], a, static_cast<std::uint8_t>(placed[i].glyph));
		for (std::size_t j = 0; j < placed.size(); ++j) {
			const rnd::glyph_cell& b = *atlas.find(placed[j]);
			if (i == j || a.page != b.page) {
				continue;
			}
			if (j > i) {
				BOOST_TEST(!overlap(rect_of(a, k_padding), rect_of(b)), "glyph " << placed[i].glyph << " and "
					<< placed[j].glyph);
			}
			BOOST_TEST(!overlap(rect_of(rec.uploads[i].region), rect_of(b)), "border of " << placed[i].glyph
				<< " over " << placed[j].glyph);
		}
	}
}

BOOST_AUTO_TEST_CASE(ShelfPacking_AShortGlyphGoesToTheShortestShelfThatFits)
{
	recorder rec;
	rnd::glyph_atlas atlas(small_options(1), rec.ports());
	atlas.note_font(k_font, 1);
	BOOST_TEST((insert_sized(atlas, 1, 40, 20) == rnd::glyph_insert::placed));
	BOOST_TEST((insert_sized(atlas, 2, 30, 10) == rnd::glyph_insert::placed));
	BOOST_TEST((atlas.find({ k_font, 2 })->position == glm::ivec2(0, 20 + k_padding)));
	// Both shelves have room; the first is 20 high, the second 10.
	BOOST_TEST((insert_sized(atlas, 3, 20, 8) == rnd::glyph_insert::placed));
	BOOST_TEST((atlas.find({ k_font, 3 })->position == glm::ivec2(30 + k_padding, 20 + k_padding)));
}

BOOST_AUTO_TEST_CASE(EmptyGlyph_GetsAReadyCell_WithoutAnUpload)
{
	recorder rec;
	rnd::glyph_atlas atlas(small_options(1), rec.ports());
	atlas.note_font(k_font, 1);
	BOOST_TEST((insert_sized(atlas, 32, 0, 0) == rnd::glyph_insert::placed));
	const rnd::glyph_cell* cell = atlas.find({ k_font, 32 });
	BOOST_TEST_REQUIRE(cell != nullptr);
	BOOST_TEST(cell->ready);
	BOOST_TEST((cell->size == glm::ivec2(0, 0)));
	BOOST_TEST(atlas.pending_uploads() == 0u);
	BOOST_TEST(atlas.pages() == 0u);
	BOOST_TEST(atlas.flush_uploads() == 0u);
	BOOST_TEST(rec.uploads.empty());
	BOOST_TEST((insert_sized(atlas, 32, 0, 0) == rnd::glyph_insert::present));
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
	std::vector<rnd::glyph_request> batch;
	atlas.take_requests(batch);
	BOOST_TEST_REQUIRE(batch.size() == 2u);
	BOOST_TEST((batch[0].key == rnd::glyph_key{ k_font, 2 }));
	BOOST_TEST((batch[1].key == rnd::glyph_key{ k_font, 3 }));
	std::vector<rnd::glyph_request> again;
	atlas.take_requests(again);
	BOOST_TEST(again.empty());
	// Still being rasterized.
	BOOST_TEST(!atlas.request({ k_font, 2 }));
	BOOST_TEST((atlas.insert(fake_raster(batch[0], k_glyph, k_glyph, 2)) == rnd::glyph_insert::placed));
	BOOST_TEST(!atlas.request({ k_font, 2 }));
	// A reused buffer is emptied before the queue goes into it.
	BOOST_TEST(atlas.request({ k_font, 4 }));
	atlas.take_requests(batch);
	BOOST_TEST_REQUIRE(batch.size() == 1u);
	BOOST_TEST((batch[0].key == rnd::glyph_key{ k_font, 4 }));
}

BOOST_AUTO_TEST_CASE(Release_EndsTheRequestWithoutRefusing_TheSameKeyIsQueuedAgain)
{
	recorder rec;
	rnd::glyph_atlas atlas(small_options(1), rec.ports());
	atlas.note_font(k_font, 1);
	BOOST_TEST(atlas.request({ k_font, 2 }));
	std::vector<rnd::glyph_request> batch;
	atlas.take_requests(batch);
	BOOST_TEST_REQUIRE(batch.size() == 1u);
	BOOST_TEST(!atlas.request({ k_font, 2 }));

	atlas.release(batch[0]);
	BOOST_TEST(atlas.request({ k_font, 2 }));
	std::vector<rnd::glyph_request> again;
	atlas.take_requests(again);
	BOOST_TEST_REQUIRE(again.size() == 1u);
	BOOST_TEST((again[0] == batch[0]));
	BOOST_TEST(atlas.take_problems().empty());

	// A request of before a clear releases nothing: the key queued since then stays in flight once.
	atlas.note_font(k_font, 2);
	BOOST_TEST(atlas.request({ k_font, 2 }));
	atlas.release(batch[0]);
	BOOST_TEST(!atlas.request({ k_font, 2 }));
	// A placed glyph stays placed.
	atlas.take_requests(batch);
	BOOST_TEST_REQUIRE(batch.size() == 1u);
	BOOST_TEST((atlas.insert(fake_raster(batch[0], k_glyph, k_glyph, 2)) == rnd::glyph_insert::placed));
	atlas.release(batch[0]);
	BOOST_TEST(atlas.find({ k_font, 2 }) != nullptr);
	BOOST_TEST(!atlas.request({ k_font, 2 }));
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

BOOST_AUTO_TEST_CASE(ResolveGlyph_FirstFontThenFallbackThenNotdefOfTheFirstLoadedFont)
{
	const auto regular = metrics_with({ { U'A', 3 }, { U'B', 4 } });
	const auto symbols = metrics_with({ { U'B', 9 }, { char32_t{ 0x2116 }, 5 } });
	const std::pair<std::uint64_t, const rnd::font_metrics_table*> chain[] = { { 10, &regular }, { 20, &symbols } };

	BOOST_TEST((rnd::resolve_glyph(chain, U'A') == rnd::glyph_key{ 10, 3 }));
	BOOST_TEST((rnd::resolve_glyph(chain, U'B') == rnd::glyph_key{ 10, 4 }));
	BOOST_TEST((rnd::resolve_glyph(chain, char32_t{ 0x2116 }) == rnd::glyph_key{ 20, 5 }));
	BOOST_TEST((rnd::resolve_glyph(chain, U'Z') == rnd::glyph_key{ 10, 0 }));
	BOOST_TEST((rnd::resolve_glyph({}, U'A') == rnd::glyph_key{ 0, 0 }));

	const std::pair<std::uint64_t, const rnd::font_metrics_table*> loading_first[] = { { 5, nullptr },
		{ 20, &symbols } };
	BOOST_TEST((rnd::resolve_glyph(loading_first, U'Z') == rnd::glyph_key{ 20, 0 }));
	BOOST_TEST((rnd::resolve_glyph(loading_first, U'B') == rnd::glyph_key{ 20, 9 }));
	const std::pair<std::uint64_t, const rnd::font_metrics_table*> none_loaded[] = { { 5, nullptr } };
	BOOST_TEST((rnd::resolve_glyph(none_loaded, U'A') == rnd::glyph_key{ 0, 0 }));
}

BOOST_AUTO_TEST_SUITE_END()
