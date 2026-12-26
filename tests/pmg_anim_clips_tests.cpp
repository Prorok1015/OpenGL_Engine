#include <boost/test/unit_test.hpp>
#include "test_fixture_project.hpp"
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include <snk/project_migration/pmg_apply.h>
#include <snk/project_migration/pmg_asset_steps.h>
#include <snk/project_migration/pmg_project_steps.h>
#include <snk/desc/desc_schema.h>
#include <snk/render/rnd_render_service_init.h>
#include <snk/model_codec/res_reference.h>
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
#include <vector>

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
	return std::ranges::any_of(report.project_notes, [part](const std::string& note) { return note.find(part) != std::string::npos; });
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

	// A world of the project as a game plays it.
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
	migrate();
	const json::value idle = clips_of()[0].at("timeline");
	const json::value run = clips_of()[1].at("timeline");
	starts_with(record_of("res/levels/squad.desc", 0), run);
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
	BOOST_TEST(any_note(report, "/children/1/overrides/0 stays as it is and does nothing: its clip 'Old' has no .anim.desc"));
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

// The changes a prefab between the model and the level makes are the instance's too: that prefab gets a whole player when it can be
// written, else the instance does.
BOOST_AUTO_TEST_CASE(TheChangesOfAPrefabInBetween_StayWithTheInstance)
{
	const test_util::temp_dir library("pmg_anim_clips_between");
	const std::string still = R"({"__type":"timeline_desc","__version":1,"duration":1.0,"wrap":"loop","tracks":[]})";
	write_text(library.path() / "models/guard.Idle.anim.desc", still);
	write_text(library.path() / "models/guard.Run.anim.desc", still);
	write_text(library.path() / "models/guard.prefab.desc", R"({"__type":"prefab_desc","__version":5,"components":{
		"animation_collection_desc":{"__type":"animation_collection_desc","__version":2,"clips":[
			{"name":"Idle","timeline":"res://models/guard.Idle.anim.desc"},{"name":"Run","timeline":"res://models/guard.Run.anim.desc"}]},
		"animation_controller_desc":{"__type":"animation_controller_desc","loop":false}}})");
	const auto nested = [](std::string_view model) {
		return std::format(R"({{"__type":"prefab_desc","__version":5,"children":[{{"__id":"00000000000000d1","name":"first","components":{{
			"prefab":{{"__type":"prefab_desc","__version":5,"__parent":"{}"}}}},"overrides":[{}]}}]}})", model,
			changes_controller(R"({"default_animation":"Run","speed":0.5})"));
	};
	write_text(library.path() / "models/locked.prefab.desc", nested("res://models/robot.prefab.desc"));
	read_only = { library.path() };
	rs->unregistrate_resolver(res::tag::default_protocol());
	rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ library.path(), copy.res() });

	write_text(at(k_prefab), controlled_prefab_json(clip_json("Idle") + "," + clip_json("Run"), R"({ "loop": false })"));
	write_text(at("res/models/open.prefab.desc"), nested("res://models/guard.prefab.desc"));
	const std::string faster = R"({"target":["00000000000000d1"],"component":"animation_controller_desc","path":"","value":{"speed":2.0},"version":1})";
	for (const std::string_view folder : { "a", "z" }) {
		write_text(at(std::format("res/{}/open.desc", folder)), world_of("res://models/open.prefab.desc", { faster }));
		write_text(at(std::format("res/{}/locked.desc", folder)), world_of("res://models/locked.prefab.desc", { faster }));
	}
	migrate();
	for (const std::string_view folder : { "a", "z" }) {
		const std::string open = std::format("res/{}/open.desc", folder);
		const std::string locked = std::format("res/{}/locked.desc", folder);
		// The prefab in between is a file of the project and has the whole player: the level changes one field of it.
		BOOST_TEST((record_of(open, 0).at("value") == json::value{ { "speed", 2.0 } }));
		// Its layer is not written, so its choice of the clip is the level's to say.
		BOOST_TEST((record_of(locked, 0).at("value").at("clip") == clips_of()[1].at("timeline")));
		for (const std::string& level : { open, locked }) {
			const played_world played(*this, level);
			const auto* player = played.reg->try_get<scn::timeline_player>(played.node({ 0xc0, 0xd1 }));
			BOOST_REQUIRE(player);
			BOOST_TEST(player->playing);
			BOOST_TEST(player->clip.string().ends_with(".Run.anim.desc"), player->clip.string());
			BOOST_TEST(player->speed == 2.0f);
			BOOST_TEST((player->wrap == scn::timeline_player_wrap::once));
		}
	}
	BOOST_TEST(!planned(plan()));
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

// The import gives a channel of the model's root an empty target; the prefab does not say the root's name.
BOOST_AUTO_TEST_CASE(AClipThatMovesTheRootOfTheModel_StillMovesIt)
{
	json::value prefab = json::parse(prefab_json(clip_json("Walk", "RobotRoot")));
	prefab.at("components").as_object()["animated_node_desc"] = json::object{ { "__type", "animated_node_desc" }, { "__version", 1 } };
	write_text(at(k_prefab), json::serialize(prefab));
	write_text(at("res/levels/robots.desc"), world_of("res://models/robot.prefab.desc", { "" }));
	migrate();
	refers_to(0, "Walk", "res/models/robot.Walk.anim.desc");
	const played_world robots(*this, "res/levels/robots.desc");
	BOOST_TEST(robots.plays(0xc0, "res://models/robot.Walk.anim.desc"));
	BOOST_TEST(robots.x_of({ 0xc0 }) > 0.0f);
	BOOST_TEST(robots.x_of({ 0xc0, 0xa1, 0xa2 }) == 0.0f);
}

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
