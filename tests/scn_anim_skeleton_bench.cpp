#include <boost/json.hpp>
#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include <snk/common/logger/engine_log.h>
#include <snk/ecs/ecs_event.hpp>
#include <snk/ecs/ecs_system.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/scn_animation_clip_desc.h>
#include <snk/scene/scn_animation_collection_desc.h>
#include <snk/scene/scn_animation_job.h>
#include <snk/scene/scn_mesh_nodes.hpp>
#include <snk/scene/scn_model.h>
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
#include <string>
#include <string_view>
#include <vector>

// Skeleton benchmark of EPIC-83 section 10 (#1472 PR 3b): the frame of TODAY's skeleton systems (controller, node
// channels found by name, the transform phase, bone matrices) over N copies of a 64-bone model, the baseline US-83-C
// must not be slower than. The model and its clip are made here and loaded through the resource system (memory://).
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

// One clip moving, turning and scaling every bone, keys spread evenly over the clip.
std::string clip_collection_json()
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
	json::object clip_json;
	clip.serialize(clip_json);
	clip_json["__type"] = "animation_clip_desc";
	json::object collection;
	collection["__type"] = "animation_collection_desc";
	collection["clips"] = json::array{ std::move(clip_json) };
	return json::serialize(collection);
}

struct skeleton_bench_fixture : test_util::scene_env
{
	skeleton_bench_fixture() : lvl("bench", nullptr)
	{
		scn::init_transform_system(sf);
		scn::init_animation_system(sf);
		auto& world = lvl.create_context("w", 0);
		lvl.add_systems(world, { "scn::animation_controller_update", "scn::animation_system_node", "scn::depth_system",
			"scn::transform_system", "scn::animation_system_matrix" }, sf);
		reg = &world.state();
		collection = load<scn::animation_collection_desc>(put("bench_skeleton.desc", clip_collection_json()));
	}

	entt::entity node(entt::entity parent)
	{
		const entt::entity e = reg->create();
		reg->emplace<scn::local_transform>(e);
		reg->emplace<scn::world_transform>(e);
		reg->emplace<scn::depth_level>(e);
		if (parent != entt::null) {
			reg->emplace<scn::parent_component>(e, parent);
			if (auto* kids = reg->try_get<scn::children_component>(parent)) kids->children.push_back(e);
			else reg->emplace<scn::children_component>(parent, std::vector{ e });
		}
		return e;
	}

	entt::entity model()
	{
		const entt::entity root = node(entt::null);
		std::vector<entt::entity> bones(static_cast<std::size_t>(bones_per_copy), entt::entity{ entt::null });
		for (int bone = 0; bone < bones_per_copy; ++bone) {
			const bool spine = bone % chain_length == 0;
			const entt::entity parent = bone == 0 ? root : bones[static_cast<std::size_t>(spine ? bone - chain_length : bone - 1)];
			bones[static_cast<std::size_t>(bone)] = node(parent);
			reg->emplace<scn::animated_node_component>(bones[static_cast<std::size_t>(bone)], scn::animated_node_component{ bone_name(bone) });
			reg->emplace<scn::bone_component>(bones[static_cast<std::size_t>(bone)], scn::bone_component{ glm::mat4(1.0f), bone });
		}
		scn::animation_collection_component clips;
		clips.clips = collection->clips;
		reg->emplace<scn::animation_collection_component>(root, std::move(clips));
		auto& controller = reg->emplace<scn::animation_controller_component>(root);
		controller.current_animation = "Run";
		controller.duration = clip_ticks;
		controller.ticks_per_second = ticks_per_second;
		controller.playing = true;
		reg->emplace<scn::bone_matrices_component>(root).matrices.resize(bones_per_copy, glm::mat4(1.0f));
		reg->ctx().emplace<ecs::event<scn::hierarchy_updated>>().emit(root);
		reg->ctx().emplace<ecs::event<scn::transform_updated>>().emit(root);
		return root;
	}

	scn::context_set lvl;
	ecs::system_factory sf;
	entt::registry* reg = nullptr;
	std::shared_ptr<scn::animation_collection_desc> collection;
};

}

BOOST_FIXTURE_TEST_SUITE(AnimSkeletonBench, skeleton_bench_fixture)

BOOST_AUTO_TEST_CASE(SkeletonSystemsOnCopiesOfA64BoneModel, * tt::disabled())
{
	const std::size_t copies = copies_to_make();
	std::vector<entt::entity> roots;
	roots.reserve(copies);
	for (std::size_t i = 0; i < copies; ++i) {
		roots.push_back(model());
	}
	BOOST_REQUIRE(reg->view<scn::bone_component>().size() == copies * bones_per_copy);

	constexpr float frame_dt = 1.0f / 60.0f;
	std::vector<double> frame_ms;
	frame_ms.reserve(measured_frames);
	for (int frame = 0; frame < warmup_frames + measured_frames; ++frame) {
		const auto start = std::chrono::steady_clock::now();
		lvl.update(std::chrono::duration<float>(frame_dt));
		const auto end = std::chrono::steady_clock::now();
		if (frame >= warmup_frames) {
			frame_ms.push_back(std::chrono::duration<double, std::milli>(end - start).count());
		}
	}
	BOOST_TEST(frame_ms.size() == static_cast<std::size_t>(measured_frames));
	// The clip played: the bones moved off the matrices they started with.
	const auto& matrices = reg->get<scn::bone_matrices_component>(roots.front()).matrices;
	BOOST_TEST(std::ranges::any_of(matrices, [](const glm::mat4& m) { return m != glm::mat4(1.0f); }));

	const summary frame = summarize(frame_ms);
	egLOG_INFO("bench", "skeleton, {} copies of {} bones, {} frames after {} warm-up (frame of the skeleton systems, ms)",
		copies, bones_per_copy, measured_frames, warmup_frames);
	egLOG_INFO("bench", "{:>9} {:>9} {:>9} {:>9}", "mean", "p50", "p95", "max");
	egLOG_INFO("bench", "{:>9.4f} {:>9.4f} {:>9.4f} {:>9.4f}", frame.mean, frame.p50, frame.p95, frame.max);

#ifdef NDEBUG
	constexpr std::string_view build_type = "optimized";
#else
	constexpr std::string_view build_type = "unoptimized";
#endif
	const json::object report{
		{ "bench", "anim_skeleton" },
		{ "systems", json::array{ "scn::animation_controller_update", "scn::animation_system_node", "scn::depth_system",
			"scn::transform_system", "scn::animation_system_matrix" } },
		{ "build", build_type },
		{ "copies", copies },
		{ "bones_per_copy", bones_per_copy },
		{ "keys_per_channel", keys_per_channel },
		{ "warmup_frames", warmup_frames },
		{ "frames", measured_frames },
		{ "frame_ms", json::object{ { "mean", frame.mean }, { "p50", frame.p50 }, { "p95", frame.p95 }, { "max", frame.max } } } };

	const std::string path_env = env_value("SNK_BENCH_JSON");
	const std::string path = path_env.empty() ? "bench_anim_skeleton.json" : path_env;
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	out << json::serialize(report) << '\n';
	BOOST_TEST(out.good());
	egLOG_INFO("bench", "report written to {}", path);
}

BOOST_AUTO_TEST_SUITE_END()
