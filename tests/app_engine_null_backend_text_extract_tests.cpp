#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include "rnd_test_fonts.hpp"
#include <snk/render/rnd_frame_context.h>
#include <snk/render/text/rnd_glyph_atlas_feeder.h>
#include <snk/render/text/rnd_glyph_rasterizer.h>
#include <snk/render/text/rnd_text_frame.h>
#include <snk/render/text/rnd_text_services.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_text.h>
#include <entt/entt.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

// The texts the render extractor finds each frame (US-68-F #1655 PR 2, EPIC-68 section 4.5): the cached layout of each
// entity with a text_component, its glyphs asked of the atlas and the ready ones with their cells, in the frame's
// rnd::text_frame. Null render backend, fonts from ".tfont" files, an 8x8 fake rasterizer on a synchronous port.

namespace {

class square_rasterizer final : public rnd::glyph_rasterizer_interface
{
public:
	batch_result rasterize(std::span<const std::byte>, std::uint32_t, std::span<const rnd::glyph_request> requests,
		std::stop_token) const override
	{
		batch_result result;
		for (const rnd::glyph_request& request : requests) {
			rnd::glyph_raster raster;
			raster.request = request;
			raster.size = { 8, 8 };
			raster.pixels.assign(64, std::uint8_t{ 255 });
			result.rasters.push_back(std::move(raster));
		}
		return result;
	}
};

// What one frame's text_frame held, copied out before frame_end drops it.
struct seen_world
{
	std::uint32_t world = 0;
	std::vector<std::shared_ptr<const rnd::text_layout>> layouts;
	std::vector<std::vector<rnd::text_glyph>> glyphs;
};

struct text_extract_fixture : test_util::null_engine_fixture
{
	text_extract_fixture()
	{
		auto& resources = storage.require<res::resource_system>();
		resources.registrate_adapter<test_fonts::tfont_adapter>(test_fonts::tfont_adapter::INFO);
		auto& text = storage.require<rnd::text_services>();
		text.set_glyph_rasterizer(std::make_shared<square_rasterizer>(),
			[](rnd::glyph_atlas_feeder::batch_work work, rnd::glyph_atlas_feeder::batch_done done) {
				done(work(std::stop_token{}));
			});
		font = res::tag{ "memory://t/a.tfont" };
		memory_files->files[font] = test_util::to_bytes("glyph 65 600\nglyph 66 700\nglyph 67 800\n");
	}

	~text_extract_fixture()
	{
		storage.require<res::resource_system>().unregistrate_adapter(test_fonts::tfont_adapter::INFO);
	}

	scn::world_context& world(std::string_view name)
	{
		return storage.require<scn::context_manager>().create_context("level", name, scn::context_kind::runtime);
	}

	entt::entity spawn(scn::world_context& in, std::string text)
	{
		auto& reg = in.state();
		const entt::entity e = reg.create();
		scn::text_component component;
		component.text = std::move(text);
		component.font = font;
		component.size = 10.f;
		reg.emplace<scn::text_component>(e, std::move(component));
		reg.emplace<scn::world_transform>(e);
		return e;
	}

	// The text_frame of each of the next `frames` frames, read right behind the extract stage.
	std::vector<std::vector<seen_world>> frames_seen(int frames)
	{
		std::vector<std::vector<seen_world>> out;
		auto& stages = storage.require<app::frame_stage_registry>();
		stages.add_stage("text_probe", app::builtin_stage::extract, app::stage_side::after, [&](app::stage_context&) {
			out.push_back(current());
		});
		BOOST_REQUIRE_NO_THROW(BOOST_TEST(run_frames(frames) == frames));
		stages.remove_stage("text_probe");
		return out;
	}

	std::vector<seen_world> current()
	{
		std::vector<seen_world> worlds;
		const auto& frame = storage.require<rnd::frame_context>().data.require<rnd::text_frame>();
		for (const rnd::text_world& world : frame.worlds) {
			seen_world seen;
			seen.world = world.world;
			for (const rnd::text_run& run : frame.runs_of(world)) {
				seen.layouts.push_back(run.layout);
				const auto glyphs = frame.glyphs_of(run);
				seen.glyphs.emplace_back(glyphs.begin(), glyphs.end());
			}
			worlds.push_back(std::move(seen));
		}
		return worlds;
	}

	res::tag font;
};

bool same_place(const rnd::text_glyph& glyph, const rnd::glyph_quad& quad)
{
	return glyph.position == quad.position && glyph.extent == quad.extent;
}

}

BOOST_FIXTURE_TEST_SUITE(AppEngineNullBackendTextExtract, text_extract_fixture)

BOOST_AUTO_TEST_CASE(AText_IsExtracted_OnceItsFontAndGlyphsAreIn)
{
	scn::world_context& w = world("text");
	spawn(w, "AB");
	const auto frames = frames_seen(4);
	BOOST_TEST(frames.front().empty());
	const std::vector<seen_world>& last = frames.back();
	BOOST_REQUIRE(last.size() == 1u);
	BOOST_TEST(last[0].world == w.get_id());
	BOOST_REQUIRE(last[0].layouts.size() == 1u);
	const auto& quads = last[0].layouts[0]->run.quads;
	BOOST_REQUIRE(quads.size() == 2u);
	BOOST_REQUIRE(last[0].glyphs[0].size() == 2u);
	for (std::size_t i = 0; i < quads.size(); ++i) {
		BOOST_TEST(same_place(last[0].glyphs[0][i], quads[i]));
		BOOST_TEST(last[0].glyphs[0][i].uv_rect.z > last[0].glyphs[0][i].uv_rect.x);
	}
}

// The glyph the atlas has no cell for yet draws nothing this frame; the others stay where the layout put them.
BOOST_AUTO_TEST_CASE(AGlyphWithoutACellYet_IsLeftOut_TheOthersKeepTheirPlaces)
{
	scn::world_context& w = world("text");
	const entt::entity e = spawn(w, "AB");
	(void)frames_seen(4);
	w.state().get<scn::text_component>(e).text = "ABC";
	const auto frames = frames_seen(2);

	const seen_world& asked = frames[0].at(0);
	const auto& quads = asked.layouts.at(0)->run.quads;
	BOOST_REQUIRE(quads.size() == 3u);
	BOOST_REQUIRE(asked.glyphs[0].size() == 2u);
	BOOST_TEST(same_place(asked.glyphs[0][0], quads[0]));
	BOOST_TEST(same_place(asked.glyphs[0][1], quads[1]));

	const seen_world& drawn = frames[1].at(0);
	BOOST_REQUIRE(drawn.glyphs[0].size() == 3u);
	BOOST_TEST(same_place(drawn.glyphs[0][2], quads[2]));
}

BOOST_AUTO_TEST_CASE(TheSameText_KeepsItsCachedLayout_FrameAfterFrame)
{
	scn::world_context& w = world("text");
	spawn(w, "AB");
	(void)frames_seen(4);
	const auto frames = frames_seen(2);
	BOOST_TEST(frames[0].at(0).layouts.at(0).get() == frames[1].at(0).layouts.at(0).get());
}

BOOST_AUTO_TEST_CASE(EachWorld_HasItsOwnTexts_UnderItsId)
{
	scn::world_context& first = world("first");
	scn::world_context& second = world("second");
	spawn(first, "A");
	spawn(second, "B");
	spawn(second, "AB");
	const std::vector<seen_world> last = frames_seen(4).back();
	BOOST_REQUIRE(last.size() == 2u);
	for (const seen_world& seen : last) {
		BOOST_TEST((seen.world == first.get_id() || seen.world == second.get_id()));
		BOOST_TEST(seen.layouts.size() == (seen.world == first.get_id() ? 1u : 2u));
	}
}

BOOST_AUTO_TEST_CASE(NoTextEmptyTextOrNoTransform_AndAWorldNotExtracted_GiveNothing)
{
	scn::world_context& w = world("text");
	spawn(w, "");
	auto& reg = w.state();
	const entt::entity loose = reg.create();
	reg.emplace<scn::text_component>(loose).text = "AB";
	scn::world_context& hidden = world("hidden");
	hidden.set_extract(false);
	spawn(hidden, "AB");
	BOOST_TEST(frames_seen(4).back().empty());
}

// A run holds its layout to the end of the frame; frame_end lets it go, before the next frame resets the allocator its
// lists live on.
BOOST_AUTO_TEST_CASE(ALayoutEvictedFromTheCache_IsFreedAtFrameEnd)
{
	scn::world_context& w = world("text");
	spawn(w, "AB");
	(void)frames_seen(4);
	std::weak_ptr<const rnd::text_layout> held;
	bool held_through_the_frame = false;
	auto& stages = storage.require<app::frame_stage_registry>();
	stages.add_stage("evict_probe", app::builtin_stage::extract, app::stage_side::after, [&](app::stage_context&) {
		const auto& frame = storage.require<rnd::frame_context>().data.require<rnd::text_frame>();
		held = frame.runs.at(0).layout;
		// A changed font file: the services forget the font and the layouts made with it.
		storage.require<res::resource_system>().signal_changed(font);
		test_util::pump(tasks);
		held_through_the_frame = !held.expired();
	});
	BOOST_REQUIRE_NO_THROW(BOOST_TEST(run_frames(1) == 1));
	stages.remove_stage("evict_probe");
	BOOST_TEST(held_through_the_frame);
	BOOST_TEST(held.expired());
}

BOOST_AUTO_TEST_SUITE_END()
