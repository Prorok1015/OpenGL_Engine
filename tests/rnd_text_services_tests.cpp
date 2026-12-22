#include <boost/test/unit_test.hpp>
#include "rnd_test_fonts.hpp"
#include "test_scene_env.hpp"
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/render/text/rnd_font_resource.h>
#include <snk/render/text/rnd_glyph_atlas.h>
#include <snk/render/text/rnd_glyph_atlas_feeder.h>
#include <snk/render/text/rnd_glyph_rasterizer.h>
#include <snk/render/text/rnd_text_services.h>
#include <snk/resource/res_system.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <sstream>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// rnd::text_services and rnd::measure_text (US-68-E #1654, EPIC-68 section 4.4) on a resource system whose tasks the
// test runs itself (test_util::manual_tasks): a font is a ".tfont" text file read by test_fonts::tfont_adapter,
// no FreeType.

namespace {

using test_fonts::tfont_adapter;

bool same(float a, float b)
{
	return std::fabs(a - b) <= 1e-5f * std::max(1.0f, std::fabs(b));
}

struct services_fixture : test_util::ram_res_env
{
	services_fixture()
	{
		rs->registrate_adapter<tfont_adapter>(tfont_adapter::INFO);
	}

	~services_fixture()
	{
		services.reset();
		rs->unregistrate_adapter(tfont_adapter::INFO);
	}

	rnd::text_services& make(std::size_t cache_entries = rnd::k_layout_cache_entries)
	{
		services = std::make_unique<rnd::text_services>(*rs, cache_entries);
		return *services;
	}

	static rnd::text_request request(std::string_view text, float size = 10.0f)
	{
		rnd::text_request out;
		out.text = text;
		out.size = size;
		return out;
	}

	// Each call asks for the fonts the chain has reached so far; each pump loads them. A stale layout (a font of the
	// chain reloads) is waited past too.
	std::shared_ptr<const rnd::text_layout> ready_layout(const res::tag& font, const rnd::text_request& request)
	{
		std::shared_ptr<const rnd::text_layout> out;
		for (int round = 0; round < 6; ++round) {
			out = services->layout(font, request, std::pmr::get_default_resource());
			if (out->run.status == rnd::layout_status::ok && !out->stale) {
				break;
			}
			pump();
		}
		BOOST_REQUIRE(static_cast<int>(out->run.status) == static_cast<int>(rnd::layout_status::ok));
		BOOST_REQUIRE(!out->stale);
		return out;
	}

	std::shared_ptr<const rnd::text_layout> layout_now(const res::tag& font, std::string_view text)
	{
		return services->layout(font, request(text), std::pmr::get_default_resource());
	}

	static bool not_ready(const rnd::text_layout& laid_out)
	{
		return laid_out.run.status == rnd::layout_status::not_ready;
	}

	std::unique_ptr<rnd::text_services> services;
};

const char* const k_ab = "glyph 65 600\nglyph 66 700\n";

}

BOOST_FIXTURE_TEST_SUITE(RndTextServicesTests, services_fixture)

BOOST_AUTO_TEST_CASE(MeasureText_IsNotReadyWhileTheFontLoads_ThenGivesItsSize)
{
	const res::tag font = put("a.tfont", k_ab);
	rnd::text_services& text = make();
	const rnd::text_measure loading = rnd::measure_text(text, font, request("AB"));
	BOOST_TEST(!loading.ready);
	BOOST_TEST(loading.size.x == 0.0f);
	BOOST_TEST(text.cached_layouts() == 0u);

	pump();
	const rnd::text_measure ready = rnd::measure_text(text, font, request("AB"));
	BOOST_TEST(ready.ready);
	BOOST_TEST(same(ready.size.x, (0.6f + 0.7f) * 10.0f));
	BOOST_TEST(same(ready.size.y, (0.8f + 0.2f) * 10.0f));
	BOOST_TEST(ready.lines == 1u);
	BOOST_TEST(!ready.truncated);
}

BOOST_AUTO_TEST_CASE(AFontThatDoesNotLoad_IsReady_NotWaitedForForever)
{
	rnd::text_services& text = make();
	const res::tag missing = tag_of("missing.tfont");
	(void)rnd::measure_text(text, missing, request("AB"));
	pump();
	BOOST_TEST(rnd::measure_text(text, missing, request("AB")).ready);
}

BOOST_AUTO_TEST_CASE(TheSameRequest_GetsTheCachedRun)
{
	const res::tag font = put("a.tfont", k_ab);
	rnd::text_services& text = make();
	(void)text.layout(font, request("AB"), std::pmr::get_default_resource());
	pump();
	const auto first = text.layout(font, request("AB"), std::pmr::get_default_resource());
	const auto second = text.layout(font, request("AB"), std::pmr::get_default_resource());
	BOOST_TEST(first.get() == second.get());
	BOOST_TEST(text.cached_layouts() == 1u);
}

BOOST_AUTO_TEST_CASE(EveryFieldOfTheRequest_IsPartOfTheKey)
{
	const res::tag font = put("a.tfont", k_ab);
	rnd::text_services& text = make();
	(void)text.layout(font, request("AB"), std::pmr::get_default_resource());
	pump();
	const rnd::text_request base = request("AB");
	std::vector<rnd::text_request> changed(9, base);
	changed[0].text = "BA";
	changed[1].size = 11.0f;
	changed[2].box.x = 5.0f;
	changed[3].box.y = 5.0f;
	changed[4].wrap = rnd::text_wrap::character;
	changed[5].overflow = rnd::text_overflow::ellipsis;
	changed[6].max_lines = 1;
	changed[7].line_spacing = 1.5f;
	changed[8].align_h = rnd::text_align_h::right;
	std::vector<std::shared_ptr<const rnd::text_layout>> runs{
		text.layout(font, base, std::pmr::get_default_resource()) };
	for (const rnd::text_request& each : changed) {
		runs.push_back(text.layout(font, each, std::pmr::get_default_resource()));
	}
	rnd::text_request vertical = base;
	vertical.align_v = rnd::text_align_v::bottom;
	runs.push_back(text.layout(font, vertical, std::pmr::get_default_resource()));
	for (std::size_t i = 0; i < runs.size(); ++i) {
		for (std::size_t j = i + 1; j < runs.size(); ++j) {
			BOOST_TEST(runs[i].get() != runs[j].get(), i << " vs " << j);
		}
	}
	BOOST_TEST(text.cached_layouts() == runs.size());
}

BOOST_AUTO_TEST_CASE(AChangedFontFile_IsLaidOutAgain_WithTheNewFont)
{
	const res::tag font = put("a.tfont", k_ab);
	rnd::text_services& text = make();
	(void)text.layout(font, request("AB"), std::pmr::get_default_resource());
	pump();
	const auto before = text.layout(font, request("AB"), std::pmr::get_default_resource());
	BOOST_TEST(same(before->run.bounds.x, 13.0f));

	BOOST_TEST(text.cached_layouts() == 1u);
	put("a.tfont", "glyph 65 1000\nglyph 66 1000\n");
	rs->signal_changed(font);
	pump();
	// The layouts with the old font leave the cache with it; each is kept until its request is laid out again.
	BOOST_TEST(text.cached_layouts() == 0u);
	BOOST_TEST(text.deferred_layouts() == 1u);
	(void)text.layout(font, request("AB"), std::pmr::get_default_resource());
	pump();
	const auto after = text.layout(font, request("AB"), std::pmr::get_default_resource());
	BOOST_REQUIRE(static_cast<int>(after->run.status) == static_cast<int>(rnd::layout_status::ok));
	BOOST_TEST(!after->stale);
	BOOST_TEST(after.get() != before.get());
	BOOST_TEST(same(after->run.bounds.x, 20.0f));
	BOOST_TEST(text.deferred_layouts() == 0u);
}

BOOST_AUTO_TEST_CASE(WhileAChangedFontLoads_TheOldLayoutComesBack_MarkedStale_ThenTheNewOne)
{
	const res::tag font = put("a.tfont", k_ab);
	rnd::text_services& text = make();
	const auto before = ready_layout(font, request("AB"));

	put("a.tfont", "glyph 65 1000\nglyph 66 1000\n");
	rs->signal_changed(font);
	pump();
	const auto during = layout_now(font, "AB");
	BOOST_REQUIRE(static_cast<int>(during->run.status) == static_cast<int>(rnd::layout_status::ok));
	BOOST_TEST(during->stale);
	BOOST_TEST(!before->stale);
	BOOST_TEST(same(during->run.bounds.x, 13.0f));
	BOOST_TEST(during->fonts.front()->generation() == before->fonts.front()->generation());
	const rnd::text_measure measured = rnd::measure_text(text, font, request("AB"));
	BOOST_TEST(measured.ready);
	BOOST_TEST(same(measured.size.x, 13.0f));
	// A request no layout was kept for waits, as on a first load.
	BOOST_TEST(not_ready(*layout_now(font, "BA")));

	pump();
	const auto after = layout_now(font, "AB");
	BOOST_TEST(!after->stale);
	BOOST_TEST(same(after->run.bounds.x, 20.0f));
	BOOST_TEST(text.deferred_layouts() == 0u);
}

BOOST_AUTO_TEST_CASE(TheFirstLoadOfAFont_IsNotReady_NoLayoutIsKeptForIt)
{
	const res::tag font = put("a.tfont", k_ab);
	rnd::text_services& text = make();
	BOOST_TEST(not_ready(*layout_now(font, "AB")));
	BOOST_TEST(text.deferred_layouts() == 0u);
	pump();
	BOOST_TEST(!layout_now(font, "AB")->stale);
}

BOOST_AUTO_TEST_CASE(TheNewLoad_LaidOutWithOnce_DropsEveryLayoutKeptForTheOldOne_AndFreesIt)
{
	const res::tag font = put("a.tfont", k_ab);
	rnd::text_services& text = make();
	std::weak_ptr<const rnd::font_resource> old_font;
	{
		const auto a = ready_layout(font, request("A"));
		(void)ready_layout(font, request("B"));
		old_font = a->fonts.front();
	}

	put("a.tfont", "glyph 65 1000\nglyph 66 1000\n");
	rs->signal_changed(font);
	pump();
	BOOST_TEST(text.deferred_layouts() == 2u);
	BOOST_TEST(layout_now(font, "A")->stale);
	pump();
	// Only "A" is asked for again; the layout kept for "B" goes with it.
	BOOST_TEST(!layout_now(font, "A")->stale);
	BOOST_TEST(text.deferred_layouts() == 0u);
	BOOST_TEST(old_font.expired());
}

BOOST_AUTO_TEST_CASE(KeptLayouts_CountInTheCacheLimit_AndGoFirst_TheOldestOfThem)
{
	const res::tag steady = put("a.tfont", k_ab);
	const res::tag changed = put("b.tfont", k_ab);
	rnd::text_services& text = make(4);
	const auto steady_a = ready_layout(steady, request("A"));
	(void)ready_layout(changed, request("A"));
	(void)ready_layout(changed, request("B"));

	put("b.tfont", "glyph 65 1000\nglyph 66 1000\n");
	rs->signal_changed(changed);
	pump();
	BOOST_TEST(text.deferred_layouts() == 2u);
	BOOST_TEST(text.cached_layouts() == 1u);
	// The kept layout of "B" is used again: the one of "A" is the oldest now.
	BOOST_TEST(layout_now(changed, "B")->stale);

	(void)layout_now(steady, "B");
	BOOST_TEST(text.deferred_layouts() == 2u);
	(void)layout_now(steady, "AB");
	BOOST_TEST(text.deferred_layouts() == 1u);
	BOOST_TEST(text.cached_layouts() == 3u);
	BOOST_TEST(layout_now(changed, "B")->stale);
	BOOST_TEST(not_ready(*layout_now(changed, "A")));
	// The live layouts stay while a kept one is left to drop.
	BOOST_TEST(layout_now(steady, "A").get() == steady_a.get());
}

BOOST_AUTO_TEST_CASE(TheChainFollowsTheFallbacks_AsTheyLoad)
{
	const res::tag cyrillic = put("b.tfont", "glyph 1046 900\n");
	const res::tag font = put("a.tfont", std::string(k_ab) + "fallback " + std::string(cyrillic.view()) + "\n");
	rnd::text_services& text = make();
	const std::string_view mixed = "A\xD0\x96";
	bool ready = false;
	for (int round = 0; round < 4 && !ready; ++round) {
		ready = rnd::measure_text(text, font, request(mixed)).ready;
		pump();
	}
	BOOST_REQUIRE(ready);
	const rnd::text_measure measured = rnd::measure_text(text, font, request(mixed));
	BOOST_TEST(same(measured.size.x, (0.6f + 0.9f) * 10.0f));
}

BOOST_AUTO_TEST_CASE(TheCache_KeepsTheMostRecentRuns_UpToItsLimit)
{
	const res::tag font = put("a.tfont", k_ab);
	rnd::text_services& text = make(2);
	(void)text.layout(font, request("A"), std::pmr::get_default_resource());
	pump();
	const auto a = text.layout(font, request("A"), std::pmr::get_default_resource());
	const auto b = text.layout(font, request("B"), std::pmr::get_default_resource());
	BOOST_TEST(text.layout(font, request("A"), std::pmr::get_default_resource()).get() == a.get());
	const auto ab = text.layout(font, request("AB"), std::pmr::get_default_resource());
	BOOST_TEST(text.cached_layouts() == 2u);
	BOOST_TEST(text.layout(font, request("A"), std::pmr::get_default_resource()).get() == a.get());
	BOOST_TEST(text.layout(font, request("B"), std::pmr::get_default_resource()).get() != b.get());
}

BOOST_AUTO_TEST_CASE(TheLayout_CarriesTheResolvedChain_ThatItsFontIndicesIndex)
{
	const res::tag cyrillic = put("b.tfont", "glyph 1046 900\n");
	const res::tag font = put("a.tfont", std::string(k_ab) + "fallback " + std::string(cyrillic.view()) + "\n");
	make();
	const auto laid_out = ready_layout(font, request("A\xD0\x96"));
	BOOST_REQUIRE(laid_out->fonts.size() == 2u);
	BOOST_TEST((laid_out->fonts[0]->get_tag() == font));
	BOOST_TEST((laid_out->fonts[1]->get_tag() == cyrillic));
	BOOST_REQUIRE(laid_out->run.quads.size() == 2u);
	BOOST_TEST(laid_out->run.quads[0].font_index == 0u);
	BOOST_TEST(laid_out->run.quads[1].font_index == 1u);
}

BOOST_AUTO_TEST_CASE(AFailedFallbackInTheMiddle_IsLeftOut_TheFontsAfterItStay)
{
	const res::tag cyrillic = put("c.tfont", "glyph 1046 900\n");
	const res::tag font = put("a.tfont", std::string(k_ab) + "fallback " + std::string(tag_of("missing.tfont").view())
		+ "\nfallback " + std::string(cyrillic.view()) + "\n");
	make();
	const auto laid_out = ready_layout(font, request("A\xD0\x96"));
	BOOST_REQUIRE(laid_out->fonts.size() == 2u);
	BOOST_TEST((laid_out->fonts[1]->get_tag() == cyrillic));
	BOOST_TEST(same(laid_out->run.bounds.x, (0.6f + 0.9f) * 10.0f));
}

BOOST_AUTO_TEST_CASE(AChangedFallbackFile_IsLaidOutAgain_ItsGenerationIsInTheKey)
{
	const res::tag cyrillic = put("b.tfont", "glyph 1046 900\n");
	const res::tag font = put("a.tfont", std::string(k_ab) + "fallback " + std::string(cyrillic.view()) + "\n");
	make();
	const auto before = ready_layout(font, request("A\xD0\x96"));
	BOOST_TEST(same(before->run.bounds.x, 15.0f));

	put("b.tfont", "glyph 1046 400\n");
	rs->signal_changed(cyrillic);
	pump();
	const auto after = ready_layout(font, request("A\xD0\x96"));
	BOOST_TEST(after.get() != before.get());
	BOOST_TEST(same(after->run.bounds.x, 10.0f));
	BOOST_TEST(after->fonts[1]->generation() != before->fonts[1]->generation());
}

// The layout reads a size or a box side that is not finite or not > 0 as none, and a line spacing that is not finite
// as 1: such requests are one key, so NaN never misses the cache, and the cache never holds two entries for them.
BOOST_AUTO_TEST_CASE(SizesAndBoxesTheLayoutReadsAsNone_AreOneKey_AndNaNHitsTheCache)
{
	const res::tag font = put("a.tfont", k_ab);
	rnd::text_services& text = make(1);
	(void)ready_layout(font, request("AB"));
	const float nan = std::numeric_limits<float>::quiet_NaN();
	const float inf = std::numeric_limits<float>::infinity();

	const auto none = text.layout(font, request("AB", 0.0f), std::pmr::get_default_resource());
	for (const float size : { nan, -1.0f, -0.0f, inf, -inf }) {
		BOOST_TEST(text.layout(font, request("AB", size), std::pmr::get_default_resource()).get() == none.get());
	}
	BOOST_TEST(text.cached_layouts() == 1u);
	BOOST_TEST(none->run.quads.empty());

	rnd::text_request boxed = request("AB");
	const auto unboxed = text.layout(font, boxed, std::pmr::get_default_resource());
	for (const float side : { nan, -5.0f, -0.0f, inf }) {
		boxed.box = { side, side };
		BOOST_TEST(text.layout(font, boxed, std::pmr::get_default_resource()).get() == unboxed.get());
	}
	rnd::text_request spaced = request("AB");
	spaced.line_spacing = nan;
	BOOST_TEST(text.layout(font, spaced, std::pmr::get_default_resource()).get() == unboxed.get());
	BOOST_TEST(text.cached_layouts() == 1u);
}

BOOST_AUTO_TEST_SUITE_END()

// The glyphs of a layout through the services' atlas and feeder (#1653 PR 2b-2, EPIC-68 section 4.2), with a fake
// rasterizer (an 8x8 raster per request, no FreeType) and a synchronous, a held or the services' own worker port.

namespace {

constexpr int k_raster = 8;

class fake_rasterizer final : public rnd::glyph_rasterizer_interface
{
public:
	batch_result rasterize(std::span<const std::byte>, std::uint32_t face_index,
		std::span<const rnd::glyph_request> requests, std::stop_token stop) const override
	{
		++calls;
		faces.push_back(face_index);
		batch_result result;
		for (const rnd::glyph_request& request : requests) {
			if (stop.stop_requested()) {
				result.cancelled.push_back(request);
				continue;
			}
			rnd::glyph_raster raster;
			raster.request = request;
			raster.size = { k_raster, k_raster };
			raster.pixels.assign(static_cast<std::size_t>(k_raster * k_raster), static_cast<std::uint8_t>(request.key.glyph));
			result.rasters.push_back(std::move(raster));
		}
		return result;
	}

	// The tests call it on the main thread only (the manual task system runs its tasks there).
	mutable int calls = 0;
	mutable std::vector<std::uint32_t> faces;
};

class throwing_rasterizer final : public rnd::glyph_rasterizer_interface
{
public:
	batch_result rasterize(std::span<const std::byte>, std::uint32_t, std::span<const rnd::glyph_request>,
		std::stop_token) const override
	{
		++calls;
		throw std::runtime_error("the face table is damaged");
	}

	mutable int calls = 0;
};

rnd::glyph_atlas_feeder::task_port sync_port()
{
	return [](rnd::glyph_atlas_feeder::batch_work work, rnd::glyph_atlas_feeder::batch_done done) {
		done(work(std::stop_token{}));
	};
}

// Holds each batch until the test releases it, as a worker that has not finished yet.
struct held_port
{
	struct task
	{
		rnd::glyph_atlas_feeder::batch_work work;
		rnd::glyph_atlas_feeder::batch_done done;
	};
	std::vector<task> tasks;

	rnd::glyph_atlas_feeder::task_port port()
	{
		return [this](rnd::glyph_atlas_feeder::batch_work work, rnd::glyph_atlas_feeder::batch_done done) {
			tasks.push_back(task{ std::move(work), std::move(done) });
		};
	}

	void release_all()
	{
		std::vector<task> now = std::exchange(tasks, {});
		for (task& each : now) {
			each.done(each.work(std::stop_token{}));
		}
	}
};

struct glyphs_fixture : services_fixture
{
	rnd::text_services& make_with(const rnd::glyph_atlas_options& options)
	{
		services = std::make_unique<rnd::text_services>(*rs, rnd::k_layout_cache_entries, options);
		return *services;
	}

	std::size_t ready_glyphs(const rnd::text_layout& laid_out) const
	{
		return static_cast<std::size_t>(std::ranges::count_if(laid_out.run.quads, [&](const rnd::glyph_quad& quad) {
			const rnd::glyph_cell* cell = services->glyph(laid_out, quad);
			return cell != nullptr && cell->ready;
		}));
	}

	std::size_t cells(const rnd::text_layout& laid_out) const
	{
		return static_cast<std::size_t>(std::ranges::count_if(laid_out.run.quads,
			[&](const rnd::glyph_quad& quad) { return services->glyph(laid_out, quad) != nullptr; }));
	}

	std::shared_ptr<fake_rasterizer> rasterizer = std::make_shared<fake_rasterizer>();
};

}

BOOST_FIXTURE_TEST_SUITE(RndTextServicesGlyphsTests, glyphs_fixture)

BOOST_AUTO_TEST_CASE(RequestedGlyphs_AfterATickAndAFlush_AreAllReady)
{
	const res::tag font = put("a.tfont", k_ab);
	rnd::text_services& text = make();
	text.set_glyph_rasterizer(rasterizer, sync_port());
	const auto laid_out = ready_layout(font, request("ABBA"));
	BOOST_REQUIRE(laid_out->run.quads.size() == 4u);

	text.request_glyphs(*laid_out);
	text.tick();
	BOOST_TEST(rasterizer->calls == 1);
	BOOST_TEST(cells(*laid_out) == 4u);
	BOOST_TEST(text.flush_glyph_uploads() == 2u);
	BOOST_TEST(ready_glyphs(*laid_out) == 4u);
	BOOST_TEST(text.problems().empty());

	// Placed glyphs are not asked for again.
	text.request_glyphs(*laid_out);
	text.tick();
	BOOST_TEST(rasterizer->calls == 1);
}

BOOST_AUTO_TEST_CASE(GlyphFontTag_NamesTheFontOfAnAtlasId_AndNothingForAnUnknownOne)
{
	const res::tag font = put("a.tfont", k_ab);
	rnd::text_services& text = make();
	text.set_glyph_rasterizer(rasterizer, sync_port());
	const auto laid_out = ready_layout(font, request("AB"));
	text.request_glyphs(*laid_out);
	text.tick();
	BOOST_TEST(text.glyph_font_tag(1) == font);
	BOOST_TEST(text.glyph_font_tag(99).view().empty());
}

BOOST_AUTO_TEST_CASE(GlyphFontTag_KeepsTheIdOfAFont_ThroughAReload)
{
	const res::tag font = put("a.tfont", k_ab);
	rnd::text_services& text = make();
	text.set_glyph_rasterizer(rasterizer, sync_port());
	text.request_glyphs(*ready_layout(font, request("AB")));
	text.tick();
	BOOST_REQUIRE(text.glyph_font_tag(1) == font);

	put("a.tfont", "glyph 65 1000\nglyph 66 1000\n");
	rs->signal_changed(font);
	pump();
	BOOST_TEST(text.glyph_font_tag(1) == font);
}

BOOST_AUTO_TEST_CASE(NoRasterizer_TheRequestsWait_NothingFails_UntilOneIsSet)
{
	const res::tag font = put("a.tfont", k_ab);
	rnd::text_services& text = make();
	const auto laid_out = ready_layout(font, request("AB"));
	text.request_glyphs(*laid_out);
	text.tick();
	text.tick();
	BOOST_TEST(cells(*laid_out) == 0u);
	BOOST_TEST(text.problems().empty());
	BOOST_TEST(text.problems_generation() == 0u);

	text.set_glyph_rasterizer(rasterizer, sync_port());
	text.tick();
	text.flush_glyph_uploads();
	BOOST_TEST(ready_glyphs(*laid_out) == 2u);
	BOOST_TEST(text.problems().empty());
}

BOOST_AUTO_TEST_CASE(FontReload_WhileABatchIsHeld_ClearsTheAtlas_DropsTheLateResult_TheNewGlyphsArePlaced)
{
	const res::tag font = put("a.tfont", k_ab);
	rnd::text_services& text = make();
	held_port tasks;
	text.set_glyph_rasterizer(rasterizer, tasks.port());
	const auto before = ready_layout(font, request("AB"));
	text.request_glyphs(*before);
	text.tick();
	BOOST_REQUIRE(tasks.tasks.size() == 1u);
	const std::uint64_t atlas_generation = text.atlas().generation();

	put("a.tfont", "glyph 65 1000\nglyph 66 1000\n");
	rs->signal_changed(font);
	pump();
	// The atlas clears when the new load is laid out with, not when the file changes (#1713).
	BOOST_TEST(text.atlas().generation() == atlas_generation);
	const auto after = ready_layout(font, request("AB"));
	BOOST_REQUIRE(after.get() != before.get());
	BOOST_TEST(text.atlas().generation() != atlas_generation);
	// The late result of the old load reaches the atlas neither as cells nor as problems.
	tasks.release_all();
	text.tick();
	text.flush_glyph_uploads();
	BOOST_TEST(text.atlas().pending_uploads() == 0u);
	BOOST_TEST(cells(*before) == 0u);
	BOOST_TEST(text.problems().empty());

	text.request_glyphs(*after);
	text.tick();
	BOOST_REQUIRE(tasks.tasks.size() == 1u);
	tasks.release_all();
	text.flush_glyph_uploads();
	BOOST_TEST(ready_glyphs(*after) == 2u);
	// The layout of the old load gets no cell of the new one.
	BOOST_TEST(cells(*before) == 0u);
	BOOST_TEST(text.problems().empty());
}

BOOST_AUTO_TEST_CASE(AReplacedRasterizer_ReleasesTheOldBatches_TheirGlyphsAreRequestedAgain)
{
	const res::tag font = put("a.tfont", k_ab);
	rnd::text_services& text = make();
	held_port tasks;
	text.set_glyph_rasterizer(rasterizer, tasks.port());
	const auto laid_out = ready_layout(font, request("AB"));
	text.request_glyphs(*laid_out);
	text.tick();
	BOOST_REQUIRE(tasks.tasks.size() == 1u);

	text.set_glyph_rasterizer(rasterizer, sync_port());
	tasks.release_all();
	text.request_glyphs(*laid_out);
	text.tick();
	text.flush_glyph_uploads();
	BOOST_TEST(ready_glyphs(*laid_out) == 2u);
	// The old batch's work saw its stop and did not rasterize.
	BOOST_TEST(rasterizer->calls == 1);
}

BOOST_AUTO_TEST_CASE(AtlasMaxBytes_IsRespected_TheRefusalIsAProblem)
{
	const res::tag font = put("a.tfont", k_ab);
	// One page of 16x16: one 8x8 glyph with its padding fills it.
	rnd::text_services& text = make_with(rnd::glyph_atlas_options{ .page_size = 16, .spread = 1, .padding = 1,
		.max_bytes = 16 * 16, .upload_bytes_per_frame = 1u << 20 });
	text.set_glyph_rasterizer(rasterizer, sync_port());
	const auto laid_out = ready_layout(font, request("AB"));
	text.request_glyphs(*laid_out);
	text.tick();
	text.flush_glyph_uploads();
	BOOST_TEST(ready_glyphs(*laid_out) == 1u);
	BOOST_TEST(text.atlas().pages() == 1u);
	const auto page_size = static_cast<std::uint64_t>(text.atlas().options().page_size);
	BOOST_TEST(text.atlas().bytes() == page_size * page_size);
	BOOST_REQUIRE(text.problems().size() == 1u);
	BOOST_TEST(text.problems().front().message.find("atlas is full") != std::string::npos);
	const std::uint64_t generation = text.problems_generation();
	BOOST_TEST(generation != 0u);

	// Reported once: the next ticks change nothing.
	text.request_glyphs(*laid_out);
	text.tick();
	BOOST_TEST(text.problems().size() == 1u);
	BOOST_TEST(text.problems_generation() == generation);
}

BOOST_AUTO_TEST_CASE(TheAtlasPorts_MakeEachPageOnce_AndUploadEachGlyphToItsPage)
{
	const res::tag font = put("a.tfont", k_ab);
	std::vector<std::uint32_t> made;
	std::vector<std::uint32_t> uploaded;
	rnd::glyph_atlas_ports ports;
	ports.make_page = [&made](std::uint32_t page, int page_size) {
		BOOST_TEST(page_size == 16);
		made.push_back(page);
		return true;
	};
	ports.upload = [&uploaded](std::uint32_t page, const rnd::atlas_region&, std::span<const std::uint8_t> pixels) {
		BOOST_TEST(!pixels.empty());
		uploaded.push_back(page);
	};
	// A page of 16x16 holds one 8x8 glyph with its padding: two glyphs, two pages.
	services = std::make_unique<rnd::text_services>(*rs, rnd::k_layout_cache_entries, rnd::glyph_atlas_options{
		.page_size = 16, .spread = 1, .padding = 1, .max_bytes = 4 * 16 * 16, .upload_bytes_per_frame = 1u << 20 },
		std::move(ports));
	rnd::text_services& text = *services;
	text.set_glyph_rasterizer(rasterizer, sync_port());
	const auto laid_out = ready_layout(font, request("ABAB"));
	text.request_glyphs(*laid_out);
	text.tick();
	BOOST_TEST(text.flush_glyph_uploads() == 2u);
	BOOST_TEST((made == std::vector<std::uint32_t>{ 0, 1 }));
	BOOST_TEST((uploaded == std::vector<std::uint32_t>{ 0, 1 }));
	BOOST_TEST(ready_glyphs(*laid_out) == 4u);

	// Placed glyphs make no page and upload nothing again.
	text.request_glyphs(*laid_out);
	text.tick();
	BOOST_TEST(text.flush_glyph_uploads() == 0u);
	BOOST_TEST(made.size() == 2u);
	BOOST_TEST(uploaded.size() == 2u);
}

BOOST_AUTO_TEST_CASE(WorkerPort_RasterizesOnTheTaskSystem_DoneOnTheMainQueue)
{
	const res::tag font = put("a.tfont", k_ab);
	rnd::text_services& text = make();
	text.set_glyph_rasterizer(rasterizer, text.worker_port(tasks));
	const auto laid_out = ready_layout(font, request("AB"));
	text.request_glyphs(*laid_out);
	text.tick();
	BOOST_TEST(cells(*laid_out) == 0u);
	pump();
	text.flush_glyph_uploads();
	BOOST_TEST(rasterizer->calls == 1);
	BOOST_TEST(ready_glyphs(*laid_out) == 2u);
}

BOOST_AUTO_TEST_CASE(ServicesDestroyed_WithABatchOnTheWorkerPort_TheLateDoneIsNeverCalled)
{
	const res::tag font = put("a.tfont", k_ab);
	rnd::text_services& text = make();
	int dones = 0;
	const rnd::glyph_atlas_feeder::task_port inner = text.worker_port(tasks);
	text.set_glyph_rasterizer(rasterizer,
		[inner, &dones](rnd::glyph_atlas_feeder::batch_work work, rnd::glyph_atlas_feeder::batch_done done) {
			inner(std::move(work), [&dones, done = std::move(done)](rnd::glyph_atlas_feeder::batch_result result) {
				++dones;
				done(std::move(result));
			});
		});
	const auto laid_out = ready_layout(font, request("AB"));
	text.request_glyphs(*laid_out);
	text.tick();

	services.reset();
	pump();
	BOOST_TEST(dones == 0);
	BOOST_TEST(rasterizer->calls == 0);
}

BOOST_AUTO_TEST_CASE(ServicesDestroyed_WithTheDoneAlreadyQueued_TheDoneIsNeverCalled)
{
	const res::tag font = put("a.tfont", k_ab);
	rnd::text_services& text = make();
	int dones = 0;
	const rnd::glyph_atlas_feeder::task_port inner = text.worker_port(tasks);
	text.set_glyph_rasterizer(rasterizer,
		[inner, &dones](rnd::glyph_atlas_feeder::batch_work work, rnd::glyph_atlas_feeder::batch_done done) {
			inner(std::move(work), [&dones, done = std::move(done)](rnd::glyph_atlas_feeder::batch_result result) {
				++dones;
				done(std::move(result));
			});
		});
	const auto laid_out = ready_layout(font, request("AB"));
	text.request_glyphs(*laid_out);
	text.tick();
	const std::size_t queued = tasks.pending_main(ds::main_class::general);
	while (tasks.run_one(ds::lane::compute)) {}
	BOOST_TEST(rasterizer->calls == 1);
	BOOST_REQUIRE(tasks.pending_main(ds::main_class::general) > queued);

	services.reset();
	pump();
	BOOST_TEST(dones == 0);
}

BOOST_AUTO_TEST_CASE(TheFaceIndexOfTheFont_IsTheFaceTheRasterizerGets)
{
	const res::tag font = put("a.tfont", "face 1\nglyph 65 600\n");
	rnd::text_services& text = make();
	text.set_glyph_rasterizer(rasterizer, sync_port());
	const auto laid_out = ready_layout(font, request("A"));
	text.request_glyphs(*laid_out);
	text.tick();
	BOOST_REQUIRE(rasterizer->faces.size() == 1u);
	BOOST_TEST(rasterizer->faces.front() == 1u);
}

BOOST_AUTO_TEST_CASE(ARasterizerThatThrows_FailsItsGlyphs_AsAProblem_AndIsNotAskedAgain)
{
	const res::tag font = put("a.tfont", k_ab);
	rnd::text_services& text = make();
	const auto throwing = std::make_shared<throwing_rasterizer>();
	text.set_glyph_rasterizer(throwing, sync_port());
	const auto laid_out = ready_layout(font, request("AB"));
	text.request_glyphs(*laid_out);
	text.tick();
	BOOST_TEST(throwing->calls == 1);
	BOOST_TEST(cells(*laid_out) == 0u);
	BOOST_REQUIRE(text.problems().size() == 1u);
	BOOST_TEST(text.problems().front().message.find("the face table is damaged") != std::string::npos);

	text.request_glyphs(*laid_out);
	text.tick();
	BOOST_TEST(throwing->calls == 1);
	BOOST_TEST(text.problems().size() == 1u);
}

// The text keeps its cells while the changed font loads; once the new one is laid out the atlas clears, and the
// text has no cell until its new glyphs are rasterized (a frame or two, EPIC-68 section 4.2).
BOOST_AUTO_TEST_CASE(WhileAChangedFontLoads_TheKeptLayoutDrawsWithTheOldCells_ThenTheNewGlyphsAreAllReady)
{
	const res::tag font = put("a.tfont", k_ab);
	rnd::text_services& text = make();
	text.set_glyph_rasterizer(rasterizer, sync_port());
	const auto before = ready_layout(font, request("AB"));
	text.request_glyphs(*before);
	text.tick();
	text.flush_glyph_uploads();
	BOOST_REQUIRE(ready_glyphs(*before) == 2u);

	put("a.tfont", "glyph 65 1000\nglyph 66 1000\n");
	rs->signal_changed(font);
	pump();
	const auto during = layout_now(font, "AB");
	BOOST_REQUIRE(during->stale);
	text.request_glyphs(*during);
	text.tick();
	BOOST_TEST(ready_glyphs(*during) == 2u);
	BOOST_TEST(rasterizer->calls == 1);

	pump();
	const auto after = ready_layout(font, request("AB"));
	BOOST_TEST(ready_glyphs(*during) == 0u);
	BOOST_TEST(ready_glyphs(*after) == 0u);
	text.request_glyphs(*after);
	text.tick();
	text.flush_glyph_uploads();
	BOOST_TEST(ready_glyphs(*after) == 2u);
	BOOST_TEST(text.problems().empty());
}

BOOST_AUTO_TEST_CASE(AChangedFontThatFailsToLoad_DropsItsCellsAndEveryLayoutKeptForIt)
{
	const res::tag font = put("a.tfont", k_ab);
	rnd::text_services& text = make();
	text.set_glyph_rasterizer(rasterizer, sync_port());
	for (std::string_view each : { "AB", "BA" }) {
		const auto laid_out = ready_layout(font, request(each));
		text.request_glyphs(*laid_out);
	}
	text.tick();
	text.flush_glyph_uploads();

	ram->erase(font);
	rs->signal_changed(font);
	pump();
	const auto during = layout_now(font, "AB");
	BOOST_REQUIRE(during->stale);
	BOOST_TEST(ready_glyphs(*during) == 2u);
	BOOST_TEST(text.deferred_layouts() == 2u);
	pump();
	// Only "AB" is asked for again; the failed load drops the layout kept for "BA" as well.
	const auto failed = layout_now(font, "AB");
	BOOST_TEST(!failed->stale);
	BOOST_TEST(failed->run.quads.empty());
	BOOST_TEST(text.deferred_layouts() == 0u);
	BOOST_TEST(ready_glyphs(*during) == 0u);
	BOOST_TEST(rnd::measure_text(text, font, request("AB")).font_missing);
}

BOOST_AUTO_TEST_SUITE_END()
