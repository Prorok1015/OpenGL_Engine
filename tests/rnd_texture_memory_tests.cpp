#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include <snk/command/cmd_registry.h>
#include <snk/render/rnd_render_system.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <boost/json.hpp>
#include <cstddef>
#include <cstdint>

// EPIC-65 #1606: the estimated video memory of the textures.
namespace {

using namespace rnd::driver;
namespace json = boost::json;

texture_header header_of(TEXTURE_TYPE type, std::uint32_t width, std::uint32_t height, texture_header::TYPE format, std::uint32_t mips = 1)
{
	texture_header header;
	header.type = type;
	header.data.extent.width = width;
	header.data.extent.height = height;
	header.data.format = format;
	header.data.mip_levels = mips;
	return header;
}

struct texture_memory_fixture : test_util::null_engine_fixture
{
	texture_memory_fixture()
		: null_engine_fixture(false)
		, textures(storage.require<rnd::render_system>().get_texture_manager())
	{
	}

	rnd::texture_manager& textures;
};

}

BOOST_AUTO_TEST_SUITE(RndTextureBytesTests)

BOOST_AUTO_TEST_CASE(A2dTexture_IsItsPixelsTimesTheBytesOfItsFormat)
{
	BOOST_TEST(rnd::texture_bytes(header_of(TEXTURE_TYPE::TEXTURE_2D, 4, 4, texture_header::TYPE::RGBA8)) == 64u);
	// RGB8 as the driver stores it, in four bytes.
	BOOST_TEST(rnd::texture_bytes(header_of(TEXTURE_TYPE::TEXTURE_2D, 4, 2, texture_header::TYPE::RGB8)) == 32u);
	BOOST_TEST(rnd::texture_bytes(header_of(TEXTURE_TYPE::TEXTURE_2D, 1, 1, texture_header::TYPE::RGBA12)) == 8u);
	BOOST_TEST(rnd::texture_bytes(header_of(TEXTURE_TYPE::TEXTURE_2D, 4, 4, texture_header::TYPE::RGBA16F)) == 128u);
	BOOST_TEST(rnd::texture_bytes(header_of(TEXTURE_TYPE::TEXTURE_2D, 3, 3, texture_header::TYPE::D16)) == 18u);
}

BOOST_AUTO_TEST_CASE(ACompressedTexture_IsItsWholeBlocks)
{
	BOOST_TEST(rnd::texture_bytes(header_of(TEXTURE_TYPE::TEXTURE_2D, 8, 8, texture_header::TYPE::BC7)) == 64u);
	BOOST_TEST(rnd::texture_bytes(header_of(TEXTURE_TYPE::TEXTURE_2D, 5, 1, texture_header::TYPE::BC5)) == 32u);
	// 8x8, 4x4, 2x2 and 1x1: the last three are a block each.
	BOOST_TEST(rnd::texture_bytes(header_of(TEXTURE_TYPE::TEXTURE_2D, 8, 8, texture_header::TYPE::BC7, 4)) == 112u);
}

BOOST_AUTO_TEST_CASE(Mips_AddEveryLevelDownToOnePixel)
{
	// 4x4 + 2x2 + 1x1
	BOOST_TEST(rnd::texture_bytes(header_of(TEXTURE_TYPE::TEXTURE_2D, 4, 4, texture_header::TYPE::RGBA8, 3)) == 84u);
	// 4x1 + 2x1 + 1x1: a side stops at one pixel
	BOOST_TEST(rnd::texture_bytes(header_of(TEXTURE_TYPE::TEXTURE_2D, 4, 1, texture_header::TYPE::R8, 3)) == 7u);
	// More levels than the chain has count as the full chain.
	BOOST_TEST(rnd::texture_bytes(header_of(TEXTURE_TYPE::TEXTURE_2D, 4, 4, texture_header::TYPE::RGBA8, 40)) == 84u);
	BOOST_TEST(rnd::texture_bytes(header_of(TEXTURE_TYPE::RENDERBUFFER, 4, 4, texture_header::TYPE::D32, 3)) == 64u);
}

BOOST_AUTO_TEST_CASE(DepthCountsOnlyForA3dTexture_LayersOnlyForAnArray)
{
	auto flat = header_of(TEXTURE_TYPE::TEXTURE_2D, 2, 2, texture_header::TYPE::RGBA8);
	flat.data.extent.depth = 4;
	flat.data.extent.layers = 3;
	BOOST_TEST(rnd::texture_bytes(flat) == 16u);
	auto volume = header_of(TEXTURE_TYPE::TEXTURE_3D, 2, 2, texture_header::TYPE::RGBA8, 2);
	volume.data.extent.depth = 4;
	// 2x2x4 + 1x1x2
	BOOST_TEST(rnd::texture_bytes(volume) == 72u);
	auto array = header_of(TEXTURE_TYPE::TEXTURE_2D_ARRAY, 2, 2, texture_header::TYPE::RGBA8);
	array.data.extent.layers = 3;
	BOOST_TEST(rnd::texture_bytes(array) == 48u);
}

BOOST_AUTO_TEST_CASE(ACubeMap_HasSixFaces)
{
	BOOST_TEST(rnd::texture_bytes(header_of(TEXTURE_TYPE::TEXTURE_CUBE_MAP, 2, 2, texture_header::TYPE::RGBA8)) == 96u);
	BOOST_TEST(rnd::texture_bytes(header_of(TEXTURE_TYPE::TEXTURE_CUBE_MAP, 2, 2, texture_header::TYPE::RGBA8, 2)) == 120u);
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_FIXTURE_TEST_SUITE(RndTextureMemoryTests, texture_memory_fixture)

BOOST_AUTO_TEST_CASE(TheManager_SumsItsFilledSlots_AndForgetsARemovedOne)
{
	const rnd::texture_stats before = textures.stats();
	const auto flat = header_of(TEXTURE_TYPE::TEXTURE_2D, 64, 32, texture_header::TYPE::RGBA8, 2);
	const auto cube = header_of(TEXTURE_TYPE::TEXTURE_CUBE_MAP, 16, 16, texture_header::TYPE::RGBA8);
	const res::tag flat_tag{ "memory://memory_tests/flat" };
	const res::tag cube_tag{ "memory://memory_tests/cube" };
	textures.generate(flat_tag, flat);
	textures.generate(cube_tag, cube);

	const rnd::texture_stats filled = textures.stats();
	BOOST_TEST(filled.bytes == before.bytes + rnd::texture_bytes(flat) + rnd::texture_bytes(cube));
	BOOST_TEST(filled.slots == before.slots + 2u);
	BOOST_TEST(filled.filled == before.filled + 2u);

	const auto largest = textures.largest(filled.filled);
	BOOST_REQUIRE(!largest.empty());
	for (std::size_t i = 1; i < largest.size(); ++i) {
		BOOST_TEST(largest[i - 1].bytes >= largest[i].bytes);
	}
	BOOST_TEST(textures.largest(1).size() == 1u);

	textures.remove(flat_tag);
	const rnd::texture_stats removed = textures.stats();
	BOOST_TEST(removed.bytes == before.bytes + rnd::texture_bytes(cube));
	BOOST_TEST(removed.slots == filled.slots);
	BOOST_TEST(removed.filled == filled.filled - 1u);

	// The slot filled again at another size: the sum follows the texture it has now.
	const auto smaller = header_of(TEXTURE_TYPE::TEXTURE_2D, 8, 8, texture_header::TYPE::RGBA8);
	textures.generate(flat_tag, smaller);
	BOOST_TEST(textures.stats().bytes == before.bytes + rnd::texture_bytes(cube) + rnd::texture_bytes(smaller));
}

BOOST_AUTO_TEST_CASE(TheSum_IsTheSumOfEveryFilledSlot_AfterAnyMixOfChanges)
{
	const auto check = [this] {
		const rnd::texture_stats stats = textures.stats();
		std::uint64_t sum = 0;
		const auto all = textures.largest(stats.slots);
		for (const auto& entry : all) {
			sum += entry.bytes;
		}
		BOOST_TEST(sum == stats.bytes);
		BOOST_TEST(all.size() == stats.filled);
	};
	check();
	const res::tag memory{ "memory://memory_tests/kept" };
	const res::tag file{ "res://memory_tests/dropped_by_clear_cache" };
	textures.generate(memory, header_of(TEXTURE_TYPE::TEXTURE_2D, 16, 16, texture_header::TYPE::RGBA8, 5));
	textures.generate(file, header_of(TEXTURE_TYPE::TEXTURE_CUBE_MAP, 8, 8, texture_header::TYPE::RGBA16F));
	check();
	textures.clear_cache();
	BOOST_TEST(!textures.is_ready(textures.id_of(file)));
	BOOST_TEST(textures.is_ready(textures.id_of(memory)));
	check();
	textures.remove(memory);
	check();
	textures.generate(file, header_of(TEXTURE_TYPE::TEXTURE_2D, 4, 4, texture_header::TYPE::R8));
	check();
}

BOOST_AUTO_TEST_CASE(TheCommand_AnswersTheSumAndTheLargest)
{
	const auto big = header_of(TEXTURE_TYPE::TEXTURE_2D, 1024, 1024, texture_header::TYPE::RGBA32F);
	const res::tag tag{ "memory://memory_tests/big" };
	textures.generate(tag, big);

	textures.set_texture_budget(64u << 20, 2);
	auto& commands = storage.require<cmd::command_registry>();
	const auto result = commands.invoke("render.textures", json::parse(R"({"count":1})"), cmd::origin::test());
	BOOST_REQUIRE_MESSAGE(result.ok, result.error);
	const json::object& answer = result.value.as_object();
	BOOST_TEST(answer.at("bytes").to_number<std::uint64_t>() == textures.stats().bytes);
	// #1809: it answered 0 whatever the budget was.
	BOOST_TEST(answer.at("budget_bytes").to_number<std::uint64_t>() == 64u << 20);
	const json::array& largest = answer.at("largest").as_array();
	BOOST_REQUIRE_EQUAL(largest.size(), 1u);
	BOOST_TEST(largest[0].as_object().at("tag").as_string() == tag.view());
	BOOST_TEST(largest[0].as_object().at("bytes").to_number<std::uint64_t>() == rnd::texture_bytes(big));
	BOOST_TEST(largest[0].as_object().at("width").to_number<std::uint64_t>() == 1024u);
}

BOOST_AUTO_TEST_SUITE_END()
