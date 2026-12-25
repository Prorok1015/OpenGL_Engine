#include <boost/json.hpp>
#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include <snk/common/logger/engine_log.h>
#include <snk/common/mem_allocator.h>
#include <snk/desc/desc_node_id.h>
#include <snk/ecs/ecs_event.hpp>
#include <snk/ecs/ecs_system.h>
#include <snk/resource/res_json_body.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/scn_animation_clip_desc.h>
#include <snk/scene/scn_animation_collection_desc.h>
#include <snk/scene/scn_animation_job.h>
#include <snk/scene/scn_clip_timeline.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_mesh_nodes.hpp>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_timeline_desc.h>
#include <snk/scene/scn_timeline_player.h>
#include <snk/scene/scn_transform_system.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <fstream>
#include <memory>
#include <numeric>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Skeleton benchmark of EPIC-83 section 10 (#1472 PR 3b, #1474): N copies of a 64-bone model played two ways in one run,
// by the skeleton controller (channels found by name) and by a timeline player with the same clip converted as the model
// import does. Measured for both: the frame of the systems, and the first frame after the copies were made, where the
// timeline binds. The timeline must not be slower (US-83-C). Everything is loaded through the resource system (memory://).
// Disabled by default, like AppEngineNullBackendBench: run it by name, in an optimized build,
//
//   unit_tests --run_test=AnimSkeletonBench
//
// SNK_ANIM_BENCH_COPIES sets the number of copies (default 32). The report goes to the log (category "bench") and to the
// JSON file named by SNK_BENCH_JSON (default: bench_anim_skeleton.json in the working directory).

namespace {

namespace tt = boost::unit_test;
namespace json = boost::json;

constexpr int warmup_frames = 30;
constexpr int measured_frames = 300;
constexpr int spawn_rounds = 20;
constexpr float frame_dt = 1.0f / 60.0f;
constexpr int bones_per_copy = 64;
// Bones hang in chains of this length off a spine of as many, so the deepest bone is 15 below the model.
constexpr int chain_length = 8;
constexpr int keys_per_channel = 10;
constexpr float clip_ticks = 30.0f;
constexpr float ticks_per_second = 30.0f;
constexpr std::size_t default_copies = 32;

// Value of an environment variable, empty when it is not set. std::getenv is deprecated on MSVC (C4996).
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

std::size_t copies_to_make()
{
	const std::string text = env_value("SNK_ANIM_BENCH_COPIES");
	if (text.empty()) return default_copies;
	const long long copies = std::strtoll(text.c_str(), nullptr, 10);
	return copies > 0 ? static_cast<std::size_t>(copies) : default_copies;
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

std::string bone_name(int bone)
{
	return std::format("bone_{:02}", bone);
}

std::uint64_t bone_id(int bone)
{
	return static_cast<std::uint64_t>(bone) + 1;
}

// One clip moving, turning and scaling every bone, keys spread evenly over the clip.
json::object clip_json()
{
	scn::animation_clip_desc clip;
	clip.name = "Run";
	clip.duration = clip_ticks;
	clip.ticks_per_second = ticks_per_second;
	for (int bone = 0; bone < bones_per_copy; ++bone) {
		scn::animation_node channel;
		for (int key = 0; key < keys_per_channel; ++key) {
			const float time = clip_ticks * static_cast<float>(key) / static_cast<float>(keys_per_channel - 1);
			const float phase = static_cast<float>(key + bone) * 0.3f;
			channel.pos_keys.push_back({ glm::vec3{ std::sin(phase), 0.5f, std::cos(phase) }, time });
			channel.rotate_keys.push_back({ glm::angleAxis(phase, glm::normalize(glm::vec3{ 0.3f, 1.0f, 0.2f })), time });
			channel.scale_keys.push_back({ glm::vec3{ 1.0f + 0.1f * std::sin(phase) }, time });
		}
		clip.channels[bone_name(bone)] = std::move(channel);
	}
	json::object out;
	clip.serialize(out);
	out["__type"] = "animation_clip_desc";
	return out;
}

std::string clip_collection_json()
{
	json::object collection;
	collection["__type"] = "animation_collection_desc";
	collection["clips"] = json::array{ clip_json() };
	return json::serialize(collection);
}

std::string clip_timeline_json()
{
	std::string error;
	std::vector<std::string> skipped;
	const auto target_of = [](std::string_view name) -> std::optional<std::vector<std::string>> {
		for (int bone = 0; bone < bones_per_copy; ++bone) {
			if (bone_name(bone) == name) return std::vector{ desc::format_node_id(bone_id(bone)) };
		}
		return std::nullopt;
	};
	const std::vector<std::byte> file = scn::timeline_file_of_clip(clip_json(), target_of, res::max_json_bytes, error, skipped);
	BOOST_REQUIRE_MESSAGE(error.empty() && skipped.empty(), error);
	return std::string(reinterpret_cast<const char*>(file.data()), file.size());
}

enum class skeleton_path { controller, timeline };

std::vector<std::string> systems_of(skeleton_path path)
{
	if (path == skeleton_path::controller) {
		return { "scn::animation_controller_update", "scn::animation_system_node", "scn::depth_system", "scn::transform_system",
			"scn::animation_system_matrix" };
	}
	return { "scn::timeline", "scn::timeline_trs", "scn::depth_system", "scn::transform_system", "scn::animation_system_matrix" };
}

json::object json_of(const summary& values)
{
	return { { "mean", values.mean }, { "p50", values.p50 }, { "p95", values.p95 }, { "max", values.max } };
}

json::array json_of(const std::vector<std::string>& names)
{
	return json::array(names.begin(), names.end());
}

bool same_pose(const std::vector<glm::mat4>& a, const std::vector<glm::mat4>& b)
{
	constexpr float tolerance = 1e-2f;
	if (a.size() != b.size()) return false;
	for (std::size_t bone = 0; bone < a.size(); ++bone) {
		for (glm::length_t column = 0; column < 4; ++column) {
			for (glm::length_t row = 0; row < 4; ++row) {
				if (std::fabs(a[bone][column][row] - b[bone][column][row]) > tolerance) return false;
			}
		}
	}
	return true;
}

struct bench_content
{
	std::shared_ptr<scn::animation_collection_desc> collection;
	res::tag timeline;
	scn::timeline_services services;
	ecs::system_factory* systems = nullptr;
};

// Copies of the model in a world of their own, played one of the two ways.
class skeleton_world
{
public:
	skeleton_world(skeleton_path path, std::size_t copies, const bench_content& content)
		: m_path(path), m_level("bench", nullptr)
	{
		auto& world = m_level.create_context("w", 0);
		m_level.add_systems(world, systems_of(path), *content.systems);
		m_reg = &world.state();
		scn::node_index::get(*m_reg);
		scn::attach_timeline_services(*m_reg, content.services);
		for (std::size_t copy = 0; copy < copies; ++copy) {
			m_roots.push_back(model(static_cast<std::uint64_t>(copy) + 1, content));
		}
	}

	double frame_ms()
	{
		ds::frame_allocator_reset();
		const auto start = std::chrono::steady_clock::now();
		m_level.update(std::chrono::duration<float>(frame_dt));
		return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
	}

	const std::vector<glm::mat4>& last_pose() const { return m_reg->get<scn::bone_matrices_component>(m_roots.back()).matrices; }

private:
	entt::entity node(entt::entity parent, std::vector<std::uint64_t> path)
	{
		const entt::entity e = m_reg->create();
		m_reg->emplace<scn::node_id_component>(e, scn::node_id_component{ std::move(path) });
		m_reg->emplace<scn::local_transform>(e);
		m_reg->emplace<scn::world_transform>(e);
		m_reg->emplace<scn::depth_level>(e);
		if (parent != entt::null) {
			m_reg->emplace<scn::parent_component>(e, parent);
			if (auto* kids = m_reg->try_get<scn::children_component>(parent)) kids->children.push_back(e);
			else m_reg->emplace<scn::children_component>(parent, std::vector{ e });
		}
		return e;
	}

	entt::entity model(std::uint64_t id, const bench_content& content)
	{
		const entt::entity root = node(entt::null, { id });
		std::vector<entt::entity> bones(static_cast<std::size_t>(bones_per_copy), entt::entity{ entt::null });
		for (int bone = 0; bone < bones_per_copy; ++bone) {
			const bool spine = bone % chain_length == 0;
			const entt::entity parent = bone == 0 ? root : bones[static_cast<std::size_t>(spine ? bone - chain_length : bone - 1)];
			const entt::entity e = node(parent, { id, bone_id(bone) });
			bones[static_cast<std::size_t>(bone)] = e;
			m_reg->emplace<scn::bone_component>(e, scn::bone_component{ glm::mat4(1.0f), bone });
			if (m_path == skeleton_path::controller) {
				m_reg->emplace<scn::animated_node_component>(e, scn::animated_node_component{ bone_name(bone) });
			}
		}
		if (m_path == skeleton_path::controller) {
			scn::animation_collection_component clips;
			clips.clips = content.collection->clips;
			m_reg->emplace<scn::animation_collection_component>(root, std::move(clips));
			auto& controller = m_reg->emplace<scn::animation_controller_component>(root);
			controller.current_animation = "Run";
			controller.duration = clip_ticks;
			controller.ticks_per_second = ticks_per_second;
			controller.playing = true;
		} else {
			BOOST_REQUIRE(scn::play_timeline(*m_reg, root, content.timeline));
		}
		m_reg->emplace<scn::bone_matrices_component>(root).matrices.resize(bones_per_copy, glm::mat4(1.0f));
		m_reg->ctx().emplace<ecs::event<scn::hierarchy_updated>>().emit(root);
		m_reg->ctx().emplace<ecs::event<scn::transform_updated>>().emit(root);
		return root;
	}

	skeleton_path m_path;
	scn::context_set m_level;
	entt::registry* m_reg = nullptr;
	std::vector<entt::entity> m_roots;
};

struct skeleton_bench_fixture : test_util::scene_env
{
	skeleton_bench_fixture()
	{
		scn::init_transform_system(systems);
		scn::init_animation_system(systems);
		scn::init_timeline_system(systems);
		scn::register_engine_components(catalog);
		content.collection = load<scn::animation_collection_desc>(put("bench_skeleton.desc", clip_collection_json()));
		content.timeline = put("bench_skeleton.anim.desc", clip_timeline_json());
		// Held for the whole run: a timeline nobody holds would load again for each world.
		timeline = require_loaded<scn::timeline_desc>(content.timeline);
		content.services = { &catalog, rs.get(), descs.get(), nullptr };
		content.systems = &systems;
	}
	~skeleton_bench_fixture() { ds::frame_allocator_reset(); }

	scn::component_catalog catalog;
	ecs::system_factory systems;
	res::res_handle<scn::timeline_desc> timeline;
	bench_content content;
};

}

BOOST_FIXTURE_TEST_SUITE(AnimSkeletonBench, skeleton_bench_fixture)

BOOST_AUTO_TEST_CASE(SkeletonSystemsOnCopiesOfA64BoneModel, * tt::disabled())
{
	const std::size_t copies = copies_to_make();
	BOOST_REQUIRE(timeline.is_ready());

	std::vector<double> controller_ms;
	std::vector<double> timeline_ms;
	controller_ms.reserve(measured_frames);
	timeline_ms.reserve(measured_frames);
	{
		skeleton_world by_controller(skeleton_path::controller, copies, content);
		skeleton_world by_timeline(skeleton_path::timeline, copies, content);
		for (int frame = 0; frame < warmup_frames + measured_frames; ++frame) {
			// The two take turns in going first, so neither always finds the caches the other left.
			const bool controller_first = frame % 2 == 0;
			double controller = controller_first ? by_controller.frame_ms() : 0.0;
			const double timeline_frame = by_timeline.frame_ms();
			if (!controller_first) controller = by_controller.frame_ms();
			if (frame == 0) {
				// The same clip in the same pose: both did the whole work.
				BOOST_TEST(same_pose(by_controller.last_pose(), by_timeline.last_pose()));
				BOOST_TEST(std::ranges::any_of(by_timeline.last_pose(), [](const glm::mat4& m) { return m != glm::mat4(1.0f); }));
			}
			if (frame >= warmup_frames) {
				controller_ms.push_back(controller);
				timeline_ms.push_back(timeline_frame);
			}
		}
	}

	std::vector<double> controller_first_ms;
	std::vector<double> timeline_first_ms;
	for (int round = 0; round < spawn_rounds; ++round) {
		controller_first_ms.push_back(skeleton_world(skeleton_path::controller, copies, content).frame_ms());
		timeline_first_ms.push_back(skeleton_world(skeleton_path::timeline, copies, content).frame_ms());
	}

	const summary controller = summarize(controller_ms);
	const summary by_timeline = summarize(timeline_ms);
	const summary controller_first = summarize(controller_first_ms);
	const summary timeline_first = summarize(timeline_first_ms);
	egLOG_INFO("bench", "skeleton, {} copies of {} bones, {} frames after {} warm-up, {} spawns (ms)",
		copies, bones_per_copy, measured_frames, warmup_frames, spawn_rounds);
	egLOG_INFO("bench", "{:<26} {:>9} {:>9} {:>9} {:>9}", "", "mean", "p50", "p95", "max");
	const auto log_row = [](std::string_view name, const summary& row) {
		egLOG_INFO("bench", "{:<26} {:>9.4f} {:>9.4f} {:>9.4f} {:>9.4f}", name, row.mean, row.p50, row.p95, row.max);
	};
	log_row("controller, frame", controller);
	log_row("timeline, frame", by_timeline);
	log_row("controller, first frame", controller_first);
	log_row("timeline, first frame", timeline_first);

#ifdef NDEBUG
	constexpr std::string_view build_type = "optimized";
#else
	constexpr std::string_view build_type = "unoptimized";
#endif
	// `systems` and `frame_ms` are the controller's, under the names they had before the timeline was measured: the nights
	// stay comparable.
	const json::object report{
		{ "bench", "anim_skeleton" },
		{ "systems", json_of(systems_of(skeleton_path::controller)) },
		{ "build", build_type },
		{ "copies", copies },
		{ "bones_per_copy", bones_per_copy },
		{ "keys_per_channel", keys_per_channel },
		{ "warmup_frames", warmup_frames },
		{ "frames", measured_frames },
		{ "spawn_rounds", spawn_rounds },
		{ "frame_ms", json_of(controller) },
		{ "first_frame_ms", json_of(controller_first) },
		{ "timeline", json::object{
			{ "systems", json_of(systems_of(skeleton_path::timeline)) },
			{ "frame_ms", json_of(by_timeline) },
			{ "first_frame_ms", json_of(timeline_first) } } } };

	const std::string path_env = env_value("SNK_BENCH_JSON");
	const std::string path = path_env.empty() ? "bench_anim_skeleton.json" : path_env;
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	out << json::serialize(report) << '\n';
	BOOST_TEST(out.good());
	egLOG_INFO("bench", "report written to {}", path);
}

BOOST_AUTO_TEST_SUITE_END()
