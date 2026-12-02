#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include <snk/render/rnd_render_system.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/resource/adapters/res_pct_adapter.h>
#include <snk/image/img_image.h>
#include <snk/desc/desc_system.h>
#include <snk/resource/res_system.h>
#include <boost/json.hpp>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <vector>

// EPIC-65 #1610: pictures a game makes while it runs, registered under memory://runtime/ and drawn by their texture_id.
namespace {

namespace json = boost::json;

struct runtime_image_fixture : test_util::null_engine_fixture
{
	runtime_image_fixture()
		: null_engine_fixture(false)
		, textures(storage.require<rnd::render_system>().get_texture_manager())
	{
	}

	static res::tag runtime(const std::string& name) { return res::tag{ "memory://runtime/" + name }; }

	static std::vector<std::uint8_t> pixels(int width, int height, std::uint8_t value = 200)
	{
		return std::vector<std::uint8_t>(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4, value);
	}

	static std::vector<std::byte> png(int width, int height)
	{
		const std::vector<std::uint8_t> rgba = pixels(width, height);
		std::vector<std::byte> file;
		img::image::write_to_memory(img::image_type::png, rgba.data(), width, height, 4, file);
		return file;
	}

	rnd::texture_id add_pixels(const std::string& name, int width, int height, rnd::runtime_image_options options = {})
	{
		const std::vector<std::uint8_t> rgba = pixels(width, height);
		return textures.register_pixels(runtime(name), rgba, { width, height }, options);
	}

	std::uint32_t width_of(rnd::texture_id id) const { return textures.info(id).data.extent.width; }

	// Textures of `side` x `side` RGBA8 loaded from descs: 4 bytes each at side 1, as in the upload limit tests.
	void add_descs(std::size_t count, int side = 1)
	{
		for (std::size_t i = descs.size(); i < count; ++i) {
			const res::tag image{ "memory://runtime_order/map" + std::to_string(i) + ".raw" };
			const res::tag texture{ "memory://runtime_order/map" + std::to_string(i) + ".desc" };
			res::raw_image_adapter::raw_image_header header{ { side, side }, 4 };
			std::vector<std::byte> bytes(sizeof(header) + static_cast<std::size_t>(side) * static_cast<std::size_t>(side) * 4, std::byte{ 9 });
			std::memcpy(bytes.data(), &header, sizeof(header));
			BOOST_REQUIRE(storage.require<res::resource_system>().store(image, bytes));
			const json::object body{ { "__type", "texture_2d_desc" }, { "data", std::string(image.view()) } };
			BOOST_REQUIRE(storage.require<res::resource_system>().store(texture, test_util::to_bytes(json::serialize(body))));
			descs.push_back(texture);
		}
	}

	// One render frame: the first pass, the materials asking for every desc texture while their loads finish, the second pass.
	void frame()
	{
		textures.begin_upload_frame();
		for (int ask = 0; ask < 10; ++ask) {
			for (const auto& tag : descs) {
				textures.require(tag);
			}
			test_util::pump(tasks);
		}
		textures.end_upload_frame();
	}

	std::size_t descs_ready() const
	{
		std::size_t count = 0;
		for (const auto& tag : descs) {
			count += textures.is_ready(textures.id_of(tag)) ? 1u : 0u;
		}
		return count;
	}

	std::size_t ready(const std::vector<rnd::texture_id>& ids) const
	{
		std::size_t count = 0;
		for (const auto id : ids) {
			count += textures.is_ready(id) ? 1u : 0u;
		}
		return count;
	}

	rnd::texture_manager& textures;
	std::vector<res::tag> descs;
};

}

BOOST_FIXTURE_TEST_SUITE(RndRuntimeImageTests, runtime_image_fixture)

BOOST_AUTO_TEST_CASE(RegisteredPixels_AreATextureOfTheirSize)
{
	const rnd::texture_id id = add_pixels("a.png", 2, 3);
	BOOST_REQUIRE(id.is_valid());
	BOOST_TEST(textures.is_ready(id));
	BOOST_TEST(width_of(id) == 2u);
	BOOST_TEST(textures.info(id).data.extent.height == 3u);
	BOOST_TEST((textures.id_of(runtime("a.png")) == id));
}

BOOST_AUTO_TEST_CASE(TheSameTagAgain_KeepsItsId_AndItsGenerationGrows)
{
	const rnd::texture_id first = add_pixels("swap.png", 2, 2);
	const std::uint32_t generation = textures.binding(first).generation;
	const rnd::texture_id second = add_pixels("swap.png", 4, 4);
	BOOST_TEST((second == first));
	BOOST_TEST(textures.binding(second).generation > generation);
	BOOST_TEST(width_of(second) == 4u);
}

BOOST_AUTO_TEST_CASE(OnlyMemoryRuntimeTags_AndWholePictures_AreTaken)
{
	const std::vector<std::uint8_t> rgba = pixels(2, 2);
	BOOST_TEST(!textures.register_pixels(res::tag{ "memory://other/a.png" }, rgba, { 2, 2 }).is_valid());
	BOOST_TEST(!textures.register_pixels(res::tag{ "res://runtime/a.png" }, rgba, { 2, 2 }).is_valid());
	BOOST_TEST(!textures.register_pixels(runtime("short.png"), rgba, { 3, 2 }).is_valid());
	BOOST_TEST(!textures.register_pixels(runtime("empty.png"), rgba, { 0, 2 }).is_valid());
	BOOST_TEST(!textures.register_image(runtime("none.png"), std::span<const std::byte>{}).is_valid());
}

BOOST_AUTO_TEST_CASE(AnEncodedPicture_DecodesOnTheTasks_AndIsUploadedInAFrame)
{
	textures.set_decode_tasks(&tasks);
	textures.begin_upload_frame();
	const std::vector<std::byte> file = png(3, 2);
	const rnd::texture_id id = textures.register_image(runtime("decoded.png"), file);
	BOOST_REQUIRE(id.is_valid());
	BOOST_TEST(!textures.is_ready(id));
	BOOST_TEST(!textures.has_failed(id));
	test_util::pump(tasks);
	textures.end_upload_frame();
	BOOST_TEST(textures.is_ready(id));
	BOOST_TEST(width_of(id) == 3u);
	// What is kept to make it again is the file, not its pixels.
	BOOST_TEST(textures.stats().cpu_copy_bytes == file.size());
}

BOOST_AUTO_TEST_CASE(TheLastRegistrationWins_OverADecodeInFlight)
{
	textures.set_decode_tasks(&tasks);
	textures.begin_upload_frame();
	const rnd::texture_id id = textures.register_image(runtime("race.png"), png(2, 2));
	textures.register_image(runtime("race.png"), png(5, 5));
	test_util::pump(tasks);
	textures.end_upload_frame();
	BOOST_TEST(textures.is_ready(id));
	BOOST_TEST(width_of(id) == 5u);
}

BOOST_AUTO_TEST_CASE(BytesThatDoNotDecode_FailTheSlot)
{
	const std::vector<std::byte> junk(16, std::byte{ 7 });
	const rnd::texture_id id = textures.register_image(runtime("junk.png"), junk);
	BOOST_REQUIRE(id.is_valid());
	BOOST_TEST(!textures.is_ready(id));
	BOOST_TEST(textures.has_failed(id));
}

BOOST_AUTO_TEST_CASE(AReplacementThatDoesNotDecode_LeavesThePictureBefore)
{
	const rnd::texture_id id = add_pixels("kept.png", 2, 2);
	const std::vector<std::byte> junk(16, std::byte{ 7 });
	textures.register_image(runtime("kept.png"), junk);
	BOOST_TEST(textures.is_ready(id));
	BOOST_TEST(!textures.has_failed(id));
	BOOST_TEST(width_of(id) == 2u);
}

BOOST_AUTO_TEST_CASE(Release_DropsTheTextureAndTheCopy_TheSlotStays)
{
	const rnd::texture_id id = add_pixels("gone.png", 2, 2);
	BOOST_TEST(textures.stats().cpu_copy_bytes == 16u);
	const std::uint64_t generation = textures.generation();
	BOOST_TEST(textures.release(runtime("gone.png")));
	BOOST_TEST(!textures.is_ready(id));
	BOOST_TEST(textures.has_failed(id));
	BOOST_TEST(textures.stats().cpu_copy_bytes == 0u);
	BOOST_TEST(textures.generation() > generation);
	BOOST_TEST(!textures.release(runtime("gone.png")));
	BOOST_TEST((textures.require(runtime("gone.png")) == id));
	BOOST_TEST(textures.has_failed(id));
	// Registered again: the same id, a picture again.
	BOOST_TEST((add_pixels("gone.png", 3, 3) == id));
	BOOST_TEST(textures.is_ready(id));
	BOOST_TEST(!textures.has_failed(id));
}

BOOST_AUTO_TEST_CASE(APinnedPicture_KeepsNoCopy_AnotherKeepsItsPixels)
{
	rnd::runtime_image_options pinned;
	pinned.pin = true;
	const rnd::texture_id pin = add_pixels("pinned.png", 2, 2, pinned);
	BOOST_TEST(textures.is_ready(pin));
	BOOST_TEST(textures.stats().cpu_copy_bytes == 0u);
	add_pixels("copied.png", 2, 2);
	BOOST_TEST(textures.stats().cpu_copy_bytes == 16u);
}

BOOST_AUTO_TEST_CASE(AnEmptiedSlot_IsMadeAgainFromTheCopy_APinnedOneFails)
{
	const rnd::texture_id copied = add_pixels("again.png", 2, 2);
	textures.remove(runtime("again.png"));
	BOOST_TEST(!textures.is_ready(copied));
	textures.require(runtime("again.png"));
	BOOST_TEST(textures.is_ready(copied));

	rnd::runtime_image_options pinned;
	pinned.pin = true;
	const rnd::texture_id pin = add_pixels("lost.png", 2, 2, pinned);
	textures.remove(runtime("lost.png"));
	textures.require(runtime("lost.png"));
	BOOST_TEST(!textures.is_ready(pin));
	BOOST_TEST(textures.has_failed(pin));
}

BOOST_AUTO_TEST_CASE(OverTheBudget_ARuntimeImageIsUnloaded_AndComesBackFromItsCopy_APinnedOneStays)
{
	rnd::runtime_image_options pinned;
	pinned.pin = true;
	const rnd::texture_id pin = add_pixels("budget_pin.png", 2, 2, pinned);
	const rnd::texture_id copied = add_pixels("budget_copy.png", 2, 2);
	BOOST_REQUIRE(textures.is_ready(pin));
	BOOST_REQUIRE(textures.is_ready(copied));
	// The two take 32 bytes: past the grace frame the one with a copy is unloaded, the pinned one never.
	textures.set_texture_budget(16, 1);
	BOOST_REQUIRE(run_frames(3) == 3);
	BOOST_TEST(textures.is_ready(pin));
	BOOST_TEST(!textures.is_ready(copied));
	BOOST_TEST(!textures.has_failed(copied));
	BOOST_TEST(textures.stats().cpu_copy_bytes == 16u);
	// Drawn by its id alone (as UI holds it, no require): it is uploaded from the copy in the next frame.
	textures.binding_or_placeholder(copied);
	BOOST_REQUIRE(run_frames(1) == 1);
	BOOST_TEST(textures.is_ready(copied));
	BOOST_TEST(textures.is_ready(pin));
}

BOOST_AUTO_TEST_CASE(TheOldPictureShows_UntilTheNewOneIsUploaded)
{
	const rnd::texture_id id = add_pixels("slow.png", 2, 2);
	const std::uint32_t generation = textures.binding(id).generation;
	// A limit of one: no share in the first pass, the replacement waits for the second.
	textures.set_upload_limits(1, 0);
	textures.begin_upload_frame();
	add_pixels("slow.png", 4, 4);
	BOOST_TEST(textures.is_ready(id));
	BOOST_TEST(width_of(id) == 2u);
	BOOST_TEST(textures.binding(id).generation == generation);
	textures.end_upload_frame();
	BOOST_TEST(width_of(id) == 4u);
	BOOST_TEST(textures.binding(id).generation > generation);
}

BOOST_AUTO_TEST_CASE(PixelsRegisteredOverADecodeInFlight_Win)
{
	textures.set_decode_tasks(&tasks);
	textures.begin_upload_frame();
	const rnd::texture_id id = textures.register_image(runtime("mixed.png"), png(5, 5));
	add_pixels("mixed.png", 2, 2);
	test_util::pump(tasks);
	textures.end_upload_frame();
	BOOST_TEST(width_of(id) == 2u);
	textures.begin_upload_frame();
	test_util::pump(tasks);
	textures.end_upload_frame();
	BOOST_TEST(width_of(id) == 2u);
	BOOST_TEST(textures.stats().cpu_copy_bytes == 16u);
}

BOOST_AUTO_TEST_CASE(AReplacementThatDoesNotDecode_KeepsTheCopy_TheOldPictureComesBack)
{
	const std::vector<std::byte> file = png(3, 3);
	const rnd::texture_id id = textures.register_image(runtime("keep.png"), file);
	BOOST_REQUIRE(textures.is_ready(id));
	const std::vector<std::byte> junk(16, std::byte{ 7 });
	textures.register_image(runtime("keep.png"), junk);
	BOOST_TEST(textures.stats().cpu_copy_bytes == file.size());
	textures.remove(runtime("keep.png"));
	textures.require(runtime("keep.png"));
	BOOST_TEST(textures.is_ready(id));
	BOOST_TEST(width_of(id) == 3u);
}

BOOST_AUTO_TEST_CASE(ADecodeThatFailsOnTheTasks_FailsTheSlot)
{
	textures.set_decode_tasks(&tasks);
	textures.begin_upload_frame();
	const std::vector<std::byte> junk(16, std::byte{ 7 });
	const rnd::texture_id id = textures.register_image(runtime("async_junk.png"), junk);
	BOOST_TEST(!textures.has_failed(id));
	test_util::pump(tasks);
	textures.end_upload_frame();
	BOOST_TEST(!textures.is_ready(id));
	BOOST_TEST(textures.has_failed(id));
}

BOOST_AUTO_TEST_CASE(ReleaseDuringADecode_DropsItsResult)
{
	textures.set_decode_tasks(&tasks);
	textures.begin_upload_frame();
	const rnd::texture_id id = textures.register_image(runtime("early.png"), png(2, 2));
	BOOST_TEST(textures.release(runtime("early.png")));
	test_util::pump(tasks);
	textures.end_upload_frame();
	BOOST_TEST(!textures.is_ready(id));
	BOOST_TEST(textures.has_failed(id));
	BOOST_TEST(textures.stats().cpu_copy_bytes == 0u);
}

BOOST_AUTO_TEST_CASE(AManagerDestroyedWithADecodeInFlight_LeavesTheTaskHarmless)
{
	{
		rnd::texture_manager local(storage.require<rnd::render_system>().get_driver(), storage.require<desc::desc_system>(),
			storage.require<res::resource_system>());
		local.set_decode_tasks(&tasks);
		local.begin_upload_frame();
		BOOST_REQUIRE(local.register_image(runtime("orphan.png"), png(2, 2)).is_valid());
	}
	test_util::pump(tasks);
}

BOOST_AUTO_TEST_CASE(AnUnregisteredRuntimeTag_Fails)
{
	const rnd::texture_id id = textures.require(runtime("never.png"));
	BOOST_TEST(textures.has_failed(id));
}

BOOST_AUTO_TEST_CASE(TheOptionsDefaultToZero)
{
	const rnd::runtime_image_options defaults;
	BOOST_TEST(defaults.priority == 0u);
	BOOST_TEST(!defaults.pin);
	for (const std::uint8_t byte : defaults.reserved) {
		BOOST_TEST(byte == 0u);
	}
}

BOOST_AUTO_TEST_SUITE_END()

// EPIC-65 4.2, the lead's decision on #1610: runtime images take at most half the frame first, the descs the rest, the
// runtime images what is left after the descs; one that waited too long goes first.
BOOST_FIXTURE_TEST_SUITE(RndRuntimeImageOrderTests, runtime_image_fixture)

BOOST_AUTO_TEST_CASE(ManyRuntimeImages_DoNotHoldADescTexture)
{
	textures.set_upload_limits(4, 0);
	add_descs(5);
	textures.begin_upload_frame();
	std::vector<rnd::texture_id> images;
	for (int i = 0; i < 10; ++i) {
		images.push_back(add_pixels("many" + std::to_string(i) + ".png", 1, 1));
	}
	BOOST_TEST(ready(images) == 0u);
	frame();
	BOOST_TEST(ready(images) == 2u);
	BOOST_TEST(descs_ready() == 2u);
	frame();
	BOOST_TEST(descs_ready() == 4u);
}

BOOST_AUTO_TEST_CASE(ALargeDescTexture_StillGoesAsTheFirstDescUploadOfTheFrame)
{
	// 16 bytes a frame: the runtime images take their 8 first; the 64-byte desc texture is over what is left, yet it goes.
	textures.set_upload_limits(0, 16);
	add_descs(1, 4);
	textures.begin_upload_frame();
	std::vector<rnd::texture_id> images;
	for (int i = 0; i < 10; ++i) {
		images.push_back(add_pixels("small" + std::to_string(i) + ".png", 1, 1));
	}
	frame();
	BOOST_TEST(ready(images) == 2u);
	BOOST_TEST(descs_ready() == 1u);
}

BOOST_AUTO_TEST_CASE(TheRuntimeImagesTakeHalf_OfALimitOfTwoAndOfEight)
{
	add_descs(10);
	textures.begin_upload_frame();
	std::vector<rnd::texture_id> images;
	for (int i = 0; i < 10; ++i) {
		images.push_back(add_pixels("half" + std::to_string(i) + ".png", 1, 1));
	}
	textures.set_upload_limits(2, 0);
	frame();
	BOOST_TEST(ready(images) == 1u);
	BOOST_TEST(descs_ready() == 1u);
	textures.set_upload_limits(8, 0);
	frame();
	BOOST_TEST(ready(images) == 5u);
	BOOST_TEST(descs_ready() == 5u);
}

BOOST_AUTO_TEST_CASE(ALimitOfOne_NeitherSideWaitsForever)
{
	textures.set_upload_limits(1, 0);
	add_descs(3);
	textures.begin_upload_frame();
	std::vector<rnd::texture_id> images;
	for (int i = 0; i < 2; ++i) {
		images.push_back(add_pixels("one" + std::to_string(i) + ".png", 1, 1));
	}
	frame();
	// No share of a limit of one: the desc texture goes first.
	BOOST_TEST(descs_ready() == 1u);
	BOOST_TEST(ready(images) == 0u);
	for (int i = 0; i < 4; ++i) {
		frame();
	}
	BOOST_TEST(descs_ready() == 3u);
	BOOST_TEST(ready(images) == 2u);
}

BOOST_AUTO_TEST_CASE(NoDescTextureWaiting_RuntimeImagesTakeTheWholeLimit)
{
	textures.set_upload_limits(4, 0);
	textures.begin_upload_frame();
	std::vector<rnd::texture_id> images;
	for (int i = 0; i < 6; ++i) {
		images.push_back(add_pixels("all" + std::to_string(i) + ".png", 1, 1));
	}
	frame();
	BOOST_TEST(ready(images) == 4u);
	BOOST_TEST(textures.stats().deferred_this_frame == 2u);
}

BOOST_AUTO_TEST_CASE(ARuntimeImageOverItsShareOfBytes_LoadsInAFrameWithoutDescUploads)
{
	// 16 bytes a frame: the descs (4 bytes each) take four, then one, then none; the 64-byte picture waits for that frame.
	textures.set_upload_limits(0, 16);
	textures.set_runtime_image_max_wait(0);
	add_descs(5);
	textures.begin_upload_frame();
	const rnd::texture_id big = add_pixels("big.png", 4, 4);
	frame();
	BOOST_TEST(!textures.is_ready(big));
	frame();
	BOOST_TEST(descs_ready() == 5u);
	BOOST_TEST(!textures.is_ready(big));
	frame();
	BOOST_TEST(textures.is_ready(big));
}

BOOST_AUTO_TEST_CASE(ARuntimeImageThatWaitedTooLong_GoesFirst_InAStreamOfDescUploads)
{
	textures.set_upload_limits(0, 16);
	textures.set_runtime_image_max_wait(3);
	add_descs(40);
	textures.begin_upload_frame();
	const rnd::texture_id big = add_pixels("old.png", 4, 4);
	// Queued in frame 1: frames 2 and 3 are the descs', frame 4 (3 frames on) is its at the latest.
	for (int i = 0; i < 2; ++i) {
		frame();
		BOOST_TEST(!textures.is_ready(big));
	}
	const std::size_t before = descs_ready();
	frame();
	BOOST_TEST(textures.is_ready(big));
	// The descs keep the first upload of their own in that frame.
	BOOST_TEST(descs_ready() > before);
}

BOOST_AUTO_TEST_SUITE_END()
