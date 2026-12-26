#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include "rnd_test_fonts.hpp"
#include <snk/render/rnd_frame_context.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/text/rnd_glyph_atlas_feeder.h>
#include <snk/render/text/rnd_glyph_rasterizer.h>
#include <snk/render/text/rnd_text_frame.h>
#include <snk/render/text/rnd_text_services.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_text_problems.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_debug_draw.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/scn_text_key.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <entt/entt.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <memory_resource>
#include <span>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

// The texts the render extractor finds each frame (US-68-F #1655 PR 2, EPIC-68 section 4.5), in the frame's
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
	std::vector<rnd::text_run> runs;
	std::vector<std::vector<rnd::text_glyph>> glyphs;
};

struct text_extract_fixture : test_util::null_engine_fixture
{
	text_extract_fixture()
	{
		auto& resources = storage.require<res::resource_system>();
		resources.registrate_adapter<test_fonts::tfont_adapter>(test_fonts::tfont_adapter::INFO);
		text().set_glyph_rasterizer(std::make_shared<square_rasterizer>(),
			[](rnd::glyph_atlas_feeder::batch_work work, rnd::glyph_atlas_feeder::batch_done done) {
				done(work(std::stop_token{}));
			});
		font = res::tag{ "memory://t/a.tfont" };
		memory_files->files[font] = test_util::to_bytes(k_font);
	}

	~text_extract_fixture()
	{
		storage.require<res::resource_system>().unregistrate_adapter(test_fonts::tfont_adapter::INFO);
	}

	static constexpr std::string_view k_font = "glyph 65 600\nglyph 66 700\nglyph 67 800\n";

	rnd::text_services& text() { return storage.require<rnd::text_services>(); }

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

	// The layout the extractor gets for a text spawned as above: the services' cached one.
	std::shared_ptr<const rnd::text_layout> layout_of(std::string_view text_value)
	{
		rnd::text_request request;
		request.text = text_value;
		request.size = 10.f;
		return text().layout(font, request, std::pmr::get_default_resource());
	}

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
				seen.runs.push_back(run);
				const auto glyphs = frame.glyphs_of(run);
				seen.glyphs.emplace_back(glyphs.begin(), glyphs.end());
			}
			worlds.push_back(std::move(seen));
		}
		return worlds;
	}

	// The texts of the last of `frames` frames; the fonts and the glyphs are in by the fourth.
	std::vector<seen_world> settled(int frames = 4) { return frames_seen(frames).back(); }

	res::tag font;
};

bool same_place(const rnd::text_glyph& glyph, const rnd::glyph_quad& quad)
{
	// The fake cell is 8x8 with its corner at the pen.
	return glyph.position == quad.origin && glyph.ink_left == quad.position.x && glyph.baseline == quad.baseline;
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
	BOOST_REQUIRE(last[0].runs.size() == 1u);
	const auto& quads = layout_of("AB")->run.quads;
	BOOST_REQUIRE(quads.size() == 2u);
	BOOST_REQUIRE(last[0].glyphs[0].size() == 2u);
	for (std::size_t i = 0; i < quads.size(); ++i) {
		BOOST_TEST(same_place(last[0].glyphs[0][i], quads[i]));
		BOOST_TEST(last[0].glyphs[0][i].uv_rect.z > last[0].glyphs[0][i].uv_rect.x);
	}
}

BOOST_AUTO_TEST_CASE(ALocalizedText_IsDrawnInPlaceOfTheComponentsOwn)
{
	scn::world_context& w = world("text");
	const entt::entity e = spawn(w, "AB");
	w.state().emplace<scn::localized_text>(e).text = "ABC";
	const std::vector<seen_world> last = settled();
	BOOST_REQUIRE(last.size() == 1u);
	BOOST_REQUIRE(last[0].glyphs.size() == 1u);
	BOOST_TEST(last[0].glyphs[0].size() == 3u);
}

BOOST_AUTO_TEST_CASE(AKeyNothingShows_IsAProblemRowOfItsWorld)
{
	scn::world_context& w = world("text");
	const entt::entity label = spawn(w, "AB");
	w.state().emplace<scn::text_key>(label).key = "play";
	const entt::entity bare = w.state().create();
	w.state().emplace<scn::text_key>(bare).key = "play";
	(void)settled();

	const auto rows = [&] { return w.state().ctx().get<scn::text_problems>().rows; };
	BOOST_TEST(std::ranges::count_if(rows(), [&](const auto& row) { return row.entity == label && row.key_without_system; }) == 1);
	BOOST_TEST(std::ranges::count_if(rows(), [&](const auto& row) { return row.entity == bare && row.key_without_text; }) == 1);

	w.set_systems({ std::string{ scn::k_localize_text_system } });
	(void)settled();
	BOOST_TEST(std::ranges::count_if(rows(), [](const auto& row) { return row.key_without_system; }) == 0);
}

BOOST_AUTO_TEST_CASE(TheRun_CarriesTheComponentsDrawingFields_AndTheLayoutsBounds)
{
	scn::world_context& w = world("text");
	const entt::entity e = spawn(w, "AB");
	auto& component = w.state().get<scn::text_component>(e);
	component.color = { 0.25f, 0.5f, 0.75f, 1.f };
	component.render_mode = scn::text_render_mode::cutout;
	component.pixel_snap = false;
	const glm::mat4 placed = glm::translate(glm::mat4{ 1.f }, glm::vec3{ 3.f, 4.f, 5.f });
	w.state().get<scn::world_transform>(e).world = placed;
	const std::vector<seen_world> last = settled();
	BOOST_REQUIRE(last.size() == 1u);
	BOOST_REQUIRE(last[0].runs.size() == 1u);
	const rnd::text_run& run = last[0].runs[0];
	BOOST_TEST((run.world == placed));
	BOOST_TEST((run.color == glm::vec4{ 0.25f, 0.5f, 0.75f, 1.f }));
	BOOST_TEST((run.render_mode == rnd::text_render_mode::cutout));
	BOOST_TEST(!run.pixel_snap);
	const auto layout = layout_of("AB");
	BOOST_TEST((run.bounds == layout->run.bounds));
	BOOST_TEST(run.lines == layout->run.lines);
}

// The glyph the atlas has no cell for yet draws nothing this frame; the others stay where the layout put them.
BOOST_AUTO_TEST_CASE(AGlyphWithoutACellYet_IsLeftOut_TheOthersKeepTheirPlaces)
{
	scn::world_context& w = world("text");
	const entt::entity e = spawn(w, "AB");
	(void)settled();
	w.state().get<scn::text_component>(e).text = "ABC";
	const auto frames = frames_seen(2);
	const auto& quads = layout_of("ABC")->run.quads;
	BOOST_REQUIRE(quads.size() == 3u);

	const seen_world& asked = frames[0].at(0);
	BOOST_REQUIRE(asked.glyphs.at(0).size() == 2u);
	BOOST_TEST(same_place(asked.glyphs[0][0], quads[0]));
	BOOST_TEST(same_place(asked.glyphs[0][1], quads[1]));

	const seen_world& drawn = frames[1].at(0);
	BOOST_REQUIRE(drawn.glyphs.at(0).size() == 3u);
	BOOST_TEST(same_place(drawn.glyphs[0][2], quads[2]));
}

// #1713: while the changed font loads, the text keeps its run and the cells of the old load, frame after frame.
BOOST_AUTO_TEST_CASE(WhileAChangedFontLoads_TheTextKeepsItsRunAndGlyphs)
{
	scn::world_context& w = world("text");
	spawn(w, "AB");
	const std::vector<seen_world> before = settled();
	BOOST_REQUIRE(before.size() == 1u);
	BOOST_REQUIRE(before[0].glyphs.size() == 1u);
	BOOST_REQUIRE(before[0].glyphs[0].size() == 2u);

	memory_files->hold(font);
	storage.require<res::resource_system>().signal_changed(font);
	for (const std::vector<seen_world>& frame : frames_seen(3)) {
		BOOST_REQUIRE(frame.size() == 1u);
		BOOST_REQUIRE(frame[0].runs.size() == 1u);
		BOOST_TEST(frame[0].runs[0].bounds.x == before[0].runs[0].bounds.x);
		BOOST_TEST(frame[0].runs[0].bounds.y == before[0].runs[0].bounds.y);
		BOOST_TEST(frame[0].glyphs[0].size() == 2u);
	}
	BOOST_TEST(layout_of("AB")->stale);
	// release() fails the held load; the next change of the file loads it, and the text gets its glyphs again.
	memory_files->release(font);
	BOOST_REQUIRE_NO_THROW(BOOST_TEST(run_frames(2) == 2));
	storage.require<res::resource_system>().signal_changed(font);
	const std::vector<seen_world> after = settled();
	BOOST_REQUIRE(after.size() == 1u);
	BOOST_REQUIRE(after[0].glyphs.size() == 1u);
	BOOST_TEST(after[0].glyphs[0].size() == 2u);
	BOOST_TEST(!layout_of("AB")->stale);
}

BOOST_AUTO_TEST_CASE(TheSameText_IsLaidOutOnce_FrameAfterFrame)
{
	scn::world_context& w = world("text");
	spawn(w, "AB");
	(void)settled();
	const std::size_t cached = text().cached_layouts();
	const auto before = layout_of("AB");
	(void)frames_seen(3);
	BOOST_TEST(text().cached_layouts() == cached);
	BOOST_TEST(layout_of("AB").get() == before.get());
}

// #1658: what an edit in the Inspector does to the live entity (edt::patch_live_nodes) is in the picture of the next frame.
BOOST_AUTO_TEST_CASE(ATextAssembledAgain_IsDrawnWithItsNewLetters)
{
	scn::world_context& w = world("text");
	const entt::entity e = spawn(w, "AB");
	spawn(w, "C");
	(void)settled();
	scn::text_component changed = w.state().get<scn::text_component>(e);
	changed.text = "CAB";
	w.state().emplace_or_replace<scn::text_component>(e, std::move(changed));
	const std::vector<seen_world> next = settled(1);
	BOOST_REQUIRE(next.size() == 1u);
	const auto run = std::ranges::find(next[0].runs, entt::to_integral(e), &rnd::text_run::entity);
	BOOST_REQUIRE(run != next[0].runs.end());
	BOOST_TEST(run->glyph_count == 3u);
	BOOST_TEST((run->bounds == layout_of("CAB")->run.bounds));
}

// #1658: an edit of the font file reaches the texts that name it, without a change of the component.
BOOST_AUTO_TEST_CASE(AChangedFontFile_ChangesTheTextsThatNameIt)
{
	scn::world_context& w = world("text");
	spawn(w, "AB");
	const std::vector<seen_world> before = settled();
	BOOST_REQUIRE(before.size() == 1u);
	const float width = before[0].runs.at(0).bounds.x;

	memory_files->files[font] = test_util::to_bytes("glyph 65 1200\nglyph 66 1400\n");
	storage.require<res::resource_system>().signal_changed(font);
	const std::vector<seen_world> after = settled(8);
	BOOST_REQUIRE(after.size() == 1u);
	BOOST_TEST(after[0].runs.at(0).bounds.x > 1.5f * width);
	BOOST_TEST(after[0].runs.at(0).glyph_count == 2u);
}

namespace
{
	const scn::text_problem* problem_of(scn::world_context& w, entt::entity e)
	{
		const auto* problems = w.state().ctx().find<scn::text_problems>();
		if (!problems) return nullptr;
		const auto found = std::ranges::find(problems->rows, e, &scn::text_problem::entity);
		return found == problems->rows.end() ? nullptr : &*found;
	}
}

// #1658: one layout serves equal texts, a row is of an entity.
BOOST_AUTO_TEST_CASE(EachTextWithAProblem_HasARow_AlsoWhenTheyShareTheirLayout)
{
	scn::world_context& w = world("text");
	const entt::entity fine = spawn(w, "AB");
	const entt::entity first = spawn(w, "AZ");
	const entt::entity second = spawn(w, "AZ");
	(void)settled();
	const auto* problems = w.state().ctx().find<scn::text_problems>();
	BOOST_REQUIRE(problems);
	BOOST_TEST(problems->rows.size() == 2u);
	BOOST_TEST(!problem_of(w, fine));
	for (const entt::entity e : { first, second }) {
		const scn::text_problem* row = problem_of(w, e);
		BOOST_REQUIRE(row);
		BOOST_TEST(row->missing_glyphs == 1u);
		BOOST_TEST((row->missing_examples[0] == U'Z'));
		BOOST_TEST(!row->sticks_out);
	}

	const std::uint64_t generation = problems->generation;
	(void)settled(3);
	BOOST_TEST(problems->generation == generation);

	w.state().get<scn::text_component>(first).text = "BA";
	(void)settled(1);
	BOOST_TEST(!problem_of(w, first));
	BOOST_TEST(problem_of(w, second));
	BOOST_TEST(problems->generation == generation + 1);

	scn::set_visible(w.state(), second, false);
	(void)settled(1);
	BOOST_TEST(problems->rows.empty());
}

BOOST_AUTO_TEST_CASE(AWorldWithoutAProblem_GetsNoRows)
{
	scn::world_context& w = world("text");
	spawn(w, "AB");
	(void)settled();
	BOOST_TEST(!w.state().ctx().contains<scn::text_problems>());
}

BOOST_AUTO_TEST_CASE(ATextLargerThanItsBox_AndOneWithoutAFont_HaveRows)
{
	scn::world_context& w = world("text");
	const entt::entity large = spawn(w, "AAAA");
	auto& boxed = w.state().get<scn::text_component>(large);
	boxed.wrap = scn::text_wrap::none;
	boxed.box = { 12.f, 100.f };
	const entt::entity lost = spawn(w, "A");
	w.state().get<scn::text_component>(lost).font = res::tag{ "memory://t/none.tfont" };
	(void)settled();
	BOOST_REQUIRE(problem_of(w, large));
	BOOST_TEST(problem_of(w, large)->sticks_out);
	BOOST_REQUIRE(problem_of(w, lost));
	BOOST_TEST(problem_of(w, lost)->font_missing);
	BOOST_TEST(!problem_of(w, lost)->sticks_out);

	// An element of a layout has its rect in place of the box.
	w.state().emplace<scn::ui_rect>(large, scn::ui_rect{ { 0.f, 0.f }, { 100.f, 100.f } });
	(void)settled(1);
	BOOST_TEST(!problem_of(w, large));
}

BOOST_AUTO_TEST_CASE(WhileAFontLoadsAgain_TheRowsStay)
{
	scn::world_context& w = world("text");
	const entt::entity e = spawn(w, "AZ");
	(void)settled();
	BOOST_REQUIRE(problem_of(w, e));
	memory_files->hold(font);
	storage.require<res::resource_system>().signal_changed(font);
	(void)settled(3);
	BOOST_TEST(problem_of(w, e));
}

BOOST_AUTO_TEST_CASE(EachWorld_HasItsOwnTexts_UnderItsId)
{
	scn::world_context& first = world("first");
	scn::world_context& second = world("second");
	spawn(first, "A");
	spawn(second, "B");
	spawn(second, "AB");
	const std::vector<seen_world> last = settled();
	BOOST_REQUIRE(last.size() == 2u);
	for (const seen_world& seen : last) {
		BOOST_TEST((seen.world == first.get_id() || seen.world == second.get_id()));
		BOOST_TEST(seen.runs.size() == (seen.world == first.get_id() ? 1u : 2u));
	}
}

BOOST_AUTO_TEST_CASE(AnEmptyText_GivesNoRun)
{
	scn::world_context& w = world("text");
	spawn(w, "AB");
	spawn(w, "");
	const std::vector<seen_world> last = settled();
	BOOST_REQUIRE(last.size() == 1u);
	BOOST_TEST(last[0].runs.size() == 1u);
}

BOOST_AUTO_TEST_CASE(ATextWithoutATransform_GivesNoRun)
{
	scn::world_context& w = world("text");
	spawn(w, "AB");
	auto& reg = w.state();
	const entt::entity loose = reg.create();
	scn::text_component component;
	component.text = "AB";
	component.font = font;
	reg.emplace<scn::text_component>(loose, std::move(component));
	const std::vector<seen_world> last = settled();
	BOOST_REQUIRE(last.size() == 1u);
	BOOST_TEST(last[0].runs.size() == 1u);
}

BOOST_AUTO_TEST_CASE(AWorldNotExtracted_GivesNoTexts)
{
	scn::world_context& shown = world("shown");
	scn::world_context& hidden = world("hidden");
	hidden.set_extract(false);
	spawn(shown, "AB");
	spawn(hidden, "AB");
	const std::vector<seen_world> last = settled();
	BOOST_REQUIRE(last.size() == 1u);
	BOOST_TEST(last[0].world == shown.get_id());
}

// The default font is served here under the tag engine_file gives, read by the test adapter.
BOOST_AUTO_TEST_CASE(AnEmptyFont_IsTheDefaultFont)
{
	auto& resources = storage.require<res::resource_system>();
	resources.registrate_adapter<test_fonts::tfont_desc_adapter>(test_fonts::tfont_desc_adapter::INFO);
	resources.store(text().default_font(), test_util::to_bytes(k_font));
	scn::world_context& w = world("text");
	const entt::entity e = spawn(w, "AB");
	w.state().get<scn::text_component>(e).font = res::tag{};
	const std::vector<seen_world> last = settled();
	resources.unregistrate_adapter(test_fonts::tfont_desc_adapter::INFO);
	BOOST_REQUIRE(last.size() == 1u);
	BOOST_REQUIRE(last[0].runs.size() == 1u);
	BOOST_TEST(last[0].glyphs[0].size() == 2u);
}

// The fixture runs the engine's frame stages, frame_end among them: the text_frame goes with frame_context there.
BOOST_AUTO_TEST_CASE(TheTextFrame_IsDroppedAtFrameEnd)
{
	scn::world_context& w = world("text");
	spawn(w, "AB");
	const std::vector<seen_world> during = settled();
	BOOST_TEST(!during.empty());
	BOOST_TEST(!storage.require<rnd::frame_context>().data.has_value<rnd::text_frame>());
}

BOOST_AUTO_TEST_CASE(ATextFrameLeftByAFrameThatThrew_IsReplaced)
{
	scn::world_context& w = world("text");
	spawn(w, "AB");
	(void)settled();
	auto& stages = storage.require<app::frame_stage_registry>();
	stages.add_stage("left_over", app::builtin_stage::extract, app::stage_side::before, [&](app::stage_context&) {
		storage.require<rnd::frame_context>().data.construct<rnd::text_frame>(std::pmr::get_default_resource());
	});
	const auto frames = frames_seen(1);
	stages.remove_stage("left_over");
	BOOST_REQUIRE(frames.size() == 1u);
	BOOST_REQUIRE(frames[0].size() == 1u);
	BOOST_TEST(frames[0][0].runs.size() == 1u);
}

// #1636: laid out in its rect and drawn there, whatever its own box and transform; a rect needs no transform.
BOOST_AUTO_TEST_CASE(a_text_of_a_ui_layout_takes_its_rect)
{
	auto& ui = world("ui");
	auto& reg = ui.state();
	const entt::entity label = spawn(ui, "AB");
	auto& text = reg.get<scn::text_component>(label);
	text.box = { 1000.f, 1000.f };
	text.overflow = scn::text_overflow::clip;
	reg.get<scn::world_transform>(label).world = glm::translate(glm::mat4{ 1.f }, glm::vec3{ 7.f });
	BOOST_REQUIRE_EQUAL(settled().size(), 1u);
	BOOST_REQUIRE_EQUAL(settled(1).front().runs.size(), 1u);
	BOOST_TEST(settled(1).front().runs.front().lines == 1u);

	// As wide as one of the letters.
	reg.emplace<scn::ui_rect>(label, scn::ui_rect{ { 30.f, 40.f }, { 38.f, 140.f } });
	reg.remove<scn::world_transform>(label);
	const std::vector<seen_world> laid = settled(2);
	BOOST_REQUIRE_EQUAL(laid.size(), 1u);
	BOOST_REQUIRE_EQUAL(laid.front().runs.size(), 1u);
	const rnd::text_run& run = laid.front().runs.front();
	BOOST_TEST(run.lines == 2u);
	BOOST_TEST((run.clip_box == glm::vec2{ 8.f, 100.f }));
	BOOST_TEST((run.world == glm::translate(glm::mat4{ 1.f }, glm::vec3{ 30.f, -40.f, 0.f })));

	// Offsets larger than the parent leave a rect inside out.
	reg.replace<scn::ui_rect>(label, scn::ui_rect{ { 30.f, 40.f }, { 20.f, 140.f } });
	BOOST_TEST((settled(1).empty() || settled(1).front().runs.empty()));
}

// #1626: a view drawn on request is drawn until its texts are whole, and then costs its world no layout.
BOOST_AUTO_TEST_CASE(AViewOnRequest_WaitsForItsGlyphs_AndNoticesAChangedFont)
{
	std::vector<std::function<void()>> batches;
	text().set_glyph_rasterizer(std::make_shared<square_rasterizer>(),
		[&batches](rnd::glyph_atlas_feeder::batch_work work, rnd::glyph_atlas_feeder::batch_done done) {
			batches.push_back([work = std::move(work), done = std::move(done)]() mutable { done(work(std::stop_token{})); });
		});
	scn::world_context& w = world("ui");
	auto& reg = w.state();
	const entt::entity camera = reg.create();
	reg.emplace<scn::world_transform>(camera);
	auto& component = reg.emplace<scn::camera_component>(camera);
	component.m_viewport = scn::viewport{ glm::ivec4{ 0, 0, 64, 64 } };
	component.color_targets.push_back(res::tag{ res::tag::memory, "text_extract/ui" });
	reg.emplace<scn::camera_pipeline>(camera).refresh = scn::camera_refresh::on_request;
	spawn(w, "AB");

	const auto laid_out = [&](int frames) {
		std::size_t with_text = 0;
		for (const std::vector<seen_world>& frame : frames_seen(frames)) with_text += frame.empty() ? 0u : 1u;
		return with_text;
	};
	laid_out(6);
	BOOST_TEST(laid_out(4) == 4u);
	BOOST_TEST(reg.get<scn::camera_pipeline>(camera).redraw);

	BOOST_REQUIRE(!batches.empty());
	const auto finish = [&] {
		for (const auto& batch : std::exchange(batches, {})) batch();
	};
	finish();
	laid_out(8);
	BOOST_TEST(laid_out(4) == 0u);
	BOOST_TEST(!reg.get<scn::camera_pipeline>(camera).redraw);

	storage.require<res::resource_system>().signal_changed(font);
	BOOST_TEST(laid_out(6) >= 1u);
	finish();
	laid_out(8);
	BOOST_TEST(laid_out(4) == 0u);

	// Its glyphs are never asked for: the view does not wait for them.
	const entt::entity inside_out = spawn(w, "CD");
	reg.emplace<scn::ui_rect>(inside_out, scn::ui_rect{ { 30.f, 40.f }, { 20.f, 140.f } });
	laid_out(4);
	BOOST_TEST(batches.empty());
	BOOST_TEST(!reg.get<scn::camera_pipeline>(camera).redraw);
}

// #1636: one rule for a text and a ui_image: shown as emplaced, hidden by set_visible(false).
BOOST_AUTO_TEST_CASE(a_hidden_text_is_not_extracted)
{
	auto& ui = world("ui");
	spawn(ui, "A");
	const entt::entity other = spawn(ui, "B");
	BOOST_REQUIRE_EQUAL(settled().size(), 1u);
	BOOST_TEST(settled(1).front().runs.size() == 2u);

	scn::set_visible(ui.state(), other, false);
	BOOST_REQUIRE_EQUAL(settled(1).size(), 1u);
	BOOST_TEST(settled(1).front().runs.size() == 1u);

	scn::set_visible(ui.state(), other, true);
	BOOST_TEST(settled(1).front().runs.size() == 2u);
}

// #566: labels of scn::debug_draw have no entity and are in no text_frame: their letters go with the packet of each camera.
BOOST_AUTO_TEST_CASE(DebugLabels_AreLettersOfEveryPacketOfTheirWorld)
{
	auto& resources = storage.require<res::resource_system>();
	resources.registrate_adapter<test_fonts::tfont_desc_adapter>(test_fonts::tfont_desc_adapter::INFO);
	resources.store(text().default_font(), test_util::to_bytes(k_font));
	scn::world_context& w = world("labels");
	auto& reg = w.state();
	for (const int layer : { 0, 1 }) {
		auto& camera = reg.emplace<scn::camera_component>(reg.create());
		camera.layer = layer;
		camera.m_viewport = scn::viewport{ glm::ivec4{ 0, 0, 64, 64 } };
	}
	const glm::vec3 at{ 1.f, 2.f, 3.f };
	const scn::debug_draw::style look{ .seconds = 1e6f, .depth_test = true };
	scn::debug_draw::text(reg, at, "AB", look);
	scn::debug_draw::text(reg, at, "", look);
	scn::debug_draw::text(reg, glm::vec3{ std::numeric_limits<float>::infinity() }, "AB", look);

	std::vector<std::vector<rnd::debug_glyph_t>> seen;
	auto& stages = storage.require<app::frame_stage_registry>();
	const auto last_frame = [&](int frames) {
		stages.add_stage("label_probe", app::builtin_stage::extract, app::stage_side::after, [&](app::stage_context&) {
			seen.clear();
			for (const auto& packet : storage.require<rnd::frame_context>().data.require<std::pmr::vector<rnd::render_packet_t>>()) {
				seen.emplace_back(packet.debug_draws.glyphs.begin(), packet.debug_draws.glyphs.end());
			}
		});
		BOOST_TEST(run_frames(frames) == frames);
		stages.remove_stage("label_probe");
	};
	last_frame(4);
	BOOST_REQUIRE_EQUAL(seen.size(), 2u);
	for (const std::vector<rnd::debug_glyph_t>& letters : seen) {
		BOOST_REQUIRE_EQUAL(letters.size(), 2u);
		BOOST_TEST((letters[0].at == at));
		BOOST_TEST(letters[0].depth_test);
		BOOST_TEST(letters[0].page.is_valid());
		// Side by side, above the point.
		BOOST_TEST(letters[0].rect_px.x < letters[1].rect_px.x);
		BOOST_TEST(letters[0].rect_px.y < 0.f);
	}

	// 255 letters of a byte, then one of two that does not fit whole.
	scn::debug_draw::text(reg, at, std::string(255, 'A') + "\xd0\x96" + "A", look);
	last_frame(3);
	BOOST_TEST(seen.at(0).size() == 257u);

	for (int i = 0; i < 300; ++i) scn::debug_draw::text(reg, at, "B", look);
	last_frame(3);
	BOOST_TEST(seen.at(0).size() == 257u + 254u);
	resources.unregistrate_adapter(test_fonts::tfont_desc_adapter::INFO);
}

BOOST_AUTO_TEST_SUITE_END()
