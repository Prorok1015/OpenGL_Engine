#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include "geom/rnd_geom_manager.h"
#include <snk/common/eng_frame_metrics.h>
#include <snk/render/geom/rnd_geometry_desc.h>
#include <snk/render/rnd_render_system.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/resource/res_memory.h>
#include <snk/resource/res_system.h>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

// #1816: the renderer's rows of the memory report.

namespace
{
	using namespace rnd::driver;

	struct render_memory_fixture : test_util::null_engine_fixture
	{
		render_memory_fixture()
			: null_engine_fixture(false, [this](res::resource_system&) {
				storage.construct<ds::frame_metrics>();
				storage.construct<res::resource_sizes>();
			})
			, textures(storage.require<rnd::render_system>().get_texture_manager())
			, resources(storage.require<res::resource_system>())
		{
		}

		// The owners asked now, those render_init registered too.
		ds::memory_snapshot ask()
		{
			ds::frame_metrics now;
			const auto render = now.memory().add("render", [this](ds::memory_rows& rows) { storage.require<rnd::render_system>().report_memory(rows); });
			const auto cache = now.memory().add("resource",
				[this](ds::memory_rows& rows) { res::report_memory(resources, storage.require<res::resource_sizes>(), rows); });
			now.watch();
			now.begin_frame();
			return *now.memory().snapshot();
		}

		static ds::memory_row row_of(const std::vector<ds::memory_row>& rows, std::string_view what)
		{
			for (const ds::memory_row& row : rows) {
				if (row.what == what) return row;
			}
			return { .module = {}, .what = {}, .bytes = 0, .count = 0 };
		}

		ds::memory_row video(std::string_view what) { return row_of(ask().video, what); }

		void check_textures_add_up()
		{
			const ds::memory_snapshot memory = ask();
			std::uint64_t sum = 0;
			for (const std::string_view kind : { "textures of files", "runtime images", "render targets", "glyph atlas", "other textures" }) {
				sum += row_of(memory.video, kind).bytes.value();
			}
			BOOST_TEST(sum == textures.stats().bytes);
			BOOST_REQUIRE(memory.textures.has_value());
			BOOST_TEST(memory.textures->bytes == sum);
		}

		static texture_header header_of(std::uint32_t side, texture_usage usage)
		{
			texture_header header;
			header.usage = usage;
			header.data.extent.width = side;
			header.data.extent.height = side;
			header.data.format = texture_header::TYPE::RGBA8;
			return header;
		}

		rnd::texture_manager& textures;
		res::resource_system& resources;
	};
}

BOOST_FIXTURE_TEST_SUITE(RndMemoryReportTests, render_memory_fixture)

BOOST_AUTO_TEST_CASE(EveryTexture_IsInOneKind)
{
	check_textures_add_up();
	const ds::memory_snapshot before = ask();
	const auto grown = [&](std::string_view what) { return video(what).bytes.value() - row_of(before.video, what).bytes.value(); };

	textures.generate(res::tag{ "memory://report/plain" }, header_of(8, texture_usage::sampled));
	BOOST_TEST(grown("other textures") == 256u);
	textures.generate(res::tag{ "memory://report/target" }, header_of(16, texture_usage::color_target | texture_usage::sampled));
	BOOST_TEST(grown("render targets") == 1024u);
	textures.generate(res::tag{ "memory://glyph_atlas/page_77" }, header_of(4, texture_usage::sampled));
	BOOST_TEST(grown("glyph atlas") == 64u);
	const res::tag picture{ "memory://runtime/report" };
	const std::vector<std::uint8_t> pixels(2 * 2 * 4, std::uint8_t{ 1 });
	BOOST_REQUIRE(textures.register_pixels(picture, pixels, { 2, 2 }).is_valid());
	BOOST_TEST(grown("runtime images") == 16u);
	BOOST_TEST(row_of(ask().cpu, "copies of runtime images").bytes.value() == 16u);
	check_textures_add_up();

	BOOST_TEST(textures.release(picture));
	textures.remove(res::tag{ "memory://report/target" });
	BOOST_TEST(grown("runtime images") == 0u);
	BOOST_TEST(grown("render targets") == 0u);
	check_textures_add_up();
}

BOOST_AUTO_TEST_CASE(ATextureTheBudgetUnloads_LeavesItsRow_AndIsCounted)
{
	const std::vector<std::uint8_t> pixels(2 * 2 * 4, std::uint8_t{ 1 });
	BOOST_REQUIRE(textures.register_pixels(res::tag{ "memory://runtime/unused" }, pixels, { 2, 2 }).is_valid());
	textures.set_texture_budget(1, 1);
	BOOST_REQUIRE_EQUAL(run_frames(6), 6);
	const ds::memory_snapshot memory = ask();
	BOOST_TEST(row_of(memory.video, "runtime images").bytes.value() == 0u);
	BOOST_TEST(memory.textures->budget == 1u);
	BOOST_TEST(memory.textures->unloaded >= 1u);
	check_textures_add_up();
}

BOOST_AUTO_TEST_CASE(AGeometry_IsCountedInTheCacheAndOnTheGpu)
{
	const std::uint64_t loaded_before = row_of(ask().cpu, "geometry").bytes.value();
	rnd::geom_manager geometry(storage.require<rnd::render_system>().get_driver(), resources);
	const res::tag tag{ "memory://report/triangle.desc" };
	BOOST_REQUIRE(resources.store(tag, test_util::to_bytes(
		R"json({"__type":"geometry_desc","layout":{"position":"vec3"},"indices":[0,1,2],"vertices":[0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0]})json")));
	const auto held = resources.require_sync<rnd::geometry_desc>(tag);
	test_util::pump(tasks);
	BOOST_REQUIRE(held.is_ready());
	for (int attempt = 0; attempt < 16 && !geometry.require_geometry(tag); ++attempt) test_util::pump(tasks);
	BOOST_REQUIRE(geometry.find_geometry(tag));

	constexpr std::uint64_t vertex_bytes = 36;
	constexpr std::uint64_t index_bytes = 12;
	BOOST_TEST(row_of(ask().cpu, "geometry").bytes.value() >= loaded_before + vertex_bytes + index_bytes);

	ds::frame_metrics now;
	const auto owner = now.memory().add("render", [&](ds::memory_rows& rows) { geometry.report_memory(rows); });
	now.watch();
	now.begin_frame();
	BOOST_TEST(row_of(now.memory().snapshot()->video, "geometry").bytes.value() == vertex_bytes + index_bytes);
	BOOST_TEST(row_of(now.memory().snapshot()->cpu, "indices kept to check draws").bytes.value() == index_bytes);
}

BOOST_AUTO_TEST_CASE(TheRenderer_RegistersItself_AndItsBuffersAreThere)
{
	auto& metrics = storage.require<ds::frame_metrics>();
	metrics.watch();
	metrics.begin_frame();
	BOOST_REQUIRE(metrics.memory().snapshot());
	const auto& rows = metrics.memory().snapshot()->video;
	BOOST_TEST(row_of(rows, "geometry").module == "render");
	BOOST_TEST(row_of(rows, "objects and bones of the frame").bytes.value() > 0u);
	BOOST_TEST(row_of(rows, "material parameters").module == "render");
}

BOOST_AUTO_TEST_SUITE_END()
