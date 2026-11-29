#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "edt_node_patch.h"
#include "edt_scene_document.h"
#include <snk/scene/level/scn_level_desc.h>
#include <snk/ecs/ecs_event.hpp>
#include <snk/scene/level/scn_node_index.h>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/level/scn_world_desc.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_model.h>
#include <snk/scene/level/scn_screen_anchor.h>
#include <snk/scene/scn_animated_trs.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_timeline_binding.h>
#include <snk/scene/scn_timeline_desc.h>
#include <snk/scene/scn_timeline_player.h>
#include <glm/glm.hpp>
#include <boost/json/array.hpp>
#include <cstddef>
#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <span>
#include <string>
#include <vector>

// #1190: a field edit of one node reaches its live entity without a rebuild of the world, and what it gives equals what a
// rebuild of the same descs gives.

namespace {

using prefab_node = scn::prefab_desc::prefab_node;

constexpr std::uint64_t CAM_ID = 0xc1;
constexpr std::uint64_t BOX_ID = 0xc2;

constexpr const char* WORLD = R"({
	"__type": "world_desc", "__version": 5, "name": "w0", "systems": [],
	"children": [
		{ "__id": "00000000000000c1", "name": "Cam",
		  "components": { "camera_desc": { "__type": "camera_desc", "__version": 2, "fov": 70.0 } } },
		{ "__id": "00000000000000c2", "name": "Box" }
	]
})";

constexpr const char* PREFAB = R"({ "__type": "prefab_desc", "__version": 5, "name": "rig", "children": [ { "__id": "00000000000000f1", "name": "leg" } ] })";

struct patch_fixture : test_util::scene_env
{
	patch_fixture()
	{
		put("rig.prefab.desc", PREFAB);
		auto loaded = load<scn::world_desc>(put("w0.desc", WORLD));
		BOOST_REQUIRE(loaded);
		world = *loaded;
		scene.world_descs.push_back(world);
		scene.world_names.emplace_back("w0");
		scene.active_world_idx = 0;
		scene.reset_history();
		scene.mark_clean();
		scene.set_pusher([this] { ++pushes; return true; });
		scene.set_world_reloader([this](std::size_t) { ++reloads; return true; });
		root = reg.create();
		scn::spawn_world(*assembler, reg, root, scene.world_descs[0], "w0", res::tag{});
	}

	static prefab_node* node_of(scn::world_desc& desc, std::uint64_t id)
	{
		for (auto& child : desc.get_root().children) {
			if (child.node_id == id) return &child;
		}
		return nullptr;
	}

	prefab_node& node(std::uint64_t id) { return *node_of(scene.world_descs[0], id); }

	entt::entity live(entt::registry& from, std::uint64_t id)
	{
		const std::vector<std::uint64_t> path{ id };
		return scn::node_index::get(from).find(path);
	}

	void edit_fov(float fov) { node(CAM_ID).components["camera_desc"].overrides["fov"] = fov; }

	void install_patcher(bool result)
	{
		scene.set_node_patcher([this, result](std::span<const edt::scene_node_edit> edits) {
			++patches;
			last_edits.assign(edits.begin(), edits.end());
			return result;
		});
	}

	scn::world_desc world;
	edt::scene_document scene;
	entt::registry reg;
	entt::entity root = entt::null;
	int pushes = 0;
	int reloads = 0;
	int patches = 0;
	std::vector<edt::scene_node_edit> last_edits;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtNodePatch, patch_fixture)

BOOST_AUTO_TEST_CASE(AFieldEdit_GivesWhatARebuildGives_OnTheSameEntity)
{
	const entt::entity cam = live(reg, CAM_ID);
	BOOST_REQUIRE(reg.valid(cam));
	const std::size_t entities_before = reg.storage<entt::entity>().size();

	edit_fov(40.f);
	node(CAM_ID).position = { 1.f, 2.f, 3.f };
	node(CAM_ID).has_transform = true;
	node(CAM_ID).name = "Eye";
	const edt::scene_node_edit edit{ 0, CAM_ID, true, true, { "camera_desc" } };
	BOOST_REQUIRE(edt::patch_live_nodes(scene.world_descs[0], reg, *assembler, std::span(&edit, 1)));

	entt::registry rebuilt;
	const auto rebuilt_root = rebuilt.create();
	scn::spawn_world(*assembler, rebuilt, rebuilt_root, scene.world_descs[0], "w0", res::tag{});
	const entt::entity fresh = live(rebuilt, CAM_ID);
	BOOST_REQUIRE(rebuilt.valid(fresh));

	BOOST_TEST((live(reg, CAM_ID) == cam));
	BOOST_TEST(reg.storage<entt::entity>().size() == entities_before);
	BOOST_TEST(reg.get<scn::camera_component>(cam).fov == rebuilt.get<scn::camera_component>(fresh).fov);
	BOOST_TEST(reg.get<scn::camera_component>(cam).fov == 40.f);
	BOOST_TEST((reg.get<scn::local_transform>(cam).local == rebuilt.get<scn::local_transform>(fresh).local));
	BOOST_TEST(reg.get<scn::name_component>(cam).name == rebuilt.get<scn::name_component>(fresh).name);
}

// The descs of the document are the source of truth (a push reloads the world from them, a save writes them): a patch
// never writes anywhere else, so every later rebuild, hot reload and save must still see what it applied.
BOOST_AUTO_TEST_CASE(APatchedField_SurvivesAHotReloadOfItsParentDesc_ARebuild_AndIsSaved)
{
	const res::tag lens_tag = put("lens.desc", R"({ "__type": "camera_desc", "fov": 30.0 })");
	scn::prefab_desc::prefab_comp_node lens;
	lens.type_name = "camera_desc";
	lens.parent_desc = require_loaded<desc::desc_base>(lens_tag);
	lens.overrides["fov"] = 50.0;
	node(BOX_ID).components["lens"] = lens;

	entt::registry live_reg;
	const auto live_root = live_reg.create();
	scn::spawn_world(*assembler, live_reg, live_root, scene.world_descs[0], "w0", res::tag{});
	const entt::entity box = live(live_reg, BOX_ID);
	BOOST_REQUIRE(live_reg.valid(box));
	BOOST_TEST(live_reg.get<scn::camera_component>(box).fov == 50.f);

	node(BOX_ID).components["lens"].overrides["fov"] = 65.0;
	const edt::scene_node_edit edit{ 0, BOX_ID, false, false, { "lens" } };
	BOOST_REQUIRE(edt::patch_live_nodes(scene.world_descs[0], live_reg, *assembler, std::span(&edit, 1)));
	BOOST_TEST(live_reg.get<scn::camera_component>(box).fov == 65.f);

	put("lens.desc", R"({ "__type": "camera_desc", "fov": 31.0 })");
	rs->signal_changed(lens_tag);
	pump();
	assembler->trigger_hot_reload_for_component(live_reg, require_loaded<desc::desc_base>(lens_tag));
	BOOST_TEST(live_reg.get<scn::camera_component>(box).fov == 65.f);

	entt::registry rebuilt;
	const auto rebuilt_root = rebuilt.create();
	scn::spawn_world(*assembler, rebuilt, rebuilt_root, scene.world_descs[0], "w0", res::tag{});
	BOOST_TEST(rebuilt.get<scn::camera_component>(live(rebuilt, BOX_ID)).fov == 65.f);

	// Boost.JSON writes 65.0 as 6.5E1: the saved value is read back as a number, not searched as text.
	const auto saved = scn::level_desc::build_json("lvl", scene.world_descs, *descs);
	const auto saved_text = boost::json::serialize(saved);
	const auto reread = boost::json::parse(saved_text);
	const auto& children = reread.at("worlds").as_array().at(0).as_object().at("children").as_array();
	const auto saved_box = std::ranges::find_if(children, [](const boost::json::value& child) {
		return child.as_object().at("__id").as_string() == "00000000000000c2";
	});
	BOOST_REQUIRE(saved_box != children.end());
	BOOST_TEST(saved_box->at("components").at("lens").at("fov").to_number<double>() == 65.0);
}

BOOST_AUTO_TEST_CASE(ANodeWithAComponentThatMayBeAPrefabRef_IsNeverPatched_EvenForItsTransform)
{
	scn::prefab_desc::prefab_comp_node untyped;
	untyped.parent_desc = require_loaded<desc::desc_base>(res::tag{ "memory://t/rig.prefab.desc" });
	node(BOX_ID).components["ref"] = untyped;
	const entt::entity box = live(reg, BOX_ID);
	const glm::mat4 before = reg.get<scn::local_transform>(box).local;
	node(BOX_ID).position = { 4.f, 0.f, 0.f };
	node(BOX_ID).has_transform = true;
	const edt::scene_node_edit edit{ 0, BOX_ID, true, false, {} };
	BOOST_TEST(!edt::patch_live_nodes(scene.world_descs[0], reg, *assembler, std::span(&edit, 1)));
	BOOST_TEST((reg.get<scn::local_transform>(box).local == before));
}

BOOST_AUTO_TEST_CASE(ARecordOfAnAncestor_StopsThePatchOfAFieldOfItsDescendant)
{
	node(BOX_ID).children.push_back([] {
		prefab_node child;
		child.name = "Inner";
		child.node_id = 0xc4;
		child.components["camera_desc"].type_name = "camera_desc";
		child.components["camera_desc"].overrides["fov"] = 70.0;
		return child;
	}());
	entt::registry deep;
	const auto deep_root = deep.create();
	scn::spawn_world(*assembler, deep, deep_root, scene.world_descs[0], "w0", res::tag{});
	const std::vector<std::uint64_t> inner_path{ BOX_ID, 0xc4 };
	const entt::entity inner = scn::node_index::get(deep).find(inner_path);
	BOOST_REQUIRE(deep.valid(inner));

	node(BOX_ID).children[0].components["camera_desc"].overrides["fov"] = 33.0;
	const edt::scene_node_edit edit{ 0, 0xc4, false, false, { "camera_desc" } };
	BOOST_TEST(edt::patch_live_nodes(scene.world_descs[0], deep, *assembler, std::span(&edit, 1)));

	scn::override_record record;
	record.component = "camera_desc";
	record.path = "/fov";
	record.value = 10.0;
	node(BOX_ID).overrides.push_back(record);
	node(BOX_ID).children[0].components["camera_desc"].overrides["fov"] = 34.0;
	BOOST_TEST(!edt::patch_live_nodes(scene.world_descs[0], deep, *assembler, std::span(&edit, 1)));
	BOOST_TEST(deep.get<scn::camera_component>(inner).fov == 33.f);
}

BOOST_AUTO_TEST_CASE(OnlyAllowlistedComponentTypesArePatched_AMeshNodeFallsBackToARebuild)
{
	const entt::entity box = live(reg, BOX_ID);
	scn::prefab_desc::prefab_comp_node mesh;
	mesh.type_name = "mesh_node_desc";
	mesh.overrides["material"] = "";
	node(BOX_ID).components["mesh"] = mesh;
	const edt::scene_node_edit edit{ 0, BOX_ID, false, false, { "mesh" } };
	BOOST_TEST(!edt::patch_live_nodes(scene.world_descs[0], reg, *assembler, std::span(&edit, 1)));
	BOOST_TEST(!reg.all_of<scn::camera_component>(box));
}

BOOST_AUTO_TEST_CASE(ATransformPatch_AnnouncesTheEntity_SoTheTransformSystemMovesItsChildren)
{
	entt::registry with_events;
	with_events.ctx().emplace<ecs::event<scn::transform_updated>>();
	const auto events_root = with_events.create();
	scn::spawn_world(*assembler, with_events, events_root, scene.world_descs[0], "w0", res::tag{});
	auto& events = with_events.ctx().get<ecs::event<scn::transform_updated>>();
	events.clear();
	const entt::entity cam = live(with_events, CAM_ID);

	node(CAM_ID).position = { 0.f, 1.f, 0.f };
	node(CAM_ID).has_transform = true;
	const edt::scene_node_edit edit{ 0, CAM_ID, true, false, {} };
	BOOST_REQUIRE(edt::patch_live_nodes(scene.world_descs[0], with_events, *assembler, std::span(&edit, 1)));
	BOOST_TEST((std::find(events.begin(), events.end(), cam) != events.end()));
}

BOOST_AUTO_TEST_CASE(APatcherThatThrows_IsFollowedByARebuild)
{
	scene.set_node_patcher([this](std::span<const edt::scene_node_edit>) -> bool {
		++patches;
		throw std::runtime_error("boom");
	});
	edit_fov(35.f);
	scene.commit("Edit node");
	BOOST_TEST(patches == 1);
	BOOST_TEST(pushes == 1);
}

BOOST_AUTO_TEST_CASE(AScreenAnchorField_GivesWhatARebuildGives)
{
	scn::prefab_desc::prefab_comp_node anchor;
	anchor.type_name = "screen_anchor_desc";
	anchor.overrides["target_context"] = "w0";
	node(BOX_ID).components["marker"] = anchor;
	entt::registry marked;
	const auto marked_root = marked.create();
	scn::spawn_world(*assembler, marked, marked_root, scene.world_descs[0], "w0", res::tag{});
	const entt::entity box = live(marked, BOX_ID);
	BOOST_REQUIRE(marked.all_of<scn::screen_anchor_component>(box));

	node(BOX_ID).components["marker"].overrides["target_context"] = "other";
	node(BOX_ID).components["marker"].overrides["offset"] = boost::json::array{ 1.0, 2.0, 3.0 };
	const edt::scene_node_edit edit{ 0, BOX_ID, false, false, { "marker" } };
	BOOST_REQUIRE(edt::patch_live_nodes(scene.world_descs[0], marked, *assembler, std::span(&edit, 1)));

	entt::registry rebuilt;
	const auto rebuilt_root = rebuilt.create();
	scn::spawn_world(*assembler, rebuilt, rebuilt_root, scene.world_descs[0], "w0", res::tag{});
	const auto& patched = marked.get<scn::screen_anchor_component>(box);
	const auto& fresh = rebuilt.get<scn::screen_anchor_component>(live(rebuilt, BOX_ID));
	BOOST_TEST((patched.offset == fresh.offset));
	BOOST_TEST((patched.offset == glm::vec3{ 1.f, 2.f, 3.f }));
	BOOST_TEST((patched.target == fresh.target));
}

// A field edit of a timeline player is patched (it registers a patcher). A patch first ends every preview of the world
// through the release of #1472 PR 3a, so the previewed node is back at its rest pose, without animated_trs; the player is
// then spawned again, at time 0 with the preview off (#1539).
BOOST_AUTO_TEST_CASE(ATimelinePlayerField_IsPatched_AfterThePreviewPutTheNodeBack)
{
	const res::tag clip = put("moves.anim.desc", R"({"__type":"timeline_desc","duration":1.0,"wrap":"loop","tracks":[
		{"target":[],"component":"transform","path":"/position","type":"vec3","times":[0.0,1.0],"values":[0,0,0,4,0,0]}]})");
	const auto held = require_loaded<scn::timeline_desc>(clip);
	BOOST_REQUIRE(held.is_ready());
	scn::component_catalog catalog;
	scn::register_engine_components(catalog);

	scn::prefab_desc::prefab_comp_node player;
	player.type_name = "timeline_player_desc";
	player.overrides["clip"] = clip.string();
	node(BOX_ID).components["player"] = player;
	entt::registry live_world;
	const auto root = live_world.create();
	scn::spawn_world(*assembler, live_world, root, scene.world_descs[0], "w0", res::tag{});
	scn::attach_timeline_services(live_world, { &catalog, rs.get(), descs.get(), nullptr });
	const entt::entity box = live(live_world, BOX_ID);
	BOOST_REQUIRE(live_world.all_of<scn::timeline_player>(box));
	const glm::mat4 rest = live_world.get<scn::local_transform>(box).local;

	live_world.get<scn::timeline_player>(box).preview = true;
	scn::timeline_frame frame;
	frame.dt = 0.25f;
	frame.unscaled_dt = 0.25f;
	frame.editing = true;
	scn::timeline_frame_output out;
	scn::update_timeline_players(live_world, frame, out);
	ecs::event<scn::transform_updated> updated;
	scn::finish_transforms(live_world, updated);
	BOOST_REQUIRE(live_world.all_of<scn::animated_trs>(box));
	BOOST_REQUIRE((live_world.get<scn::local_transform>(box).local != rest));

	node(BOX_ID).components["player"].overrides["speed"] = 2.0;
	const edt::scene_node_edit edit{ 0, BOX_ID, false, false, { "player" } };
	BOOST_REQUIRE(edt::patch_live_nodes(scene.world_descs[0], live_world, *assembler, std::span(&edit, 1)));
	BOOST_TEST(!live_world.all_of<scn::animated_trs>(box));
	BOOST_TEST((live_world.get<scn::local_transform>(box).local == rest));
	const auto& patched = live_world.get<scn::timeline_player>(box);
	BOOST_TEST(patched.speed == 2.f);
	BOOST_TEST(!patched.preview);
	BOOST_TEST(patched.time == 0.0);
	BOOST_TEST(patched.clip.string() == clip.string());
	node(BOX_ID).components.erase("player");
}

// A transform edit of a node during a preview of its position: the preview ends first, so the edit stays in the ECS and
// nothing of the preview writes over it on the next frame.
BOOST_AUTO_TEST_CASE(ATransformEditDuringAPreview_EndsThePreview_AndTheEditStays)
{
	const res::tag clip = put("moves.anim.desc", R"({"__type":"timeline_desc","duration":1.0,"wrap":"loop","tracks":[
		{"target":[],"component":"transform","path":"/position","type":"vec3","times":[0.0,1.0],"values":[0,0,0,4,0,0]}]})");
	const auto held = require_loaded<scn::timeline_desc>(clip);
	BOOST_REQUIRE(held.is_ready());
	scn::component_catalog catalog;
	scn::register_engine_components(catalog);

	scn::prefab_desc::prefab_comp_node player;
	player.type_name = "timeline_player_desc";
	player.overrides["clip"] = clip.string();
	node(BOX_ID).components["player"] = player;
	entt::registry live_world;
	const auto root = live_world.create();
	scn::spawn_world(*assembler, live_world, root, scene.world_descs[0], "w0", res::tag{});
	scn::attach_timeline_services(live_world, { &catalog, rs.get(), descs.get(), nullptr });
	const entt::entity box = live(live_world, BOX_ID);
	live_world.get<scn::timeline_player>(box).preview = true;
	scn::timeline_frame frame;
	frame.dt = 0.25f;
	frame.unscaled_dt = 0.25f;
	frame.editing = true;
	scn::timeline_frame_output out;
	ecs::event<scn::transform_updated> updated;
	scn::update_timeline_players(live_world, frame, out);
	scn::finish_transforms(live_world, updated);
	BOOST_REQUIRE(live_world.all_of<scn::animated_trs>(box));

	node(BOX_ID).position = { 0.f, 5.f, 0.f };
	node(BOX_ID).has_transform = true;
	const edt::scene_node_edit edit{ 0, BOX_ID, true, false, {} };
	BOOST_REQUIRE(edt::patch_live_nodes(scene.world_descs[0], live_world, *assembler, std::span(&edit, 1)));
	BOOST_TEST(!live_world.get<scn::timeline_player>(box).preview);
	BOOST_TEST(!live_world.all_of<scn::animated_trs>(box));
	scn::update_timeline_players(live_world, frame, out);
	scn::finish_transforms(live_world, updated);
	const glm::mat4& local = live_world.get<scn::local_transform>(box).local;
	BOOST_TEST(local[3].y == 5.f);
	BOOST_TEST(local[3].x == 0.f);
	node(BOX_ID).components.erase("player");
}

BOOST_AUTO_TEST_CASE(ASkyboxAnObjectAndAnAnchor_GiveWhatARebuildGives)
{
	for (const char* type : { "skybox_desc", "object_desc", "anchor_desc" }) {
		scn::prefab_desc::prefab_comp_node comp;
		comp.type_name = type;
		node(BOX_ID).components["thing"] = comp;
		entt::registry patched;
		const auto patched_root = patched.create();
		scn::spawn_world(*assembler, patched, patched_root, scene.world_descs[0], "w0", res::tag{});
		const entt::entity box = live(patched, BOX_ID);
		patched.clear<scn::object_component>();
		patched.clear<scn::scene_anchor_component>();
		patched.clear<scn::sky_component>();
		const edt::scene_node_edit edit{ 0, BOX_ID, false, false, { "thing" } };
		BOOST_REQUIRE(edt::patch_live_nodes(scene.world_descs[0], patched, *assembler, std::span(&edit, 1)));

		entt::registry rebuilt;
		const auto rebuilt_root = rebuilt.create();
		scn::spawn_world(*assembler, rebuilt, rebuilt_root, scene.world_descs[0], "w0", res::tag{});
		const entt::entity fresh = live(rebuilt, BOX_ID);
		BOOST_TEST(patched.all_of<scn::object_component>(box) == rebuilt.all_of<scn::object_component>(fresh));
		BOOST_TEST(patched.all_of<scn::scene_anchor_component>(box) == rebuilt.all_of<scn::scene_anchor_component>(fresh));
		BOOST_TEST(patched.all_of<scn::sky_component>(box) == rebuilt.all_of<scn::sky_component>(fresh));
		BOOST_TEST(patched.all_of<scn::renderable>(box) == rebuilt.all_of<scn::renderable>(fresh));
		node(BOX_ID).components.erase("thing");
	}
}

BOOST_AUTO_TEST_CASE(ATypeThatReadsOtherNodesOrKeepsStaleStateIsStillRebuilt)
{
	const entt::entity box = live(reg, BOX_ID);
	for (const char* type : { "mesh_node_desc", "skinning_desc", "skin_weights_desc", "bone_desc", "animation_controller_desc",
			"animated_node_desc", "animation_collection_desc" }) {
		scn::prefab_desc::prefab_comp_node comp;
		comp.type_name = type;
		node(BOX_ID).components["thing"] = comp;
		const edt::scene_node_edit edit{ 0, BOX_ID, false, false, { "thing" } };
		BOOST_TEST(!edt::patch_live_nodes(scene.world_descs[0], reg, *assembler, std::span(&edit, 1)));
		node(BOX_ID).components.erase("thing");
	}
	BOOST_TEST(reg.valid(box));
}

BOOST_AUTO_TEST_CASE(AnEditOfANodeThatIsNotLive_TouchesNothing_AndIsRefused)
{
	const entt::entity cam = live(reg, CAM_ID);
	edit_fov(40.f);
	const std::vector<edt::scene_node_edit> edits{
		{ 0, CAM_ID, false, false, { "camera_desc" } },
		{ 0, 0xdead, true, false, {} },
	};
	BOOST_TEST(!edt::patch_live_nodes(scene.world_descs[0], reg, *assembler, edits));
	BOOST_TEST(reg.get<scn::camera_component>(cam).fov == 70.f);
}

BOOST_AUTO_TEST_CASE(AFieldEditOfAComponent_GoesToThePatcher_NotToThePusher)
{
	install_patcher(true);
	edit_fov(35.f);
	scene.commit("Edit node");
	BOOST_TEST(patches == 1);
	BOOST_TEST(pushes == 0);
	BOOST_REQUIRE(last_edits.size() == 1u);
	BOOST_TEST(last_edits[0].id == CAM_ID);
	BOOST_TEST(!last_edits[0].transform);
	BOOST_TEST((last_edits[0].components == std::vector<std::string>{ "camera_desc" }));
	BOOST_TEST(scene.is_dirty());
}

BOOST_AUTO_TEST_CASE(ATransformEdit_IsAFieldEdit)
{
	install_patcher(true);
	node(BOX_ID).position = { 0.f, 5.f, 0.f };
	node(BOX_ID).has_transform = true;
	scene.commit("Move entity");
	BOOST_TEST(patches == 1);
	BOOST_TEST(pushes == 0);
	BOOST_REQUIRE(last_edits.size() == 1u);
	BOOST_TEST(last_edits[0].transform);
}

BOOST_AUTO_TEST_CASE(APatcherThatRefuses_LeavesTheRebuildToThePusher)
{
	install_patcher(false);
	edit_fov(35.f);
	scene.commit("Edit node");
	BOOST_TEST(patches == 1);
	BOOST_TEST(pushes == 1);
}

BOOST_AUTO_TEST_CASE(AStructuralEdit_IsNeverPatched)
{
	install_patcher(true);
	prefab_node added;
	added.name = "New";
	added.node_id = 0xc3;
	scene.world_descs[0].get_root().children.push_back(added);
	scene.commit("Create entity");
	BOOST_TEST(patches == 0);
	BOOST_TEST(pushes == 1);
}

BOOST_AUTO_TEST_CASE(AddingOrRemovingAComponent_IsStructural)
{
	install_patcher(true);
	scn::prefab_desc::prefab_comp_node extra;
	extra.type_name = "camera_desc";
	node(BOX_ID).components["camera_desc"] = extra;
	scene.commit("Add component");
	BOOST_TEST(patches == 0);
	BOOST_TEST(pushes == 1);
}

BOOST_AUTO_TEST_CASE(ANodeThatInstantiatesAPrefab_IsAlwaysRebuilt_EvenForItsTransform)
{
	install_patcher(true);
	scn::prefab_desc::prefab_comp_node instance;
	instance.type_name = "prefab_desc";
	instance.parent_desc = require_loaded<desc::desc_base>(res::tag{ "memory://t/rig.prefab.desc" });
	node(BOX_ID).components["inst"] = instance;
	scene.commit("Add instance");
	BOOST_REQUIRE(pushes == 1);

	node(BOX_ID).position = { 3.f, 0.f, 0.f };
	node(BOX_ID).has_transform = true;
	scene.commit("Move entity");
	BOOST_TEST(patches == 0);
	BOOST_TEST(pushes == 2);
}

BOOST_AUTO_TEST_CASE(AnEditOfAWorldThatIsNotActive_IsRebuiltNotPatched)
{
	scene.world_descs.push_back(scene.world_descs[0]);
	scene.world_names.emplace_back("w1");
	scene.reset_history();
	install_patcher(true);
	scene.world_descs[1].get_root().children[0].components["camera_desc"].overrides["fov"] = 20.f;
	scene.commit("Edit node");
	BOOST_TEST(patches == 0);
	BOOST_TEST(reloads == 1);
}

BOOST_AUTO_TEST_CASE(WhileEditsAreLocked_NothingIsPatched)
{
	install_patcher(true);
	scene.set_edits_locked(true);
	edit_fov(35.f);
	scene.commit("Edit node");
	BOOST_TEST(patches == 0);
	BOOST_TEST(pushes == 0);
}

BOOST_AUTO_TEST_SUITE_END()
