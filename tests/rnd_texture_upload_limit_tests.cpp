#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include <snk/render/rnd_render_system.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/resource/adapters/res_pct_adapter.h>
#include <boost/json.hpp>
#include <cstddef>
#include <cstdint>
#include <cstring>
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
		for (int i = 0; i < 5; ++i) {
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
	BOOST_TEST(textures.stats().deferred_this_frame > 0u);
	BOOST_TEST(frame() == 4u);
	BOOST_TEST(frame() == 5u);
	BOOST_TEST(textures.stats().deferred_this_frame == 0u);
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
