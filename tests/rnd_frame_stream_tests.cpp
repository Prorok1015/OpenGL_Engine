#include <boost/test/unit_test.hpp>
#include "rnd_frame_stream_buffer.h"
#include "rnd_null_driver.h"
#include "rnd_null_objects.h"
#include <snk/render/rnd_frame_stream.h>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory_resource>
#include <vector>

// The frame's vertex stream (EPIC-85 section 3.3, #1623 PR 2): what extraction appends and what reaches the GPU buffers.

namespace {

namespace null = rnd::driver::null;

rnd::stream_quad quad_at(float x)
{
	rnd::stream_quad quad;
	quad[0].position = { x, 0.0f, 0.0f };
	quad[1].position = { x + 1.0f, 0.0f, 0.0f };
	quad[2].position = { x + 1.0f, 1.0f, 0.0f };
	quad[3].position = { x, 1.0f, 0.0f };
	return quad;
}

rnd::frame_stream stream_of(std::size_t quads)
{
	rnd::frame_stream stream(std::pmr::get_default_resource());
	for (std::size_t i = 0; i < quads; ++i) {
		const rnd::stream_quad quad = quad_at(static_cast<float>(i));
		stream.append_quads({ &quad, 1 });
	}
	return stream;
}

struct stream_buffer_fixture
{
	const null::vertex_array& vertex_array() const
	{
		const auto* found = dynamic_cast<const null::vertex_array*>(buffer.vertex_array());
		BOOST_REQUIRE(found);
		return *found;
	}
	const null::buffer& vertices() const { return dynamic_cast<const null::buffer&>(*vertex_array().vertex_buffers().at(0)); }
	const null::buffer& indices() const { return dynamic_cast<const null::buffer&>(*vertex_array().index_buffer()); }

	null::driver driver;
	rnd::frame_stream_buffer buffer;
};

}

BOOST_FIXTURE_TEST_SUITE(RndFrameStreamTests, stream_buffer_fixture)

BOOST_AUTO_TEST_CASE(AppendedQuadsAreOneRangeTogether)
{
	rnd::frame_stream stream(std::pmr::get_default_resource());
	const std::vector<rnd::stream_quad> two{ quad_at(0.0f), quad_at(1.0f) };
	const rnd::stream_quad third = quad_at(2.0f);

	const rnd::stream_range first = stream.append_quads(two);
	const rnd::stream_range second = stream.append_quads({ &third, 1 });

	BOOST_TEST(first.ind_begin == 0u);
	BOOST_TEST(first.indices_count == 12u);
	BOOST_TEST(second.ind_begin == first.ind_begin + first.indices_count);
	BOOST_TEST(second.indices_count == 6u);
	const std::vector<std::uint32_t> expected{ 0, 1, 2, 2, 3, 0, 4, 5, 6, 6, 7, 4, 8, 9, 10, 10, 11, 8 };
	BOOST_TEST(stream.indices() == expected, boost::test_tools::per_element());
	BOOST_REQUIRE(stream.vertices().size() == 12u);
	BOOST_TEST(stream.vertices()[8].position.x == 2.0f);
}

BOOST_AUTO_TEST_CASE(NoQuadsAreAnEmptyRange)
{
	rnd::frame_stream stream = stream_of(1);
	const rnd::stream_range range = stream.append_quads({});
	BOOST_TEST(range.ind_begin == 6u);
	BOOST_TEST(range.indices_count == 0u);
	BOOST_TEST(stream.vertices().size() == 4u);
}

BOOST_AUTO_TEST_CASE(UploadWritesTheStreamInItsVertexLayout)
{
	const rnd::frame_stream stream = stream_of(3);
	buffer.upload(driver, &stream);

	const rnd::driver::BufferLayout& layout = vertices().get_layout();
	BOOST_TEST(layout.get_stride() == sizeof(rnd::stream_vertex));
	std::vector<std::size_t> offsets;
	for (const auto& element : layout) offsets.push_back(element.Offset);
	const std::vector<std::size_t> expected{ offsetof(rnd::stream_vertex, position), offsetof(rnd::stream_vertex, uv),
		offsetof(rnd::stream_vertex, color) };
	BOOST_TEST(offsets == expected, boost::test_tools::per_element());

	BOOST_REQUIRE(vertices().size() >= stream.vertices().size_bytes());
	BOOST_TEST(std::memcmp(vertices().bytes().data(), stream.vertices().data(), stream.vertices().size_bytes()) == 0);
	BOOST_REQUIRE(indices().size() >= stream.indices().size_bytes());
	BOOST_TEST(std::memcmp(indices().bytes().data(), stream.indices().data(), stream.indices().size_bytes()) == 0);
}

BOOST_AUTO_TEST_CASE(CapacityGrowsTwiceOverAndThenStays)
{
	const rnd::frame_stream small = stream_of(2);
	buffer.upload(driver, &small);
	const std::size_t first_vertices = vertices().size();
	const std::size_t first_indices = indices().size();
	BOOST_TEST(first_vertices == small.vertices().size_bytes() * 2);
	BOOST_TEST(first_indices == small.indices().size_bytes() * 2);

	const rnd::frame_stream within = stream_of(4);
	buffer.upload(driver, &within);
	BOOST_TEST(vertices().size() == first_vertices);
	BOOST_TEST(indices().size() == first_indices);

	const rnd::frame_stream large = stream_of(5);
	buffer.upload(driver, &large);
	BOOST_TEST(vertices().size() == large.vertices().size_bytes() * 2);
	BOOST_TEST(indices().size() == large.indices().size_bytes() * 2);

	buffer.upload(driver, &small);
	BOOST_TEST(vertices().size() == large.vertices().size_bytes() * 2);
	BOOST_TEST(driver.stats().buffers.created == 2u);
	BOOST_TEST(driver.stats().vertex_arrays.created == 1u);
}

BOOST_AUTO_TEST_CASE(AFrameWithoutAStreamHasNoVertexArray)
{
	BOOST_TEST(!buffer.vertex_array());
	buffer.upload(driver, nullptr);
	BOOST_TEST(!buffer.vertex_array());
	BOOST_TEST(driver.stats().buffers.created == 0u);

	const rnd::frame_stream stream = stream_of(1);
	buffer.upload(driver, &stream);
	BOOST_TEST(buffer.vertex_array());

	const rnd::frame_stream empty = stream_of(0);
	buffer.upload(driver, &empty);
	BOOST_TEST(!buffer.vertex_array());
	BOOST_TEST(!buffer.fits(6, 0, 0));
}

BOOST_AUTO_TEST_CASE(OnlyARangeOfThisFrameFits)
{
	const rnd::frame_stream stream = stream_of(2);
	buffer.upload(driver, &stream);
	BOOST_TEST(buffer.fits(12, 0, 0));
	BOOST_TEST(buffer.fits(6, 0, 6));
	BOOST_TEST(!buffer.fits(12, 0, 6));
	BOOST_TEST(!buffer.fits(6, 0, 13));
	BOOST_TEST(!buffer.fits(6, 1, 0));
	BOOST_TEST(!buffer.fits(0xffffffffu, 0, 6));

	const rnd::frame_stream smaller = stream_of(1);
	buffer.upload(driver, &smaller);
	BOOST_TEST(!buffer.fits(6, 0, 6));
}

BOOST_AUTO_TEST_SUITE_END()
