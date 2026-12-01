#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include <snk/render/rnd_render_system.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/resource/adapters/res_pct_adapter.h>
#include <snk/config/cfg_variables.h>
#include <boost/json.hpp>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

// EPIC-65 #1607: a frame uploads at most N textures and M bytes from loaded descs; the rest wait for later frames.
namespace {

namespace json = boost::json;

struct upload_limit_fixture : test_util::null_engine_fixture
{
	upload_limit_fixture()
		: null_engine_fixture(false)
		, textures(storage.require<rnd::render_system>().get_texture_manager())
	{
		add_textures(5);
	}

	// Textures of 1x1 RGBA8: 4 bytes each.
	void add_textures(std::size_t count)
	{
		for (std::size_t i = tags.size(); i < count; ++i) {
			const res::tag image{ "memory://upload_limit/map" + std::to_string(i) + ".raw" };
			const res::tag texture{ "memory://upload_limit/map" + std::to_string(i) + ".desc" };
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

	// One frame: its count starts, the materials ask for every texture while the loads finish in the background.
	std::size_t frame()
	{
		textures.begin_upload_frame();
		return ask_all();
	}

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

	rnd::texture_manager& textures;
	std::vector<res::tag> tags;
};

}

BOOST_FIXTURE_TEST_SUITE(RndTextureUploadLimitTests, upload_limit_fixture)

BOOST_AUTO_TEST_CASE(AFrameUploadsAtMostTheCountOfItsLimit_TheRestComeLater)
{
	textures.set_upload_limits(2, 0);
	BOOST_TEST(frame() == 2u);
	// Each waiting texture once, however often its material asked.
	BOOST_TEST(textures.stats().deferred_this_frame == 3u);
	BOOST_TEST(frame() == 4u);
	BOOST_TEST(textures.stats().deferred_this_frame == 1u);
	BOOST_TEST(frame() == 5u);
	BOOST_TEST(textures.stats().deferred_this_frame == 0u);
}

BOOST_AUTO_TEST_CASE(TheBytesOfAFrameAddUp_TheTextureOverTheLimitWaits)
{
	textures.set_upload_limits(0, 8);
	BOOST_TEST(frame() == 2u);
	BOOST_TEST(textures.stats().deferred_this_frame == 3u);
	BOOST_TEST(frame() == 4u);
	BOOST_TEST(frame() == 5u);
}

BOOST_AUTO_TEST_CASE(BothLimits_TheTighterOneHolds)
{
	textures.set_upload_limits(3, 8);
	BOOST_TEST(frame() == 2u);
	textures.set_upload_limits(1, 100);
	BOOST_TEST(frame() == 3u);
}

BOOST_AUTO_TEST_CASE(AWaitingTextureIsNotReadyAndNotFailed_ItsMaterialAsksAgain)
{
	// The material compiler keeps a material incomplete (compiled again) while a texture is neither ready nor failed.
	textures.set_upload_limits(1, 0);
	BOOST_TEST(frame() == 1u);
	std::size_t waiting = 0;
	for (const auto& tag : tags) {
		const rnd::texture_id id = textures.id_of(tag);
		if (!textures.is_ready(id)) {
			++waiting;
			BOOST_TEST(!textures.has_failed(id));
		}
	}
	BOOST_TEST(waiting == 4u);
}

BOOST_AUTO_TEST_CASE(TheRenderFramesStartTheCount)
{
	// The extract stage's render_system::begin_frame starts the count: without it no limit would hold.
	textures.set_upload_limits(1, 0);
	BOOST_REQUIRE(run_frames(1) == 1);
	BOOST_TEST(ask_all() <= 1u);
}

BOOST_AUTO_TEST_CASE(TheFirstUploadOfAFrameGoes_EvenOverTheByteLimit)
{
	// Each texture is 4 bytes: over a 1-byte limit, yet one a frame still loads.
	textures.set_upload_limits(0, 1);
	BOOST_TEST(frame() == 1u);
	BOOST_TEST(frame() == 2u);
}

BOOST_AUTO_TEST_CASE(NoLimit_UploadsEveryTextureInOneFrame)
{
	textures.set_upload_limits(0, 0);
	BOOST_TEST(frame() == 5u);
	BOOST_TEST(textures.stats().deferred_this_frame == 0u);
}

BOOST_AUTO_TEST_CASE(WithoutRenderFrames_NoLimitHolds)
{
	// A tool, an import or a test that never starts a frame: every texture loads, nothing waits for a reset.
	textures.set_upload_limits(1, 1);
	for (int ask = 0; ask < 10; ++ask) {
		for (const auto& tag : tags) {
			textures.require(tag);
		}
		test_util::pump(tasks);
	}
	BOOST_TEST(ready() == 5u);
	BOOST_TEST(textures.stats().deferred_this_frame == 0u);
}

BOOST_AUTO_TEST_CASE(GenerateIsNotCounted)
{
	textures.set_upload_limits(1, 0);
	BOOST_TEST(frame() == 1u);
	rnd::driver::texture_header header;
	header.data.extent.width = 2;
	header.data.extent.height = 2;
	const rnd::texture_id generated = textures.generate(res::tag{ "memory://upload_limit/target" }, header);
	BOOST_TEST(textures.is_ready(generated));
	BOOST_TEST(ready() == 1u);
}

BOOST_AUTO_TEST_SUITE_END()

namespace {

void set_config(const char* name, const char* value)
{
	std::string program = "unit_tests";
	std::string flag = "--set";
	std::string key = name;
	std::string text = value;
	char* argv[] = { program.data(), flag.data(), key.data(), text.data() };
	cfg::initialize_configs(static_cast<int>(std::size(argv)), argv);
}

// render_init reads the limits from cfg; 0 there is no limit. Set before the engine starts, the defaults back after.
struct zero_limits_config
{
	zero_limits_config()
	{
		set_config("render/texture_uploads_per_frame", "0");
		set_config("render/texture_upload_mb_per_frame", "0");
	}
};

struct zero_limits_fixture : zero_limits_config, upload_limit_fixture
{
	zero_limits_fixture()
	{
		set_config("render/texture_uploads_per_frame", "8");
		set_config("render/texture_upload_mb_per_frame", "64");
	}
};

}

BOOST_FIXTURE_TEST_SUITE(RndTextureUploadLimitConfigTests, zero_limits_fixture)

BOOST_AUTO_TEST_CASE(ZeroInTheConfig_NoLimit)
{
	// More textures than the default count of 8: all of them load in one frame.
	add_textures(10);
	BOOST_TEST(frame() == 10u);
	BOOST_TEST(textures.stats().deferred_this_frame == 0u);
}

BOOST_AUTO_TEST_SUITE_END()
