#include <snk/font_rasterizer/fnt_font_metrics.h>
#include <snk/font_rasterizer/fnt_glyph_rasterizer.h>
#include <snk/font_rasterizer/fnt_sdf.h>
#include <snk/render/text/rnd_font_metrics.h>
#include <snk/render/text/rnd_font_resource.h>
#include <snk/render/text/rnd_glyph_atlas.h>
#include <snk/render/text/rnd_glyph_atlas_feeder.h>
#include <snk/render/text/rnd_glyph_rasterizer.h>
#include <snk/resource/resources/res_resource_binary.h>

#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

// #1653 PR 2b: fnt::freetype_glyph_rasterizer over the shipped Noto Sans, fed to a real rnd::glyph_atlas by
// rnd::glyph_atlas_feeder through a synchronous or a held task port, with a recording upload port (no GL).

namespace
{
	std::vector<std::byte> read_noto_sans()
	{
		const std::filesystem::path path = std::filesystem::path(SNK_CORE_RES_DIR) / "fonts" / "NotoSans-Regular.ttf";
		std::ifstream stream(path, std::ios::binary);
		BOOST_REQUIRE_MESSAGE(stream.good(), path.string());
		const std::vector<char> chars((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
		std::vector<std::byte> bytes(chars.size());
		for (std::size_t i = 0; i < chars.size(); ++i) {
			bytes[i] = static_cast<std::byte>(chars[i]);
		}
		return bytes;
	}

	const std::vector<std::byte>& noto_sans()
	{
		static const std::vector<std::byte> bytes = read_noto_sans();
		return bytes;
	}

	// U+0020..U+007E, one glyph index each, deduplicated.
	std::vector<std::uint32_t> basic_latin()
	{
		std::vector<char32_t> codepoints;
		for (char32_t c = U' '; c <= U'~'; ++c) {
			codepoints.push_back(c);
		}
		std::vector<std::uint32_t> glyphs = fnt::glyph_indices(noto_sans(), codepoints);
		BOOST_REQUIRE(std::none_of(glyphs.begin(), glyphs.end(), [](std::uint32_t glyph) { return glyph == 0; }));
		std::sort(glyphs.begin(), glyphs.end());
		glyphs.erase(std::unique(glyphs.begin(), glyphs.end()), glyphs.end());
		return glyphs;
	}

	struct upload_recorder
	{
		std::vector<std::uint32_t> made_pages;
		std::size_t uploads = 0;

		rnd::glyph_atlas_ports ports()
		{
			return rnd::glyph_atlas_ports{
				.make_page = [this](std::uint32_t page, int) {
					made_pages.push_back(page);
					return true;
				},
				.upload = [this](std::uint32_t, const rnd::atlas_region&, std::span<const std::uint8_t>) { ++uploads; },
			};
		}
	};

	// What each rasterize call gave back, per font of the batch.
	struct batch_record
	{
		std::uint64_t font = 0;
		std::size_t requests = 0;
		std::size_t rasters = 0;
		std::size_t failures = 0;
		std::size_t cancelled = 0;
	};

	class recording_rasterizer final : public rnd::glyph_rasterizer_interface
	{
	public:
		batch_result rasterize(std::span<const std::byte> font_bytes, std::uint32_t face_index,
			std::span<const rnd::glyph_request> requests, std::stop_token stop) const override
		{
			batch_result result = m_inner.rasterize(font_bytes, face_index, requests, stop);
			records.push_back(batch_record{ .font = requests.empty() ? 0 : requests.front().key.font,
				.requests = requests.size(), .rasters = result.rasters.size(), .failures = result.failures.size(),
				.cancelled = result.cancelled.size() });
			return result;
		}

		mutable std::vector<batch_record> records;

	private:
		fnt::freetype_glyph_rasterizer m_inner;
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

	struct font_env
	{
		std::unordered_map<std::uint64_t, std::shared_ptr<const rnd::font_resource>> fonts;
		upload_recorder recorder;
		rnd::glyph_atlas atlas{ rnd::glyph_atlas_options{}, recorder.ports() };

		void load(std::uint64_t font, std::uint64_t generation)
		{
			set_lookup(font, generation);
			atlas.note_font(font, generation);
		}

		// What the lookup hands out, without telling the atlas.
		void set_lookup(std::uint64_t font, std::uint64_t generation)
		{
			const res::tag tag{ "memory://t/noto.ttf" };
			auto file = std::make_shared<const res::binary_resource>(tag, noto_sans());
			fonts[font] = std::make_shared<const rnd::font_resource>(tag, std::move(file),
				std::make_shared<const rnd::font_metrics_table>(), std::vector<res::tag>{}, 1.f, generation);
		}

		rnd::glyph_atlas_feeder::font_lookup lookup()
		{
			return [this](std::uint64_t font) {
				const auto it = fonts.find(font);
				return it != fonts.end() ? rnd::glyph_font_source{ .font = it->second, .face_index = 0 } : rnd::glyph_font_source{};
			};
		}

		std::size_t request_all(std::uint64_t font, const std::vector<std::uint32_t>& glyphs)
		{
			std::size_t queued = 0;
			for (const std::uint32_t glyph : glyphs) {
				queued += atlas.request(rnd::glyph_key{ .font = font, .glyph = glyph }) ? 1 : 0;
			}
			return queued;
		}

		void drain_uploads()
		{
			while (atlas.pending_uploads() > 0) {
				atlas.flush_uploads();
			}
		}

		std::size_t ready(std::uint64_t font, const std::vector<std::uint32_t>& glyphs) const
		{
			return static_cast<std::size_t>(std::count_if(glyphs.begin(), glyphs.end(), [&](std::uint32_t glyph) {
				const rnd::glyph_cell* cell = atlas.find(rnd::glyph_key{ .font = font, .glyph = glyph });
				return cell != nullptr && cell->ready;
			}));
		}

		std::size_t cells(std::uint64_t font, const std::vector<std::uint32_t>& glyphs) const
		{
			return static_cast<std::size_t>(std::count_if(glyphs.begin(), glyphs.end(),
				[&](std::uint32_t glyph) { return atlas.find(rnd::glyph_key{ .font = font, .glyph = glyph }) != nullptr; }));
		}
	};

	std::vector<rnd::glyph_request> requests_of(std::uint64_t font, std::span<const std::uint32_t> glyphs)
	{
		std::vector<rnd::glyph_request> requests;
		for (const std::uint32_t glyph : glyphs) {
			requests.push_back(rnd::glyph_request{ .key = { .font = font, .glyph = glyph }, .font_generation = 1,
				.atlas_generation = 0 });
		}
		return requests;
	}

	// A..Z and a..x, as the parallel test of rasterize_sdf (fnt_sdf_tests.cpp).
	std::vector<std::uint32_t> fifty_letters()
	{
		std::vector<char32_t> codepoints;
		codepoints.reserve(50);
		for (char32_t c = U'A'; c <= U'Z'; ++c) {
			codepoints.push_back(c);
		}
		for (char32_t c = U'a'; c <= U'x'; ++c) {
			codepoints.push_back(c);
		}
		const std::vector<std::uint32_t> glyphs = fnt::glyph_indices(noto_sans(), codepoints);
		BOOST_REQUIRE_EQUAL(glyphs.size(), codepoints.size());
		BOOST_REQUIRE(std::none_of(glyphs.begin(), glyphs.end(), [](std::uint32_t glyph) { return glyph == 0; }));
		return glyphs;
	}

	bool same(const rnd::glyph_rasterizer_interface::batch_result& a, const rnd::glyph_rasterizer_interface::batch_result& b)
	{
		const auto same_raster = [](const rnd::glyph_raster& x, const rnd::glyph_raster& y) {
			return x.request == y.request && x.size == y.size && x.offset == y.offset && x.pixels == y.pixels;
		};
		return a.rasters.size() == b.rasters.size() &&
			std::equal(a.rasters.begin(), a.rasters.end(), b.rasters.begin(), same_raster) && a.failures == b.failures &&
			a.cancelled == b.cancelled;
	}
}

BOOST_FIXTURE_TEST_SUITE(FntGlyphRasterizer, font_env)

BOOST_AUTO_TEST_CASE(BasicLatin_FedSynchronously_IsAllReadyOnOnePage)
{
	const std::vector<std::uint32_t> glyphs = basic_latin();
	load(1, 1);
	BOOST_REQUIRE_EQUAL(request_all(1, glyphs), glyphs.size());
	const auto rasterizer = std::make_shared<const fnt::freetype_glyph_rasterizer>();
	rnd::glyph_atlas_feeder feeder(atlas, rasterizer, lookup(), sync_port());
	feeder.tick();
	BOOST_TEST(feeder.in_flight() == 0u);
	BOOST_TEST(feeder.waiting() == 0u);
	drain_uploads();

	BOOST_TEST(ready(1, glyphs) == glyphs.size());
	BOOST_TEST(atlas.pages() == 1u);
	BOOST_TEST(recorder.made_pages.size() == 1u);
	BOOST_TEST(atlas.take_problems().empty());
	// The space draws nothing: a 0x0 cell and no upload; every other glyph is one region.
	const std::uint32_t space = fnt::glyph_index(noto_sans(), U' ');
	const rnd::glyph_cell* space_cell = atlas.find(rnd::glyph_key{ .font = 1, .glyph = space });
	BOOST_REQUIRE(space_cell != nullptr);
	BOOST_TEST(space_cell->size.x == 0);
	BOOST_TEST(recorder.uploads == glyphs.size() - 1);
	// The offset is the bitmap's top-left corner, y up: an 'A' starts above the baseline.
	const rnd::glyph_cell* a = atlas.find(rnd::glyph_key{ .font = 1, .glyph = fnt::glyph_index(noto_sans(), U'A') });
	BOOST_REQUIRE(a != nullptr);
	BOOST_TEST(a->offset.y > 0);
	BOOST_TEST(a->size.y > a->offset.y);
}

BOOST_AUTO_TEST_CASE(FontReload_WhileABatchIsInFlight_DropsTheLateResult_AndPlacesTheNewRequests)
{
	const std::vector<std::uint32_t> glyphs = basic_latin();
	load(1, 1);
	request_all(1, glyphs);
	held_port tasks;
	const auto rasterizer = std::make_shared<const fnt::freetype_glyph_rasterizer>();
	rnd::glyph_atlas_feeder feeder(atlas, rasterizer, lookup(), tasks.port());
	feeder.tick();
	BOOST_REQUIRE_EQUAL(tasks.tasks.size(), 1u);

	load(1, 2);
	tasks.release_all();
	BOOST_TEST(cells(1, glyphs) == 0u);
	BOOST_TEST(atlas.take_problems().empty());

	BOOST_REQUIRE_EQUAL(request_all(1, glyphs), glyphs.size());
	feeder.tick();
	BOOST_REQUIRE_EQUAL(tasks.tasks.size(), 1u);
	tasks.release_all();
	drain_uploads();
	BOOST_TEST(ready(1, glyphs) == glyphs.size());
	BOOST_TEST(atlas.pages() == 1u);
	BOOST_TEST(atlas.take_problems().empty());
}

BOOST_AUTO_TEST_CASE(ForgetFont_WhileItsBatchIsHeld_ReachesTheAtlasNeitherAsRastersNorFailures)
{
	const std::vector<std::uint32_t> glyphs = basic_latin();
	load(1, 1);
	load(2, 1);
	request_all(1, glyphs);
	request_all(2, glyphs);
	held_port tasks;
	const auto rasterizer = std::make_shared<recording_rasterizer>();
	rnd::glyph_atlas_feeder feeder(atlas, rasterizer, lookup(), tasks.port());
	feeder.tick();
	BOOST_REQUIRE_EQUAL(tasks.tasks.size(), 2u);

	atlas.forget_font(1);
	fonts.erase(1);
	feeder.cancel_font(1, UINT64_MAX);
	tasks.release_all();

	// Font 1's batch returned without reaching the rasterizer; font 2's ran to the end.
	BOOST_REQUIRE_EQUAL(rasterizer->records.size(), 1u);
	BOOST_TEST(rasterizer->records.front().font == 2u);
	BOOST_TEST(rasterizer->records.front().rasters == glyphs.size());
	BOOST_TEST(rasterizer->records.front().cancelled == 0u);
	BOOST_TEST(cells(1, glyphs) == 0u);
	BOOST_TEST(atlas.take_problems().empty());
	BOOST_TEST(!atlas.request(rnd::glyph_key{ .font = 1, .glyph = glyphs.front() }));

	// Forgetting a font with glyphs in flight cleared the atlas, so font 2's late rasters were stale: it asks again.
	BOOST_TEST(cells(2, glyphs) == 0u);
	BOOST_REQUIRE_EQUAL(request_all(2, glyphs), glyphs.size());
	feeder.tick();
	tasks.release_all();
	drain_uploads();
	BOOST_TEST(ready(2, glyphs) == glyphs.size());
	BOOST_TEST(atlas.take_problems().empty());
}

BOOST_AUTO_TEST_CASE(Limits_CutBatches_KeepTheRestWaiting_UntilAllArePlaced)
{
	const std::vector<std::uint32_t> glyphs = basic_latin();
	load(1, 1);
	request_all(1, glyphs);
	held_port tasks;
	const auto rasterizer = std::make_shared<recording_rasterizer>();
	rnd::glyph_atlas_feeder feeder(atlas, rasterizer, lookup(), tasks.port(),
		rnd::glyph_feeder_limits{ .max_glyphs_per_batch = 16, .max_batches_in_flight = 2 });
	feeder.tick();
	BOOST_TEST(feeder.in_flight() == 2u);
	BOOST_TEST(feeder.waiting() == glyphs.size() - 32);

	for (int round = 0; round < 16 && !tasks.tasks.empty(); ++round) {
		tasks.release_all();
		feeder.tick();
	}
	BOOST_TEST(tasks.tasks.empty());
	BOOST_TEST(feeder.waiting() == 0u);
	drain_uploads();
	BOOST_TEST(ready(1, glyphs) == glyphs.size());
	BOOST_TEST(std::all_of(rasterizer->records.begin(), rasterizer->records.end(),
		[](const batch_record& record) { return record.requests <= 16u && record.cancelled == 0u; }));
}

BOOST_AUTO_TEST_CASE(FeederDestroyed_WhileABatchIsHeld_TheLateDoneTouchesNothing)
{
	const std::vector<std::uint32_t> glyphs = basic_latin();
	load(1, 1);
	request_all(1, glyphs);
	held_port tasks;
	const auto rasterizer = std::make_shared<recording_rasterizer>();
	{
		rnd::glyph_atlas_feeder feeder(atlas, rasterizer, lookup(), tasks.port());
		feeder.tick();
	}
	tasks.release_all();
	BOOST_TEST(rasterizer->records.empty());
	BOOST_TEST(cells(1, glyphs) == 0u);
}

BOOST_AUTO_TEST_CASE(PortStopsABatch_ItsRequestsAreDropped_NotSubmittedAgain)
{
	const std::vector<std::uint32_t> glyphs = basic_latin();
	load(1, 1);
	BOOST_REQUIRE_EQUAL(request_all(1, glyphs), glyphs.size());
	std::stop_source shutdown;
	shutdown.request_stop();
	std::size_t submitted = 0;
	const auto rasterizer = std::make_shared<recording_rasterizer>();
	rnd::glyph_atlas_feeder feeder(atlas, rasterizer, lookup(),
		[&](rnd::glyph_atlas_feeder::batch_work work, rnd::glyph_atlas_feeder::batch_done done) {
			++submitted;
			done(work(shutdown.get_token()));
		});
	feeder.tick();
	BOOST_TEST(submitted == 1u);
	BOOST_REQUIRE_EQUAL(rasterizer->records.size(), 1u);
	BOOST_TEST(rasterizer->records.front().cancelled == glyphs.size());
	BOOST_TEST(feeder.in_flight() == 0u);
	BOOST_TEST(feeder.waiting() == 0u);
	BOOST_TEST(cells(1, glyphs) == 0u);
	BOOST_TEST(atlas.take_problems().empty());

	feeder.tick();
	BOOST_TEST(submitted == 1u);
	BOOST_TEST(rasterizer->records.size() == 1u);
	// Neither placed nor refused: released in the atlas, so asking again queues the glyph again.
	BOOST_TEST(atlas.request(rnd::glyph_key{ .font = 1, .glyph = glyphs.front() }));
	BOOST_TEST(atlas.take_problems().empty());
}

BOOST_AUTO_TEST_CASE(LateCancelOfTheOldGeneration_DropsOnlyItsBatch_TheNewOneIsPlaced)
{
	const std::vector<std::uint32_t> glyphs = basic_latin();
	load(1, 1);
	request_all(1, glyphs);
	held_port tasks;
	const auto rasterizer = std::make_shared<recording_rasterizer>();
	rnd::glyph_atlas_feeder feeder(atlas, rasterizer, lookup(), tasks.port());
	feeder.tick();
	BOOST_REQUIRE_EQUAL(tasks.tasks.size(), 1u);

	load(1, 2);
	BOOST_REQUIRE_EQUAL(request_all(1, glyphs), glyphs.size());
	feeder.tick();
	BOOST_REQUIRE_EQUAL(tasks.tasks.size(), 2u);
	feeder.cancel_font(1, 2);
	tasks.release_all();

	// Only the generation 2 batch reached the rasterizer.
	BOOST_REQUIRE_EQUAL(rasterizer->records.size(), 1u);
	BOOST_TEST(rasterizer->records.front().rasters == glyphs.size());
	BOOST_TEST(feeder.in_flight() == 0u);
	drain_uploads();
	BOOST_TEST(ready(1, glyphs) == glyphs.size());
	BOOST_TEST(atlas.take_problems().empty());
}

BOOST_AUTO_TEST_CASE(FontFileOverTheLimit_FailsEveryRequest_WithoutFreeType)
{
	const std::vector<std::byte> huge(fnt::k_max_font_file_bytes + 1, std::byte{ 0 });
	const std::uint32_t glyphs[]{ 1, 2, 3 };
	const std::vector<rnd::glyph_request> requests = requests_of(1, glyphs);
	const fnt::freetype_glyph_rasterizer rasterizer;
	const auto result = rasterizer.rasterize(huge, 0, requests, std::stop_token{});
	BOOST_TEST(result.rasters.empty());
	BOOST_TEST(result.cancelled.empty());
	BOOST_REQUIRE_EQUAL(result.failures.size(), requests.size());
	for (std::size_t i = 0; i < requests.size(); ++i) {
		BOOST_TEST((result.failures[i].first == requests[i]));
		// Zero bytes through FreeType would say "not a font".
		BOOST_TEST(result.failures[i].second == "font file of " + std::to_string(huge.size()) + " bytes is over the 64 MiB limit");
	}
}

BOOST_AUTO_TEST_CASE(BadGlyphIndex_FailsAlone_TheOthersArePlaced)
{
	const std::vector<std::uint32_t> good{ fnt::glyph_index(noto_sans(), U'A'), fnt::glyph_index(noto_sans(), U'B') };
	constexpr std::uint32_t k_bad = 99999;
	load(1, 1);
	request_all(1, good);
	BOOST_REQUIRE(atlas.request(rnd::glyph_key{ .font = 1, .glyph = k_bad }));
	const auto rasterizer = std::make_shared<const fnt::freetype_glyph_rasterizer>();
	rnd::glyph_atlas_feeder feeder(atlas, rasterizer, lookup(), sync_port());
	feeder.tick();
	drain_uploads();

	BOOST_TEST(ready(1, good) == good.size());
	BOOST_TEST(atlas.find(rnd::glyph_key{ .font = 1, .glyph = k_bad }) == nullptr);
	BOOST_TEST(!atlas.request(rnd::glyph_key{ .font = 1, .glyph = k_bad }));
	const std::vector<rnd::atlas_problem> problems = atlas.take_problems();
	BOOST_REQUIRE_EQUAL(problems.size(), 1u);
	BOOST_TEST(problems.front().font == 1u);
	BOOST_TEST(problems.front().message.find("99999") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(FontTheLookupDoesNotHave_ItsRequestsFail)
{
	load(1, 1);
	fonts.erase(1);
	const std::uint32_t glyph = fnt::glyph_index(noto_sans(), U'A');
	BOOST_REQUIRE(atlas.request(rnd::glyph_key{ .font = 1, .glyph = glyph }));
	const auto rasterizer = std::make_shared<recording_rasterizer>();
	rnd::glyph_atlas_feeder feeder(atlas, rasterizer, lookup(), sync_port());
	feeder.tick();
	BOOST_TEST(rasterizer->records.empty());
	BOOST_TEST(!atlas.request(rnd::glyph_key{ .font = 1, .glyph = glyph }));
	const std::vector<rnd::atlas_problem> problems = atlas.take_problems();
	BOOST_REQUIRE_EQUAL(problems.size(), 1u);
	BOOST_TEST(problems.front().message.find("font is not loaded") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(LookupHasANewerLoad_TheRequestsAreDropped_NothingFails)
{
	const std::vector<std::uint32_t> glyphs{ fnt::glyph_index(noto_sans(), U'A'), fnt::glyph_index(noto_sans(), U'B') };
	load(1, 1);
	BOOST_REQUIRE_EQUAL(request_all(1, glyphs), glyphs.size());
	set_lookup(1, 2);
	const auto rasterizer = std::make_shared<recording_rasterizer>();
	rnd::glyph_atlas_feeder feeder(atlas, rasterizer, lookup(), sync_port());
	feeder.tick();

	BOOST_TEST(rasterizer->records.empty());
	BOOST_TEST(feeder.waiting() == 0u);
	BOOST_TEST(feeder.in_flight() == 0u);
	BOOST_TEST(cells(1, glyphs) == 0u);
	BOOST_TEST(atlas.take_problems().empty());
}

BOOST_AUTO_TEST_CASE(LookupHasAnOlderLoad_TheRequestsWait_AndGoOnceItCatchesUp)
{
	const std::vector<std::uint32_t> glyphs{ fnt::glyph_index(noto_sans(), U'A'), fnt::glyph_index(noto_sans(), U'B') };
	set_lookup(1, 1);
	atlas.note_font(1, 2);
	BOOST_REQUIRE_EQUAL(request_all(1, glyphs), glyphs.size());
	const auto rasterizer = std::make_shared<recording_rasterizer>();
	rnd::glyph_atlas_feeder feeder(atlas, rasterizer, lookup(), sync_port());
	feeder.tick();

	BOOST_TEST(rasterizer->records.empty());
	BOOST_TEST(feeder.waiting() == glyphs.size());
	BOOST_TEST(feeder.in_flight() == 0u);
	feeder.tick();
	BOOST_TEST(feeder.waiting() == glyphs.size());

	set_lookup(1, 2);
	feeder.tick();
	drain_uploads();
	BOOST_REQUIRE_EQUAL(rasterizer->records.size(), 1u);
	BOOST_TEST(rasterizer->records.front().rasters == glyphs.size());
	BOOST_TEST(feeder.waiting() == 0u);
	BOOST_TEST(ready(1, glyphs) == glyphs.size());
	BOOST_TEST(atlas.take_problems().empty());
}

BOOST_AUTO_TEST_CASE(TwoRasterizersOnTwoThreads_OverTheSameBytes_GiveTheSingleThreadedResults)
{
	// AC 3 of #1653 through the class: two instances at once over one font, no race (TSan and ASan run this). The
	// constructor pins spread_px to rnd::sdf_spread_px, so the instances differ by em_px instead.
	const std::vector<std::uint32_t> glyphs = fifty_letters();
	const std::vector<rnd::glyph_request> requests = requests_of(1, glyphs);
	fnt::sdf_settings large;
	large.em_px = 64;
	const fnt::freetype_glyph_rasterizer at48;
	const fnt::freetype_glyph_rasterizer at64(large);
	const auto expected48 = at48.rasterize(noto_sans(), 0, requests, std::stop_token{});
	const auto expected64 = at64.rasterize(noto_sans(), 0, requests, std::stop_token{});
	BOOST_REQUIRE_EQUAL(expected48.rasters.size(), requests.size());
	BOOST_REQUIRE_EQUAL(expected64.rasters.size(), requests.size());
	BOOST_REQUIRE(!same(expected48, expected64));

	for (int round = 0; round < 4; ++round) {
		rnd::glyph_rasterizer_interface::batch_result got48;
		rnd::glyph_rasterizer_interface::batch_result got64;
		// No BOOST_TEST on the threads: Boost.Test is not thread-safe.
		std::thread first([&] { got48 = at48.rasterize(noto_sans(), 0, requests, std::stop_token{}); });
		std::thread second([&] { got64 = at64.rasterize(noto_sans(), 0, requests, std::stop_token{}); });
		first.join();
		second.join();
		BOOST_TEST(same(got48, expected48), "round " << round << ", em 48");
		BOOST_TEST(same(got64, expected64), "round " << round << ", em 64");
	}
}

BOOST_AUTO_TEST_SUITE_END()
