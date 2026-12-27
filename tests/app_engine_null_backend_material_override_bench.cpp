#include <boost/json.hpp>
#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include "rnd_frame_upload_pass.h"
#include "rnd_test_render_context.hpp"
#include <snk/common/eng_profiler.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/mem_allocator.h>
#include <snk/render/rnd_bindings.h>
#include <snk/render/rnd_frame_context.h>
#include <snk/render/rnd_material_instance_cache.h>
#include <snk/render/rnd_per_draw_data.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/rnd_render_system.h>
#include <snk/scene/level/scn_world.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_material_params_override.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_timeline_player.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory_resource>
#include <numeric>
#include <set>
#include <string>
#include <string_view>
#include <vector>

// Benchmark of an object's own material parameters (#1473, EPIC-83 section 13): N objects of one material, each playing
// its own "/uniforms/emissive" track (a clip made here, started at its own time of it). Disabled by
// default, like AppEngineNullBackendBench: run it by name, in an optimized build,
//
//   unit_tests --run_test=MaterialOverrideBench
//
// SNK_MATERIAL_BENCH_OBJECTS sets N (default 256). Two cases:
//   - FrameOfObjectsWithTheirOwnEmissive: the engine frame on the null backend (levels/smoke_quads.desc with the timeline
//     system, a camera and N copies of one of its quads, res://base_material.desc). Times the extract stage (and Pass.FrameUpload when the internal profiler records it), checks
//     that the sorted draws switch material once per material and that the material cache compiles nothing while the
//     tracks play. Report: SNK_BENCH_JSON (default bench_material_override.json).
//   - ObjectBlockOf208Versus256Bytes: the upload of N objects' per-draw data at the ObjectData of before #1676 (208 bytes:
//     four vec4 of parameters) and of now (256 bytes: seven). Report: SNK_BENCH_BLOCK_JSON (default
//     bench_material_override_block.json).
//
// Why the block comparison replicates the upload instead of setting every mask to 0: a mask of 0 still packs and
// uploads the whole block, so it measures nothing of the larger block. Both sizes go through one copy of the code of
// frame_upload_pass + per_draw_data::upload (pack each draw, copy it into a staging buffer at the ring's stride, one
// update_buffer), templated on the element, over the same draws, interleaved frame by frame; the real
// frame_upload_pass (256) is timed beside them to show the copy tracks it. The ring's stride rounds the element up to
// the uniform offset alignment: at 256 (the null backend, most GPUs) and at 64 both sizes upload 256 bytes per object, so
// the difference is the packing and the copy; at 16 it is 208 against 256 bytes, timed as well.

namespace {

namespace tt = boost::unit_test;
namespace json = boost::json;

constexpr int warmup_frames = 30;
constexpr int measured_frames = 300;
constexpr std::size_t default_objects = 256;
// The second of phong_params, a vec4 as the first.
constexpr std::uint32_t emissive_bit = 1u << 1;
constexpr std::size_t small_alignment = 16;

std::string env_value(const char* name)
{
#ifdef _MSC_VER
	char* buffer = nullptr;
	std::size_t length = 0;
	if (_dupenv_s(&buffer, &length, name) != 0 || buffer == nullptr) return {};
	std::string value(buffer);
	std::free(buffer);
	return value;
#else
	const char* value = std::getenv(name);
	return value ? std::string(value) : std::string();
#endif
}

std::size_t objects_to_make()
{
	const std::string text = env_value("SNK_MATERIAL_BENCH_OBJECTS");
	if (text.empty()) return default_objects;
	const long long objects = std::strtoll(text.c_str(), nullptr, 10);
	return objects > 0 ? static_cast<std::size_t>(objects) : default_objects;
}

struct summary
{
	double mean = 0.0;
	double p50 = 0.0;
	double p95 = 0.0;
	double max = 0.0;
};

summary summarize(std::vector<double> values)
{
	summary out;
	if (values.empty()) return out;
	std::ranges::sort(values);
	const auto nearest_rank = [&values](double q) {
		const auto rank = static_cast<std::size_t>(std::ceil(q * static_cast<double>(values.size())));
		return values[std::clamp<std::size_t>(rank, 1, values.size()) - 1];
	};
	out.mean = std::accumulate(values.begin(), values.end(), 0.0) / static_cast<double>(values.size());
	out.p50 = nearest_rank(0.50);
	out.p95 = nearest_rank(0.95);
	out.max = values.back();
	return out;
}

json::object json_of(const summary& s)
{
	return json::object{ { "mean", s.mean }, { "p50", s.p50 }, { "p95", s.p95 }, { "max", s.max } };
}

void log_row(std::string_view name, const summary& s)
{
	egLOG_INFO("bench", "{:<28} {:>9.4f} {:>9.4f} {:>9.4f} {:>9.4f}", name, s.mean, s.p50, s.p95, s.max);
}

constexpr std::string_view build_type()
{
#ifdef NDEBUG
	return "optimized";
#else
	return "unoptimized";
#endif
}

void write_report(const json::object& report, const char* env, std::string_view fallback)
{
	const std::string path_env = env_value(env);
	const std::string path = path_env.empty() ? std::string{ fallback } : path_env;
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	out << json::serialize(report) << '\n';
	BOOST_TEST(out.good());
	egLOG_INFO("bench", "report written to {}", path);
}

double ms_since(std::chrono::steady_clock::time_point start)
{
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

// The ObjectData of before #1676.
struct object_data_208
{
	glm::mat4 world{ 1.0f };
	std::uint32_t bone_offset = 0;
	std::uint32_t param_mask = 0;
	std::uint32_t pad0[2]{};
	glm::vec4 params[4]{};
	glm::vec4 uv_rect = rnd::whole_uv_rect;
	glm::vec4 tint{ 1.0f };
	glm::vec4 slice{ 0.0f };
	glm::vec4 slice_uv{ 0.0f };
};
static_assert(sizeof(object_data_208) == 208);
static_assert(sizeof(rnd::object_data) == 256);

template<class Object>
Object object_of(const rnd::render_packet_t& packet, const rnd::draw_call_t& dc)
{
	Object object;
	object.world = dc.transform;
	object.bone_offset = packet.bone_base + dc.bone_offset;
	if (const rnd::object_params* params = packet.params_of(dc)) {
		object.param_mask = params->mask;
		std::copy_n(std::begin(params->values), std::size(object.params), std::begin(object.params));
	}
	return object;
}

std::size_t align_up(std::size_t value, std::size_t alignment)
{
	return (value + alignment - 1) / alignment * alignment;
}

// frame_upload_pass + per_draw_data::upload for one element type and stride, into a ring of its own.
template<class Object>
struct upload_copy
{
	upload_copy(rnd::driver::driver_interface& device, std::size_t capacity, std::size_t alignment)
		: drv(device), stride(align_up(sizeof(Object), alignment))
	{
		rnd::driver::buffer_desc desc;
		desc.size = capacity * stride;
		desc.usage = rnd::driver::buffer_usage::uniform;
		desc.update = rnd::driver::buffer_update::per_frame;
		desc.debug_name = "bench object ring";
		ring = drv.create_buffer(desc);
	}
	~upload_copy() { drv.destroy_buffer(ring); }
	upload_copy(const upload_copy&) = delete;
	upload_copy& operator=(const upload_copy&) = delete;

	void upload(const rnd::render_packet_t& packet)
	{
		std::pmr::vector<Object> objects(ds::frame_allocator());
		objects.reserve(packet.opaque_draws.size());
		for (const auto& dc : packet.opaque_draws) {
			objects.push_back(object_of<Object>(packet, dc));
		}
		std::pmr::vector<std::byte> staging(ds::frame_allocator());
		staging.reserve(objects.size() * stride);
		staging.resize(objects.size() * stride);
		for (std::size_t i = 0; i < objects.size(); ++i) {
			std::memcpy(staging.data() + i * stride, &objects[i], sizeof(Object));
		}
		drv.update_buffer(ring, 0, staging);
	}

	rnd::driver::driver_interface& drv;
	std::size_t stride = 0;
	rnd::driver::buffer_handle ring;
};

constexpr std::string_view k_pulse_clip = R"({ "__type": "timeline_desc", "__version": 1, "duration": 1.0, "wrap": "loop",
	"tracks": [ { "target": [], "component": "material", "path": "/uniforms/emissive", "type": "color",
		"times": [0.0, 0.5, 1.0], "values": [0.0, 0.0, 0.0, 1.0, 1.0, 0.5, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0], "interp": "linear" } ] })";

res::tag pulse_tag()
{
	return res::tag{ "bench", "emissive_pulse.anim.desc" };
}

void serve_pulse_clip(res::resource_system& rs)
{
	auto& ram = rs.registrate_resolver<test_util::ram_resolver>("bench");
	std::vector<std::byte> bytes(k_pulse_clip.size());
	std::memcpy(bytes.data(), k_pulse_clip.data(), k_pulse_clip.size());
	ram.files[pulse_tag()] = std::move(bytes);
}

struct frame_bench_fixture : test_util::null_engine_fixture
{
	frame_bench_fixture() : null_engine_fixture(false, serve_pulse_clip) {}

	std::pmr::vector<rnd::render_packet_t>& packets()
	{
		return storage.require<rnd::frame_context>().data.require<std::pmr::vector<rnd::render_packet_t>>();
	}
};

struct block_bench_fixture
{
	block_bench_fixture()
	{
		ds::frame_allocator_reset();
		driver.record_bindings(true);
	}
	~block_bench_fixture() { ds::frame_allocator_reset(); }

	rnd::driver::null::driver driver;
};

}

BOOST_AUTO_TEST_SUITE(MaterialOverrideBench)

BOOST_FIXTURE_TEST_CASE(FrameOfObjectsWithTheirOwnEmissive, frame_bench_fixture, * tt::disabled())
{
	const std::size_t objects = objects_to_make();
	auto& levels = storage.require<scn::context_manager>();
	BOOST_REQUIRE(levels.load_level(res::tag::make("levels/smoke_quads.desc")));
	test_util::pump(tasks);
	BOOST_REQUIRE(run_frames(3) == 3);
	scn::world_context* world = nullptr;
	levels.level_set().for_each([&world](scn::world_context& w) {
		if (!world) world = &w;
	});
	BOOST_REQUIRE(world);
	// smoke_quads lists no timeline system.
	levels.level_set().add_systems(*world, { "inp::update_input_state", "inp::update_actions", "scn::timeline", "scn::timeline_trs",
		"scn::depth_system", "scn::transform_system", "scn::update_camera_matrix_system" }, storage.require<ecs::system_factory>());
	entt::registry& reg = world->state();

	entt::entity card = entt::null;
	for (auto [ent, name] : reg.view<scn::name_component>().each()) {
		if (name.name == "quad_00_01") card = ent;
	}
	BOOST_REQUIRE(card != entt::null);
	BOOST_REQUIRE(reg.get<scn::material_desc_component>(card).mlt_desc.get());

	// The level's camera is left out: one at the origin looking down -Z sees the copies.
	for (auto [ent, cam] : reg.view<scn::camera_component>().each()) {
		reg.remove<scn::camera_component>(ent);
	}
	const entt::entity camera = reg.create();
	reg.emplace<scn::camera_component>(camera);
	reg.emplace<scn::local_transform>(camera);
	reg.emplace<scn::world_transform>(camera);

	// Copies, not references: the pools grow while the copies are made.
	const auto material = reg.get<scn::material_desc_component>(card).mlt_desc;
	const scn::mesh_component mesh = reg.get<scn::mesh_component>(card);
	const scn::geometry_component geometry = reg.get<scn::geometry_component>(card);
	for (std::size_t i = 0; i < objects; ++i) {
		const entt::entity copy = reg.create();
		glm::mat4 at{ 1.0f };
		at[3] = glm::vec4{ static_cast<float>(i % 32) - 16.0f, static_cast<float>(i / 32) - 4.0f, -20.0f, 1.0f };
		reg.emplace<scn::name_component>(copy, std::format("card {}", i));
		reg.emplace<scn::mesh_component>(copy, mesh);
		reg.emplace<scn::geometry_component>(copy, geometry);
		reg.emplace<scn::material_desc_component>(copy, scn::material_desc_component{ material, false });
		reg.emplace<scn::local_transform>(copy, scn::local_transform{ at });
		reg.emplace<scn::world_transform>(copy, scn::world_transform{ at });
		reg.emplace<scn::depth_level>(copy);
		reg.emplace<scn::renderable>(copy);
		BOOST_REQUIRE(scn::play_timeline(reg, copy, pulse_tag()));
		auto& player = reg.get<scn::timeline_player>(copy);
		// Edit writes only a preview; each object is at its own point of the clip, so its emissive is its own.
		player.preview = true;
		player.time = static_cast<double>(i) / static_cast<double>(objects);
	}

	auto& instances = storage.require<rnd::render_system>().material_instances();
	std::vector<double> extract_ms;
	std::vector<double> upload_ms;
	extract_ms.reserve(measured_frames);
	upload_ms.reserve(measured_frames);
	std::uint64_t compilations_before = 0;
	std::size_t own_draws = 0;
	std::size_t material_runs = 0;
	std::size_t materials = 0;
	bool runs_match = true;
	int frame = 0;
	std::chrono::steady_clock::time_point extract_start;
	auto& stages = storage.require<app::frame_stage_registry>();
	stages.add_stage("bench_extract_start", app::builtin_stage::extract, app::stage_side::before,
		[&](app::stage_context&) { extract_start = std::chrono::steady_clock::now(); });
	stages.add_stage("bench_extract_end", app::builtin_stage::extract, app::stage_side::after, [&](app::stage_context&) {
		const double took = ms_since(extract_start);
		if (frame < warmup_frames) {
			return;
		}
		if (frame == warmup_frames) {
			compilations_before = instances.compilations();
		}
		extract_ms.push_back(took);
		own_draws = 0;
		material_runs = 0;
		std::set<std::uint32_t> distinct;
		for (const auto& packet : packets()) {
			std::size_t runs = 0;
			for (std::size_t i = 0; i < packet.opaque_draws.size(); ++i) {
				const auto& dc = packet.opaque_draws[i];
				if (i == 0 || dc.material.index != packet.opaque_draws[i - 1].material.index) ++runs;
				distinct.insert(dc.material.index);
				if (const rnd::object_params* params = packet.params_of(dc); params && (params->mask & (emissive_bit))) {
					++own_draws;
				}
			}
			material_runs += runs;
		}
		materials = distinct.size();
		runs_match = runs_match && material_runs == materials;
	});
	stages.add_stage("bench_upload_zone", app::builtin_stage::render, app::stage_side::after, [&](app::stage_context&) {
		if (frame++ < warmup_frames) {
			return;
		}
		const ds::profiler_thread_data& td = ds::profiler_get_thread_data();
		double total_us = 0.0;
		bool seen = false;
		for (std::uint32_t i = 0; i < td.entry_count(); ++i) {
			const ds::profile_entry& e = td.entries[i];
			if (e.frame_number == td.frame_number && e.name && std::string_view{ e.name } == "Pass.FrameUpload") {
				total_us += e.duration_us;
				seen = true;
			}
		}
		if (seen) upload_ms.push_back(total_us / 1000.0);
	});
	BOOST_REQUIRE_NO_THROW(BOOST_TEST(run_frames(warmup_frames + measured_frames) == warmup_frames + measured_frames));
	stages.remove_stage("bench_upload_zone");
	stages.remove_stage("bench_extract_end");
	stages.remove_stage("bench_extract_start");

	BOOST_TEST(extract_ms.size() == static_cast<std::size_t>(measured_frames));
	// Every copy draws its own emissive, through the one material of the level (its quads too).
	BOOST_TEST(own_draws == objects);
	BOOST_TEST(materials == 1u);
	BOOST_CHECK_MESSAGE(runs_match, "the sorted draws switch material more often than once per material");
	const std::uint64_t compiled = instances.compilations() - compilations_before;
	BOOST_TEST(compiled == 0u);

	const summary extract = summarize(extract_ms);
	egLOG_INFO("bench", "material override, {} objects of one material with their own emissive track, {} frames after {} warm-up (ms)",
		objects, measured_frames, warmup_frames);
	egLOG_INFO("bench", "{:<28} {:>9} {:>9} {:>9} {:>9}", "", "mean", "p50", "p95", "max");
	log_row("extract stage", extract);
	json::value upload = nullptr;
	if (upload_ms.size() == static_cast<std::size_t>(measured_frames)) {
		const summary s = summarize(upload_ms);
		log_row("Pass.FrameUpload", s);
		upload = json_of(s);
	} else {
		egLOG_INFO("bench", "Pass.FrameUpload: not recorded (no internal profiler in this build)");
	}
	egLOG_INFO("bench", "material runs in the sorted draws: {} for {} material(s); compilations while measuring: {}",
		material_runs, materials, compiled);

	write_report(json::object{
		{ "bench", "material_override" },
		{ "backend", "null" },
		{ "build", build_type() },
		{ "objects", objects },
		{ "warmup_frames", warmup_frames },
		{ "frames", measured_frames },
		{ "own_draws", own_draws },
		{ "materials", materials },
		{ "material_runs", material_runs },
		{ "compilations_while_measuring", compiled },
		{ "extract_ms", json_of(extract) },
		{ "upload_ms", upload } }, "SNK_BENCH_JSON", "bench_material_override.json");
}

BOOST_FIXTURE_TEST_CASE(ObjectBlockOf208Versus256Bytes, block_bench_fixture, * tt::disabled())
{
	const std::size_t objects = objects_to_make();
	std::vector<rnd::draw_call_t> draws(objects);
	std::vector<rnd::object_params> params(objects);
	for (std::size_t i = 0; i < objects; ++i) {
		draws[i].transform[3] = glm::vec4{ static_cast<float>(i), 0.0f, -20.0f, 1.0f };
		draws[i].params.index = static_cast<std::uint32_t>(i);
		params[i].mask = emissive_bit;
		params[i].values[1] = glm::vec4{ static_cast<float>(i) / static_cast<float>(objects), 0.5f, 0.0f, 1.0f };
	}

	const std::size_t alignment = driver.uniform_offset_alignment();
	rnd::per_draw_data draw_data{ driver };
	test_util::test_render_context context(&draw_data);
	rnd::frame_upload_pass pass;
	upload_copy<object_data_208> small_driver(driver, objects, alignment);
	upload_copy<rnd::object_data> large_driver(driver, objects, alignment);
	upload_copy<object_data_208> small_16(driver, objects, small_alignment);
	upload_copy<rnd::object_data> large_16(driver, objects, small_alignment);

	// The copy is the production upload: same stride, same bytes for an object, or the comparison measures something else.
	BOOST_TEST(large_driver.stride == draw_data.object_stride());
	{
		std::pmr::vector<rnd::render_packet_t> packets(ds::frame_allocator());
		packets.emplace_back();
		packets.front().opaque_draws.assign(draws.begin(), draws.end());
		packets.front().params.assign(params.begin(), params.end());
		context.use_packets(&packets);
		pass.execute(context, driver);
		large_driver.upload(packets.front());
		rnd::driver::render_pass_desc backbuffer;
		backbuffer.backbuffer = true;
		backbuffer.colors.push_back({});
		driver.begin_render_pass(backbuffer);
		draw_data.bind_object(0, {}, nullptr);
		const rnd::driver::bind_group_handle group = driver.bound(rnd::driver::object_set).group;
		driver.end_render_pass();
		const auto* info = driver.group_info(group);
		BOOST_REQUIRE(info);
		const auto* real = driver.buffer_bytes(info->entries[0].buffer);
		const auto* copied = driver.buffer_bytes(large_driver.ring);
		BOOST_REQUIRE(real);
		BOOST_REQUIRE(copied);
		const std::size_t compared = std::min<std::size_t>(objects, 2) * draw_data.object_stride();
		BOOST_REQUIRE(real->size() >= compared);
		BOOST_REQUIRE(copied->size() >= compared);
		BOOST_CHECK_MESSAGE(std::memcmp(real->data(), copied->data(), compared) == 0, "the bench's copy packs other bytes than frame_upload_pass");
	}

	struct variant
	{
		std::string name;
		std::size_t element = 0;
		std::size_t stride = 0;
		std::function<void(std::pmr::vector<rnd::render_packet_t>&)> run;
		std::vector<double> ms;
	};
	std::vector<variant> variants;
	variants.push_back({ "frame_upload_pass (256)", sizeof(rnd::object_data), draw_data.object_stride(),
		[&](std::pmr::vector<rnd::render_packet_t>& packets) { context.use_packets(&packets); pass.execute(context, driver); }, {} });
	variants.push_back({ "copy 208", sizeof(object_data_208), small_driver.stride,
		[&](std::pmr::vector<rnd::render_packet_t>& packets) { small_driver.upload(packets.front()); }, {} });
	variants.push_back({ "copy 256", sizeof(rnd::object_data), large_driver.stride,
		[&](std::pmr::vector<rnd::render_packet_t>& packets) { large_driver.upload(packets.front()); }, {} });
	variants.push_back({ "copy 208, align 16", sizeof(object_data_208), small_16.stride,
		[&](std::pmr::vector<rnd::render_packet_t>& packets) { small_16.upload(packets.front()); }, {} });
	variants.push_back({ "copy 256, align 16", sizeof(rnd::object_data), large_16.stride,
		[&](std::pmr::vector<rnd::render_packet_t>& packets) { large_16.upload(packets.front()); }, {} });
	for (auto& v : variants) v.ms.reserve(measured_frames);

	for (int frame = 0; frame < warmup_frames + measured_frames; ++frame) {
		// Each variant in its own frame of the frame allocator, the draws as the extractor leaves them; the order turns
		// every frame so none is always first after a reset.
		for (std::size_t k = 0; k < variants.size(); ++k) {
			variant& v = variants[(k + static_cast<std::size_t>(frame)) % variants.size()];
			ds::frame_allocator_reset();
			std::pmr::vector<rnd::render_packet_t> packets(ds::frame_allocator());
			packets.emplace_back();
			rnd::render_packet_t& packet = packets.front();
			packet.opaque_draws.assign(draws.begin(), draws.end());
			packet.params.assign(params.begin(), params.end());
			const auto start = std::chrono::steady_clock::now();
			v.run(packets);
			const double took = ms_since(start);
			if (frame >= warmup_frames) v.ms.push_back(took);
		}
	}

	egLOG_INFO("bench", "object block, {} objects, {} frames after {} warm-up, uniform offset alignment {} (upload, ms)",
		objects, measured_frames, warmup_frames, alignment);
	egLOG_INFO("bench", "{:<28} {:>9} {:>9} {:>9} {:>9}", "", "mean", "p50", "p95", "max");
	json::array rows;
	for (const auto& v : variants) {
		BOOST_TEST(v.ms.size() == static_cast<std::size_t>(measured_frames));
		const summary s = summarize(v.ms);
		log_row(std::format("{} (stride {})", v.name, v.stride), s);
		rows.push_back(json::object{ { "name", v.name }, { "element_bytes", v.element }, { "stride_bytes", v.stride },
			{ "upload_ms", json_of(s) } });
	}
	write_report(json::object{
		{ "bench", "material_override_block" },
		{ "backend", "null" },
		{ "build", build_type() },
		{ "objects", objects },
		{ "uniform_offset_alignment", alignment },
		{ "warmup_frames", warmup_frames },
		{ "frames", measured_frames },
		{ "variants", rows } }, "SNK_BENCH_BLOCK_JSON", "bench_material_override_block.json");
}

BOOST_AUTO_TEST_SUITE_END()
