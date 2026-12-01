#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include "texture/rnd_texture_variant.h"
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/resource/adapters/res_pct_adapter.h>
#include <boost/json.hpp>
#include <cstddef>
#include <cstdint>
#include <chrono>
#include <cstring>
#include <thread>
#include <string>
#include <vector>

namespace {
using namespace rnd::driver;
namespace json = boost::json;

struct texture_variant_fixture : test_util::null_engine_fixture
{
	texture_variant_fixture()
		: null_engine_fixture(false)
		, render(storage.require<rnd::render_system>())
		, gpu(dynamic_cast<null::driver&>(*render.get_driver()))
		, textures(render.get_texture_manager())
	{
		rnd::variant_access::set_task_system(textures, &tasks);
		gpu.observe_texture_uploads([this](texture_handle, const void* data, const texture_region& region) {
			const auto* bytes = static_cast<const unsigned char*>(data);
			uploads.emplace_back(bytes, bytes + static_cast<std::size_t>(region.width) * region.height * 4);
		});
	}
	~texture_variant_fixture() { gpu.observe_texture_uploads({}); }

	res::resource_system& resources() { return storage.require<res::resource_system>(); }

	void picture(const res::tag& tag, std::int32_t width, std::int32_t height, unsigned char value)
	{
		res::raw_image_adapter::raw_image_header header{ { width, height }, 4 };
		std::vector<std::byte> bytes(sizeof(header) + static_cast<std::size_t>(width) * height * 4, static_cast<std::byte>(value));
		std::memcpy(bytes.data(), &header, sizeof(header));
		BOOST_REQUIRE(resources().store(tag, bytes));
	}

	void description(const res::tag& tag, const res::tag& image)
	{
		const json::object body{ { "__type", "texture_2d_desc" }, { "data", std::string(image.view()) } };
		BOOST_REQUIRE(resources().store(tag, test_util::to_bytes(json::serialize(body))));
	}

	rnd::texture_id settle(const res::tag& tag)
	{
		rnd::texture_id id;
		for (int frame = 0; frame < 20; ++frame) {
			test_util::pump(tasks);
			gpu.begin_frame();
			id = textures.require(tag);
			if (static_cast<bool>(textures.binding(id).handle) && !textures.has_failed(id)) return id;
			if (textures.has_failed(id)) return id;
		}
		return id;
	}

	rnd::render_system& render;
	null::driver& gpu;
	rnd::texture_manager& textures;
	std::vector<std::vector<unsigned char>> uploads;
};
}

BOOST_FIXTURE_TEST_SUITE(RndTextureVariantTests, texture_variant_fixture)

BOOST_AUTO_TEST_CASE(AVariantIsASlotOfItsOwnWithTheShrunkExtent)
{
	const res::tag image{ "memory://variant/map.raw" };
	const res::tag texture{ "memory://variant/map.desc" };
	picture(image, 8, 4, 90);
	description(texture, image);
	const auto full = settle(texture);
	const auto variant_tag = rnd::texture_variant_tag(texture, 4);
	const auto small = settle(variant_tag);
	BOOST_REQUIRE(!textures.has_failed(small));
	BOOST_CHECK(small != full);
	BOOST_TEST(textures.info(full).data.extent.width == 8u);
	BOOST_TEST(textures.info(small).data.extent.width == 4u);
	BOOST_TEST(textures.info(small).data.extent.height == 2u);
	BOOST_CHECK(textures.id_of(variant_tag) == small);
	BOOST_CHECK(textures.require(variant_tag) == small);
}

BOOST_AUTO_TEST_CASE(AVariantOfAPictureThatFitsKeepsItsSize)
{
	const res::tag image{ "memory://variant/fit.raw" };
	const res::tag texture{ "memory://variant/fit.desc" };
	picture(image, 4, 4, 7);
	description(texture, image);
	const auto id = settle(rnd::texture_variant_tag(texture, 64));
	BOOST_REQUIRE(!textures.has_failed(id));
	BOOST_TEST(textures.info(id).data.extent.width == 4u);
	BOOST_TEST(textures.info(id).data.extent.height == 4u);
}

BOOST_AUTO_TEST_CASE(TheTagOfAVariantIsTheBaseTagWithItsMaxSide)
{
	BOOST_TEST(rnd::texture_variant_tag(res::tag{ "res://maps/rock.desc" }, 512).view() == "res://maps/rock.desc?max=512");
}

BOOST_AUTO_TEST_CASE(ABadQueryFailsTheSlotWithoutLoadingAnything)
{
	const res::tag image{ "memory://variant/bad.raw" };
	const res::tag texture{ "memory://variant/bad.desc" };
	picture(image, 4, 4, 7);
	description(texture, image);
	for (const char* bad : { "?max=0", "?max=16385", "?max=012", "?max=", "?max=-4", "?max=4x", "?size=4", "?max=4&x=1" }) {
		const auto id = textures.require(res::tag{ std::string(texture.view()) + bad });
		BOOST_TEST(textures.has_failed(id), bad);
	}
}

BOOST_AUTO_TEST_CASE(TheVariantFollowsItsSourceFile)
{
	const res::tag image{ "memory://variant/hot.raw" };
	const res::tag texture{ "memory://variant/hot.desc" };
	picture(image, 8, 8, 10);
	description(texture, image);
	const auto variant_tag = rnd::texture_variant_tag(texture, 2);
	const auto first = settle(variant_tag);
	BOOST_REQUIRE(!textures.has_failed(first));
	BOOST_TEST(textures.info(first).data.extent.width == 2u);
	const auto before = textures.binding(first).generation;

	picture(image, 8, 8, 200);
	uploads.clear();
	resources().signal_changed(image);
	const auto again = settle(variant_tag);
	BOOST_REQUIRE(!textures.has_failed(again));
	BOOST_TEST(textures.binding(again).generation != before);
	BOOST_REQUIRE(!uploads.empty());
	BOOST_TEST(uploads.back() == std::vector<unsigned char>(2 * 2 * 4, 200));
}

BOOST_AUTO_TEST_CASE(RemovingASlotWhoseWorkerIsQueuedDropsItsResult)
{
	const res::tag image{ "memory://variant/queued.raw" };
	const res::tag texture{ "memory://variant/queued.desc" };
	picture(image, 8, 8, 40);
	description(texture, image);
	settle(texture);
	const auto variant_tag = rnd::texture_variant_tag(texture, 4);
	textures.require(variant_tag); // the desc and the picture are cached: the worker is queued, nothing has run
	const std::size_t before = uploads.size();
	textures.remove(variant_tag);
	test_util::pump(tasks);
	BOOST_TEST(uploads.size() == before);
	const auto id = settle(variant_tag);
	BOOST_REQUIRE(!textures.has_failed(id));
	BOOST_TEST(textures.info(id).data.extent.width == 4u);
	BOOST_TEST(uploads.size() == before + 1);
}

BOOST_AUTO_TEST_CASE(AFileChangeWhileTheWorkerIsQueuedMakesTheNewPixels)
{
	const res::tag image{ "memory://variant/race.raw" };
	const res::tag texture{ "memory://variant/race.desc" };
	picture(image, 8, 8, 40);
	description(texture, image);
	settle(texture);
	const auto variant_tag = rnd::texture_variant_tag(texture, 4);
	textures.require(variant_tag);
	picture(image, 8, 8, 222);
	resources().signal_changed(image);
	const auto id = settle(variant_tag);
	BOOST_REQUIRE(!textures.has_failed(id));
	BOOST_REQUIRE(!uploads.empty());
	BOOST_TEST(uploads.back() == std::vector<unsigned char>(4 * 4 * 4, 222));
}

BOOST_AUTO_TEST_CASE(AMissingPictureFailsTheVariant_ThePictureArrivingLoadsIt)
{
	const res::tag image{ "memory://variant/late.raw" };
	const res::tag texture{ "memory://variant/late.desc" };
	description(texture, image);
	const auto variant_tag = rnd::texture_variant_tag(texture, 2);
	const auto failed = settle(variant_tag);
	BOOST_REQUIRE(textures.has_failed(failed));

	picture(image, 8, 8, 99);
	resources().signal_changed(image);
	resources().signal_changed(texture);
	const auto loaded = settle(variant_tag);
	BOOST_REQUIRE(!textures.has_failed(loaded));
	BOOST_TEST(textures.info(loaded).data.extent.width == 2u);
	BOOST_REQUIRE(!uploads.empty());
	BOOST_TEST(uploads.back() == std::vector<unsigned char>(2 * 2 * 4, 99));
}

BOOST_AUTO_TEST_CASE(InlinePixelsMakeAVariantToo)
{
	const res::tag texture{ "memory://variant/inline.desc" };
	const json::object pixels{ { "width", 2 }, { "height", 2 }, { "format", "RGBA8" }, { "base64", "/////////////////////w==" } };
	const json::object body{ { "__type", "texture_2d_desc" }, { "pixels", pixels } };
	BOOST_REQUIRE(resources().store(texture, test_util::to_bytes(json::serialize(body))));
	const auto id = settle(rnd::texture_variant_tag(texture, 1));
	BOOST_REQUIRE(!textures.has_failed(id));
	BOOST_TEST(textures.info(id).data.extent.width == 1u);
	BOOST_TEST(textures.info(id).data.extent.height == 1u);
	BOOST_REQUIRE(!uploads.empty());
	BOOST_TEST(uploads.back() == std::vector<unsigned char>(4, 255));
}

BOOST_AUTO_TEST_CASE(VariantsShareTheUploadLimitOfTheFrame_TheRestComeLater)
{
	std::vector<res::tag> variants;
	for (int i = 0; i < 3; ++i) {
		const res::tag image{ "memory://variant/limit" + std::to_string(i) + ".raw" };
		const res::tag texture{ "memory://variant/limit" + std::to_string(i) + ".desc" };
		picture(image, 4, 4, 30);
		description(texture, image);
		variants.push_back(rnd::texture_variant_tag(texture, 2));
	}
	textures.set_upload_limits(1, 0);
	const auto frame = [&] {
		textures.begin_upload_frame();
		std::size_t ready = 0;
		for (int ask = 0; ask < 10; ++ask) {
			for (const auto& tag : variants) textures.require(tag);
			test_util::pump(tasks);
		}
		for (const auto& tag : variants) ready += textures.is_ready(textures.id_of(tag)) ? 1u : 0u;
		return ready;
	};
	BOOST_TEST(frame() == 1u);
	BOOST_TEST(textures.stats().deferred_this_frame == 2u);
	BOOST_TEST(frame() == 2u);
	BOOST_TEST(frame() == 3u);
}

BOOST_AUTO_TEST_CASE(ACubemapHasNoVariants)
{
	json::object faces;
	for (const char* name : { "right", "left", "bottom", "top", "front", "back" }) {
		const std::string path = std::string("memory://variant/") + name + ".raw";
		picture(res::tag{ path }, 2, 2, 5);
		faces[name] = path;
	}
	const res::tag texture{ "memory://variant/sky.desc" };
	const json::object body{ { "__type", "texture_cubemap_desc" }, { "data", faces } };
	BOOST_REQUIRE(resources().store(texture, test_util::to_bytes(json::serialize(body))));
	const auto id = settle(rnd::texture_variant_tag(texture, 1));
	BOOST_TEST(textures.has_failed(id));
}

BOOST_AUTO_TEST_CASE(AWorkerThreadMakesTheVariant)
{
	const res::tag image{ "memory://variant/threads.raw" };
	const res::tag texture{ "memory://variant/threads.desc" };
	picture(image, 16, 8, 60);
	description(texture, image);
	settle(texture);

	ds::task_system_config threaded;
	threaded.compute_threads = 2;
	ds::task_system pool{ threaded };
	struct restore
	{
		texture_variant_fixture& fixture;
		~restore() { rnd::variant_access::set_task_system(fixture.textures, &fixture.tasks); }
	} guard{ *this };
	rnd::variant_access::set_task_system(textures, &pool);

	const auto variant_tag = rnd::texture_variant_tag(texture, 8);
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	rnd::texture_id id;
	do {
		test_util::pump(tasks);
		pool.drain_main(std::chrono::milliseconds(5));
		gpu.begin_frame();
		id = textures.require(variant_tag);
		if (textures.has_failed(id) || textures.info(id).data.extent.width == 8u) break;
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	} while (std::chrono::steady_clock::now() < deadline);
	BOOST_REQUIRE(!textures.has_failed(id));
	BOOST_TEST(textures.info(id).data.extent.width == 8u);
	BOOST_TEST(textures.info(id).data.extent.height == 4u);
}

BOOST_AUTO_TEST_SUITE_END()
