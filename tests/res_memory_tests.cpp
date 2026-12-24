#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include <snk/common/eng_frame_metrics.h>
#include <snk/resource/adapters/res_pct_adapter.h>
#include <snk/resource/res_memory.h>
#include <snk/resource/resources/res_resource_binary.h>
#include <snk/resource/resources/res_resource_picture.h>
#include <cstddef>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// #1816: the rows of the resource cache in the memory report.

namespace
{
	std::vector<std::byte> raw_picture(int width, int height, int channels)
	{
		const res::raw_image_adapter::raw_image_header header{ { width, height }, channels };
		std::vector<std::byte> bytes(sizeof(header) + static_cast<std::size_t>(width) * static_cast<std::size_t>(height)
			* static_cast<std::size_t>(channels), std::byte{ 9 });
		std::memcpy(bytes.data(), &header, sizeof(header));
		return bytes;
	}

	struct res_memory_fixture : test_util::ram_res_env
	{
		// The row `what`, asked anew; nothing when there is none.
		std::optional<ds::memory_row> row(std::string_view what)
		{
			ds::frame_metrics metrics;
			const auto owner = metrics.memory().add("resource", [this](ds::memory_rows& rows) { res::report_memory(*rs, sizes, rows); });
			metrics.watch();
			metrics.begin_frame();
			for (const ds::memory_row& found : metrics.memory().snapshot()->cpu) {
				if (found.what == what) return found;
			}
			return std::nullopt;
		}

		std::uint64_t picture_bytes()
		{
			const auto found = row("pictures");
			return found ? found->bytes.value() : 0;
		}

		res::tag put_picture(std::string_view name, int width, int height, int channels)
		{
			const res::tag tag = tag_of(name);
			BOOST_REQUIRE(rs->store(tag, raw_picture(width, height, channels)));
			return tag;
		}

		res::resource_sizes sizes;
	};

	// A resource that keeps a file alive, as a font does.
	struct holder_resource : res::resource_entry
	{
		std::shared_ptr<const res::binary_resource> file;
	};

	std::optional<res::resource_size> size_of_holder(const res::resource_entry& resource)
	{
		const auto* holder = dynamic_cast<const holder_resource*>(&resource);
		if (!holder) return std::nullopt;
		return res::resource_size{ .what = "holders", .bytes = 1, .part = holder->file };
	}
}

BOOST_FIXTURE_TEST_SUITE(ResMemoryTests, res_memory_fixture)

BOOST_AUTO_TEST_CASE(APicture_AddsExactlyItsPixels_AndTakesThemWithIt)
{
	const res::tag kept_tag = put_picture("kept.raw", 2, 2, 4);
	const auto kept = require_loaded<res::picture_resource>(kept_tag);
	const std::uint64_t before = picture_bytes();
	BOOST_TEST(before == 16u);
	{
		const auto picture = require_loaded<res::picture_resource>(put_picture("big.raw", 64, 32, 3));
		BOOST_REQUIRE(picture.is_ready());
		BOOST_TEST(picture_bytes() == before + 64u * 32u * 3u);
		BOOST_TEST(row("pictures")->count == 2u);
	}
	pump();
	BOOST_TEST(picture_bytes() == before);
}

BOOST_AUTO_TEST_CASE(AResourceHeldTwice_IsCountedOnce)
{
	const res::tag tag = put_picture("twice.raw", 4, 4, 4);
	const auto as_picture = require_loaded<res::picture_resource>(tag);
	const auto again = rs->require_sync<res::picture_resource>(tag);
	BOOST_TEST(again.get_control_block().get() == as_picture.get_control_block().get());
	BOOST_TEST(row("pictures")->count == 1u);
	BOOST_TEST(picture_bytes() == 64u);
}

BOOST_AUTO_TEST_CASE(ATypeNobodyKnows_IsOnlyCounted)
{
	BOOST_TEST(!row("other resources").has_value());
	BOOST_TEST(!sizes.of(holder_resource{}).has_value());
	sizes.add(&size_of_holder);
	sizes.add(&size_of_holder);
	holder_resource holder;
	holder.file = std::make_shared<res::binary_resource>(tag_of("font.ttf"), std::vector<std::byte>(100));
	const auto size = sizes.of(holder);
	BOOST_REQUIRE(size.has_value());
	BOOST_TEST(size->bytes == 1u);
	BOOST_REQUIRE(size->part);
	BOOST_TEST(sizes.of(*size->part)->bytes == 100u);
}

BOOST_AUTO_TEST_CASE(ThePicturesOfALayer_AreInTheRowsOfItsBase)
{
	const res::tag tag = put_picture("base.raw", 2, 1, 4);
	res::resource_system layer(*rs);
	const res::tag own{ "memory://t/of_layer.raw" };
	BOOST_REQUIRE(layer.store(own, raw_picture(3, 1, 4)));
	const auto of_layer = layer.require_sync<res::picture_resource>(own);
	const auto of_base = layer.require_sync<res::picture_resource>(tag);
	pump();
	BOOST_REQUIRE(of_layer.is_ready());
	BOOST_REQUIRE(of_base.is_ready());
	BOOST_TEST(picture_bytes() == 20u);
}

// As a font and its file, both in the cache.
BOOST_AUTO_TEST_CASE(APartThatIsInTheCacheToo_IsCountedOnce)
{
	using block = res::resource_system::resource_handle;
	const auto ready = [](std::shared_ptr<res::resource_entry> resource) {
		auto made = std::make_shared<block>();
		made->set_ready(std::move(resource));
		return made;
	};
	const auto binary = std::make_shared<res::binary_resource>(tag_of("font.ttf"), std::vector<std::byte>(100));
	const auto first = std::make_shared<holder_resource>();
	const auto second = std::make_shared<holder_resource>();
	first->file = binary;
	second->file = binary;
	const std::vector<std::shared_ptr<block>> alive{ ready(first), ready(binary), ready(second) };
	res::resource_system::live_blocks blocks;
	// The first one under two keys.
	blocks.cached = { alive[0], alive[0], alive[1], alive[2] };
	// Displaced here, but still in the cache of another layer.
	blocks.displaced = { alive[1] };
	sizes.add(&size_of_holder);

	const auto rows_of = [&] {
		ds::frame_metrics metrics;
		const auto owner = metrics.memory().add("resource", [&](ds::memory_rows& rows) { res::report_memory(blocks, sizes, rows); });
		metrics.watch();
		metrics.begin_frame();
		return metrics.memory().snapshot()->cpu;
	};
	const std::vector<ds::memory_row> rows = rows_of();
	BOOST_REQUIRE_EQUAL(rows.size(), 2u);
	BOOST_TEST(rows[0].what == "binary files");
	BOOST_TEST(rows[0].count == 1u);
	BOOST_TEST(rows[0].bytes.value() == 100u);
	BOOST_TEST(rows[1].what == "holders");
	BOOST_TEST(rows[1].count == 2u);

	blocks.cached = { alive[0] };
	blocks.displaced = { alive[2] };
	const std::vector<ds::memory_row> replaced = rows_of();
	BOOST_REQUIRE_EQUAL(replaced.size(), 3u);
	BOOST_TEST(replaced[2].what == "replaced resources still held");
	BOOST_TEST(replaced[2].count == 1u);
	BOOST_TEST(replaced[2].bytes.value() == 1u);
}

// For the thread sanitizer: the cache changes on another thread while the list is copied and read.
BOOST_AUTO_TEST_CASE(TheCacheMayChange_WhileItIsMeasured)
{
	ds::task_system_config config;
	config.compute_threads = 2;
	config.io_threads = 1;
	ds::task_system threads{ config };
	res::resource_system resources(threads);
	resources.unregistrate_resolver(res::tag::memory);
	auto& files = resources.registrate_resolver<test_util::ram_resolver>(res::tag::memory);
	std::vector<res::tag> tags;
	for (int i = 0; i < 32; ++i) {
		tags.push_back(tag_of("busy" + std::to_string(i) + ".raw"));
		files.files[tags.back()] = raw_picture(8, 8, 4);
	}
	for (int round = 0; round < 20; ++round) {
		std::vector<res::res_handle<res::picture_resource>> handles;
		for (const res::tag& tag : tags) handles.push_back(resources.require<res::picture_resource>(tag));
		ds::frame_metrics fresh;
		const auto walks = fresh.memory().add("resource", [&](ds::memory_rows& rows) { res::report_memory(resources, sizes, rows); });
		fresh.watch();
		fresh.begin_frame();
		BOOST_TEST((fresh.memory().snapshot() != nullptr));
		handles.clear();
		threads.drain_main();
	}
	resources.stop_loading();
}

BOOST_AUTO_TEST_SUITE_END()
