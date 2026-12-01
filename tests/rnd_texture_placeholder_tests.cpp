#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include "rnd_null_driver.h"
#include <snk/render/rnd_render_system.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/resource/adapters/res_pct_adapter.h>
#include <boost/json.hpp>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

// EPIC-65 #1609: a slot without a texture binds a placeholder of the manager, and a texture that did not load is not asked
// for again every frame.
namespace {

using namespace rnd::driver;
namespace json = boost::json;

struct texture_placeholder_fixture : test_util::null_engine_fixture
{
	texture_placeholder_fixture()
		: null_engine_fixture(false)
		, render(storage.require<rnd::render_system>())
		, textures(render.get_texture_manager())
	{
	}

	res::resource_system& resources() { return storage.require<res::resource_system>(); }

	void picture(const res::tag& tag)
	{
		res::raw_image_adapter::raw_image_header header{ { 1, 1 }, 4 };
		std::vector<std::byte> bytes(sizeof(header) + 4, std::byte{ 7 });
		std::memcpy(bytes.data(), &header, sizeof(header));
		BOOST_REQUIRE(resources().store(tag, bytes));
	}

	void store(const res::tag& tag, const std::string& text)
	{
		BOOST_REQUIRE(resources().store(tag, test_util::to_bytes(text)));
	}

	// As the frames ask for it: the desc and its picture load in the background.
	rnd::texture_id frames(const res::tag& tag, int count)
	{
		rnd::texture_id id = textures.require(tag);
		for (int frame = 0; frame < count; ++frame) {
			test_util::pump(tasks);
			id = textures.require(tag);
		}
		return id;
	}

	std::string name_of(const rnd::texture_binding& binding) const { return render.get_driver()->info(binding.handle).name; }

	rnd::render_system& render;
	rnd::texture_manager& textures;
};

}

BOOST_FIXTURE_TEST_SUITE(RndTexturePlaceholderTests, texture_placeholder_fixture)

BOOST_AUTO_TEST_CASE(ASlotWithoutATexture_BindsTheLoadingPlaceholder)
{
	const rnd::texture_binding none = textures.binding_or_placeholder(rnd::texture_id{});
	BOOST_REQUIRE(static_cast<bool>(none.handle));
	BOOST_TEST(name_of(none) == "texture loading placeholder");
	// One placeholder for every empty slot, made once.
	BOOST_CHECK(textures.binding_or_placeholder(rnd::texture_id{}).handle == none.handle);
}

BOOST_AUTO_TEST_CASE(ATextureThatFails_BindsTheFailedPlaceholder_IsNotAskedAgain_UntilItsFileChanges)
{
	const res::tag image{ "memory://placeholder/map.raw" };
	const res::tag texture{ "memory://placeholder/map.desc" };
	picture(image);
	store(texture, "{ not json");

	const rnd::texture_id id = frames(texture, 10);
	BOOST_REQUIRE(textures.has_failed(id));
	BOOST_TEST(!textures.is_ready(id));
	const rnd::texture_binding failed = textures.binding_or_placeholder(id);
	BOOST_TEST(name_of(failed) == "texture failed placeholder");
	BOOST_CHECK(failed.handle != textures.binding_or_placeholder(rnd::texture_id{}).handle);

	// The file is good now, but nothing said it changed: the manager does not ask for it on its own.
	store(texture, json::serialize(json::object{ { "__type", "texture_2d_desc" }, { "data", std::string(image.view()) } }));
	frames(texture, 5);
	BOOST_TEST(textures.has_failed(id));
	BOOST_TEST(!textures.is_ready(id));

	const std::uint64_t generation = textures.generation();
	resources().signal_changed(texture);
	frames(texture, 10);
	BOOST_TEST(textures.generation() > generation);
	BOOST_TEST(!textures.has_failed(id));
	BOOST_REQUIRE(textures.is_ready(id));
	BOOST_CHECK(textures.binding_or_placeholder(id).handle == textures.binding(id).handle);
}

BOOST_AUTO_TEST_CASE(NewColoursOfThePlaceholders_ChangeTheirTexelInPlace)
{
	auto& gpu = dynamic_cast<null::driver&>(*render.get_driver());
	std::vector<unsigned char> uploaded;
	gpu.observe_texture_uploads([&uploaded](texture_handle, const void* data, const texture_region&) {
		const auto* bytes = static_cast<const unsigned char*>(data);
		uploaded.assign(bytes, bytes + 4);
	});
	const rnd::texture_binding before = textures.binding_or_placeholder(rnd::texture_id{});
	textures.set_placeholder_colors({ 1, 2, 3, 255 }, { 4, 5, 6, 255 });
	gpu.observe_texture_uploads({});
	const rnd::texture_binding after = textures.binding_or_placeholder(rnd::texture_id{});
	BOOST_CHECK(after.handle == before.handle);
	BOOST_TEST(render.get_driver()->is_alive(before.handle));
	BOOST_TEST((uploaded == std::vector<unsigned char>{ 1, 2, 3, 255 }));
}

BOOST_AUTO_TEST_CASE(AMissingPicture_FailsItsTexture_ClearCacheForgetsIt_ThePictureArrivingLoadsIt)
{
	const res::tag image{ "res://placeholder_tests/late.raw" };
	const res::tag texture{ "res://placeholder_tests/late.desc" };
	store(texture, json::serialize(json::object{ { "__type", "texture_2d_desc" }, { "data", std::string(image.view()) } }));

	const rnd::texture_id id = frames(texture, 10);
	BOOST_REQUIRE(textures.has_failed(id));
	BOOST_TEST(name_of(textures.binding_or_placeholder(id)) == "texture failed placeholder");

	// clear_cache forgets that it failed: the next ask goes to the resources again.
	const std::uint64_t generation = textures.generation();
	textures.clear_cache();
	BOOST_TEST(textures.generation() > generation);
	BOOST_TEST(!textures.has_failed(id));

	// The picture arrives later; its change reaches the texture through the desc.
	frames(texture, 10);
	picture(image);
	resources().signal_changed(image);
	resources().signal_changed(texture);
	frames(texture, 10);
	BOOST_TEST(!textures.has_failed(id));
	BOOST_TEST(textures.is_ready(id));
}

BOOST_AUTO_TEST_SUITE_END()
