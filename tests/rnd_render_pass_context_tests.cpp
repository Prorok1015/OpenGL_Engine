#include <boost/test/unit_test.hpp>
#include "rnd_null_driver.h"
#include "rnd_drawing_test_context.hpp"
#include "rnd_test_render_context.hpp"
#include "rnd_composition_pass.h"
#include "rnd_frame_upload_pass.h"
#include "rnd_opaque_pass.h"
#include "rnd_skybox_pass.h"
#include "rnd_transparent_pass.h"
#include "rnd_z_prepass.h"
#include <snk/common/mem_allocator.h>
#include <memory>
#include <memory_resource>
#include <optional>
#include <vector>

// The passes run on nothing but a render_context: a test implements it and runs them without a render_system,
// a texture, shader or geometry manager.

namespace {

using namespace rnd;

std::vector<std::unique_ptr<render_pass_interface>> scene_passes()
{
	std::vector<std::unique_ptr<render_pass_interface>> passes;
	passes.push_back(std::make_unique<frame_upload_pass>());
	passes.push_back(std::make_unique<z_prepass>(res::tag::make("shaders/z_prepass.vert"), res::tag::make("shaders/z_prepass.frag")));
	passes.push_back(std::make_unique<opaque_pass>());
	passes.push_back(std::make_unique<skybox_pass>());
	passes.push_back(std::make_unique<transparent_pass>());
	passes.push_back(std::make_unique<composition_pass>(res::tag::make("shaders/composition.vert"), res::tag::make("shaders/composition.frag")));
	return passes;
}

}

BOOST_AUTO_TEST_SUITE(RndRenderPassContextTests)

BOOST_AUTO_TEST_CASE(PassesDoNothingForAFrameWithoutPackets)
{
	driver::null::driver drv;
	test_util::test_render_context context;
	for (const auto& pass : scene_passes()) {
		BOOST_REQUIRE_NO_THROW(pass->execute(context, drv));
	}
	BOOST_TEST(drv.calls().render_pass_begins == 0u);
	BOOST_TEST(drv.calls().draws == 0u);

	std::pmr::vector<render_packet_t> none(ds::frame_allocator());
	context.use_packets(&none);
	for (const auto& pass : scene_passes()) {
		BOOST_REQUIRE_NO_THROW(pass->execute(context, drv));
	}
	BOOST_TEST(drv.calls().render_pass_begins == 0u);
}

BOOST_AUTO_TEST_CASE(APassTalksToTheContextForEverythingItNeeds)
{
	ds::frame_allocator_reset();
	driver::null::driver drv;
	test_util::test_render_context context;
	std::pmr::vector<render_packet_t> packets(ds::frame_allocator());
	render_packet_t packet;
	packet.camera.viewport = { 0, 0, 64, 64 };
	packets.push_back(std::move(packet));
	context.use_packets(&packets);

	// A camera on the backbuffer without a draw: the opaque pass still clears its rectangle in a pass of its own.
	opaque_pass pass;
	BOOST_REQUIRE_NO_THROW(pass.execute(context, drv));
	BOOST_TEST(drv.calls().render_pass_begins == 1u);
	BOOST_TEST(drv.calls().render_pass_ends == 1u);
	BOOST_TEST(drv.calls().draws == 0u);
}

// #1623: the rect sampler 0 is read at. A draw's texture brings its own rect, the whole one too; a rect alone is taken; a
// block with neither (a tint, a clip rect) and a draw without a block keep the material's.
BOOST_AUTO_TEST_CASE(TheObjectBlockHasTheRectOfSampler0_AndTheDrawsOwnValues)
{
	ds::frame_allocator_reset();
	driver::null::driver drv;
	test_util::drawing_context context(drv);
	const glm::vec4 of_material{ 0.25f, 0.f, 0.25f, 1.f };
	const glm::vec4 of_draw{ 0.5f, 0.5f, 0.5f, 0.5f };
	context.edit_material().runtime.sampler_uv_rects = { of_material };

	std::pmr::vector<render_packet_t> packets(ds::frame_allocator());
	render_packet_t packet;
	const auto add = [&](std::optional<per_draw_params> own) {
		draw_call_t draw;
		draw.material = material_instance_id{ 0 };
		if (own) {
			draw.per_draw.index = static_cast<std::uint32_t>(packet.per_draw.size());
			packet.per_draw.push_back(*own);
		}
		packet.opaque_draws.push_back(draw);
	};
	per_draw_params texture_and_rect;
	texture_and_rect.texture = texture_id{ 7 };
	texture_and_rect.uv_rect = of_draw;
	per_draw_params texture_only;
	texture_only.texture = texture_id{ 7 };
	per_draw_params rect_only;
	rect_only.uv_rect = of_draw;
	per_draw_params neither;
	neither.tint = { 1.f, 0.5f, 0.25f, 0.5f };
	neither.slice = { 0.1f, 0.2f, 0.3f, 0.4f };
	neither.slice_uv = { 0.5f, 0.6f, 0.7f, 0.8f };
	add(texture_and_rect);
	add(texture_only);
	add(rect_only);
	add(neither);
	add(std::nullopt);
	packets.push_back(std::move(packet));
	context.use_packets(&packets);
	frame_upload_pass{}.execute(context, drv);

	const std::vector<object_data>& objects = context.uploaded();
	BOOST_REQUIRE_EQUAL(objects.size(), 5u);
	BOOST_TEST((objects[0].uv_rect == of_draw));
	BOOST_TEST((objects[1].uv_rect == whole_uv_rect));
	BOOST_TEST((objects[2].uv_rect == of_draw));
	BOOST_TEST((objects[3].uv_rect == of_material));
	BOOST_TEST((objects[4].uv_rect == of_material));
	BOOST_TEST((objects[3].tint == neither.tint));
	BOOST_TEST((objects[3].slice == neither.slice));
	BOOST_TEST((objects[3].slice_uv == neither.slice_uv));
	BOOST_TEST((objects[4].tint == glm::vec4{ 1.f }));

	context.edit_material().runtime.sampler_uv_rects.clear();
	frame_upload_pass{}.execute(context, drv);
	BOOST_TEST((context.uploaded()[4].uv_rect == whole_uv_rect));
}

// #1623: the frame's vertex stream reaches the pipeline's passes only; these leave its draws out and draw the others.
BOOST_AUTO_TEST_CASE(TheOldPassesLeaveStreamDrawsOut)
{
	ds::frame_allocator_reset();
	driver::null::driver drv;
	test_util::drawing_context context(drv);
	std::pmr::vector<render_packet_t> packets(ds::frame_allocator());
	render_packet_t packet;
	packet.camera.viewport = { 0, 0, 64, 64 };
	packet.geometries.push_back(res::tag::make("geometry/mesh"));
	draw_call_t mesh;
	mesh.geometry = geometry_id{ 0 };
	mesh.indices_count = 3;
	draw_call_t streamed = mesh;
	streamed.geometry = frame_stream_geometry;
	for (auto* draws : { &packet.opaque_draws, &packet.transparent_draws }) {
		draws->push_back(streamed);
		draws->push_back(mesh);
	}
	packets.push_back(std::move(packet));
	context.use_packets(&packets);

	z_prepass prepass(res::tag::make("shaders/z_prepass.vert"), res::tag::make("shaders/z_prepass.frag"));
	opaque_pass opaque;
	transparent_pass transparent;
	for (render_pass_interface* pass : { static_cast<render_pass_interface*>(&prepass), static_cast<render_pass_interface*>(&opaque),
			static_cast<render_pass_interface*>(&transparent) }) {
		const auto before = drv.calls().draws;
		pass->execute(context, drv);
		BOOST_TEST(drv.calls().draws == before + 1u);
	}
}

BOOST_AUTO_TEST_SUITE_END()
