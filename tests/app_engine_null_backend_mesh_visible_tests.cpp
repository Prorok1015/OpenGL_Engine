#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include <snk/render/rnd_frame_context.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/rnd_render_system.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_world.h>
#include <snk/config/cfg_variables.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_particles.h>
#include <snk/render/rnd_frame_stream.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_camera_pipeline.h>
#include <glm/gtc/matrix_transform.hpp>
#include <functional>
#include <string>
#include <vector>

// #560: the render data extractor draws a mesh only while it has scn::renderable (scn::set_visible).

namespace {

struct mesh_ref
{
	entt::registry* reg = nullptr;
	entt::entity ent = entt::null;
};

struct mesh_visible_fixture : test_util::null_engine_fixture
{
	// The variable outlives the fixture, and an engine name keeps no config layers to clear: the value is put back.
	~mesh_visible_fixture() { allow_shadow_maps(4); }

	static void allow_shadow_maps(int count) { cfg::set_variable("render/max_shadow_maps", std::to_string(count)); }

	mesh_ref first_drawn_mesh()
	{
		mesh_ref out;
		storage.require<scn::context_manager>().level_set().for_each([&out](scn::world_context& w) {
			if (out.reg) return;
			const auto drawn = w.state().view<scn::material_desc_component, scn::mesh_component, scn::renderable>();
			for (const auto ent : drawn) {
				if (drawn.get<scn::material_desc_component>(ent).mlt_desc.get()) {
					out = { &w.state(), ent };
					return;
				}
			}
		});
		return out;
	}

	// Runs one frame and looks at what it extracted while the frame still has it: its data is gone after run_frames.
	void in_a_frame(const std::function<void()>& look)
	{
		auto& stages = storage.require<app::frame_stage_registry>();
		bool looked = false;
		stages.add_stage("mesh_visible_probe", app::builtin_stage::extract, app::stage_side::after,
			[&](app::stage_context&) { look(); looked = true; });
		BOOST_REQUIRE_EQUAL(run_frames(1), 1);
		stages.remove_stage("mesh_visible_probe");
		BOOST_REQUIRE(looked);
	}

	std::size_t drawn_in_this_frame()
	{
		std::size_t draws = 0;
		auto& packets = storage.require<rnd::frame_context>().data.require<std::pmr::vector<rnd::render_packet_t>>();
		for (const auto& packet : packets) {
			draws += packet.opaque_draws.size() + packet.transparent_draws.size() + packet.additive_draws.size();
		}
		return draws;
	}

	// The cameras of the level name no pipeline: give them one that has a shadow pass, and draw until it is built.
	void draw_shadow_maps()
	{
		const res::tag tag{ res::tag::memory, "fixture_pipelines/casters.pipeline.desc" };
		const std::string_view text = R"({"__type":"pipeline_desc","__version":1,"targets":{)"
			R"("shadow":{"format":"D32F","size":"fixed","resolution":64,"sampler":{"filter":"linear","compare":true}},)"
			R"("depth":{"format":"D32","size":"view","camera":"depth_target"}},"passes":[)"
			R"({"name":"map","__parent":"engine://passes/depth_prepass.pass.desc","filter":{"queue":"shadow"},)"
			R"("targets":{"depth":{"name":"shadow","load":"clear"}}},)"
			R"({"name":"opaque","__parent":"engine://passes/opaque_screen.pass.desc","when":{"view":{"target_is_texture":false}}},)"
			R"({"name":"texture_depth","__parent":"engine://passes/depth_prepass.pass.desc","when":{"view":{"target_is_texture":true}}},)"
			R"({"name":"texture","__parent":"engine://passes/opaque_texture.pass.desc","when":{"view":{"target_is_texture":true}}}]})";
		const auto* bytes = reinterpret_cast<const std::byte*>(text.data());
		BOOST_REQUIRE(storage.require<res::resource_system>().store(tag, { bytes, bytes + text.size() }));
		storage.require<rnd::render_system>().set_default_pipeline(tag);
		test_util::pump(tasks);
		BOOST_REQUIRE(run_frames(3) == 3);
	}

	// before[i] runs ahead of the extract stage of frame i; the draws of every frame are counted right behind it.
	std::vector<std::size_t> draws_per_frame(std::vector<std::function<void()>> before)
	{
		std::vector<std::size_t> draws;
		auto& stages = storage.require<app::frame_stage_registry>();
		int frame = 0;
		stages.add_stage("mesh_visible_before", app::builtin_stage::extract, app::stage_side::before,
			[&](app::stage_context&) {
				if (frame < static_cast<int>(before.size()) && before[frame]) before[frame]();
				++frame;
			});
		stages.add_stage("mesh_visible_after", app::builtin_stage::extract, app::stage_side::after,
			[&](app::stage_context&) { draws.push_back(drawn_in_this_frame()); });
		BOOST_REQUIRE_NO_THROW(BOOST_TEST(run_frames(static_cast<int>(before.size())) == static_cast<int>(before.size())));
		stages.remove_stage("mesh_visible_before");
		stages.remove_stage("mesh_visible_after");
		return draws;
	}

	void load_quads_level()
	{
		auto& levels = storage.require<scn::context_manager>();
		BOOST_REQUIRE(levels.load_level(res::tag::make("levels/smoke_quads.desc")));
		test_util::pump(tasks);
		BOOST_REQUIRE(run_frames(3) == 3);
	}
};

}

BOOST_FIXTURE_TEST_SUITE(AppEngineNullBackendMeshVisible, mesh_visible_fixture)

BOOST_AUTO_TEST_CASE(AMeshWithoutTheRenderableMark_IsNotInTheRenderData_AndComesBackWithIt)
{
	load_quads_level();
	const mesh_ref mesh = first_drawn_mesh();
	BOOST_REQUIRE(mesh.reg);

	const std::vector<std::size_t> draws = draws_per_frame({
		nullptr,
		[&] { scn::set_visible(*mesh.reg, mesh.ent, false); },
		[&] { scn::set_visible(*mesh.reg, mesh.ent, true); },
	});
	BOOST_REQUIRE(draws.size() == 3u);
	BOOST_TEST(draws[0] > 0u);
	BOOST_TEST(draws[1] < draws[0]);
	BOOST_TEST(draws[2] == draws[0]);
}

// #2047: what the camera cannot see is not drawn.
BOOST_AUTO_TEST_CASE(AMeshOutOfTheCamerasView_IsNotInTheRenderData)
{
	load_quads_level();
	const mesh_ref mesh = first_drawn_mesh();
	BOOST_REQUIRE(mesh.reg);
	const glm::mat4 home = mesh.reg->get<scn::world_transform>(mesh.ent).world;
	const auto put = [&](float x) {
		auto& world = mesh.reg->get<scn::world_transform>(mesh.ent).world;
		world = home;
		world[3][0] += x;
	};

	const std::vector<std::size_t> draws = draws_per_frame({ nullptr, [&] { put(1.0e6f); }, [&] { put(0.f); } });
	BOOST_REQUIRE(draws.size() == 3u);
	BOOST_TEST(draws[1] < draws[0]);
	BOOST_TEST(draws[2] == draws[0]);
}

// #2040: an emitter with live particles is one transparent draw, and none once the node is hidden.
BOOST_AUTO_TEST_CASE(AnEmitterWithLiveParticles_IsOneDraw)
{
	load_quads_level();
	const mesh_ref mesh = first_drawn_mesh();
	BOOST_REQUIRE(mesh.reg);
	const std::size_t all = draws_per_frame({ nullptr, nullptr, nullptr }).back();

	const entt::entity node = mesh.reg->create();
	mesh.reg->emplace<scn::world_transform>(node);
	auto& emitter = mesh.reg->emplace<scn::particle_emitter>(node);
	emitter.burst = 5;
	emitter.rate = 0.f;
	emitter.lifetime = { 100.f, 100.f };
	test_util::pump(tasks);
	BOOST_TEST(draws_per_frame({ nullptr, nullptr, nullptr }).back() == all + 1);

	scn::set_visible(*mesh.reg, node, false);
	BOOST_TEST(draws_per_frame({ nullptr, nullptr, nullptr }).back() == all);
}

// #2040: an additive emitter has its draw in the list of its own, and one whose particles the camera cannot see has none.
BOOST_AUTO_TEST_CASE(AnAdditiveEmitter_HasItsOwnQueue_AndIsLeftOutOfView)
{
	load_quads_level();
	const mesh_ref mesh = first_drawn_mesh();
	BOOST_REQUIRE(mesh.reg);
	const entt::entity node = mesh.reg->create();
	mesh.reg->emplace<scn::world_transform>(node).world[3] = mesh.reg->get<scn::world_transform>(mesh.ent).world[3];
	auto& emitter = mesh.reg->emplace<scn::particle_emitter>(node);
	emitter.burst = 5;
	emitter.rate = 0.f;
	emitter.speed = { 0.f, 0.f };
	emitter.lifetime = { 100.f, 100.f };
	emitter.follow_node = true;
	emitter.blend = scn::particles::blend_mode::additive;
	test_util::pump(tasks);
	const auto additive = [&] {
		std::size_t draws = 0;
		for (const auto& packet : storage.require<rnd::frame_context>().data.require<std::pmr::vector<rnd::render_packet_t>>()) {
			draws += packet.additive_draws.size();
		}
		return draws;
	};
	BOOST_REQUIRE(run_frames(2) == 2);
	in_a_frame([&] { BOOST_TEST(additive() == 1u); });

	mesh.reg->get<scn::world_transform>(node).world[3][0] += 1.0e6f;
	BOOST_REQUIRE(run_frames(2) == 2);
	in_a_frame([&] { BOOST_TEST(additive() == 0u); });
}

// #2123: what is brighter than white does not fit the vertex colour: the draw carries it.
BOOST_AUTO_TEST_CASE(AGlowingEmitter_CarriesItsGlowWithItsDraw)
{
	load_quads_level();
	const mesh_ref mesh = first_drawn_mesh();
	BOOST_REQUIRE(mesh.reg);
	const entt::entity node = mesh.reg->create();
	mesh.reg->emplace<scn::world_transform>(node).world[3] = mesh.reg->get<scn::world_transform>(mesh.ent).world[3];
	scn::particle_emitter_desc desc;
	desc.burst = 5;
	desc.rate = 0.f;
	desc.speed = { 0.f, 0.f };
	desc.lifetime = { 100.f, 100.f };
	desc.blend = scn::particles::blend_mode::additive;
	desc.glow = 4.f;
	scn::assemble_particle_emitter(*mesh.reg, node, desc, "spark");
	test_util::pump(tasks);
	BOOST_REQUIRE(run_frames(2) == 2);

	in_a_frame([&] {
		std::vector<glm::vec4> tints;
		for (const auto& packet : storage.require<rnd::frame_context>().data.require<std::pmr::vector<rnd::render_packet_t>>()) {
			for (const rnd::draw_call_t& draw : packet.additive_draws) {
				const rnd::per_draw_params* own = packet.per_draw_of(draw);
				tints.push_back(own ? own->tint : glm::vec4{ 1.f });
			}
		}
		BOOST_REQUIRE(tints.size() == 1u);
		BOOST_TEST((tints.front() == glm::vec4{ 4.f, 4.f, 4.f, 1.f }));
	});
}

// #2040: a camera under a scaled node draws a particle as large as its size says.
BOOST_AUTO_TEST_CASE(AScaledCameraNode_DoesNotChangeTheSizeOfAParticle)
{
	load_quads_level();
	const mesh_ref mesh = first_drawn_mesh();
	BOOST_REQUIRE(mesh.reg);
	const entt::entity node = mesh.reg->create();
	mesh.reg->emplace<scn::world_transform>(node).world[3] = mesh.reg->get<scn::world_transform>(mesh.ent).world[3];
	auto& emitter = mesh.reg->emplace<scn::particle_emitter>(node);
	emitter.burst = 1;
	emitter.rate = 0.f;
	emitter.speed = { 0.f, 0.f };
	emitter.lifetime = { 100.f, 100.f };
	emitter.size = { 0.5f, 0.5f };
	test_util::pump(tasks);
	for (const auto camera : mesh.reg->view<scn::camera_component, scn::world_transform>()) {
		auto& world = mesh.reg->get<scn::world_transform>(camera).world;
		for (int axis = 0; axis < 3; ++axis) world[axis] *= 3.f;
	}
	BOOST_REQUIRE(run_frames(2) == 2);

	in_a_frame([&] {
		const auto vertices = storage.require<rnd::frame_context>().data.require<rnd::frame_stream>().vertices();
		BOOST_REQUIRE(vertices.size() >= 4u);
		BOOST_TEST(glm::distance(vertices[0].position, vertices[1].position) == 0.5f, boost::test_tools::tolerance(1.0e-3f));
	});
}

// #1788: a pass that culls turns the side of every draw of a mirrored camera, so the corners of a particle go the other way too.
BOOST_AUTO_TEST_CASE(AMirroredCamera_TurnsTheCornersOfItsParticles)
{
	load_quads_level();
	const mesh_ref mesh = first_drawn_mesh();
	BOOST_REQUIRE(mesh.reg);
	const entt::entity node = mesh.reg->create();
	mesh.reg->emplace<scn::world_transform>(node).world[3] = mesh.reg->get<scn::world_transform>(mesh.ent).world[3];
	auto& emitter = mesh.reg->emplace<scn::particle_emitter>(node);
	emitter.burst = 1;
	emitter.rate = 0.f;
	emitter.speed = { 0.f, 0.f };
	emitter.lifetime = { 100.f, 100.f };
	test_util::pump(tasks);
	for (const float side : { 1.f, -1.f }) {
		for (const auto camera : mesh.reg->view<scn::camera_component, scn::world_transform>()) {
			auto& world = mesh.reg->get<scn::world_transform>(camera).world;
			world[0] = glm::vec4{ glm::cross(glm::vec3{ world[1] }, glm::vec3{ world[2] }) * side, 0.f };
		}
		BOOST_REQUIRE(run_frames(2) == 2);
		in_a_frame([&] {
			auto& data = storage.require<rnd::frame_context>().data;
			const auto vertices = data.require<rnd::frame_stream>().vertices();
			BOOST_REQUIRE(vertices.size() >= 4u);
			const glm::mat4& view = data.require<std::pmr::vector<rnd::render_packet_t>>().front().camera.view_matrix;
			const auto seen = [&](std::size_t corner) { return glm::vec3{ view * glm::vec4{ vertices[corner].position, 1.f } }; };
			const float turn = glm::cross(seen(1) - seen(0), seen(2) - seen(0)).z;
			BOOST_TEST(turn * side > 0.f, "side " << side << ": " << turn);
		});
	}
}

// #2047: a skeleton moves vertices out of the box of the bind pose, and a shader that does not say "culling" may move them
// too: neither is left out of view.
BOOST_AUTO_TEST_CASE(WhatMayLeaveItsBox_IsDrawnOutOfView)
{
	load_quads_level();
	const mesh_ref mesh = first_drawn_mesh();
	BOOST_REQUIRE(mesh.reg);
	const auto drawn = [&] { return draws_per_frame({ nullptr, nullptr, nullptr }).back(); };
	const std::size_t all = drawn();
	mesh.reg->get<scn::world_transform>(mesh.ent).world[3][0] += 1.0e6f;
	BOOST_REQUIRE(drawn() == all - 1);

	const entt::entity skeleton = mesh.reg->create();
	mesh.reg->emplace<scn::bone_matrices_component>(skeleton).matrices.assign(1, glm::mat4{ 1.f });
	mesh.reg->emplace<scn::skinning_component>(mesh.ent).skeleton_entity = skeleton;
	BOOST_TEST_CONTEXT("skinned") { BOOST_TEST(drawn() == all); }
	mesh.reg->remove<scn::skinning_component>(mesh.ent);
	BOOST_REQUIRE(drawn() == all - 1);

	auto& resources = storage.require<res::resource_system>();
	const res::tag moving{ res::tag::memory, "mesh_visible/moving.shader.desc" };
	const std::string_view text = R"({"__type":"shader_desc","__version":1,)"
		R"("vertex":"res://shaders/scene.vert","fragment":"res://shaders/scene.frag"})";
	const auto* bytes = reinterpret_cast<const std::byte*>(text.data());
	BOOST_REQUIRE(resources.store(moving, { bytes, bytes + text.size() }));
	scn::material_desc material;
	material.queue = scn::pass_queue::OPAQUE;
	material.shader = resources.require<rnd::shader_desc>(moving);
	const res::tag own{ res::tag::memory, "mesh_visible/moving.mat.desc" };
	resources.pin_resource(own, std::move(material));
	mesh.reg->replace<scn::material_desc_component>(mesh.ent, scn::material_desc_component{ resources.require<scn::material_desc>(own), true });
	test_util::pump(tasks);
	BOOST_TEST_CONTEXT("a shader without culling") { BOOST_TEST(drawn() == all); }
}

// #2038: what casts is drawn into the shadow list, and nothing is while no light casts.
BOOST_AUTO_TEST_CASE(ACastingLight_ListsTheCasters_AndAnyOtherListsNone)
{
	load_quads_level();
	draw_shadow_maps();
	const mesh_ref mesh = first_drawn_mesh();
	BOOST_REQUIRE(mesh.reg);
	std::vector<std::size_t> casters;
	auto& stages = storage.require<app::frame_stage_registry>();
	stages.add_stage("shadow_casters", app::builtin_stage::extract, app::stage_side::after, [&](app::stage_context&) {
		std::size_t count = 0;
		for (const auto& packet : storage.require<rnd::frame_context>().data.require<std::pmr::vector<rnd::render_packet_t>>()) {
			count += packet.shadow_draws.size();
		}
		casters.push_back(count);
	});
	BOOST_REQUIRE(run_frames(1) == 1);
	const auto lit = mesh.reg->create();
	auto& light = mesh.reg->emplace<scn::directional_light>(lit);
	light.direction = { 0.f, -1.f, -1.f, 0.f };
	light.cast_shadows = true;
	BOOST_REQUIRE(run_frames(1) == 1);
	stages.remove_stage("shadow_casters");
	BOOST_REQUIRE(casters.size() == 2u);
	BOOST_TEST(casters[0] == 0u);
	BOOST_TEST(casters[1] > 0u);
}

// #1878: a light shines as its node is turned, and its shadows fall the same way.
BOOST_AUTO_TEST_CASE(ATurnedLightNode_CastsAlongTheTurnedDirection)
{
	load_quads_level();
	draw_shadow_maps();
	const mesh_ref mesh = first_drawn_mesh();
	BOOST_REQUIRE(mesh.reg);
	const auto lit = mesh.reg->create();
	mesh.reg->emplace<scn::world_transform>(lit).world = glm::rotate(glm::mat4{ 1.f }, glm::radians(90.f), glm::vec3{ 0.f, 1.f, 0.f });
	auto& light = mesh.reg->emplace<scn::directional_light>(lit);
	light.direction = { 0.f, -1.f, -1.f, 0.f };
	light.cast_shadows = true;
	std::vector<glm::vec3> cast_along;
	auto& stages = storage.require<app::frame_stage_registry>();
	stages.add_stage("shadow_maps", app::builtin_stage::extract, app::stage_side::after, [&](app::stage_context&) {
		for (const auto& packet : storage.require<rnd::frame_context>().data.require<std::pmr::vector<rnd::render_packet_t>>()) {
			if (!packet.shadow) continue;
			const glm::mat4& view = packet.shadow->view;
			cast_along.push_back(-glm::vec3{ view[0][2], view[1][2], view[2][2] });
		}
	});
	BOOST_REQUIRE(run_frames(1) == 1);
	stages.remove_stage("shadow_maps");
	BOOST_REQUIRE(!cast_along.empty());
	const glm::vec3 turned = glm::normalize(glm::vec3{ -1.f, -1.f, 0.f });
	for (const glm::vec3& along : cast_along) BOOST_TEST(glm::dot(along, turned) > 0.999f);
}

BOOST_AUTO_TEST_CASE(PastTheLimitOfMaps_ACameraDrawsWithoutShadows)
{
	load_quads_level();
	draw_shadow_maps();
	const mesh_ref mesh = first_drawn_mesh();
	BOOST_REQUIRE(mesh.reg);
	const auto lit = mesh.reg->create();
	auto& light = mesh.reg->emplace<scn::directional_light>(lit);
	light.direction = { 0.f, -1.f, -1.f, 0.f };
	light.cast_shadows = true;
	std::size_t with_shadow = 0;
	auto& stages = storage.require<app::frame_stage_registry>();
	stages.add_stage("shadow_maps", app::builtin_stage::extract, app::stage_side::after, [&](app::stage_context&) {
		with_shadow = 0;
		for (const auto& packet : storage.require<rnd::frame_context>().data.require<std::pmr::vector<rnd::render_packet_t>>()) {
			with_shadow += packet.shadow ? 1 : 0;
		}
	});
	BOOST_REQUIRE(run_frames(1) == 1);
	BOOST_REQUIRE(with_shadow > 0u);
	allow_shadow_maps(0);
	BOOST_REQUIRE(run_frames(1) == 1);
	stages.remove_stage("shadow_maps");
	allow_shadow_maps(4);
	BOOST_TEST(with_shadow == 0u);
}

// A camera on request past the limit keeps its picture until there is a map for it, and then draws once more.
BOOST_AUTO_TEST_CASE(ACameraOnRequestPastTheLimit_WaitsForAMap_WithoutDrawingEveryFrame)
{
	load_quads_level();
	draw_shadow_maps();
	const mesh_ref mesh = first_drawn_mesh();
	BOOST_REQUIRE(mesh.reg);
	const auto lit = mesh.reg->create();
	auto& light = mesh.reg->emplace<scn::directional_light>(lit);
	light.direction = { 0.f, -1.f, -1.f, 0.f };
	light.cast_shadows = true;
	// Only a camera that draws into a texture waits for a request: that of a window is drawn every frame.
	for (const entt::entity camera : mesh.reg->view<scn::camera_component>()) {
		auto& component = mesh.reg->get<scn::camera_component>(camera);
		component.m_viewport = scn::viewport{ glm::ivec4{ 0, 0, 64, 64 } };
		component.color_targets.clear();
		component.color_targets.push_back(res::tag{ res::tag::memory, "casters/colour" });
		component.depth_target = res::tag{ res::tag::memory, "casters/depth" };
		mesh.reg->get_or_emplace<scn::camera_pipeline>(camera).refresh = scn::camera_refresh::on_request;
	}
	allow_shadow_maps(0);
	BOOST_REQUIRE(run_frames(12) == 12);

	std::size_t drawn = 0;
	std::size_t with_shadow = 0;
	auto& stages = storage.require<app::frame_stage_registry>();
	stages.add_stage("shadow_maps", app::builtin_stage::extract, app::stage_side::after, [&](app::stage_context&) {
		for (const auto& packet : storage.require<rnd::frame_context>().data.require<std::pmr::vector<rnd::render_packet_t>>()) {
			++drawn;
			with_shadow += packet.shadow ? 1 : 0;
		}
	});
	BOOST_REQUIRE(run_frames(3) == 3);
	BOOST_TEST(drawn == 0u);
	allow_shadow_maps(4);
	BOOST_REQUIRE(run_frames(3) == 3);
	stages.remove_stage("shadow_maps");
	BOOST_TEST(with_shadow > 0u);
}

BOOST_AUTO_TEST_SUITE_END()
