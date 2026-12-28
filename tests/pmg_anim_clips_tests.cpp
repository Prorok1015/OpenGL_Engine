#include <boost/test/unit_test.hpp>
#include "test_endless_prefabs.hpp"
#include "test_fixture_project.hpp"
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include <snk/project/prj_manifest.h>
#include <snk/project_migration/pmg_anim_compose.h>
#include <snk/project_migration/pmg_apply.h>
#include <snk/project_migration/pmg_asset_steps.h>
#include <snk/project_migration/pmg_project_steps.h>
#include <snk/common/logger/engine_log.h>
#include <snk/desc/desc_node_id.h>
#include <snk/desc/desc_schema.h>
#include <snk/render/rnd_render_service_init.h>
#include <snk/model_codec/res_reference.h>
#include <snk/resource/res_json_body.h>
#include <snk/resource/res_asset_meta.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include <snk/scene/scn_clip_timeline.h>
#include <snk/scene/scn_timeline_desc.h>
#include <snk/scene/scn_timeline_player.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_transform_system.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/level/scn_world_desc.h>
#include <snk/ecs/ecs_system.h>
#include <boost/json.hpp>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define SNK_PMG_TESTS_SANITIZED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define SNK_PMG_TESTS_SANITIZED 1
#endif
#endif

namespace json = boost::json;
namespace fs = std::filesystem;
namespace pmg = prj::migration;

// The project step engine.anim_clips (EPIC-83 US-83-C, #1474) on copies of the fixture of old versions (#750): the clips
// inside a prefab become .anim.desc files beside it, those the model import wrote are taken, and nothing is lost.
namespace {

constexpr std::string_view k_prefab = "res/models/robot.prefab.desc";
constexpr std::string_view k_run = "res/models/robot.Run.anim.desc";
constexpr std::string_view k_second = "res/models/robot.Run_2.anim.desc";

std::string read_text(const fs::path& path)
{
	std::ifstream in(path, std::ios::binary);
	return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void write_text(const fs::path& path, std::string_view text)
{
	fs::create_directories(path.parent_path());
	std::ofstream(path, std::ios::binary) << text;
}

std::string clip_json(std::string_view name, std::string_view node = "Hand")
{
	return std::format(R"({{"__type":"animation_clip_desc","__version":1,"name":"{}","duration":30.0,"ticks_per_second":30.0,"channels":{{
		"{}":{{"position":[{{"value":[0,0,0],"time":0.0}},{{"value":[4,0,0],"time":30.0}}],"rotation":[],"scale":[]}}}}}})", name, node);
}

// Arm is the parent of Hand; a node without animated_node_desc has the name of the hand too and comes first.
std::string prefab_json(std::string_view clips)
{
	return std::format(R"({{"__type":"prefab_desc","__version":5,"components":{{"animation_collection_desc":{{"__type":"animation_collection_desc",
		"__version":1,"clips":[{}]}}}},"children":[
		{{"__id":"00000000000000a0","name":"Hand"}},
		{{"__id":"00000000000000a1","name":"Arm","components":{{"animated_node_desc":{{"__type":"animated_node_desc","__version":1}}}},"children":[
			{{"__id":"00000000000000a2","name":"Hand","components":{{"animated_node_desc":{{"__type":"animated_node_desc","__version":1}}}}}}]}}]}})", clips);
}

// The prefab above with an animation controller beside its clips.
std::string controlled_prefab_json(std::string_view clips, std::string_view controller)
{
	json::value prefab = json::parse(prefab_json(clips));
	json::object fields = json::parse(controller).as_object();
	fields["__type"] = "animation_controller_desc";
	prefab.at("components").as_object()["animation_controller_desc"] = std::move(fields);
	return json::serialize(prefab);
}

// A world with an instance of `prefab` per records.
std::string world_of(std::string_view prefab, const std::vector<std::string>& records)
{
	std::string children;
	for (std::size_t i = 0; i < records.size(); ++i) {
		children += std::format(R"({}{{"__id":"00000000000000c{}","name":"robot{}","components":{{"prefab":{{"__type":"prefab_desc","__version":5,"__parent":"{}"}}}},
			"overrides":[{}]}})", i == 0 ? "" : ",", i, i, prefab, records[i]);
	}
	return std::format(R"({{"__type":"world_desc","__version":6,"name":"w","systems":[],"children":[{}]}})", children);
}

std::string starts_with_clip(std::string_view clip, std::string_view target = "")
{
	return std::format(R"({{"target":[{}],"component":"animation_controller_desc","path":"/default_animation","value":"{}","version":1}})", target, clip);
}

// As the Inspector writes a change: one record at the component with the changed fields alone.
std::string changes_controller(std::string_view fields, std::string_view component = "animation_controller_desc")
{
	return std::format(R"({{"target":[],"component":"{}","path":"","value":{},"version":1}})", component, fields);
}

// A world with an instance of the prefab above that changes its controller.
std::string instance_json(std::string_view record)
{
	return std::format(R"({{"__type":"world_desc","__version":6,"name":"w","systems":[],"children":[{{"__id":"00000000000000b1","name":"robot",
		"components":{{"robot":{{"__type":"prefab_desc","__version":5}}}},"overrides":[{}]}}]}})", record);
}

bool any_note(const pmg::migration_report& report, std::string_view part)
{
	// A file the step has nothing to change in is listed among those left as they are.
	return std::ranges::any_of(report.project_notes, [part](const std::string& note) { return note.find(part) != std::string::npos; })
		|| std::ranges::any_of(report.skipped, [part](const pmg::skipped_file& file) { return (file.path + ": " + file.reason).find(part) != std::string::npos; });
}

struct clips_fixture : test_util::scene_env
{
	clips_fixture()
	{
		fs::remove(copy.res() / "newer.desc");
		fs::remove(copy.res() / "broken.desc");
		rs->unregistrate_resolver(res::tag::default_protocol());
		rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ copy.res() });
		engine::render::register_render_descs(*descs);
		descs->register_schema(desc::parse_type_schema(json::parse(R"({"name": "migration_fixture_module_desc", "kind": "component",
			"fields": [{ "name": "hp", "kind": "i32", "default": 0 }]})").as_object()));
		pmg::register_project_steps(registry);
	}

	~clips_fixture() { engine::render::unregister_render_descs(*descs); }

	pmg::migration_plan plan()
	{
		pmg::plan_options options;
		options.project_steps = &registry;
		options.scan.read_only_layers = read_only;
		return pmg::plan_migration(copy.root(), pmg::scan_project(copy.root(), *descs, options.scan), *descs, options);
	}

	static bool planned(const pmg::migration_plan& plan)
	{
		return std::ranges::find(plan.project_steps, "engine.anim_clips", &pmg::planned_project_step::id) != plan.project_steps.end();
	}

	pmg::apply_context context()
	{
		pmg::apply_context context{ copy.root(), *descs, *rs, {}, {}, {}, {}, &registry, {}, {} };
		context.make_id = [] { return std::string{ "test-migration" }; };
		return context;
	}

	pmg::migration_report migrate()
	{
		const pmg::migration_plan planned_now = plan();
		BOOST_REQUIRE(planned(planned_now));
		pmg::apply_outcome outcome = pmg::apply_migration(planned_now, context());
		BOOST_REQUIRE_MESSAGE(outcome.refused.empty(), outcome.refused);
		BOOST_REQUIRE_MESSAGE(outcome.report.error.empty(), outcome.report.error);
		// The one who applies a migration tells the resources about the files, as the editor does.
		for (const pmg::applied_file& file : outcome.report.files) {
			if (file.path.starts_with("res/")) rs->evict_cached(res::tag{ "res://" + file.path.substr(4) });
		}
		return outcome.report;
	}

	fs::path at(std::string_view path) const { return copy.root() / std::string(path); }

	json::value record_at(std::string_view world, std::size_t instance, std::size_t index) const
	{
		return json::parse(read_text(at(world))).at("children").at(instance).at("overrides").at(index);
	}

	json::value record_of(std::string_view world, std::size_t instance) const { return record_at(world, instance, 0); }

	void starts_with(const json::value& record, const json::value& timeline) const
	{
		BOOST_TEST(record.at("component").as_string() == "timeline_player_desc");
		BOOST_TEST(record.at("path").as_string() == "/clip");
		BOOST_TEST((record.at("value") == timeline));
	}

	json::array clips_of(std::string_view path = k_prefab) const
	{
		return json::parse(read_text(at(path))).at("components").at("animation_collection_desc").at("clips").as_array();
	}

	// Clip `index` refers to the file at `path` ("res/..."), by the ID of its .resource and its path.
	void refers_to(std::size_t index, std::string_view name, std::string_view path)
	{
		const json::array clips = clips_of();
		BOOST_REQUIRE(clips.size() > index);
		BOOST_TEST(clips[index].at("name").as_string() == name);
		BOOST_TEST(!clips[index].as_object().contains("inline"));
		const auto reference = res::reference_from_json(clips[index].at("timeline"));
		BOOST_REQUIRE(reference);
		BOOST_TEST(reference->path.string() == "res://" + std::string(path.substr(4)));
		const res::asset_meta_result meta = res::read_asset_meta(read_text(at(std::string(path) + ".resource")));
		BOOST_REQUIRE(meta);
		BOOST_TEST((reference->guid == meta.meta->guid));
	}

	// The file the import would write for a clip of the prefab above.
	static std::string imported_file(std::string_view clip)
	{
		std::string error;
		std::vector<std::string> skipped;
		const auto bytes = scn::timeline_file_of_clip(json::parse(clip).as_object(), [](std::string_view) {
			return std::optional{ std::vector<std::string>{ "00000000000000a1", "00000000000000a2" } };
		}, 1u << 20, error, skipped);
		return { reinterpret_cast<const char*>(bytes.data()), bytes.size() };
	}

	void record_import(std::string_view made)
	{
		res::asset_meta meta;
		meta.guid = res::generate_asset_id();
		meta.importer = "model";
		meta.settings = json::object{ { "version", 1 }, { "made", json::object{ { made, std::string(64, 'a') } } } };
		write_text(at(std::string(k_prefab) + ".resource"), res::write_asset_meta(meta));
	}

	// Runs the loads the players asked for to their end, failed ones too: a disk mount reads on its io thread, which pump()
	// does not wait for. False: nothing was loading.
	bool finish_loads()
	{
		if (rs->pending_loads() == 0) return false;
		const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		for (pump(); rs->pending_loads() > 0; pump()) {
			BOOST_REQUIRE_MESSAGE(std::chrono::steady_clock::now() < limit, rs->pending_loads() << " file(s) of the world still load after 30 s");
			std::this_thread::yield();
		}
		return true;
	}

	// A world of the project as a game plays it, 0.2 s after every clip it plays was there.
	struct played_world
	{
		played_world(clips_fixture& project, std::string_view path)
		{
			scn::register_engine_components(catalog);
			scn::init_timeline_system(systems);
			scn::init_transform_system(systems);
			json::object world = json::parse(read_text(project.at(path))).as_object();
			world["systems"] = json::array{ "scn::timeline", "scn::timeline_trs", "scn::depth_system", "scn::transform_system" };
			json::array worlds;
			worlds.push_back(std::move(world));
			const json::object text{ { "__type", "level_desc" }, { "__version", 2 }, { "name", "lv" }, { "worlds", std::move(worlds) } };
			level = project.load<scn::level_desc>(project.put(path, json::serialize(text)));
			BOOST_REQUIRE(level);
			lvl.load_from_desc(*level, systems, *project.assembler);
			reg = &lvl.get("w").state();
			scn::attach_timeline_services(*reg, { &catalog, project.rs.get(), project.descs.get(), nullptr });
			do {
				lvl.update(std::chrono::duration<float>(0.0f));
			} while (project.finish_loads());
			for (int i = 0; i < 4; ++i) {
				lvl.update(std::chrono::duration<float>(0.05f));
				project.pump();
			}
		}

		entt::entity node(const std::vector<std::uint64_t>& path) const
		{
			const entt::entity found = scn::node_index::get(*reg).find(path);
			BOOST_REQUIRE((found != entt::null));
			return found;
		}

		const scn::timeline_player& player(std::uint64_t instance) const
		{
			const auto* found = reg->try_get<scn::timeline_player>(node({ instance }));
			BOOST_REQUIRE(found);
			return *found;
		}

		bool plays(std::uint64_t instance, std::string_view clip) const
		{
			const scn::timeline_player& found = player(instance);
			return found.playing && found.time > 0.0 && found.clip.string() == clip;
		}

		float x_of(const std::vector<std::uint64_t>& path) const { return reg->get<scn::local_transform>(node(path)).local[3].x; }

		scn::component_catalog catalog;
		ecs::system_factory systems;
		std::shared_ptr<scn::level_desc> level;
		scn::context_set lvl{ "level", nullptr };
		entt::registry* reg = nullptr;
	};

	test_util::fixture_copy copy{ "migration_v1" };
	pmg::project_step_registry registry;
	// scan_options::read_only_layers of plan().
	std::vector<fs::path> read_only;
};

}

BOOST_FIXTURE_TEST_SUITE(PmgAnimClipsTests, clips_fixture)

BOOST_AUTO_TEST_CASE(AClipInsideAPrefab_BecomesAFileBesideIt_OnTheAnimatedNodeOfItsName)
{
	write_text(at(k_prefab), prefab_json(clip_json("Run")));
	const pmg::migration_report report = migrate();
	refers_to(0, "Run", k_run);
	BOOST_TEST(any_note(report, "1 animation clips refer to a .anim.desc, 0 not migrated"));

	const auto timeline = load<scn::timeline_desc>(res::tag::make("models/robot.Run.anim.desc"));
	BOOST_REQUIRE(timeline);
	BOOST_REQUIRE(timeline->tracks.size() == 1u);
	BOOST_TEST((timeline->tracks[0].target == std::vector<std::string>{ "00000000000000a1", "00000000000000a2" }));
	BOOST_TEST(timeline->duration == 1.0f);

	BOOST_TEST(!planned(plan()));
}

// #2107: 0.3 never played the channel of a model's root, so the step leaves it out and says so.
BOOST_AUTO_TEST_CASE(TheChannelOfTheModelsRoot_IsLeftOut_AsThe03GamePlayedIt)
{
	const std::string key = R"("position":[{"value":[0,0,0],"time":0.0},{"value":[4,0,0],"time":30.0}],"rotation":[],"scale":[])";
	const auto clip_of = [&key](std::string_view name, bool with_hand) {
		return std::format(R"({{"__type":"animation_clip_desc","__version":1,"name":"{}","duration":30.0,"ticks_per_second":30.0,
			"channels":{{"Model":{{{}}}{}}}}})", name, key, with_hand ? std::format(R"(,"Hand":{{{}}})", key) : std::string{});
	};
	std::string prefab = prefab_json(clip_of("Run", true) + "," + clip_of("Spin", false));
	prefab.insert(1, std::format(R"("__id":"{}",)", desc::format_node_id(desc::derive_node_id("Model"))));
	write_text(at(k_prefab), prefab);
	const pmg::migration_report report = migrate();

	BOOST_TEST(any_note(report, "the movement of the model's root 'Model' is left out"));
	BOOST_TEST(any_note(report, "clip 'Spin': not migrated, it will not play: it moves only the model's root"));
	const auto timeline = load<scn::timeline_desc>(res::tag::make("models/robot.Run.anim.desc"));
	BOOST_REQUIRE(timeline);
	BOOST_REQUIRE(timeline->tracks.size() == 1u);
	BOOST_TEST((timeline->tracks[0].target == std::vector<std::string>{ "00000000000000a1", "00000000000000a2" }));
}

BOOST_AUTO_TEST_CASE(ARollback_PutsTheClipBack_AndDeletesItsFile)
{
	write_text(at(k_prefab), prefab_json(clip_json("Run")));
	const std::string before = read_text(at(k_prefab));
	pmg::project_step broken;
	broken.id = "test.fails";
	broken.phase = pmg::project_phase::post;
	broken.summary = "fails";
	broken.needed = [](const pmg::scan_result&) { return true; };
	broken.apply = [](pmg::project_step_context&) { throw std::runtime_error("on purpose"); };
	registry.add(broken);
	const pmg::apply_outcome outcome = pmg::apply_migration(plan(), context());
	BOOST_TEST(!outcome.report.error.empty());
	BOOST_TEST(read_text(at(k_prefab)) == before);
	BOOST_TEST(!fs::exists(at(k_run)));
	BOOST_TEST(!fs::exists(at(std::string(k_run) + ".resource")));
}

BOOST_AUTO_TEST_CASE(TheFileOfTheImport_OrOfAnInterruptedRun_IsTaken_WithoutACopy)
{
	write_text(at(k_prefab), prefab_json(clip_json("Run")));
	write_text(at(k_run), imported_file(clip_json("Run")));
	migrate();
	refers_to(0, "Run", k_run);
	BOOST_TEST(read_text(at(k_run)) == imported_file(clip_json("Run")));
	BOOST_TEST(!fs::exists(at(k_second)));
}

BOOST_AUTO_TEST_CASE(AFileOfTheImportThatSomeoneChanged_IsTaken_KeptAndNamedInTheReport)
{
	const std::string edited = R"({ "__type": "timeline_desc", "__version": 1, "duration": 5.0, "wrap": "once", "tracks": [] })";
	write_text(at(k_prefab), prefab_json(clip_json("Run")));
	write_text(at(k_run), edited);
	record_import("robot.Run.anim.desc");
	const pmg::migration_report report = migrate();
	refers_to(0, "Run", k_run);
	BOOST_TEST(read_text(at(k_run)) == edited);
	BOOST_TEST(any_note(report, "not the same as the clip any more: kept as it is"));
	BOOST_TEST(!fs::exists(at(k_second)));
}

BOOST_AUTO_TEST_CASE(AFileOfTheNameThatIsNotOurs_StaysAsItIs_AndTheClipGetsTheNextName)
{
	const std::string foreign = R"({ "__type": "timeline_desc", "__version": 1, "duration": 5.0, "wrap": "once", "tracks": [] })";
	write_text(at(k_prefab), prefab_json(clip_json("Run")));
	write_text(at(k_run), foreign);
	migrate();
	refers_to(0, "Run", k_second);
	BOOST_TEST(read_text(at(k_run)) == foreign);
}

BOOST_AUTO_TEST_CASE(ClipsWhoseNamesMakeOneFileName_GetAFileEach)
{
	write_text(at(k_prefab), prefab_json(clip_json("Run a") + "," + clip_json("Run_a") + "," + clip_json("RUN a")));
	migrate();
	refers_to(0, "Run a", "res/models/robot.Run_a.anim.desc");
	refers_to(1, "Run_a", "res/models/robot.Run_a_2.anim.desc");
	const auto third = res::reference_from_json(clips_of()[2].at("timeline"));
	BOOST_REQUIRE(third);
	BOOST_TEST(fs::exists(at("res/" + third->path.string().substr(6))));
	BOOST_TEST(third->path.string() != "res://models/robot.RUN_a.anim.desc");
}

BOOST_AUTO_TEST_CASE(AClipThatCannotMove_StaysInside_AndIsListedWithWhatToDo_WhileTheOthersMove)
{
	write_text(at(k_prefab), prefab_json(clip_json("Lost", "Nobody") + "," + clip_json("Run")));
	const pmg::migration_report report = migrate();
	BOOST_TEST(any_note(report, "clip 'Lost': not migrated, it will not play: none of the nodes it moves is in this file. Import the model again"));
	const json::array clips = clips_of();
	BOOST_TEST(clips[0].at("name").as_string() == "Lost");
	BOOST_TEST(clips[0].at("inline").at("channels").as_object().contains("Nobody"));
	refers_to(1, "Run", k_run);

	const pmg::migration_plan again = plan();
	BOOST_TEST(!planned(again));
	const auto skipped = pmg::skipped_by(again);
	const auto listed = std::ranges::find(skipped, std::string(k_prefab), &pmg::skipped_file::path);
	BOOST_REQUIRE(listed != skipped.end());
	BOOST_TEST(listed->reason.find("Import the model again") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AChangeOfAClipInAnInstance_IsListed_NotLostInSilence)
{
	constexpr std::string_view level = "res/levels/robots.desc";
	write_text(at(level), R"({"__type":"world_desc","__version":5,"name":"w","systems":[],"children":[{"__id":"00000000000000b1","name":"robot",
		"components":{"robot":{"__type":"prefab_desc","__version":5}},"overrides":[{"target":[],"op":"set","component":"animation_collection_desc",
		"path":"/clips/0/duration","value":15.0,"version":1}]}]})");
	const pmg::migration_plan planned_now = plan();
	const pmg::scanned_file* file = planned_now.scan.find(level);
	BOOST_REQUIRE(file);
	BOOST_TEST(!file->inline_clips);
	BOOST_TEST(file->clips_left.find("/children/0/overrides/0") != std::string::npos, file->clips_left);
	const auto skipped = pmg::skipped_by(planned_now);
	BOOST_TEST((std::ranges::find(skipped, std::string(level), &pmg::skipped_file::path) != skipped.end()));
}

BOOST_AUTO_TEST_CASE(AController_BecomesAPlayer_WithItsClipSpeedLoopAndAutoplay)
{
	write_text(at(k_prefab), controlled_prefab_json(clip_json("Idle") + "," + clip_json("Run"),
		R"({ "default_animation": "Run", "speed": 0.5, "loop": false, "autoplay": false })"));
	const pmg::migration_report report = migrate();
	BOOST_TEST(any_note(report, "is a timeline_player_desc now"));
	const json::value prefab = json::parse(read_text(at(k_prefab)));
	const json::object& components = prefab.at("components").as_object();
	BOOST_TEST(!components.contains("animation_controller_desc"));
	const json::object& player = components.at("timeline_player_desc").as_object();
	BOOST_TEST(player.at("__type").as_string() == "timeline_player_desc");
	BOOST_TEST((player.at("clip") == clips_of()[1].at("timeline")));
	BOOST_TEST(player.at("speed").to_number<double>() == 0.5);
	BOOST_TEST(player.at("wrap").as_string() == "once");
	BOOST_TEST(!player.at("playing").as_bool());

	const std::string once = read_text(at(k_prefab));
	const pmg::migration_plan again = plan();
	BOOST_TEST(!planned(again));
	BOOST_TEST(again.scan.find(k_prefab)->clips_left.empty());
	pmg::apply_migration(again, context());
	BOOST_TEST(read_text(at(k_prefab)) == once);
}

BOOST_AUTO_TEST_CASE(AControllerWithoutAClip_StartsWithTheFirst_AsItDid)
{
	write_text(at(k_prefab), controlled_prefab_json(clip_json("Idle") + "," + clip_json("Run"), "{}"));
	migrate();
	const json::value player = json::parse(read_text(at(k_prefab))).at("components").at("timeline_player_desc");
	BOOST_TEST((player.at("clip") == clips_of()[0].at("timeline")));
	BOOST_TEST(player.at("speed").to_number<double>() == 1.0);
	BOOST_TEST(player.at("wrap").as_string() == "loop");
	BOOST_TEST(player.at("playing").as_bool());
}

BOOST_AUTO_TEST_CASE(AControllerOfAnUnknownClip_Stays_AndIsNamedInTheReport)
{
	write_text(at(k_prefab), controlled_prefab_json(clip_json("Run"), R"({ "default_animation": "Jump" })"));
	const pmg::migration_report report = migrate();
	refers_to(0, "Run", k_run);
	BOOST_TEST(any_note(report, "is not migrated: its clip 'Jump' is not in the collection. The model plays its first clip in a loop now"));
	const json::value prefab = json::parse(read_text(at(k_prefab)));
	BOOST_TEST(prefab.at("components").as_object().contains("animation_controller_desc"));
	BOOST_TEST(!prefab.at("components").as_object().contains("timeline_player_desc"));

	const pmg::migration_plan again = plan();
	BOOST_TEST(!planned(again));
	BOOST_TEST(again.completes());
	const auto skipped = pmg::skipped_by(again);
	const auto listed = std::ranges::find(skipped, std::string(k_prefab), &pmg::skipped_file::path);
	BOOST_REQUIRE(listed != skipped.end());
	BOOST_TEST(listed->reason.find("'Jump'") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AChangeOfAControllerInAnInstance_ChangesThePlayer)
{
	constexpr std::string_view level = "res/levels/robots.desc";
	const auto record = [](std::string_view path, std::string_view value) {
		return std::format(R"({{"target":[],"component":"animation_controller_desc","path":"{}","value":{},"version":1}})", path, value);
	};
	write_text(at(k_prefab), controlled_prefab_json(clip_json("Idle"), "{}"));
	write_text(at(level), world_of("res://models/robot.prefab.desc", { record("/speed", "2.0") + "," + record("/loop", "false") + ","
		+ record("", R"({"autoplay":false})") + "," + record("/default_animation", R"("Run")")
		+ R"(,{"target":[],"op":"remove","component":"animation_controller_desc"})" }));
	const pmg::migration_report report = migrate();
	BOOST_TEST(any_note(report, "the change of an animation controller at /children/0/overrides/3 stays as it is and does nothing"));
	const json::value world = json::parse(read_text(at(level)));
	const json::array& records = world.at("children").at(0).at("overrides").as_array();
	BOOST_REQUIRE(records.size() == 5u);
	for (const std::size_t moved : { 0u, 1u, 2u, 4u }) BOOST_TEST(records[moved].at("component").as_string() == "timeline_player_desc");
	BOOST_TEST(records[0].at("path").as_string() == "/speed");
	BOOST_TEST(records[0].at("value").to_number<double>() == 2.0);
	BOOST_TEST(records[1].at("path").as_string() == "/wrap");
	BOOST_TEST(records[1].at("value").as_string() == "once");
	BOOST_TEST((records[2].at("value") == json::value{ { "playing", false } }));
	BOOST_TEST(records[3].at("component").as_string() == "animation_controller_desc");
	BOOST_TEST(records[4].at("op").as_string() == "remove");
	BOOST_TEST(!planned(plan()));
}

// One robot stands, another walks: the usual level. The files migrate in the order of their paths, so one level comes before
// the prefab and one after it.
BOOST_AUTO_TEST_CASE(InstancesThatStartWithDifferentClips_KeepThem_InWhateverOrderTheFilesCome)
{
	write_text(at(k_prefab), controlled_prefab_json(clip_json("Idle") + "," + clip_json("Run"), "{}"));
	const std::string level = world_of("res://models/robot.prefab.desc", { starts_with_clip("Run"), starts_with_clip("Idle"), starts_with_clip("Jump") });
	write_text(at("res/a_levels/robots.desc"), level);
	write_text(at("res/z_levels/robots.desc"), level);
	const pmg::migration_report report = migrate();
	for (const std::string_view path : { "res/a_levels/robots.desc", "res/z_levels/robots.desc" }) {
		starts_with(record_of(path, 0), clips_of()[1].at("timeline"));
		starts_with(record_of(path, 1), clips_of()[0].at("timeline"));
		BOOST_TEST(record_of(path, 2).at("component").as_string() == "animation_controller_desc");
		BOOST_TEST(any_note(report, std::string(path) + ": the change of an animation controller at /children/2/overrides/0 stays as it is and does nothing: its clip 'Jump' is not in the collection"));
	}
	// These play what the player of their prefab says.
	BOOST_TEST(!any_note(report, "The model plays its first clip"));
	const pmg::migration_plan again = plan();
	BOOST_TEST(!planned(again));
	BOOST_TEST(again.scan.find("res/a_levels/robots.desc")->clips_left.find("'Jump'") != std::string::npos);
}

// The controller of the prefab names a clip that is gone and stays: a record that changes one field of a player would then
// change nothing, so the instance gets a whole one.
BOOST_AUTO_TEST_CASE(WhenThePrefabKeepsItsController_AnInstanceGetsAWholePlayer)
{
	write_text(at(k_prefab), controlled_prefab_json(clip_json("Idle") + "," + clip_json("Run"),
		R"({ "default_animation": "Jump", "speed": 0.5, "loop": false })"));
	const auto change = [](std::string_view path, std::string_view value) {
		return std::format(R"({{"target":[],"component":"animation_controller_desc","path":"{}","value":{},"version":1}})", path, value);
	};
	constexpr std::string_view level = "res/levels/robots.desc";
	write_text(at(level), world_of("res://models/robot.prefab.desc", {
		starts_with_clip("Run") + R"(,{"target":[],"component":"transform","path":"/position","value":[1,2,3]},)" + change("/autoplay", "false"),
		change("/speed", "2.0") }));
	const pmg::migration_report report = migrate();
	BOOST_TEST(any_note(report, "the instance changed at /children/0/overrides/0 has a whole timeline_player_desc of its own now"));

	const json::value children = json::parse(read_text(at(level))).at("children");
	const json::array& records = children.at(0).at("overrides").as_array();
	BOOST_REQUIRE(records.size() == 2u); // the player, and the move that has nothing to do with it
	BOOST_TEST(records[1].at("component").as_string() == "transform");
	BOOST_TEST(records[0].at("component").as_string() == "timeline_player_desc");
	BOOST_TEST(records[0].at("path").as_string().empty());
	const json::value& player = records[0].at("value");
	BOOST_TEST(player.at("__type").as_string() == "timeline_player_desc");
	BOOST_TEST((player.at("clip") == clips_of()[1].at("timeline")));
	BOOST_TEST(player.at("speed").to_number<double>() == 0.5);
	BOOST_TEST(player.at("wrap").as_string() == "once");
	BOOST_TEST(!player.at("playing").as_bool());

	// This one chose no clip: there is none to give it.
	BOOST_TEST(children.at(1).at("overrides").at(0).at("component").as_string() == "animation_controller_desc");
	BOOST_TEST(any_note(report, "/children/1/overrides/0 stays as it is and does nothing: its clip 'Jump' is not in the collection"));
	BOOST_TEST(!planned(plan()));
}

BOOST_AUTO_TEST_CASE(WhenThePrefabsControllerMoves_AnInstanceKeepsItsShortRecords)
{
	write_text(at(k_prefab), controlled_prefab_json(clip_json("Idle") + "," + clip_json("Run"), R"({ "default_animation": "Idle", "speed": 0.5 })"));
	for (const std::string_view level : { "res/a_levels/robots.desc", "res/z_levels/robots.desc" }) {
		write_text(at(level), world_of("res://models/robot.prefab.desc", { starts_with_clip("Run")
			+ R"(,{"target":[],"component":"animation_controller_desc","path":"/loop","value":false,"version":1})" }));
	}
	migrate();
	for (const std::string_view level : { "res/a_levels/robots.desc", "res/z_levels/robots.desc" }) {
		starts_with(record_of(level, 0), clips_of()[1].at("timeline"));
		const json::value second = json::parse(read_text(at(level))).at("children").at(0).at("overrides").at(1);
		BOOST_TEST(second.at("path").as_string() == "/wrap");
		BOOST_TEST(second.at("value").as_string() == "once");
	}
}

BOOST_AUTO_TEST_CASE(AnInstanceOfANestedOrADerivedPrefab_FindsTheClipsOfTheModel)
{
	write_text(at(k_prefab), controlled_prefab_json(clip_json("Idle") + "," + clip_json("Run"), "{}"));
	write_text(at("res/models/squad.prefab.desc"), R"({"__type":"prefab_desc","__version":5,"children":[{"__id":"00000000000000d1","name":"first",
		"components":{"prefab":{"__type":"prefab_desc","__version":5,"__parent":"res://models/robot.prefab.desc"}}}]})");
	write_text(at("res/models/red.prefab.desc"), std::format(R"({{"__type":"prefab_desc","__version":5,"__parent":"res://models/robot.prefab.desc",
		"overrides":[{}]}})", starts_with_clip("Run")));
	write_text(at("res/levels/squad.desc"), world_of("res://models/squad.prefab.desc", { starts_with_clip("Run", R"("00000000000000d1")") }));
	write_text(at("res/levels/red.desc"), world_of("res://models/red.prefab.desc", { starts_with_clip("Idle") }));
	const pmg::migration_report report = migrate();
	const json::value idle = clips_of()[0].at("timeline");
	const json::value run = clips_of()[1].at("timeline");
	// A field of a component on the root of a nested instance: 0.3 did not apply such a record (#2021).
	BOOST_TEST(record_of("res/levels/squad.desc", 0).at("component").as_string() == "animation_controller_desc");
	BOOST_TEST(any_note(report, "res/levels/squad.desc: the change of an animation controller at /children/0/overrides/0 stays as it is and does nothing"));
	starts_with(record_of("res/levels/red.desc", 0), idle);
	starts_with(json::parse(read_text(at("res/models/red.prefab.desc"))).at("overrides").at(0), run);
	BOOST_TEST(!planned(plan()));
}

BOOST_AUTO_TEST_CASE(ALevelOlderThanItsPrefab_TakesTheClipsAsTheyAreNow)
{
	write_text(at(k_prefab), R"({"__type":"prefab_desc","__version":5,"components":{"animation_collection_desc":{"__type":"animation_collection_desc",
		"__version":2,"clips":[{"name":"Idle","timeline":"res://models/robot.Idle.anim.desc"},{"name":"Run","timeline":"res://models/robot.Run.anim.desc"}]}}})");
	const std::string prefab = read_text(at(k_prefab));
	write_text(at("res/levels/robots.desc"), world_of("res://models/robot.prefab.desc", { changes_controller(R"({"default_animation":"Run"})") }));
	migrate();
	BOOST_TEST((record_of("res/levels/robots.desc", 0).at("value").at("clip") == json::value("res://models/robot.Run.anim.desc")));
	BOOST_TEST(read_text(at(k_prefab)) == prefab);
}

BOOST_AUTO_TEST_CASE(APrefabOfAReadOnlyLayer_GivesItsClips_AndIsNotWritten)
{
	const test_util::temp_dir library("pmg_anim_clips_library");
	const fs::path prefab = library.path() / "models/guard.prefab.desc";
	write_text(prefab, R"({"__type":"prefab_desc","__version":5,"components":{"animation_collection_desc":{"__type":"animation_collection_desc",
		"__version":2,"clips":[{"name":"Idle","timeline":"res://models/guard.Idle.anim.desc"},{"name":"Old","inline":{"name":"Old"}}]}}})");
	const std::string before = read_text(prefab);
	read_only = { library.path() };
	write_text(at("res/levels/guards.desc"), world_of("res://models/guard.prefab.desc",
		{ changes_controller(R"({"default_animation":"Idle"})"), changes_controller(R"({"default_animation":"Old"})") }));
	const pmg::migration_report report = migrate();
	BOOST_TEST((record_of("res/levels/guards.desc", 0).at("value").at("clip") == json::value("res://models/guard.Idle.anim.desc")));
	BOOST_TEST(any_note(report, "/children/1/overrides/0 stays as it is and does nothing: its clip 'Old' has no .anim.desc. "
		"The model plays its first clip in a loop now."));
	BOOST_TEST(read_text(prefab) == before);
	BOOST_TEST(!planned(plan()));
}

// #1474: the prefab gets no player (its layer is not written, its controller stays, or it has none), so the few fields an
// instance changes would make a player without a clip in place of the automatic one, and the model would stand.
BOOST_AUTO_TEST_CASE(AnInstanceWhosePrefabGetsNoPlayer_Plays_WithWhatItChanged)
{
	const test_util::temp_dir library("pmg_anim_clips_played");
	const auto moves_to = [](int x) {
		return std::format(R"({{"__type":"timeline_desc","__version":1,"duration":1.0,"wrap":"loop","tracks":[{{"target":[],"component":"transform",
			"path":"/position","type":"vec3","times":[0.0],"values":[{},0,0]}}]}})", x);
	};
	write_text(library.path() / "models/guard.Idle.anim.desc", moves_to(1));
	write_text(library.path() / "models/guard.Run.anim.desc", moves_to(2));
	write_text(library.path() / "models/guard.prefab.desc", R"({"__type":"prefab_desc","__version":5,"components":{
		"animation_collection_desc":{"__type":"animation_collection_desc","__version":2,"clips":[
			{"name":"Idle","timeline":"res://models/guard.Idle.anim.desc"},{"name":"Run","timeline":"res://models/guard.Run.anim.desc"}]},
		"animation_controller_desc":{"__type":"animation_controller_desc","default_animation":"Run","loop":false}}})");
	read_only = { library.path() };
	rs->unregistrate_resolver(res::tag::default_protocol());
	rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ library.path(), copy.res() });

	write_text(at(k_prefab), controlled_prefab_json(clip_json("Idle") + "," + clip_json("Run"), R"({ "default_animation": "Jump" })"));
	write_text(at("res/models/plain.prefab.desc"), prefab_json(clip_json("Idle") + "," + clip_json("Run")));
	const std::vector<std::string> changes{ changes_controller(R"({"speed":2.0})"), changes_controller(R"({"speed":2.0,"default_animation":"Idle"})") };
	write_text(at("res/levels/guards.desc"), world_of("res://models/guard.prefab.desc", changes));
	write_text(at("res/levels/robots.desc"), world_of("res://models/robot.prefab.desc", changes));
	write_text(at("res/levels/plain.desc"), world_of("res://models/plain.prefab.desc", changes));
	const pmg::migration_report report = migrate();
	BOOST_TEST(any_note(report, "res/levels/robots.desc: the change of an animation controller at /children/0/overrides/0 stays as it is"));
	BOOST_TEST(!planned(plan()));
	{
		const played_world guards(*this, "res/levels/guards.desc");
		BOOST_TEST(guards.plays(0xc0, "res://models/guard.Run.anim.desc"));
		BOOST_TEST(guards.x_of({ 0xc0 }) == 2.0f);
		BOOST_TEST(guards.player(0xc0).speed == 2.0f);
		BOOST_TEST((guards.player(0xc0).wrap == scn::timeline_player_wrap::once));
		BOOST_TEST(guards.plays(0xc1, "res://models/guard.Idle.anim.desc"));
		BOOST_TEST(guards.x_of({ 0xc1 }) == 1.0f);
	}
	{
		// The first names the clip that is gone, as its prefab does: it plays what the prefab plays.
		const played_world robots(*this, "res/levels/robots.desc");
		BOOST_TEST(robots.plays(0xc0, "res://models/robot.Idle.anim.desc"));
		BOOST_TEST(robots.plays(0xc1, "res://models/robot.Idle.anim.desc"));
		BOOST_TEST(robots.player(0xc1).speed == 2.0f);
	}
	{
		const played_world plain(*this, "res/levels/plain.desc");
		BOOST_TEST(plain.plays(0xc0, "res://models/plain.Idle.anim.desc"));
		BOOST_TEST(plain.player(0xc0).speed == 2.0f);
		BOOST_TEST(plain.x_of({ 0xc0, 0xa1, 0xa2 }) > 0.0f);
	}
}

BOOST_AUTO_TEST_CASE(AControllerUnderItsOwnKey_Moves_AndSoDoTheRecordsThatNameTheKey)
{
	json::value prefab = json::parse(controlled_prefab_json(clip_json("Idle") + "," + clip_json("Run"), R"({ "default_animation": "Run" })"));
	json::object& components = prefab.at("components").as_object();
	json::value controller = components.at("animation_controller_desc");
	components.erase("animation_controller_desc");
	components["controller"] = std::move(controller);
	write_text(at(k_prefab), json::serialize(prefab));
	for (const std::string_view level : { "res/a_levels/robots.desc", "res/z_levels/robots.desc" }) {
		write_text(at(level), world_of("res://models/robot.prefab.desc",
			{ changes_controller(R"({"speed":2.0,"loop":false})", "controller"), changes_controller(R"({"default_animation":"Idle"})", "controller") }));
	}
	migrate();
	for (const std::string_view level : { "res/a_levels/robots.desc", "res/z_levels/robots.desc" }) {
		const played_world robots(*this, level);
		BOOST_TEST(robots.plays(0xc0, "res://models/robot.Run.anim.desc"));
		BOOST_TEST(robots.player(0xc0).speed == 2.0f);
		BOOST_TEST((robots.player(0xc0).wrap == scn::timeline_player_wrap::once));
		BOOST_TEST(robots.plays(0xc1, "res://models/robot.Idle.anim.desc"));
		BOOST_TEST((robots.player(0xc1).wrap == scn::timeline_player_wrap::loop));
	}
	BOOST_TEST(!planned(plan()));
}

// A record of another component with a field of the same name is none of ours.
BOOST_AUTO_TEST_CASE(ARecordOfAnotherComponentWithALoop_StaysAsItIs)
{
	write_text(at(k_prefab), controlled_prefab_json(clip_json("Run"), "{}"));
	write_text(at("res/levels/robots.desc"), world_of("res://models/robot.prefab.desc",
		{ changes_controller(R"({"loop":true})", "audio_source_desc") + "," + changes_controller(R"({"loop":true})", "music") }));
	const json::value before = record_of("res/levels/robots.desc", 0);
	migrate();
	BOOST_TEST((record_of("res/levels/robots.desc", 0) == before));
	BOOST_TEST(record_at("res/levels/robots.desc", 0, 1).at("component").as_string() == "music");
}

BOOST_AUTO_TEST_CASE(ARecordWithATypeOverAController_ChangesOnlyTheFieldsItHas)
{
	write_text(at(k_prefab), controlled_prefab_json(clip_json("Idle") + "," + clip_json("Run"),
		R"({ "default_animation": "Run", "speed": 0.5, "loop": false })"));
	write_text(at("res/levels/robots.desc"), world_of("res://models/robot.prefab.desc",
		{ changes_controller(R"({"__type":"animation_controller_desc","speed":2.0})") }));
	migrate();
	BOOST_TEST((record_of("res/levels/robots.desc", 0).at("value") == json::value{ { "__type", "timeline_player_desc" }, { "speed", 2.0 } }));
	const played_world robots(*this, "res/levels/robots.desc");
	BOOST_TEST(robots.plays(0xc0, "res://models/robot.Run.anim.desc"));
	BOOST_TEST(robots.player(0xc0).speed == 2.0f);
	BOOST_TEST((robots.player(0xc0).wrap == scn::timeline_player_wrap::once));
}

// The root of a model has no name in its file, so 0.3 never moved it (#2107): its clip stays inside, and says why.
BOOST_AUTO_TEST_CASE(AClipThatMovesOnlyTheRootOfTheModel_StaysInside_AsNothingMovedInTheGame)
{
	// A second clip that moves: a step with nothing to move is not planned.
	json::value prefab = json::parse(prefab_json(clip_json("Walk", "RobotRoot") + "," + clip_json("Run")));
	prefab.at("components").as_object()["animated_node_desc"] = json::object{ { "__type", "animated_node_desc" }, { "__version", 1 } };
	prefab.as_object()["__id"] = desc::format_node_id(desc::derive_node_id("RobotRoot"));
	write_text(at(k_prefab), json::serialize(prefab));
	const pmg::migration_report report = migrate();
	BOOST_TEST(any_note(report, "clip 'Walk': not migrated, it will not play: it moves only the model's root"));
	BOOST_TEST(clips_of()[0].as_object().contains("inline"));
}

// #2128: what no later run can migrate is named, and does not keep the project of the old engine.
BOOST_AUTO_TEST_CASE(AProjectWithAClipThatCannotMove_BecomesOfThisEngine_AndHasNothingMoreToDo)
{
	json::value prefab = json::parse(prefab_json(clip_json("Walk", "RobotRoot") + "," + clip_json("Run")));
	prefab.at("components").as_object()["animated_node_desc"] = json::object{ { "__type", "animated_node_desc" }, { "__version", 1 } };
	prefab.as_object()["__id"] = desc::format_node_id(desc::derive_node_id("RobotRoot"));
	write_text(at(k_prefab), json::serialize(prefab));
	const pmg::migration_report report = migrate();
	BOOST_TEST((report.status == pmg::migration_status::partial));
	BOOST_TEST(json::parse(read_text(at("project.snkproj"))).at("engine_version").as_string()
		== prj::to_string(prj::current_engine_version()));

	const pmg::migration_plan again = plan();
	BOOST_TEST(again.empty());
	BOOST_TEST(!pmg::skipped_by(again).empty());
	const pmg::apply_outcome outcome = pmg::apply_migration(again, context());
	BOOST_TEST((outcome.report.status == pmg::migration_status::ok));
	BOOST_TEST(outcome.report.id.empty());
}

// A node with a name of its own was moved by the channel of that name, so it still is.
BOOST_AUTO_TEST_CASE(AClipThatMovesANamedNodeThatHoldsIt_StillMovesIt)
{
	write_text(at(k_prefab), std::format(R"({{"__type":"prefab_desc","__version":5,"children":[
		{{"__id":"00000000000000b0","name":"RobotRoot","components":{{"animation_collection_desc":{{"__type":"animation_collection_desc",
			"__version":1,"clips":[{}]}}}}}}]}})", clip_json("Walk", "RobotRoot")));
	migrate();
	const auto timeline = load<scn::timeline_desc>(res::tag::make("models/robot.Walk.anim.desc"));
	BOOST_REQUIRE(timeline);
	BOOST_REQUIRE(timeline->tracks.size() == 1u);
	BOOST_TEST(timeline->tracks[0].target.empty());
}

// An import of 0.3 left the file beside the prefab with the root's track on the player: untouched, it is written again.
BOOST_AUTO_TEST_CASE(TheFileA03ImportLeftWithTheRootsTrack_IsWrittenWithoutIt)
{
	const std::string key = R"("position":[{"value":[0,0,0],"time":0.0},{"value":[4,0,0],"time":30.0}],"rotation":[],"scale":[])";
	const std::string clip = std::format(R"({{"__type":"animation_clip_desc","__version":1,"name":"Run","duration":30.0,"ticks_per_second":30.0,
		"channels":{{"Model":{{{}}},"Hand":{{{}}}}}}})", key, key);
	std::string prefab = prefab_json(clip);
	prefab.insert(1, std::format(R"("__id":"{}",)", desc::format_node_id(desc::derive_node_id("Model"))));
	write_text(at(k_prefab), prefab);
	std::string problem;
	std::vector<std::string> skipped;
	const std::vector<std::byte> bytes = scn::timeline_file_of_clip(json::parse(clip).as_object(), [](std::string_view name) {
		return std::optional{ name == "Model" ? std::vector<std::string>{}
			: std::vector<std::string>{ "00000000000000a1", "00000000000000a2" } };
	}, res::max_json_bytes, problem, skipped);
	BOOST_REQUIRE_MESSAGE(problem.empty(), problem);
	write_text(at(k_run), std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
	record_import("robot.Run.anim.desc");
	migrate();
	refers_to(0, "Run", k_run);
	const auto timeline = load<scn::timeline_desc>(res::tag::make("models/robot.Run.anim.desc"));
	BOOST_REQUIRE(timeline);
	BOOST_REQUIRE(timeline->tracks.size() == 1u);
	BOOST_TEST((timeline->tracks[0].target == std::vector<std::string>{ "00000000000000a1", "00000000000000a2" }));
	BOOST_TEST(!fs::exists(at(k_second)));
}

// The tracks of a node that is gone must not move the whole model.
BOOST_AUTO_TEST_CASE(AClipOfALostNode_DoesNotMoveTheRoot)
{
	json::value prefab = json::parse(prefab_json(clip_json("Lost", "Nobody") + "," + clip_json("Run")));
	prefab.at("components").as_object()["animated_node_desc"] = json::object{ { "__type", "animated_node_desc" }, { "__version", 1 } };
	prefab.as_object()["__id"] = desc::format_node_id(desc::derive_node_id("RobotRoot"));
	write_text(at(k_prefab), json::serialize(prefab));
	const pmg::migration_report report = migrate();
	BOOST_TEST(any_note(report, "clip 'Lost': not migrated, it will not play: none of the nodes it moves is in this file"));
	BOOST_TEST(clips_of()[0].as_object().contains("inline"));
}

#ifndef _WIN32 // Windows cannot make the file
BOOST_AUTO_TEST_CASE(AClipBesideAFileWithANameWindowsRefuses_IsListed_AndNotOfferedAgain)
{
	write_text(at("res/models/aux.prefab.desc"), prefab_json(clip_json("Run")));
	const pmg::migration_plan planned_now = plan();
	const pmg::scanned_file* file = planned_now.scan.find("res/models/aux.prefab.desc");
	BOOST_REQUIRE(file);
	BOOST_TEST(!file->inline_clips);
	BOOST_TEST(file->clips_left.find("no file can be named beside this one") != std::string::npos, file->clips_left);
}
#endif

BOOST_AUTO_TEST_CASE(AVariant_TakesThePlayerAway_AndFindsTheClipsOfItsBase)
{
	write_text(at(k_prefab), controlled_prefab_json(clip_json("Idle") + "," + clip_json("Run"), R"({ "default_animation": "Run" })"));
	write_text(at("res/models/squad.prefab.desc"), R"({"__type":"prefab_desc","__version":5,"children":[{"__id":"00000000000000d1","name":"first",
		"components":{"prefab":{"__type":"prefab_desc","__version":5,"__parent":"res://models/robot.prefab.desc"}}}]})");
	write_text(at("res/models/still.prefab.desc"), R"({"__type":"prefab_desc","__version":5,"__parent":"res://models/robot.prefab.desc","__layer":2,
		"components":{"animation_controller_desc":null}})");
	write_text(at("res/models/squad_b.prefab.desc"), std::format(R"({{"__type":"prefab_desc","__version":5,"__parent":"res://models/squad.prefab.desc",
		"__layer":2,"children":[{{"__id":"00000000000000d1","overrides":[{}]}}]}})", changes_controller(R"({"default_animation":"Idle"})")));
	migrate();
	const json::value still = json::parse(read_text(at("res/models/still.prefab.desc"))).at("components");
	BOOST_TEST(!still.as_object().contains("animation_controller_desc"));
	BOOST_REQUIRE(still.as_object().contains("timeline_player_desc"));
	BOOST_TEST(still.at("timeline_player_desc").is_null());
	const json::value changed = json::parse(read_text(at("res/models/squad_b.prefab.desc"))).at("children").at(0).at("overrides").at(0);
	BOOST_TEST(changed.at("component").as_string() == "timeline_player_desc");
	BOOST_TEST((changed.at("value") == json::value{ { "clip", clips_of()[0].at("timeline") } }));
	BOOST_TEST(!planned(plan()));
}

// The migration leaves a file with a type of a module that is not loaded alone, its controller too.
BOOST_AUTO_TEST_CASE(AnInstanceOfAPrefabFileTheMigrationSkips_GetsAWholePlayer)
{
	const std::string still = R"({"__type":"timeline_desc","__version":1,"duration":1.0,"wrap":"loop","tracks":[]})";
	write_text(at("res/models/guard.Idle.anim.desc"), still);
	write_text(at("res/models/guard.Run.anim.desc"), still);
	write_text(at("res/models/guard.prefab.desc"), R"({"__type":"prefab_desc","__version":5,"components":{
		"gun":{"__type":"desc_of_a_module_that_is_gone"},
		"animation_collection_desc":{"__type":"animation_collection_desc","__version":2,"clips":[
			{"name":"Idle","timeline":"res://models/guard.Idle.anim.desc"},{"name":"Run","timeline":"res://models/guard.Run.anim.desc"}]},
		"animation_controller_desc":{"__type":"animation_controller_desc","default_animation":"Run","loop":false}}})");
	write_text(at("res/levels/guards.desc"), world_of("res://models/guard.prefab.desc", { changes_controller(R"({"speed":2.0})") }));
	migrate();
	BOOST_TEST(json::parse(read_text(at("res/models/guard.prefab.desc"))).at("components").as_object().contains("animation_controller_desc"));
	const played_world guards(*this, "res/levels/guards.desc");
	BOOST_TEST(guards.plays(0xc0, "res://models/guard.Run.anim.desc"));
	BOOST_TEST(guards.player(0xc0).speed == 2.0f);
	BOOST_TEST((guards.player(0xc0).wrap == scn::timeline_player_wrap::once));
	BOOST_TEST(!planned(plan()));
}

// The step does not write a file nobody reads, so it must not be offered for it.
BOOST_AUTO_TEST_CASE(APrefabAHigherRootCovers_IsListed_AndNotOfferedAgain)
{
	json::object manifest = json::parse(read_text(copy.root() / "project.snkproj")).as_object();
	manifest["content_roots"] = json::array{ "res", "base" };
	write_text(copy.root() / "project.snkproj", json::serialize(manifest));
	const std::string robot = controlled_prefab_json(clip_json("Idle") + "," + clip_json("Run"), R"({ "default_animation": "Run" })");
	write_text(at(k_prefab), robot);
	write_text(at("base/models/robot.prefab.desc"), robot);
	migrate();
	const pmg::migration_plan again = plan();
	BOOST_TEST(!planned(again));
	const pmg::scanned_file* covered = again.scan.find("base/models/robot.prefab.desc");
	BOOST_REQUIRE(covered);
	BOOST_TEST(!covered->inline_clips);
	BOOST_TEST(covered->clips_left.find("a file of a higher content root covers it") != std::string::npos, covered->clips_left);
	BOOST_TEST(again.scan.find(k_prefab)->clips_left.empty());
}

#ifndef _WIN32 // the path is longer than MAX_PATH
BOOST_AUTO_TEST_CASE(AClipWithNoRoomForAFileName_IsListed_AndNotOfferedAgainAndAgain)
{
	const std::string path = "res/models/" + std::string(240, 'm') + ".prefab.desc";
	write_text(at(path), prefab_json(clip_json("Run")));
	const pmg::migration_plan planned_now = plan();
	const pmg::scanned_file* file = planned_now.scan.find(path);
	BOOST_REQUIRE(file);
	BOOST_TEST(!file->inline_clips);
	BOOST_TEST(file->clips_left.find("no file name of it fits beside this file") != std::string::npos, file->clips_left);
}
#endif

BOOST_AUTO_TEST_CASE(WhatCannotBeMoved_IsNamed_AControllerInAFileOfItsOwn_AndOneOnAModelThatWasNotImported)
{
	write_text(at("res/models/walk.desc"), R"({"__type":"animation_controller_desc","default_animation":"Run"})");
	json::value level = json::parse(world_of("res://models/robot.glb", { "", "" }));
	level.at("children").at(0).at("components").as_object()["animation_controller_desc"] =
		json::object{ { "__type", "animation_controller_desc" }, { "default_animation", "Run" } };
	level.at("children").at(1).at("components").as_object()["animation_controller_desc"] = "res://models/walk.desc";
	write_text(at("res/levels/raw.desc"), json::serialize(level));
	const pmg::migration_plan planned_now = plan();
	const auto left = [&planned_now](std::string_view path) {
		const pmg::scanned_file* file = planned_now.scan.find(path);
		BOOST_REQUIRE(file);
		return file->clips_left;
	};
	BOOST_TEST(left("res/models/walk.desc").find("this file is an animation controller") != std::string::npos, left("res/models/walk.desc"));
	BOOST_TEST(left("res/levels/raw.desc").find("is a model that was not imported") != std::string::npos, left("res/levels/raw.desc"));
	BOOST_TEST(left("res/levels/raw.desc").find("it is a reference to another file") != std::string::npos, left("res/levels/raw.desc"));
}

BOOST_AUTO_TEST_CASE(AControllerAddedToAnInstance_AndPrefabsInsideEachOther_AreHandled)
{
	write_text(at(k_prefab), prefab_json(clip_json("Idle") + "," + clip_json("Run")));
	const auto circle = [](std::string_view other) {
		return std::format(R"({{"__type":"prefab_desc","__version":5,"components":{{"a":"{0}","b":"{0}"}},"children":[]}})", other);
	};
	write_text(at("res/models/one.prefab.desc"), circle("res://models/two.prefab.desc"));
	write_text(at("res/models/two.prefab.desc"), circle("res://models/one.prefab.desc"));
	write_text(at("res/levels/circle.desc"), world_of("res://models/one.prefab.desc", { starts_with_clip("Run") }));
	json::value level = json::parse(world_of("res://models/robot.prefab.desc", { "" }));
	level.at("children").at(0).at("components").as_object()["animation_controller_desc"] =
		json::object{ { "__type", "animation_controller_desc" }, { "default_animation", "Run" }, { "speed", 2.0 } };
	write_text(at("res/levels/own.desc"), json::serialize(level));
	const pmg::migration_report report = migrate();
	const json::value own = json::parse(read_text(at("res/levels/own.desc"))).at("children").at(0).at("components");
	BOOST_TEST((own.at("timeline_player_desc").at("clip") == clips_of()[1].at("timeline")));
	BOOST_TEST(own.at("timeline_player_desc").at("speed").to_number<double>() == 2.0);
	const pmg::migration_plan again = plan();
	BOOST_TEST(!planned(again));
	BOOST_TEST(!again.scan.find("res/levels/circle.desc")->clips_left.empty());
}

// The engine registers animation_clip_desc and animation_controller_desc no more: the scan must not take them for the types
// of a module that is not loaded, or the project would never be done.
BOOST_AUTO_TEST_CASE(AnOldProject_MigratesWhole_AndIsOfferedNothingTheSecondTime)
{
	write_text(at(k_prefab), controlled_prefab_json(clip_json("Idle") + "," + clip_json("Run"), R"({ "default_animation": "Run" })"));
	const pmg::migration_plan first = plan();
	BOOST_TEST(first.scan.find(k_prefab)->unknown_types.empty());
	BOOST_TEST((first.scan.find(k_prefab)->kind == pmg::file_class::outdated));
	BOOST_TEST(first.completes());
	migrate();
	const pmg::migration_plan again = plan();
	BOOST_TEST((again.scan.find(k_prefab)->kind == pmg::file_class::current));
	BOOST_TEST(again.completes());
	BOOST_TEST(again.files.empty());
	BOOST_TEST(again.project_steps.empty());
}

BOOST_AUTO_TEST_CASE(ARollbackAfterControllers_ReturnsTheProjectByteForByte)
{
	write_text(at(k_prefab), controlled_prefab_json(clip_json("Idle") + "," + clip_json("Run"), R"({ "default_animation": "Run", "loop": false })"));
	write_text(at("res/levels/robots.desc"),
		instance_json(R"({"target":[],"component":"animation_controller_desc","path":"/speed","value":2.0,"version":1})"));
	const auto project = [this] {
		std::map<std::string, std::string> files;
		for (const auto& item : fs::recursive_directory_iterator(copy.root())) {
			const std::string path = item.path().lexically_relative(copy.root()).generic_string();
			if (item.is_regular_file() && !path.starts_with(".snk/")) files.emplace(path, read_text(item.path()));
		}
		return files;
	};
	const auto before = project();
	migrate();
	BOOST_REQUIRE((project() != before));
	BOOST_TEST(!pmg::rollback_migration(copy.root(), "test-migration").has_value());
	BOOST_TEST((project() == before));
}

BOOST_AUTO_TEST_CASE(TheTypeStep_KeepsAClipUnderInline_AndLeavesNewEntriesAlone)
{
	json::object collection = json::parse(R"({"clips":[{"name":"Run","duration":2},"res://old.clip.desc",{"name":"New","timeline":"res://new.anim.desc"}]})").as_object();
	scn::migrate_animation_collection_v1(collection);
	const json::array& clips = collection.at("clips").as_array();
	BOOST_TEST(json::serialize(clips[0]) == R"({"name":"Run","inline":{"name":"Run","duration":2}})");
	BOOST_TEST(json::serialize(clips[1]) == R"({"name":"","inline":"res://old.clip.desc"})");
	BOOST_TEST(json::serialize(clips[2]) == R"({"name":"New","timeline":"res://new.anim.desc"})");
}

BOOST_AUTO_TEST_SUITE_END()

// Whole projects before the migration, and what the engine of 0.3 played in them (assemble_animation_controller and
// assemble_animation_collection of 0.3, records by scn_prefab_desc.cpp). '@' in a path is "a" or "z": files migrate in the order
// of their paths, and the result must not depend on it.
namespace {

struct old_play
{
	std::vector<std::uint64_t> node;
	std::string_view clip;
	double speed = 1.0;
	bool loop = true;
	bool playing = true;
};

struct project_case
{
	std::string_view name;
	std::map<std::string, std::string> files;
	// Of a read-only layer.
	std::map<std::string, std::string> library;
	std::vector<old_play> plays;
	// What the report says of a change that never worked.
	std::string_view named = {};
	// A record changes the root of a model inside another prefab, which 0.3 read in its own way (#2021).
	bool nested_root = false;
};

constexpr std::string_view k_level = "res/@levels/level.desc";

std::string with_order(std::string text, std::string_view order)
{
	for (std::size_t at = text.find('@'); at != std::string::npos; at = text.find('@', at)) text.replace(at, 1, order);
	return text;
}

// Two clips, Idle and Run. `controller`: its fields, empty for none.
std::string robot(std::string_view controller, std::string_view key = "animation_controller_desc")
{
	const std::string clips = clip_json("Idle") + "," + clip_json("Run");
	if (controller.empty()) return prefab_json(clips);
	json::value prefab = json::parse(controlled_prefab_json(clips, controller));
	json::object& components = prefab.at("components").as_object();
	json::value held = components.at("animation_controller_desc");
	components.erase("animation_controller_desc");
	components[key] = std::move(held);
	return json::serialize(prefab);
}

// As `robot`, but its clips are files already, as in a library that was migrated in part.
std::string guard(std::string_view controller, std::string_view key = "animation_controller_desc")
{
	json::value prefab = json::parse(R"({"__type":"prefab_desc","__version":5,"components":{"animation_collection_desc":{
		"__type":"animation_collection_desc","__version":2,"clips":[{"name":"Idle","timeline":"res://library/guard.Idle.anim.desc"},
		{"name":"Run","timeline":"res://library/guard.Run.anim.desc"}]}}})");
	json::object fields = json::parse(controller).as_object();
	fields["__type"] = "animation_controller_desc";
	prefab.at("components").as_object()[key] = std::move(fields);
	return json::serialize(prefab);
}

// A prefab with an instance of another at d1.
std::string holder_of(std::string_view prefab, std::string_view records = "")
{
	return std::format(R"({{"__type":"prefab_desc","__version":5,"children":[{{"__id":"00000000000000d1","name":"first","components":{{
		"prefab":{{"__type":"prefab_desc","__version":5,"__parent":"{}"}}}},"overrides":[{}]}}]}})", prefab, records);
}

std::string variant_of(std::string_view prefab, std::string_view rest)
{
	return std::format(R"({{"__type":"prefab_desc","__version":5,"__parent":"{}","__layer":2{}}})", prefab, rest);
}

std::string at_first(std::string_view path, std::string_view value)
{
	return std::format(R"({{"target":["00000000000000d1"],"component":"animation_controller_desc","path":"{}","value":{},"version":1}})", path, value);
}

std::vector<project_case> project_cases()
{
	const std::string clip_file = R"({"__type":"timeline_desc","__version":1,"duration":1.0,"wrap":"loop","tracks":[]})";
	const auto library = [&clip_file](std::string_view controller) {
		return std::map<std::string, std::string>{ { "library/guard.Idle.anim.desc", clip_file }, { "library/guard.Run.anim.desc", clip_file },
			{ "library/guard.prefab.desc", guard(controller) } };
	};
	const std::string model = "res/models/robot.prefab.desc";
	const std::string_view of_robot = "res://models/robot.prefab.desc";
	const std::string_view of_guard = "res://library/guard.prefab.desc";
	const std::string level{ k_level };
	const std::string run_slow = R"({"default_animation":"Run","speed":0.5})";

	std::vector<project_case> out;
	out.push_back({ "no controller anywhere", { { model, robot("") }, { level, world_of(of_robot, { "", changes_controller(R"({"speed":2.0})") }) } }, {},
		{ { { 0xc0 }, "Idle" }, { { 0xc1 }, "Idle", 2.0 } } });
	out.push_back({ "the root of a nested model, a component", { { model, robot(run_slow) }, { "res/@mid/squad.prefab.desc", holder_of(of_robot) },
		{ level, world_of("res://@mid/squad.prefab.desc", { at_first("", R"({"speed":2.0})"), "" }) } }, {},
		{ { { 0xc0, 0xd1 }, "Idle", 2.0 }, { { 0xc1, 0xd1 }, "Run", 0.5 } }, {}, true });
	out.push_back({ "the root of a nested model, a field", { { model, robot(run_slow) }, { "res/@mid/squad.prefab.desc", holder_of(of_robot) },
		{ level, world_of("res://@mid/squad.prefab.desc", { at_first("/speed", "2.0") }) } }, {},
		{ { { 0xc0, 0xd1 }, "Run", 0.5 } }, "it did nothing before either", true });
	out.push_back({ "a nested model with records of its own", { { model, robot(R"({"loop":false})") },
		{ "res/@mid/squad.prefab.desc", holder_of(of_robot, changes_controller(run_slow)) },
		{ level, world_of("res://@mid/squad.prefab.desc", { "", at_first("", R"({"speed":2.0,"autoplay":false})") }) } }, {},
		{ { { 0xc0, 0xd1 }, "Run", 0.5, false }, { { 0xc1, 0xd1 }, "Run", 0.5, true, false } }, {}, true });
	auto locked = library(R"({"loop":false})");
	locked.emplace("library/squad.prefab.desc", holder_of(of_guard, changes_controller(run_slow)));
	out.push_back({ "a prefab in between that is not written", { { level, world_of("res://library/squad.prefab.desc", { "", at_first("", R"({"speed":2.0})") }) } },
		locked, { { { 0xc0, 0xd1 }, "Run", 0.5, false }, { { 0xc1, 0xd1 }, "Run", 0.5 } }, {}, true });
	out.push_back({ "a model that is not written", { { level, world_of(of_guard, { "", changes_controller(R"({"speed":2.0})"), changes_controller(R"({"default_animation":"Idle"})") }) } },
		library(R"({"default_animation":"Run","loop":false})"),
		{ { { 0xc0 }, "Run", 1.0, false }, { { 0xc1 }, "Run", 2.0, false }, { { 0xc2 }, "Idle", 1.0, false } } });
	out.push_back({ "a variant without the controller", { { model, robot(run_slow) },
		{ "res/@mid/still.prefab.desc", variant_of(of_robot, R"(,"components":{"animation_controller_desc":null})") },
		{ level, world_of("res://@mid/still.prefab.desc", { "", changes_controller(R"({"speed":2.0})") }) } }, {},
		{ { { 0xc0 }, "Idle" }, { { 0xc1 }, "Idle", 2.0 } } });
	const std::string own = R"(,"components":{"animation_controller_desc":{"__type":"animation_controller_desc","speed":3.0,"loop":false}})";
	out.push_back({ "a variant with a controller of its own", { { model, robot(run_slow) },
		{ "res/@mid/red.prefab.desc", variant_of(of_robot, std::format(R"(,"overrides":[{}])", starts_with_clip("Run"))) },
		{ "res/@mid/blue.prefab.desc", variant_of("res://@mid/red.prefab.desc", own) },
		{ "res/@mid/plain.prefab.desc", variant_of(of_robot, own) },
		{ level, world_of("res://@mid/blue.prefab.desc", { "", starts_with_clip("Idle") }) }, { "res/@levels/other.desc", world_of("res://@mid/plain.prefab.desc", { "" }) } }, {},
		{ { { 0xc0 }, "Run", 3.0, false }, { { 0xc1 }, "Idle", 3.0, false } } });
	auto red = library("{}");
	red.emplace("library/red.prefab.desc", variant_of(of_guard, std::format(R"(,"overrides":[{}])", changes_controller(run_slow))));
	out.push_back({ "a variant with a controller of its own, over records that are not written", {
		{ "res/@mid/blue.prefab.desc", variant_of("res://library/red.prefab.desc", own) }, { level, world_of("res://@mid/blue.prefab.desc", { "" }) } }, red,
		{ { { 0xc0 }, "Run", 0.5, false } } });
	out.push_back({ "a key that is not the type", { { model, robot(run_slow, "controller") }, { level, world_of(of_robot,
		{ changes_controller(R"({"speed":2.0,"loop":false})", "controller"), changes_controller(R"({"default_animation":"Idle"})", "controller"), "" }) } }, {},
		{ { { 0xc0 }, "Run", 2.0, false }, { { 0xc1 }, "Idle", 0.5 }, { { 0xc2 }, "Run", 0.5 } } });
	out.push_back({ "a record without a target", { { model, robot(run_slow) },
		{ level, world_of(of_robot, { R"({"component":"animation_controller_desc","path":"","value":{"speed":2.0},"version":1})" }) } }, {},
		{ { { 0xc0 }, "Run", 2.0 } } });
	out.push_back({ "a controller taken away in the level", { { model, robot(run_slow) },
		{ level, world_of(of_robot, { R"({"target":[],"op":"remove","component":"animation_controller_desc"})" }) } }, {}, { { { 0xc0 }, "Idle" } } });
	auto own_key = library("{}");
	own_key["library/guard.prefab.desc"] = guard(R"({"default_animation":"Run","loop":false})", "controller");
	out.push_back({ "a key that is not the type, of a model that is not written", { { level, world_of(of_guard,
		{ "", changes_controller(R"({"speed":2.0})", "controller"), changes_controller(R"({"__type":"animation_controller_desc","speed":2.0})", "controller") }) } }, own_key,
		{ { { 0xc0 }, "Run", 1.0, false }, { { 0xc1 }, "Run", 2.0, false }, { { 0xc2 }, "Run", 2.0, false } } });
	out.push_back({ "the controller of a model that is not written, taken away", { { level, world_of(of_guard,
		{ R"({"target":[],"op":"remove","component":"animation_controller_desc"})", "" }) } }, library(run_slow),
		{ { { 0xc0 }, "Idle" }, { { 0xc1 }, "Run", 0.5 } } });
	out.push_back({ "a field of a nested model whose prefab gets a player of its own", { { "res/@mid/squad.prefab.desc", holder_of(of_guard) },
		{ level, world_of("res://@mid/squad.prefab.desc", { at_first("/default_animation", R"("Idle")"), at_first("", R"({"speed":2.0})") }) } }, library(run_slow),
		{ { { 0xc0, 0xd1 }, "Run", 0.5 }, { { 0xc1, 0xd1 }, "Idle", 2.0 } }, "it did nothing before either", true });
	// A controller of the instance hides the library's; the record takes away the one that is seen.
	json::value hidden = json::parse(world_of(of_guard, { R"({"target":[],"op":"remove","component":"animation_controller_desc"})", "" }));
	hidden.at("children").at(0).at("components").as_object()["animation_controller_desc"] = json::object{ { "__type", "animation_controller_desc" } };
	out.push_back({ "a controller over one that is not written, taken away", { { level, json::serialize(hidden) } }, library(R"({"speed":2.0})"),
		{ { { 0xc0 }, "Idle" }, { { 0xc1 }, "Idle", 2.0 } } });
	// Without a __type the engine takes the key for the type: nothing it knows, but it stands where the controller of the model was.
	out.push_back({ "a record without a type under a key that is not one", { { model, robot(run_slow, "controller") }, { "res/@mid/squad.prefab.desc", holder_of(of_robot) },
		{ level, world_of("res://@mid/squad.prefab.desc", { R"({"target":["00000000000000d1"],"component":"controller","path":"","value":{"speed":2.0},"version":1})" }) } }, {},
		{ { { 0xc0, 0xd1 }, "Idle" } }, {}, true });
	json::value squad = json::parse(holder_of(of_robot));
	squad.at("children").at(0).at("components").as_object()["animation_controller_desc"] =
		json::object{ { "__type", "animation_controller_desc" }, { "loop", false } };
	auto holder = library("{}");
	holder.emplace("library/holder.prefab.desc", holder_of("res://models/squad.prefab.desc",
		R"({"target":["00000000000000d1"],"op":"remove","component":"animation_controller_desc"})"));
	out.push_back({ "a model only one of the two readings looks into", { { model, robot("") }, { "res/models/squad.prefab.desc", json::serialize(squad) },
		{ level, world_of("res://library/holder.prefab.desc", { "" }) } }, holder, { { { 0xc0, 0xd1, 0xd1 }, "Idle" } } });
	return out;
}

struct case_project : clips_fixture
{
	case_project(const project_case& one, std::string_view order) : library("pmg_anim_table_library")
	{
		for (const auto& [path, text] : one.files) {
			std::string old = with_order(text, order);
			// A world as 0.3 wrote it.
			constexpr std::string_view now = R"("world_desc","__version":6)";
			if (const std::size_t at_version = old.find(now); at_version != std::string::npos) old.replace(at_version, now.size(), R"("world_desc","__version":5)");
			write_text(at(with_order(path, order)), old);
		}
		for (const auto& [path, text] : one.library) write_text(library.path() / path, text);
		read_only = { library.path() };
		rs->unregistrate_resolver(res::tag::default_protocol());
		rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ library.path(), copy.res() });
	}

	test_util::temp_dir library;
};

using components_by_node = std::map<std::vector<std::uint64_t>, json::object>;

// The fields that decide what plays, in the words of a player whatever the component is.
json::object in_player_words(const json::object& fields, bool controller)
{
	json::object out{ { "clip", nullptr }, { "speed", 1.0 }, { "playing", true }, { "wrap", json::string(controller ? "loop" : "as_clip") } };
	for (const auto& member : fields) {
		const std::string_view name = member.key();
		if (name == "clip" || name == "default_animation") out["clip"] = member.value();
		else if (name == "speed") out["speed"] = member.value().to_number<double>();
		else if (name == "playing" || name == "autoplay") out["playing"] = member.value();
		else if (name == "wrap") out["wrap"] = member.value();
		else if (name == "loop") out["wrap"] = json::string(member.value().as_bool() ? "loop" : "once");
	}
	return out;
}

// What the engine's own expansion gives every node of a world.
components_by_node expanded_by_engine(clips_fixture& project, std::string_view level, bool controllers)
{
	components_by_node out;
	const res::tag tag{ "res://" + std::string(level.substr(4)) };
	const auto world = project.load<scn::world_desc>(tag);
	BOOST_REQUIRE(world);
	const auto walk = [&](auto& self, const scn::prefab_desc::prefab_node& raw, const std::vector<std::uint64_t>& path) -> void {
		scn::prefab_desc::prefab_node made;
		res::tag source;
		const bool instance = scn::expand_instance(*project.assembler, raw, made, source, tag);
		const scn::prefab_desc::prefab_node& now = instance ? made : raw;
		for (const auto& [key, component] : now.components) {
			const bool controller = component.type_name == "animation_controller_desc";
			if (!controller && component.type_name != "timeline_player_desc") continue;
			if (controller && !controllers) continue;
			out[path][key] = in_player_words(scn::compose_component_json(component, nullptr), controller);
		}
		for (const auto& child : now.children) {
			std::vector<std::uint64_t> below = path;
			below.push_back(child.node_id);
			self(self, child, below);
		}
	};
	walk(walk, world->get_root(), {});
	return out;
}

// The same by the migration's composer.
components_by_node composed_by_migration(case_project& project, std::string_view level, pmg::anim::reading how)
{
	std::map<std::string, std::unique_ptr<json::value>> texts;
	std::map<std::string, pmg::anim::prefab_file> files;
	const auto open = [&](const json::value& reference) -> const pmg::anim::prefab_file& {
		const auto named = res::reference_from_json(reference);
		const std::string name = reference.is_string() ? std::string(reference.as_string()) : named ? named->path.string() : std::string{};
		pmg::anim::prefab_file& file = files[name];
		if (!file.name.empty()) return file;
		file.name = name;
		for (const fs::path& layer : { project.copy.res(), project.library.path() }) {
			const fs::path path = layer / name.substr(std::min<std::size_t>(name.size(), 6));
			if (file.root || !fs::is_regular_file(path)) continue;
			auto& text = texts[name];
			text = std::make_unique<json::value>(json::parse(read_text(path)));
			file.root = &text->as_object();
		}
		if (!file.root) file.problem = "missing";
		return file;
	};
	components_by_node out;
	pmg::anim::composer composer(how, open, {});
	const pmg::anim::prefab_file& file = open(json::value("res://" + std::string(level.substr(4))));
	BOOST_REQUIRE(file.root);
	composer.visit(file, *file.root, {}, [&out, how](const pmg::anim::node_path& path, const pmg::anim::node& now) {
		BOOST_TEST(now.problem.empty(), now.problem);
		for (const pmg::anim::component& one : now.components) {
			const bool controller = one.kind == pmg::anim::component_kind::controller && how == pmg::anim::reading::before;
			if (!controller && one.kind != pmg::anim::component_kind::player) continue;
			out[path][one.key] = in_player_words(one.fields, false);
		}
	});
	return out;
}

// No engine reads the records of these files as 0.3 did any more: its rules are held to what the case says the model played.
void compare_with_the_plays(const project_case& one, const components_by_node& composed)
{
	for (const old_play& was : one.plays) {
		json::object words = in_player_words({}, true);
		if (const auto found = composed.find(was.node); found != composed.end()) {
			BOOST_REQUIRE_EQUAL(found->second.size(), 1u);
			words = found->second.begin()->value().as_object();
		}
		BOOST_TEST((words.at("clip").is_null() ? std::string_view{ "Idle" } : std::string_view{ words.at("clip").as_string() }) == was.clip);
		BOOST_TEST(words.at("speed").to_number<double>() == was.speed);
		BOOST_TEST(words.at("playing").as_bool() == was.playing);
		BOOST_TEST(std::string_view{ words.at("wrap").as_string() } == (was.loop ? "loop" : "once"));
	}
}

std::string text_of(const components_by_node& all)
{
	std::string out;
	for (const auto& [path, components] : all) {
		for (const std::uint64_t id : path) out += std::format("/{:x}", id);
		out += " " + json::serialize(components) + "\n";
	}
	return out;
}

}

// #2021: a v2 file laid nodes over those of a prefab it instantiates, also over an instance inside it. On disk, through the whole
// migration: what the old file does not say stays as the model has it.
BOOST_FIXTURE_TEST_CASE(AnOldFileThatChangesAModelInsideAPrefab_KeepsTheRestOfTheModel_AfterTheMigrationOfAProject, clips_fixture)
{
	write_text(at("res/old/robot.prefab.desc"), R"({"__type":"prefab_desc","__version":2,"transform":{"position":[1,2,3],"scale":[2,2,2]},
		"components":{"stat":{"__type":"stat_desc","hp":10,"label":"robot","limits":{"min":1,"max":9}}},
		"children":[{"__id":"00000000000000a1","name":"arm","components":{"stat":{"__type":"stat_desc","hp":3,"label":"arm"}}}]})");
	write_text(at("res/old/squad.prefab.desc"), R"({"__type":"prefab_desc","__version":2,"children":[{"__id":"00000000000000c1","name":"first",
		"components":{"prefab_desc":{"__type":"prefab_desc","__version":2,"__parent":"res://old/robot.prefab.desc"}}}]})");
	write_text(at("res/old/yard.desc"), R"({"__type":"world_desc","__version":2,"name":"yard","systems":[],"children":[
		{"__id":"00000000000000e1","name":"squad","components":{"prefab_desc":{"__type":"prefab_desc","__version":2,"__parent":"res://old/squad.prefab.desc"}},
		 "children":[{"__id":"00000000000000c1","name":"first","transform":{"position":[7,0,0]},"components":{"stat":{"__type":"stat_desc","hp":5}},
			"children":[{"__id":"00000000000000a1","name":"arm","components":{"stat":{"__type":"stat_desc","hp":4}}}]}]}]})");

	const pmg::apply_outcome outcome = pmg::apply_migration(plan(), context());
	BOOST_REQUIRE_MESSAGE(outcome.refused.empty(), outcome.refused);
	BOOST_REQUIRE_MESSAGE(outcome.report.error.empty(), outcome.report.error);
	const json::value written = json::parse(read_text(at("res/old/yard.desc")));
	BOOST_TEST(written.at("__version").to_number<int>() == 6);
	BOOST_TEST(written.at("children").at(0).at("overrides").at(0).at("op").as_string() == "add_node");

	const res::tag tag{ "res://old/yard.desc" };
	const auto world = load<scn::world_desc>(tag);
	BOOST_REQUIRE(world);
	entt::registry reg;
	scn::spawn_world(*assembler, reg, reg.create(), *world, "yard", tag);
	const auto node = [&reg](const std::vector<std::uint64_t>& path) {
		const entt::entity found = scn::node_index::get(reg).find(path);
		BOOST_REQUIRE(reg.valid(found));
		return found;
	};
	const entt::entity first = node({ 0xe1, 0xc1 });
	const auto& stat = reg.get<test_util::stat_component>(first);
	BOOST_TEST(stat.hp == 5);
	BOOST_TEST(stat.label == "robot");
	BOOST_TEST(stat.limit_max == 9);
	const glm::mat4& local = reg.get<scn::local_transform>(first).local;
	BOOST_TEST(local[3].x == 7.0f);
	BOOST_TEST(local[0].x == 2.0f);
	BOOST_TEST(reg.get<scn::children_component>(first).children.size() == 1u);
	const auto& arm = reg.get<test_util::stat_component>(node({ 0xe1, 0xc1, 0xa1 }));
	BOOST_TEST(arm.hp == 4);
	BOOST_TEST(arm.label == "arm");
}

BOOST_AUTO_TEST_SUITE(PmgAnimComposeTests)

namespace
{
	// Every node the composer makes of `file` out of these texts, with why it is not known.
	std::map<std::vector<std::uint64_t>, std::string> nodes_of(const std::map<std::string, std::string>& texts, const std::string& file)
	{
		json::parse_options as_the_files; // res::parse_json_body
		as_the_files.max_depth = 128;
		std::map<std::string, json::value> parsed;
		for (const auto& [name, text] : texts) parsed.emplace(name, json::parse(text, {}, as_the_files));
		std::map<std::string, pmg::anim::prefab_file> files;
		const auto open = [&](const json::value& reference) -> const pmg::anim::prefab_file& {
			const std::string name(reference.as_string());
			pmg::anim::prefab_file& one = files[name];
			one.name = name;
			if (const auto text = parsed.find(name); text != parsed.end()) one.root = &text->second.as_object();
			else one.problem = "missing";
			return one;
		};
		std::map<std::vector<std::uint64_t>, std::string> out;
		pmg::anim::composer composer(pmg::anim::reading::after, open, { 16, 200, {} });
		const pmg::anim::prefab_file& top = open(json::value(file));
		composer.visit(top, *top.root, {}, [&out](const pmg::anim::node_path& path, const pmg::anim::node& now) { out[path] = now.problem; });
		return out;
	}
}

// #2021: the same files as in ScnPrefabMergeTests/RecordsHandedDown.
BOOST_AUTO_TEST_CASE(TheComposer_EndsOnPrefabsThatInstantiateEachOtherThroughAddedNodes)
{
	const auto looped = [](std::string_view other) {
		return std::format(R"({{"__type":"prefab_desc","__version":5,"components":{{"body":"res://empty.prefab.desc"}},"overrides":[
			{{"target":[],"op":"add_node","value":{{"__id":"00000000000000b1","name":"k","components":{{"body":"res://{}"}}}}}},
			{{"target":[],"op":"add_node","value":{{"__id":"00000000000000b1","name":"k","children":[{{"__id":"00000000000000b2","name":"w"}}]}}}}]}})", other);
	};
	const auto nodes = nodes_of({ { "res://empty.prefab.desc", R"({"__type":"prefab_desc","__version":5})" },
		{ "res://left.prefab.desc", looped("right.prefab.desc") }, { "res://right.prefab.desc", looped("left.prefab.desc") } }, "res://left.prefab.desc");
	BOOST_TEST(nodes.size() == 5u);
	BOOST_REQUIRE(nodes.contains({ 0xb1, 0xb1 }));
	BOOST_TEST(nodes.at({ 0xb1, 0xb1 }) == "res://left.prefab.desc is inside itself");
	BOOST_TEST(nodes.contains({ 0xb1, 0xb1, 0xb2 }));
	BOOST_TEST(nodes.contains({ 0xb1, 0xb2 }));
}

BOOST_AUTO_TEST_CASE(TheComposer_LetsANodeTheLevelAddsInsideTheModel_InstantiateThePrefabInBetween)
{
	const auto nodes = nodes_of({ { "res://robot.prefab.desc", R"({"__type":"prefab_desc","__version":5,"children":[{"__id":"00000000000000a1","name":"arm"}]})" },
		{ "res://squad.prefab.desc", R"({"__type":"prefab_desc","__version":5,"children":[{"__id":"00000000000000c1","components":{"body":"res://robot.prefab.desc"}}]})" },
		{ "res://level.prefab.desc", R"({"__type":"prefab_desc","__version":5,"children":[{"__id":"00000000000000f1",
			"components":{"ref":"res://squad.prefab.desc"},"overrides":[{"target":[],"op":"add_node","value":{"__id":"00000000000000c1","children":[
				{"__id":"00000000000000a1","children":[{"__id":"00000000000000a7","components":{"held":"res://squad.prefab.desc"}}]}]}}]}]})" } },
		"res://level.prefab.desc");
	BOOST_TEST(nodes.size() == 7u);
	BOOST_REQUIRE(nodes.contains({ 0xf1, 0xc1, 0xa1, 0xa7 }));
	BOOST_TEST(nodes.at({ 0xf1, 0xc1, 0xa1, 0xa7 }).empty());
	BOOST_TEST(nodes.contains({ 0xf1, 0xc1, 0xa1, 0xa7, 0xc1, 0xa1 }));
}

BOOST_AUTO_TEST_CASE(TheComposer_EndsOnAPrefabThatPutsItselfInThroughRecords)
{
	const std::string itself = R"("components":{"body":"res://robot.prefab.desc"},"overrides":[{"target":[],"op":"add_node","value":
		{"__id":"00000000000000e1","components":{"ref":"res://squad.prefab.desc"},"overrides":[)";
	const std::string on_body = R"({"target":["00000000000000c1"],"component":"body","path":"","value":"res://other.prefab.desc"})";
	const std::string on_plain = R"({"target":["00000000000000c1"],"component":"held","path":"","value":"res://other.prefab.desc"})";
	const std::vector<std::tuple<std::string, std::string, std::vector<std::uint64_t>>> cases{
		{ R"({"__id":"00000000000000c1",)" + itself + on_body + "]}}]}", on_body, { 0xf1, 0xc1, 0xe1 } },
		{ R"({"__id":"00000000000000c1","children":[{"__id":"00000000000000c2",)" + itself + on_plain + "]}}]}]}", on_plain, { 0xf1, 0xc1, 0xc2, 0xe1 } },
	};
	for (const auto& [content, record, refused] : cases) {
		BOOST_TEST_CONTEXT(content) {
			const auto prefab = [](const std::string& child) { return R"({"__type":"prefab_desc","__version":5,"children":[)" + child + "]}"; };
			const auto nodes = nodes_of({ { "res://robot.prefab.desc", prefab("") }, { "res://other.prefab.desc", prefab(R"({"__id":"00000000000000b7"})") },
				{ "res://squad.prefab.desc", prefab(content) },
				{ "res://level.prefab.desc", prefab(R"({"__id":"00000000000000f1","components":{"ref":"res://squad.prefab.desc"},"overrides":[)" + record + "]}") } },
				"res://level.prefab.desc");
			BOOST_REQUIRE(nodes.contains(refused));
			BOOST_TEST(nodes.at(refused) == "res://squad.prefab.desc is inside itself");
			BOOST_TEST(nodes.contains({ 0xf1, 0xc1, 0xb7 }));
		}
	}
}

// The composer keeps every file a node is in, so it sees the loop before the limit.
BOOST_AUTO_TEST_CASE(TheComposer_EndsOnPrefabsThatAddEachOther)
{
	for (const test_util::endless_prefabs& one : test_util::prefabs_without_end()) {
		BOOST_TEST_CONTEXT(std::string(one.name)) {
			const auto nodes = nodes_of(test_util::as_prefab_files(one, "res://"), "res://L.prefab.desc");
			BOOST_TEST(std::ranges::any_of(nodes, [](const auto& entry) { return entry.second.find("is inside itself") != std::string::npos; }));
		}
	}
}

// Two files: one that holds the whole chain is nested deeper than a desc may be.
BOOST_AUTO_TEST_CASE(TheComposer_CutsAChainOfInstances_AtTheLimit)
{
	constexpr std::size_t limit = prj::prefab_spawn_limits::k_max_instances_on_path;
	constexpr std::size_t links = 50;
	static_assert(2 * links + 1 > limit);
	const auto chain_above = [](std::string inner) {
		for (std::size_t i = links; i > 0; --i) {
			inner = std::format(R"({{"__id":"{:016x}","components":{{"ref":"res://link.prefab.desc"}},"children":[{}]}})", i, inner);
		}
		return R"({"__type":"prefab_desc","__version":5,"children":[)" + inner + "]}";
	};
	const auto nodes = nodes_of({ { "res://link.prefab.desc", R"({"__type":"prefab_desc","__version":5})" }, { "res://lower.prefab.desc", chain_above("") },
		{ "res://upper.prefab.desc", chain_above(R"({"__id":"00000000000000f1","components":{"ref":"res://lower.prefab.desc"}})") } }, "res://upper.prefab.desc");
	BOOST_TEST(nodes.size() == 2 * links + 2);
	for (const auto& [path, problem] : nodes) {
		BOOST_TEST_CONTEXT(path.size() << " instances deep") {
			BOOST_TEST((problem.find("stand one inside another") != std::string::npos) == (path.size() > limit));
		}
	}
}

// The migration composes the files by a copy of the engine's rules: here is where the two are held together.
BOOST_AUTO_TEST_CASE(TheComposer_GivesWhatTheEngineExpands_BeforeAndAfterTheMigration)
{
	for (const project_case& one : project_cases()) {
		for (const std::string_view order : { "a", "z" }) {
			BOOST_TEST_CONTEXT(one.name << ", files in order " << order) {
				const std::string level = with_order(std::string(k_level), order);
				{
					case_project old(one, order);
					const components_by_node ours = composed_by_migration(old, level, pmg::anim::reading::before);
					if (one.nested_root) {
						compare_with_the_plays(one, ours);
					} else {
						const components_by_node engine = expanded_by_engine(old, level, true);
						BOOST_TEST((engine == ours), "engine:\n" << text_of(engine) << "migration:\n" << text_of(ours));
					}
				}
				case_project migrated(one, order);
				if (migrated.planned(migrated.plan())) migrated.migrate();
				const components_by_node engine = expanded_by_engine(migrated, level, false);
				const components_by_node ours = composed_by_migration(migrated, level, pmg::anim::reading::after);
				BOOST_TEST((engine == ours), "engine:\n" << text_of(engine) << "migration:\n" << text_of(ours));
			}
		}
	}
}

BOOST_AUTO_TEST_CASE(EveryModel_PlaysAfterTheMigration_WhatItPlayedBefore)
{
	for (const project_case& one : project_cases()) {
		for (const std::string_view order : { "a", "z" }) {
			BOOST_TEST_CONTEXT(one.name << ", files in order " << order) {
				case_project project(one, order);
				const pmg::migration_report report = project.migrate();
				if (!one.named.empty()) BOOST_TEST(any_note(report, one.named));
				BOOST_TEST(!any_note(report, " and plays "));
				// The migration of its own result changes nothing, and what the first one left stays named.
				BOOST_TEST(!project.planned(project.plan()));
				const clips_fixture::played_world world(project, with_order(std::string(k_level), order));
				for (const old_play& was : one.plays) {
					const auto* player = world.reg->try_get<scn::timeline_player>(world.node(was.node));
					BOOST_REQUIRE(player);
					BOOST_TEST(player->clip.string().ends_with(std::format(".{}.anim.desc", was.clip)), player->clip.string());
					BOOST_TEST(player->speed == static_cast<float>(was.speed));
					BOOST_TEST((player->wrap == (was.loop ? scn::timeline_player_wrap::loop : scn::timeline_player_wrap::once)));
					BOOST_TEST(player->playing == was.playing);
				}
			}
		}
	}
}

// An instance put in with the new engine never played by the controller of its prefab.
BOOST_AUTO_TEST_CASE(ANewInstanceOfAModelThatKeepsItsController_IsNoReasonToMigrateAgain)
{
	const std::vector<project_case> cases = project_cases();
	const auto one = std::ranges::find(cases, std::string_view{ "a model that is not written" }, &project_case::name);
	BOOST_REQUIRE((one != cases.end()));
	case_project project(*one, "a");
	project.migrate();
	write_text(project.at("res/levels/later.desc"), world_of("res://library/guard.prefab.desc", { "" }));
	write_text(project.at("res/models/later.prefab.desc"), holder_of("res://library/guard.prefab.desc"));
	const pmg::migration_plan again = project.plan();
	BOOST_TEST(!project.planned(again));
	for (const std::string_view path : { "res/levels/later.desc", "res/models/later.prefab.desc" }) {
		const std::string& named = again.scan.find(path)->clips_left;
		BOOST_TEST(named.find("1 model(s) play without the animation controller of their prefab") != std::string::npos, named);
	}
}

// The new editor saves a world as version 6 whether the project was migrated or not.
BOOST_AUTO_TEST_CASE(ALevelSavedBeforeTheMigration_KeepsWhatItsModelsPlayed)
{
	const std::vector<project_case> cases = project_cases();
	const auto one = std::ranges::find(cases, std::string_view{ "a model that is not written" }, &project_case::name);
	BOOST_REQUIRE((one != cases.end()));
	case_project project(*one, "a");
	write_text(project.at("res/levels/saved.desc"), world_of("res://library/guard.prefab.desc", { "" }));
	project.migrate();
	const clips_fixture::played_world world(project, "res/levels/saved.desc");
	BOOST_TEST(world.player(0xc0).clip.string().ends_with(".Run.anim.desc"));
	BOOST_TEST((world.player(0xc0).wrap == scn::timeline_player_wrap::once));
	BOOST_TEST(!project.planned(project.plan()));
}

// It stood: the clip it was to start with is not there. The engine now starts the first one.
BOOST_AUTO_TEST_CASE(AModelOfALibraryThatStoodStill_IsNamed)
{
	project_case one{ "a library with a clip that is gone", { { std::string(k_level), world_of("res://library/guard.prefab.desc", { "", "" }) },
		{ "res/models/robot.prefab.desc", robot("{}") } }, {}, {} };
	one.library.emplace("library/guard.prefab.desc", guard(R"({"default_animation":"Jump"})"));
	case_project project(one, "a");
	const pmg::migration_plan planned_now = project.plan();
	const std::string& named = planned_now.scan.find("res/alevels/level.desc")->clips_left;
	BOOST_TEST(named.find("2 model(s) stood still") != std::string::npos, named);
	BOOST_TEST(!planned_now.scan.find("res/alevels/level.desc")->inline_clips);
}

// What the scan costs when a project is opened: the times go to the log (category "bench").
BOOST_AUTO_TEST_CASE(AScanOfALevelOfManyInstances_LooksAtEachOnce)
{
#ifdef SNK_PMG_TESTS_SANITIZED
	constexpr std::size_t counts[] = { 1000, 4000 }; // the full counts take 37 s under ASan
#else
	constexpr std::size_t counts[] = { 5000, 20000 };
#endif
	for (const std::size_t count : counts) {
		for (const std::string_view component : { "transform", "animation_controller_desc" }) {
			clips_fixture project;
			write_text(project.at(k_prefab), robot(R"({"default_animation":"Run"})"));
			std::string children;
			for (std::size_t i = 0; i < count; ++i) {
				children += std::format(R"({}{{"__id":"{:016x}","name":"r","components":{{"prefab":{{"__type":"prefab_desc","__version":5,
					"__parent":"res://models/robot.prefab.desc"}}}},"overrides":[{{"target":[],"component":"{}","path":"","value":{{"speed":2.0}},"version":1}}]}})",
					i == 0 ? "" : ",", i + 1000, component);
			}
			write_text(project.at("res/levels/many.desc"),
				std::format(R"({{"__type":"world_desc","__version":6,"name":"w","systems":[],"children":[{}]}})", children));
			const auto start = std::chrono::steady_clock::now();
			const pmg::scan_result scan = pmg::scan_project(project.copy.root(), *project.descs);
			const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
			egLOG_INFO("bench", "scan of a level with {} instances and {} records: {:.0f} ms", count, component, ms);
			BOOST_REQUIRE(scan.find("res/levels/many.desc"));
			BOOST_TEST(scan.find("res/levels/many.desc")->inline_clips == (component != "transform"));
			BOOST_TEST(scan.find("res/levels/many.desc")->clips_left.empty());
		}
	}
}

BOOST_AUTO_TEST_SUITE_END()
