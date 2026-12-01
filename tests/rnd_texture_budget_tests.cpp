#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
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

BOOST_AUTO_TEST_CASE(ABudgetBelowTheWorkingSet_IsLoggedOnce)
{
	BOOST_REQUIRE(ask_all() == 5u);
	warning_count warnings("below the working set");
	textures.set_texture_budget(1, 2);
	frames(5, tags);
	BOOST_TEST(ready() == 5u);
	BOOST_TEST(warnings.count == 1);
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

BOOST_AUTO_TEST_SUITE_END()
