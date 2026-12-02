#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include "texture/rnd_texture_variant.h"
#include <snk/render/rnd_material_instance_cache.h>
#include <snk/render/rnd_render_system.h>
#include <snk/render/shader/rnd_material_compiler.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/resource/adapters/res_pct_adapter.h>
#include <snk/scene/scn_material_desc.h>
#include <snk/common/logger/engine_log_sinks.h>
#include <boost/json.hpp>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// EPIC-65 #1608: over the video memory budget, the start of a frame unloads the textures drawn longest ago.
namespace {

namespace json = boost::json;

struct texture_budget_fixture : test_util::null_engine_fixture
{
	texture_budget_fixture()
		: null_engine_fixture(false)
		, textures(storage.require<rnd::render_system>().get_texture_manager())
	{
		textures.set_upload_limits(0, 0);
		// The render targets the first frames make are there before the textures of a case.
		run_frames(3);
		for (int i = 0; i < 5; ++i) {
			const res::tag image{ "memory://texture_budget/map" + std::to_string(i) + ".raw" };
			const res::tag texture{ "memory://texture_budget/map" + std::to_string(i) + ".desc" };
			res::raw_image_adapter::raw_image_header header{ { 1, 1 }, 4 };
			std::vector<std::byte> bytes(sizeof(header) + 4, std::byte{ 9 });
			std::memcpy(bytes.data(), &header, sizeof(header));
			BOOST_REQUIRE(resources().store(image, bytes));
			const json::object body{ { "__type", "texture_2d_desc" }, { "data", std::string(image.view()) } };
			BOOST_REQUIRE(resources().store(texture, test_util::to_bytes(json::serialize(body))));
			tags.push_back(texture);
		}
	}

	res::resource_system& resources() { return storage.require<res::resource_system>(); }

	// Textures of 1x1 RGBA8: 4 bytes each.
	std::size_t ask_all()
	{
		for (int ask = 0; ask < 10; ++ask) {
			for (const auto& tag : tags) {
				textures.require(tag);
			}
			test_util::pump(tasks);
		}
		return ready();
	}

	std::size_t ready() const
	{
		std::size_t count = 0;
		for (const auto& tag : tags) {
			count += textures.is_ready(textures.id_of(tag)) ? 1u : 0u;
		}
		return count;
	}

	std::uint64_t bytes() const { return textures.stats().bytes; }

	void draw(const res::tag& tag) { textures.binding_or_placeholder(textures.id_of(tag)); }

	// Render frames in which only the textures of `drawn` are drawn.
	void frames(int count, const std::vector<res::tag>& drawn = {})
	{
		for (int frame = 0; frame < count; ++frame) {
			for (const auto& tag : drawn) {
				textures.binding_or_placeholder(textures.id_of(tag));
			}
			BOOST_REQUIRE(run_frames(1) == 1);
		}
	}

	rnd::texture_manager& textures;
	std::vector<res::tag> tags;
};

struct warning_count
{
	explicit warning_count(std::string part)
		: m_part(std::move(part))
	{
		sink = engine::add_log_sink([this](std::string_view, engine::log_level level, std::string_view message) {
			if (level == engine::log_level::warn && message.find(m_part) != std::string_view::npos) ++count;
		});
	}

	std::string m_part;
	std::atomic<int> count{ 0 };
	engine::log_sink_handle sink;	// last: removed first
};

}

BOOST_FIXTURE_TEST_SUITE(RndTextureBudgetTests, texture_budget_fixture)

BOOST_AUTO_TEST_CASE(NoBudget_NothingIsUnloaded)
{
	// render/texture_budget_mb is 0 by default.
	BOOST_REQUIRE(ask_all() == 5u);
	frames(5);
	BOOST_TEST(ready() == 5u);
	BOOST_TEST(textures.stats().evicted_this_frame == 0u);
}

BOOST_AUTO_TEST_CASE(OverBudget_TheTexturesDrawnLongestAgoGo_TheTotalFits)
{
	const std::uint64_t pinned = textures.stats().bytes;
	BOOST_REQUIRE(ask_all() == 5u);
	const std::uint64_t budget = pinned + 8;
	textures.set_texture_budget(budget, 2);
	frames(2);
	BOOST_TEST(ready() == 5u);	// asked for in the last two frames
	frames(1);
	BOOST_TEST(textures.stats().evicted_this_frame > 0u);
	BOOST_TEST(textures.stats().bytes <= budget);
	BOOST_TEST(ready() < 5u);
}

BOOST_AUTO_TEST_CASE(TexturesDrawnInTheGraceFrames_AreKept)
{
	BOOST_REQUIRE(ask_all() == 5u);
	textures.set_texture_budget(1, 2);
	frames(5, { tags[0] });
	BOOST_TEST(textures.is_ready(textures.id_of(tags[0])));
	BOOST_TEST(ready() == 1u);
}

BOOST_AUTO_TEST_CASE(GeneratedTextures_AreNeverUnloaded)
{
	rnd::driver::texture_header header;
	header.data.extent.width = 2;
	header.data.extent.height = 2;
	const rnd::texture_id generated = textures.generate(res::tag{ "memory://texture_budget/target" }, header);
	BOOST_REQUIRE(ask_all() == 5u);
	textures.set_texture_budget(1, 2);
	frames(5);
	BOOST_TEST(textures.is_ready(generated));
	BOOST_TEST(ready() == 0u);
}

BOOST_AUTO_TEST_CASE(AnUnloadedTexture_IsDrawnWithThePlaceholder_AndLoadsAgain)
{
	BOOST_REQUIRE(ask_all() == 5u);
	const rnd::texture_id id = textures.id_of(tags[0]);
	const std::uint32_t generation = textures.generation_of(id);
	textures.set_texture_budget(1, 2);
	frames(5);
	BOOST_REQUIRE(!textures.is_ready(id));
	BOOST_TEST(!textures.has_failed(id));
	BOOST_TEST(textures.generation_of(id) != generation);
	BOOST_TEST((textures.id_of(tags[0]) == id));
	BOOST_TEST(static_cast<bool>(textures.binding_or_placeholder(id).handle));
	textures.set_texture_budget(0, 2);
	BOOST_TEST(ask_all() == 5u);
}

BOOST_AUTO_TEST_CASE(TheTexturesUsedLongestAgoGoFirst_OnlyAsManyAsTheGoalNeeds)
{
	BOOST_REQUIRE(ask_all() == 5u);
	const std::uint64_t pinned = bytes() - 5 * 4;
	// map0 used in frame F, map1 in F+1 ... map4 in F+4.
	for (std::size_t i = 1; i < tags.size(); ++i) {
		BOOST_REQUIRE(run_frames(1) == 1);
		draw(tags[i]);
	}
	// At F+5, map3 and map4 are in their grace frames; map0..map2 may go, oldest first.
	const std::uint64_t budget = pinned + 3 * 4;
	textures.set_texture_budget(budget, 2);
	BOOST_REQUIRE(run_frames(1) == 1);

	const std::uint64_t below = budget - budget / 10;
	const std::uint64_t goal = pinned + 2 * 4 <= below ? below : budget;
	std::uint64_t total = pinned + 5 * 4;
	std::uint32_t expected = 0;
	while (total > goal && expected < 3) {
		total -= 4;
		++expected;
	}
	BOOST_TEST(textures.stats().evicted_this_frame == expected);
	BOOST_TEST(bytes() == total);
	for (std::size_t i = 0; i < tags.size(); ++i) {
		BOOST_CHECK_MESSAGE(textures.is_ready(textures.id_of(tags[i])) == (i >= expected), "map" << i);
	}
}

BOOST_AUTO_TEST_CASE(GraceFramesOfZero_AreOne)
{
	BOOST_REQUIRE(ask_all() == 5u);
	textures.set_texture_budget(1, 0);
	frames(1);
	BOOST_TEST(ready() == 5u);	// used in the frame before
	frames(1);
	BOOST_TEST(ready() == 0u);
}

BOOST_AUTO_TEST_CASE(UnloadedTextures_LoadAgainUnderTheBudgetAndTheUploadLimit)
{
	BOOST_REQUIRE(ask_all() == 5u);
	const std::uint64_t pinned = bytes() - 5 * 4;
	textures.set_texture_budget(1, 1);
	frames(2);
	BOOST_REQUIRE(ready() == 0u);
	textures.set_texture_budget(pinned + 8, 1);
	textures.set_upload_limits(1, 0);
	for (std::size_t frame = 1; frame <= 2; ++frame) {
		BOOST_REQUIRE(run_frames(1) == 1);
		BOOST_TEST(ask_all() == frame);
		for (const auto& tag : tags) {
			draw(tag);
		}
	}
	BOOST_TEST(bytes() <= pinned + 8);
}

BOOST_AUTO_TEST_CASE(ABudgetBelowTheWorkingSet_IsLoggedOnce_AndAgainAfterTheTotalFit)
{
	BOOST_REQUIRE(ask_all() == 5u);
	const std::uint64_t pinned = bytes() - 5 * 4;
	warning_count warnings("below the working set");
	textures.set_texture_budget(pinned + 8, 2);
	frames(2, tags);
	BOOST_TEST(warnings.count == 0);	// over it no longer than the grace frames yet
	frames(4, tags);
	BOOST_TEST(warnings.count == 1);
	// Nothing drawn: the textures go, the total fits for longer than the grace frames.
	frames(6);
	BOOST_REQUIRE(ready() < 5u);
	BOOST_TEST(warnings.count == 1);
	BOOST_REQUIRE(run_frames(1) == 1);
	BOOST_REQUIRE(ask_all() == 5u);
	frames(6, tags);
	BOOST_TEST(warnings.count == 2);
}

BOOST_AUTO_TEST_CASE(AMaterialInUseKeepsItsTextures_ThoughNothingDrawsIt)
{
	// A pass skips the draw of a mesh without geometry; its material is still asked for every frame.
	rnd::shader_config_cache variants;
	rnd::material_instance_cache cache(variants, textures);
	auto* compiler = storage.require<rnd::render_system>().get_material_compiler();
	auto desc = std::make_shared<scn::material_desc>();
	desc->shader = resources().require_sync<rnd::shader_desc>(res::tag::make("shaders/scene.shader.desc"));
	desc->samplers_textures = { tags[0] };
	for (int frame = 0; frame < 10; ++frame) {
		cache.begin_frame(compiler);
		cache.acquire(desc, false, false);
		test_util::pump(tasks);
	}
	BOOST_REQUIRE(textures.is_ready(textures.id_of(tags[0])));
	const std::uint64_t compilations = cache.compilations();
	textures.set_texture_budget(1, 2);
	for (int frame = 0; frame < 6; ++frame) {
		BOOST_REQUIRE(run_frames(1) == 1);
		cache.begin_frame(compiler);
		cache.acquire(desc, false, false);
	}
	BOOST_TEST(textures.is_ready(textures.id_of(tags[0])));
	BOOST_TEST(cache.compilations() == compilations);
}

BOOST_AUTO_TEST_CASE(UnloadingATexture_CompilesOnlyTheMaterialsThatSampleIt)
{
	rnd::shader_config_cache variants;
	rnd::material_instance_cache cache(variants, textures);
	auto* compiler = storage.require<rnd::render_system>().get_material_compiler();
	const auto make_desc = [this](const res::tag& map) {
		auto desc = std::make_shared<scn::material_desc>();
		desc->shader = resources().require_sync<rnd::shader_desc>(res::tag::make("shaders/scene.shader.desc"));
		desc->samplers_textures = { map };
		return desc;
	};
	const auto unloaded = make_desc(tags[0]);
	const auto kept = make_desc(tags[1]);
	for (int frame = 0; frame < 10; ++frame) {
		cache.begin_frame(compiler);
		cache.acquire(unloaded, false, false);
		cache.acquire(kept, false, false);
		test_util::pump(tasks);
	}
	cache.begin_frame(compiler);
	const auto unloaded_id = cache.acquire(unloaded, false, false);
	const auto kept_id = cache.acquire(kept, false, false);
	BOOST_REQUIRE(cache.get(unloaded_id).complete);
	BOOST_REQUIRE(cache.get(kept_id).complete);
	const std::uint64_t compilations = cache.compilations();

	textures.set_texture_budget(1, 2);
	frames(3, { tags[1] });
	BOOST_REQUIRE(!textures.is_ready(textures.id_of(tags[0])));
	BOOST_REQUIRE(textures.is_ready(textures.id_of(tags[1])));

	cache.begin_frame(compiler);
	cache.acquire(unloaded, false, false);
	cache.acquire(kept, false, false);
	// Only the material of the unloaded texture compiles again, and asks for it.
	BOOST_TEST(cache.compilations() == compilations + 1);
	BOOST_TEST(cache.get(kept_id).complete);
}

BOOST_AUTO_TEST_CASE(AnUnloadedVariant_ComesBackWithTheSameSize)
{
	rnd::variant_access::set_task_system(textures, &tasks);
	const res::tag image{ "memory://texture_budget/wide.raw" };
	const res::tag texture{ "memory://texture_budget/wide.desc" };
	res::raw_image_adapter::raw_image_header header{ { 8, 4 }, 4 };
	std::vector<std::byte> pixels(sizeof(header) + 8 * 4 * 4, std::byte{ 7 });
	std::memcpy(pixels.data(), &header, sizeof(header));
	BOOST_REQUIRE(resources().store(image, pixels));
	const json::object body{ { "__type", "texture_2d_desc" }, { "data", std::string(image.view()) } };
	BOOST_REQUIRE(resources().store(texture, test_util::to_bytes(json::serialize(body))));
	const res::tag variant = rnd::texture_variant_tag(texture, 4);
	const auto settle = [&] {
		rnd::texture_id id;
		for (int ask = 0; ask < 20 && !textures.is_ready(id); ++ask) {
			test_util::pump(tasks);
			id = textures.require(variant);
		}
		return id;
	};

	const rnd::texture_id id = settle();
	BOOST_REQUIRE(textures.is_ready(id));
	BOOST_REQUIRE(textures.info(id).data.extent.width == 4u);
	textures.set_texture_budget(1, 1);
	frames(3);
	BOOST_REQUIRE(!textures.is_ready(id));
	BOOST_TEST(!textures.has_failed(id));

	textures.set_texture_budget(0, 1);
	BOOST_TEST((settle() == id));
	BOOST_REQUIRE(textures.is_ready(id));
	BOOST_TEST(textures.info(id).data.extent.width == 4u);
	BOOST_TEST(textures.info(id).data.extent.height == 2u);
}

BOOST_AUTO_TEST_SUITE_END()
