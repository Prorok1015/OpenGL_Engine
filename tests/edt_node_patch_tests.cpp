#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "edt_node_patch.h"
#include "edt_scene_document.h"
#include "scn_redraw_observers.h"
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/level/scn_world_display.h>
#include <snk/scene/level/scn_level_desc.h>
#include <snk/ecs/ecs_event.hpp>
#include <snk/scene/level/scn_hot_reload_manager.h>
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
#include <snk/scene/scn_text.h>
#include <glm/glm.hpp>
#include <boost/json/array.hpp>
#include <cstddef>
#include <format>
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
constexpr std::uint64_t INST_ID = 0xc5;
constexpr std::uint64_t MESH_ID = 0xe1;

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

	// A node INST_ID of the world that instantiates a prefab with one mesh node MESH_ID (material a), live in `deep`.
	static std::string prefab_with(std::string_view components)
	{
		return std::format(R"({{ "__type": "prefab_desc", "__version": 5, "name": "model", "children": [
			{{ "__id": "00000000000000e1", "name": "mesh", "components": {} }} ] }})", components);
	}

	static std::string mesh_component(std::string_view material, int vx_end = 3)
	{
		return std::format(R"({{ "mesh": {{ "__type": "mesh_node_desc", "vx_end": {}, "ind_end": 3, "material": {} }} }})", vx_end, material);
	}

	void put_materials()
	{
		put("a.mat.desc", R"({ "__type": "material_desc" })");
		put("b.mat.desc", R"({ "__type": "material_desc", "queue": "transparent" })");
	}

	void add_instance_of(std::uint64_t id, std::string_view prefab)
	{
		prefab_node instance;
		instance.name = "Inst";
		instance.node_id = id;
		instance.components["inst"].type_name = "prefab_desc";
		instance.components["inst"].parent_desc = require_loaded<desc::desc_base>(tag_of(prefab));
		scene.world_descs[0].get_root().children.push_back(instance);
		scene.commit("Add instance");
		rebuild_deep();
	}

	void add_material_instance(std::string_view components = {})
	{
		put_materials();
		put("model.prefab.desc", prefab_with(components.empty() ? mesh_component(R"("memory://t/a.mat.desc")") : std::string{ components }));
		add_instance_of(INST_ID, "model.prefab.desc");
	}

	struct mesh_state
	{
		res::tag material;
		bool dirty = false;
		std::size_t vx_end = 0;
		bool tracker = false;
		std::vector<std::string> tracked;
		std::size_t instance_records = 0;
	};

	mesh_state state_of(entt::registry& from, std::uint64_t inst = INST_ID)
	{
		mesh_state out;
		const entt::entity mesh = scn::node_index::get(from).find(std::vector<std::uint64_t>{ inst, MESH_ID });
		BOOST_REQUIRE(from.valid(mesh));
		out.material = from.get<scn::material_desc_component>(mesh).mlt_desc.get_tag();
		out.dirty = from.get<scn::material_desc_component>(mesh).dirty;
		out.vx_end = from.get<scn::mesh_component>(mesh).mesh.vx_end;
		if (const auto* tracker = from.try_get<scn::component_tracker>(mesh)) {
			out.tracker = true;
			for (const auto& [key, tracked] : tracker->tracked_components) out.tracked.push_back(key);
			std::sort(out.tracked.begin(), out.tracked.end());
		}
		const entt::entity holder = scn::node_index::get(from).find(std::vector<std::uint64_t>{ inst });
		if (const auto* instance = from.try_get<scn::prefab_instance>(holder)) {
			out.instance_records = instance->local_overrides.overrides.size();
		}
		return out;
	}

	// What the live world holds of the mesh and of its instance node is what a fresh build of the same descs holds.
	void expect_rebuild_parity(std::uint64_t inst = INST_ID)
	{
		entt::registry rebuilt;
		const auto rebuilt_root = rebuilt.create();
		scn::spawn_world(*assembler, rebuilt, rebuilt_root, scene.world_descs[0], "w0", res::tag{});
		pump();
		const mesh_state fresh = state_of(rebuilt, inst);
		const mesh_state live_state = state_of(deep, inst);
		BOOST_TEST((live_state.material == fresh.material));
		BOOST_TEST(live_state.dirty == fresh.dirty);
		BOOST_TEST(live_state.vx_end == fresh.vx_end);
		BOOST_TEST(live_state.tracker == fresh.tracker);
		BOOST_TEST(live_state.tracked == fresh.tracked, boost::test_tools::per_element());
		BOOST_TEST(live_state.instance_records == fresh.instance_records);
	}

	void rebuild_deep()
	{
		deep.clear();
		deep_root = deep.create();
		scn::spawn_world(*assembler, deep, deep_root, scene.world_descs[0], "w0", res::tag{});
		pump();
	}

	static boost::json::value json_of(std::string_view text) { return boost::json::parse(text); }

	static scn::override_record material_record(std::string_view tag)
	{
		scn::override_record record;
		record.target = { MESH_ID };
		record.component = "mesh";
		record.path = "/material";
		record.value = std::string{ tag };
		return record;
	}

	entt::entity deep_mesh() { return scn::node_index::get(deep).find(std::vector<std::uint64_t>{ INST_ID, MESH_ID }); }

	res::tag material_tag(entt::registry& from, entt::entity entity)
	{
		return from.get<scn::material_desc_component>(entity).mlt_desc.get_tag();
	}

	void patch_deep_through_the_scene()
	{
		scene.set_node_patcher([this](std::span<const edt::scene_node_edit> edits) {
			++patches;
			last_edits.assign(edits.begin(), edits.end());
			return edt::patch_live_nodes(scene.world_descs[0], deep, *assembler, edits);
		});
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
	entt::registry deep;
	entt::entity deep_root = entt::null;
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

BOOST_AUTO_TEST_CASE(ACameraPipelineField_IsPatched)
{
	scn::prefab_desc::prefab_comp_node view;
	view.type_name = "camera_pipeline_desc";
	view.overrides["cull_mask"] = 3;
	node(BOX_ID).components["view"] = view;
	entt::registry live_world;
	const auto root = live_world.create();
	scn::spawn_world(*assembler, live_world, root, scene.world_descs[0], "w0", res::tag{});
	const entt::entity box = live(live_world, BOX_ID);
	BOOST_REQUIRE(live_world.all_of<scn::camera_pipeline>(box));

	node(BOX_ID).components["view"].overrides["cull_mask"] = 9;
	node(BOX_ID).components["view"].overrides["pipeline"] = "res://p.pipeline.desc";
	const edt::scene_node_edit edit{ 0, BOX_ID, false, false, { "view" } };
	BOOST_REQUIRE(edt::patch_live_nodes(scene.world_descs[0], live_world, *assembler, std::span(&edit, 1)));
	BOOST_TEST(live_world.get<scn::camera_pipeline>(box).cull_mask.raw() == 9u);
	BOOST_TEST(live_world.get<scn::camera_pipeline>(box).pipeline.view() == "res://p.pipeline.desc");
}

// #1626: an edit of the Inspector, and its undo, which push the same patch, wake a camera drawn on request.
BOOST_AUTO_TEST_CASE(AnEditedComponent_AsksForARedraw)
{
	scn::prefab_desc::prefab_comp_node light;
	light.type_name = "directional_light_desc";
	node(BOX_ID).components["light"] = light;
	entt::registry live_world;
	scn::detail::attach_redraw_observers(live_world);
	const auto root = live_world.create();
	scn::spawn_world(*assembler, live_world, root, scene.world_descs[0], "w0", res::tag{});
	const entt::entity box = live(live_world, BOX_ID);
	BOOST_REQUIRE(live_world.all_of<scn::directional_light>(box));
	auto& view = live_world.emplace<scn::camera_pipeline>(live(live_world, CAM_ID));
	view.redraw = false;

	node(BOX_ID).components["light"].overrides["diffuse"] = boost::json::array{ 1.0, 0.0, 0.0 };
	const edt::scene_node_edit edit{ 0, BOX_ID, false, false, { "light" } };
	BOOST_REQUIRE(edt::patch_live_nodes(scene.world_descs[0], live_world, *assembler, std::span(&edit, 1)));
	BOOST_TEST(live_world.get<scn::camera_pipeline>(live(live_world, CAM_ID)).redraw);
}

// #1658: an edit of the text or its font is seen at once, without a rebuild of the world.
BOOST_AUTO_TEST_CASE(ATextField_IsPatched_AndGivesWhatARebuildGives)
{
	scn::prefab_desc::prefab_comp_node label;
	label.type_name = "text_desc";
	label.overrides["text"] = "before";
	label.overrides["size"] = 2.0;
	label.overrides["box"] = boost::json::array{ 5.0, 6.0 };
	node(BOX_ID).components["label"] = label;
	entt::registry live_world;
	const auto root = live_world.create();
	scn::spawn_world(*assembler, live_world, root, scene.world_descs[0], "w0", res::tag{});
	const entt::entity box = live(live_world, BOX_ID);
	BOOST_REQUIRE(live_world.all_of<scn::text_component>(box));

	auto& edited = node(BOX_ID).components["label"].overrides;
	edited["text"] = "after";
	edited["font"] = "res://fonts/other.font.desc";
	// Back to the default: nothing of the old value stays.
	edited.erase("box");
	const edt::scene_node_edit edit{ 0, BOX_ID, false, false, { "label" } };
	BOOST_REQUIRE(edt::patch_live_nodes(scene.world_descs[0], live_world, *assembler, std::span(&edit, 1)));

	entt::registry rebuilt;
	const auto rebuilt_root = rebuilt.create();
	scn::spawn_world(*assembler, rebuilt, rebuilt_root, scene.world_descs[0], "w0", res::tag{});
	BOOST_TEST((live(live_world, BOX_ID) == box));
	const auto& patched = live_world.get<scn::text_component>(box);
	const auto& fresh = rebuilt.get<scn::text_component>(live(rebuilt, BOX_ID));
	BOOST_TEST(patched.text == "after");
	BOOST_TEST(patched.text == fresh.text);
	BOOST_TEST((patched.font == fresh.font));
	BOOST_TEST(patched.font.view() == "res://fonts/other.font.desc");
	BOOST_TEST(patched.size == fresh.size);
	BOOST_TEST((patched.box == fresh.box));
	BOOST_TEST((patched.box == glm::vec2{ 0.f }));
}

BOOST_AUTO_TEST_CASE(AWorldDisplayField_IsPatched)
{
	scn::prefab_desc::prefab_comp_node display;
	display.type_name = "world_display_desc";
	display.overrides["world"] = "hud";
	display.overrides["anchors"] = boost::json::object{ { "min", boost::json::array{ 0.5, 0.5 } } };
	node(BOX_ID).components["display"] = display;
	entt::registry live_world;
	const auto root = live_world.create();
	scn::spawn_world(*assembler, live_world, root, scene.world_descs[0], "w0", res::tag{});
	const entt::entity box = live(live_world, BOX_ID);
	BOOST_REQUIRE(live_world.all_of<scn::world_display>(box));
	BOOST_TEST(live_world.get<scn::world_display>(box).world == "hud");

	node(BOX_ID).components["display"].overrides["output"] = "screen";
	node(BOX_ID).components["display"].overrides["z"] = 4;
	const edt::scene_node_edit edit{ 0, BOX_ID, false, false, { "display" } };
	BOOST_REQUIRE(edt::patch_live_nodes(scene.world_descs[0], live_world, *assembler, std::span(&edit, 1)));
	BOOST_CHECK(live_world.get<scn::world_display>(box).output == scn::display_output::screen);
	BOOST_TEST(live_world.get<scn::world_display>(box).z == 4);
	BOOST_TEST(live_world.get<scn::world_display>(box).anchors.has_value());

	node(BOX_ID).components["display"].overrides.erase("anchors");
	node(BOX_ID).components["display"].overrides.erase("world");
	BOOST_REQUIRE(edt::patch_live_nodes(scene.world_descs[0], live_world, *assembler, std::span(&edit, 1)));
	BOOST_TEST(!live_world.get<scn::world_display>(box).anchors.has_value());
	BOOST_TEST(live_world.get<scn::world_display>(box).world.empty());
	BOOST_TEST(live_world.get<scn::world_display>(box).z == 4);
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

BOOST_AUTO_TEST_CASE(APreviewOfADraggedField_IsDrawn_AndCommitsNothing)
{
	scene.set_node_patcher([this](std::span<const edt::scene_node_edit> edits) {
		++patches;
		return edt::patch_live_nodes(scene.world_descs[0], reg, *assembler, edits);
	});
	const std::uint64_t generation = scene.desc_generation;

	edit_fov(40.f);
	BOOST_TEST(scene.preview(node(CAM_ID), false, { "camera_desc" }));
	BOOST_TEST(reg.get<scn::camera_component>(live(reg, CAM_ID)).fov == 40.f);
	BOOST_TEST(scene.desc_generation == generation);
	BOOST_TEST(!scene.is_dirty());
	BOOST_TEST(pushes == 0);

	const prefab_node elsewhere = node(CAM_ID);
	BOOST_TEST(!scene.preview(elsewhere, false, { "camera_desc" }));
}

BOOST_AUTO_TEST_CASE(ADraggedInstance_IsShownWhereItWillStand_AndGoesBack_WithTheTurnAndSizeOfItsPrefabsRoot)
{
	put("turned.prefab.desc", R"({ "__type": "prefab_desc", "__version": 5, "name": "turned",
		"transform": { "rotation": [0.0, 90.0, 0.0], "scale": [4.0, 4.0, 4.0] }, "children": [] })");
	add_instance_of(INST_ID, "turned.prefab.desc");
	patch_deep_through_the_scene();
	edt::instance_placement_preview preview;
	scene.set_placement_previewer([&](const prefab_node& dragged) { return preview.apply(deep, dragged); });
	const entt::entity holder = scn::node_index::get(deep).find(std::vector<std::uint64_t>{ INST_ID });
	BOOST_REQUIRE(deep.valid(holder));
	const glm::mat4 before = deep.get<scn::local_transform>(holder).local;

	prefab_node& dragged = node(INST_ID);
	dragged.position = { 1.f, 2.f, 3.f };
	dragged.rotation = { 0.f, 90.f, 0.f };
	dragged.scale = { 4.f, 4.f, 4.f };
	dragged.has_transform = true;
	BOOST_TEST(scene.preview(dragged, true, {}));
	BOOST_TEST((deep.get<scn::local_transform>(holder).local == dragged.get_local_transform()));

	dragged.position = { 0.f, 0.f, 0.f };
	dragged.has_transform = false;
	BOOST_TEST(scene.preview(dragged, true, {}));
	BOOST_TEST((deep.get<scn::local_transform>(holder).local == before));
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
	for (const char* type : { "mesh_node_desc", "skinning_desc", "skin_weights_desc", "bone_desc",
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

// #1403: the material an instance gives one of the nodes of its prefab is patched on that node's entity.
BOOST_AUTO_TEST_CASE(AMaterialRecordOfAnInstance_IsPatchedOnTheSameEntity_AndGivesWhatARebuildGives)
{
	add_material_instance();
	patch_deep_through_the_scene();
	const entt::entity mesh = deep_mesh();
	BOOST_REQUIRE(deep.valid(mesh));
	BOOST_TEST((material_tag(deep, mesh) == tag_of("a.mat.desc")));
	const std::size_t entities = deep.storage<entt::entity>().size();
	const int pushes_before = pushes;

	node(INST_ID).overrides.push_back(material_record("memory://t/b.mat.desc"));
	scene.commit("Edit material");
	pump();

	BOOST_TEST(patches == 1);
	BOOST_TEST(pushes == pushes_before);
	BOOST_REQUIRE(last_edits.size() == 1);
	BOOST_TEST(last_edits[0].material_targets.size() == 1);
	BOOST_TEST((deep_mesh() == mesh));
	BOOST_TEST(deep.storage<entt::entity>().size() == entities);
	BOOST_TEST((material_tag(deep, mesh) == tag_of("b.mat.desc")));
	expect_rebuild_parity();
	BOOST_TEST(deep.get<scn::material_desc_component>(mesh).dirty);
}

BOOST_AUTO_TEST_CASE(UndoAndRedoOfAMaterialEdit_GoTheSameWay_AndGiveWhatARebuildGivesBothWays)
{
	add_material_instance();
	patch_deep_through_the_scene();
	const entt::entity mesh = deep_mesh();
	node(INST_ID).overrides.push_back(material_record("memory://t/b.mat.desc"));
	scene.commit("Edit material");
	pump();
	const int pushes_before = pushes;
	const int reloads_before = reloads;
	BOOST_REQUIRE(patches == 1);

	BOOST_REQUIRE(scene.undo());
	pump();
	BOOST_TEST(patches == 2);
	BOOST_TEST((material_tag(deep, mesh) == tag_of("a.mat.desc")));
	expect_rebuild_parity();

	BOOST_REQUIRE(scene.redo());
	pump();
	BOOST_TEST(patches == 3);
	BOOST_TEST((material_tag(deep, mesh) == tag_of("b.mat.desc")));
	expect_rebuild_parity();
	BOOST_TEST((deep_mesh() == mesh));
	BOOST_TEST(pushes == pushes_before);
	BOOST_TEST(reloads == reloads_before);
}

BOOST_AUTO_TEST_CASE(UndoOfAnEditThatIsNotAMaterialEdit_StillRebuilds)
{
	add_material_instance();
	patch_deep_through_the_scene();
	edit_fov(44.f);
	scene.commit("Edit node");
	BOOST_REQUIRE(patches == 1);
	const int pushes_before = pushes;
	BOOST_REQUIRE(scene.undo());
	BOOST_TEST(patches == 1);
	BOOST_TEST(pushes == pushes_before + 1);
}

BOOST_AUTO_TEST_CASE(RemovingTheMaterialRecord_PatchesTheMaterialOfThePrefabBack)
{
	add_material_instance();
	node(INST_ID).overrides.push_back(material_record("memory://t/b.mat.desc"));
	scene.commit("Edit material");
	rebuild_deep();
	patch_deep_through_the_scene();
	const entt::entity mesh = deep_mesh();
	BOOST_REQUIRE((material_tag(deep, mesh) == tag_of("b.mat.desc")));

	node(INST_ID).overrides.clear();
	scene.commit("Clear material");
	pump();
	BOOST_TEST(patches == 1);
	BOOST_TEST((material_tag(deep, mesh) == tag_of("a.mat.desc")));
	expect_rebuild_parity();
}

BOOST_AUTO_TEST_CASE(AMaterialPatchLeavesTheSkinningComponentOfTheEntity_TheExtractorReadsItEveryFrame)
{
	add_material_instance();
	patch_deep_through_the_scene();
	const entt::entity mesh = deep_mesh();
	deep.emplace<scn::skinning_component>(mesh);

	node(INST_ID).overrides.push_back(material_record("memory://t/b.mat.desc"));
	scene.commit("Edit material");
	pump();

	BOOST_TEST(patches == 1);
	BOOST_TEST(deep.all_of<scn::skinning_component>(mesh));
	BOOST_TEST((material_tag(deep, mesh) == tag_of("b.mat.desc")));
}

BOOST_AUTO_TEST_CASE(AnotherRecordOfTheInstance_IsNotAMaterialEdit_AndIsRebuilt)
{
	add_material_instance();
	patch_deep_through_the_scene();
	scn::override_record visible;
	visible.target = { MESH_ID };
	visible.component = "mesh";
	visible.path = "/visible";
	visible.value = false;
	node(INST_ID).overrides.push_back(visible);
	const int pushes_before = pushes;
	scene.commit("Hide mesh");
	BOOST_TEST(patches == 0);
	BOOST_TEST(pushes == pushes_before + 1);
}

BOOST_AUTO_TEST_CASE(AMaterialRecordBesideAnotherOne_IsPatched_TheOtherStaysAsItWas)
{
	add_material_instance();
	scn::override_record visible;
	visible.target = { MESH_ID };
	visible.component = "mesh";
	visible.path = "/visible";
	visible.value = true;
	node(INST_ID).overrides.push_back(visible);
	scene.commit("Add record");
	rebuild_deep();
	patch_deep_through_the_scene();

	node(INST_ID).overrides.push_back(material_record("memory://t/b.mat.desc"));
	scene.commit("Edit material");
	pump();
	BOOST_TEST(patches == 1);
	expect_rebuild_parity();
}

BOOST_AUTO_TEST_CASE(AMaterialEditWithATransformEditOfTheInstance_IsRebuilt)
{
	add_material_instance();
	patch_deep_through_the_scene();
	node(INST_ID).overrides.push_back(material_record("memory://t/b.mat.desc"));
	node(INST_ID).position = { 1.f, 0.f, 0.f };
	node(INST_ID).has_transform = true;
	const int pushes_before = pushes;
	scene.commit("Edit both");
	BOOST_TEST(patches == 0);
	BOOST_TEST(pushes == pushes_before + 1);
}

BOOST_AUTO_TEST_CASE(ARecordOfAnAncestor_StopsTheMaterialPatch_AndAnEntityWithoutAMaterialIsRebuilt)
{
	add_material_instance();
	const scn::override_record record = material_record("memory://t/b.mat.desc");
	node(INST_ID).overrides.push_back(record);
	const edt::scene_node_edit edit{ 0, INST_ID, false, false, {}, { { record.target, record.component } } };
	BOOST_TEST(edt::patch_live_nodes(scene.world_descs[0], deep, *assembler, std::span(&edit, 1)));

	deep.remove<scn::material_desc_component>(deep_mesh());
	BOOST_TEST(!edt::patch_live_nodes(scene.world_descs[0], deep, *assembler, std::span(&edit, 1)));
	rebuild_deep();

	prefab_node holder;
	holder.name = "Holder";
	holder.node_id = 0xc6;
	holder.overrides.push_back(material_record("memory://t/a.mat.desc"));
	auto& children = scene.world_descs[0].get_root().children;
	holder.children.push_back(node(INST_ID));
	std::erase_if(children, [](const prefab_node& child) { return child.node_id == INST_ID; });
	children.push_back(holder);
	BOOST_TEST(!edt::patch_live_nodes(scene.world_descs[0], deep, *assembler, std::span(&edit, 1)));
}

BOOST_AUTO_TEST_CASE(AGroupOfAgentEdits_IsPatchedOnlyWhenEveryChangeInItIsAMaterialEdit)
{
	add_material_instance();
	patch_deep_through_the_scene();
	const auto agent = cmd::origin::agent("s1");
	const auto group = scene.history().begin_group("Agent session", agent);
	{
		edt::edit_origin_scope scope(scene, agent);
		edit_fov(44.f);
		scene.commit("Edit node");
		node(INST_ID).overrides.push_back(material_record("memory://t/b.mat.desc"));
		scene.commit("Edit material");
	}
	scene.history().end_group(group);
	const int patches_before = patches;
	const int pushes_before = pushes;

	BOOST_REQUIRE(scene.undo());
	BOOST_TEST(patches == patches_before);
	BOOST_TEST(pushes == pushes_before + 1);
	BOOST_REQUIRE(scene.redo());
	BOOST_TEST(patches == patches_before);
	BOOST_TEST(pushes == pushes_before + 2);
}

BOOST_AUTO_TEST_CASE(AGroupOfTwoMaterialEdits_OnTwoInstances_IsPatchedTogether)
{
	add_material_instance();
	add_instance_of(0xc6, "model.prefab.desc");
	patch_deep_through_the_scene();
	const auto agent = cmd::origin::agent("s1");
	const auto group = scene.history().begin_group("Agent session", agent);
	{
		edt::edit_origin_scope scope(scene, agent);
		node(INST_ID).overrides.push_back(material_record("memory://t/b.mat.desc"));
		scene.commit("Edit material");
		node(0xc6).overrides.push_back(material_record("memory://t/b.mat.desc"));
		scene.commit("Edit other material");
	}
	scene.history().end_group(group);
	const int patches_before = patches;
	const int pushes_before = pushes;

	BOOST_REQUIRE(scene.undo());
	pump();
	BOOST_TEST(patches == patches_before + 1);
	BOOST_TEST(last_edits.size() == 2u);
	BOOST_TEST(pushes == pushes_before);
	BOOST_TEST((state_of(deep).material == tag_of("a.mat.desc")));
	BOOST_TEST((state_of(deep, 0xc6).material == tag_of("a.mat.desc")));
	expect_rebuild_parity(INST_ID);
	expect_rebuild_parity(0xc6);

	BOOST_REQUIRE(scene.redo());
	pump();
	BOOST_TEST((state_of(deep).material == tag_of("b.mat.desc")));
	BOOST_TEST((state_of(deep, 0xc6).material == tag_of("b.mat.desc")));
	expect_rebuild_parity(0xc6);
}

BOOST_AUTO_TEST_CASE(AfterAMaterialPatch_AHotReloadOfThePrefab_KeepsTheMaterialOfTheInstance)
{
	add_material_instance();
	patch_deep_through_the_scene();
	node(INST_ID).overrides.push_back(material_record("memory://t/b.mat.desc"));
	scene.commit("Edit material");
	pump();
	BOOST_REQUIRE(patches == 1);

	const res::tag prefab = tag_of("model.prefab.desc");
	put("model.prefab.desc", prefab_with(R"({ "mesh": { "__type": "mesh_node_desc", "vx_end": 6, "ind_end": 3, "material": "memory://t/a.mat.desc" } })"));
	rs->signal_changed(prefab);
	pump();
	scn::trigger_hot_reload(*assembler, deep, require_loaded<desc::desc_base>(prefab));
	pump();

	BOOST_TEST((state_of(deep).material == tag_of("b.mat.desc")));
	BOOST_TEST(state_of(deep).vx_end == 6u);
	expect_rebuild_parity();
}

BOOST_AUTO_TEST_CASE(AMeshComponentWithAParent_IsNoLongerTrackedAfterARecord_AsInARebuild_AndTrackedAgainWhenTheRecordGoes)
{
	put("mesh.desc", R"({ "__type": "mesh_node_desc", "vx_end": 3, "ind_end": 3, "material": "memory://t/a.mat.desc" })");
	add_material_instance(R"({ "mesh": { "__type": "mesh_node_desc", "__parent": "memory://t/mesh.desc" } })");
	patch_deep_through_the_scene();
	BOOST_REQUIRE(state_of(deep).tracker);

	node(INST_ID).overrides.push_back(material_record("memory://t/b.mat.desc"));
	scene.commit("Edit material");
	pump();
	BOOST_TEST(patches == 1);
	BOOST_TEST(!state_of(deep).tracker);
	expect_rebuild_parity();

	node(INST_ID).overrides.clear();
	scene.commit("Clear material");
	pump();
	BOOST_TEST(patches == 2);
	BOOST_TEST(state_of(deep).tracker);
	BOOST_TEST((state_of(deep).material == tag_of("a.mat.desc")));
	expect_rebuild_parity();
}

BOOST_AUTO_TEST_CASE(AnInlineMaterial_OfThePrefabAndOfTheRecord_GivesTheMemoryTagOfARebuild_AddedAndRemoved)
{
	add_material_instance(mesh_component(R"({ "__type": "material_desc" })"));
	patch_deep_through_the_scene();
	scn::override_record record = material_record("");
	record.value = json_of(R"({ "__type": "material_desc", "queue": "transparent" })");
	node(INST_ID).overrides.push_back(record);
	scene.commit("Edit material");
	pump();
	BOOST_TEST(patches == 1);
	expect_rebuild_parity();

	node(INST_ID).overrides.clear();
	scene.commit("Clear material");
	pump();
	BOOST_TEST(patches == 2);
	expect_rebuild_parity();
}

BOOST_AUTO_TEST_CASE(ARecordWhoseValueIsNoMaterial_OrWhoseTargetIsNotAPlainMesh_IsRebuilt)
{
	add_material_instance();
	const auto refused = [this](const scn::override_record& record) {
		node(INST_ID).overrides.assign(1, record);
		const edt::scene_node_edit edit{ 0, INST_ID, false, false, {}, { { record.target, record.component } } };
		const res::tag before = state_of(deep).material;
		BOOST_TEST(!edt::patch_live_nodes(scene.world_descs[0], deep, *assembler, std::span(&edit, 1)));
		BOOST_TEST((state_of(deep).material == before));
	};
	scn::override_record number = material_record("");
	number.value = 5;
	refused(number);
	scn::override_record array = material_record("");
	array.value = json_of("[1]");
	refused(array);
	scn::override_record untyped = material_record("");
	untyped.value = json_of(R"({ "queue": "transparent" })");
	refused(untyped);
	scn::override_record empty = material_record("");
	refused(empty);
	scn::override_record missing_component = material_record("memory://t/b.mat.desc");
	missing_component.component = "nothing";
	refused(missing_component);
	scn::override_record missing_node = material_record("memory://t/b.mat.desc");
	missing_node.target = { 0xdead };
	refused(missing_node);
}

BOOST_AUTO_TEST_CASE(ATargetUnderANestedInstance_AMeshNodeWithTwoMeshComponents_AndANodeThatIsNoMesh_AreRebuilt)
{
	put_materials();
	put("model.prefab.desc", prefab_with(mesh_component(R"("memory://t/a.mat.desc")")));
	put("outer.prefab.desc", R"({ "__type": "prefab_desc", "__version": 5, "name": "outer", "children": [
		{ "__id": "00000000000000e2", "name": "inner", "components": { "inst": { "__type": "prefab_desc", "__parent": "memory://t/model.prefab.desc" } } } ] })");
	add_instance_of(INST_ID, "outer.prefab.desc");
	scn::override_record nested = material_record("memory://t/b.mat.desc");
	nested.target = { 0xe2, MESH_ID };
	node(INST_ID).overrides.assign(1, nested);
	edt::scene_node_edit edit{ 0, INST_ID, false, false, {}, { { nested.target, nested.component } } };
	BOOST_TEST(!edt::patch_live_nodes(scene.world_descs[0], deep, *assembler, std::span(&edit, 1)));

	put("model.prefab.desc", prefab_with(R"({ "mesh": { "__type": "mesh_node_desc", "material": "memory://t/a.mat.desc" },
		"mesh2": { "__type": "mesh_node_desc", "material": "memory://t/a.mat.desc" } })"));
	rs->signal_changed(tag_of("model.prefab.desc"));
	pump();
	add_instance_of(0xc7, "model.prefab.desc");
	scn::override_record two = material_record("memory://t/b.mat.desc");
	node(0xc7).overrides.assign(1, two);
	edit = edt::scene_node_edit{ 0, 0xc7, false, false, {}, { { two.target, two.component } } };
	BOOST_TEST(!edt::patch_live_nodes(scene.world_descs[0], deep, *assembler, std::span(&edit, 1)));

	put("model.prefab.desc", prefab_with(R"({ "mesh": { "__type": "camera_desc", "fov": 40.0 } })"));
	rs->signal_changed(tag_of("model.prefab.desc"));
	pump();
	rebuild_deep();
	edit = edt::scene_node_edit{ 0, 0xc7, false, false, {}, { { two.target, two.component } } };
	BOOST_TEST(!edt::patch_live_nodes(scene.world_descs[0], deep, *assembler, std::span(&edit, 1)));
}

BOOST_AUTO_TEST_CASE(WhenTheBaseMaterialChangesOnDisk_TheOverrideOfTheRecordStays)
{
	add_material_instance();
	patch_deep_through_the_scene();
	scn::override_record record = material_record("");
	record.value = json_of(R"({ "__type": "material_desc", "__parent": "memory://t/a.mat.desc", "queue": "transparent" })");
	node(INST_ID).overrides.push_back(record);
	scene.commit("Edit material");
	pump();
	BOOST_REQUIRE(patches == 1);
	const entt::entity mesh = deep_mesh();
	BOOST_REQUIRE(deep.get<scn::material_desc_component>(mesh).mlt_desc.is_valid());
	BOOST_REQUIRE(deep.get<scn::material_desc_component>(mesh).mlt_desc.get_sync());
	BOOST_TEST((deep.get<scn::material_desc_component>(mesh).mlt_desc.get_sync()->queue == scn::pass_queue::TRANSPARENT));

	put("a.mat.desc", R"({ "__type": "material_desc", "defines": ["FROM_BASE"] })");
	rs->signal_changed(tag_of("a.mat.desc"));
	pump();
	const auto& after = deep.get<scn::material_desc_component>(mesh);
	BOOST_REQUIRE(after.mlt_desc.is_valid());
	BOOST_REQUIRE(after.mlt_desc.get_sync());
	BOOST_TEST((after.mlt_desc.get_sync()->queue == scn::pass_queue::TRANSPARENT));
	expect_rebuild_parity();
}


// #1515: a handle never follows a reload, so a changed material file reaches the live entity only through the hot reload
// manager, in Edit and in Play alike.
BOOST_AUTO_TEST_CASE(WithTheHotReloadManager_AMaterialChangedOnDisk_ReachesTheEntity)
{
	scn::hot_reload_manager hot(*assembler, *rs);
	hot.attach_registry(deep);
	add_material_instance();
	const entt::entity mesh = deep_mesh();
	BOOST_REQUIRE(deep.valid(mesh));
	deep.get<scn::material_desc_component>(mesh).dirty = false;

	put("a.mat.desc", R"({ "__type": "material_desc", "defines": ["FROM_BASE"] })");
	rs->signal_changed(tag_of("a.mat.desc"));
	pump();
	hot.tick();

	const auto& after = deep.get<scn::material_desc_component>(mesh);
	BOOST_TEST((after.mlt_desc.get_tag() == tag_of("a.mat.desc")));
	BOOST_REQUIRE(after.mlt_desc.get_sync());
	BOOST_TEST(after.mlt_desc.get_sync()->defines == std::vector<std::string>{ "FROM_BASE" }, boost::test_tools::per_element());
	BOOST_TEST(after.dirty);
}

// Acceptance h of M3.5: the base of an instance's inline material changes on disk; the entity takes the new inherited
// value and keeps the local edit, and the record of the node is left as it was.
BOOST_AUTO_TEST_CASE(WithTheHotReloadManager_TheBaseOfAnInlineMaterialOfTheRecordChanges_TheOverrideStays)
{
	scn::hot_reload_manager hot(*assembler, *rs);
	hot.attach_registry(deep);
	add_material_instance();
	patch_deep_through_the_scene();
	scn::override_record record = material_record("");
	record.value = json_of(R"({ "__type": "material_desc", "__parent": "memory://t/a.mat.desc", "queue": "transparent" })");
	node(INST_ID).overrides.push_back(record);
	scene.commit("Edit material");
	pump();
	BOOST_REQUIRE(patches == 1);
	const entt::entity mesh = deep_mesh();
	const res::tag inline_tag = material_tag(deep, mesh);
	BOOST_REQUIRE((inline_tag != tag_of("a.mat.desc")));

	put("a.mat.desc", R"({ "__type": "material_desc", "defines": ["FROM_BASE"] })");
	rs->signal_changed(tag_of("a.mat.desc"));
	pump();
	hot.tick();

	const auto& after = deep.get<scn::material_desc_component>(mesh);
	BOOST_TEST((after.mlt_desc.get_tag() == inline_tag));
	BOOST_REQUIRE(after.mlt_desc.get_sync());
	BOOST_TEST((after.mlt_desc.get_sync()->queue == scn::pass_queue::TRANSPARENT));
	BOOST_TEST(after.mlt_desc.get_sync()->defines == std::vector<std::string>{ "FROM_BASE" }, boost::test_tools::per_element());
	BOOST_REQUIRE(node(INST_ID).overrides.size() == 1u);
	BOOST_TEST((node(INST_ID).overrides[0].value == record.value));
	BOOST_TEST(patches == 1);
	expect_rebuild_parity();
}

BOOST_AUTO_TEST_CASE(WithTheHotReloadManager_OnlyTheEntitiesOfTheChangedMaterialAreTouched)
{
	scn::hot_reload_manager hot(*assembler, *rs);
	hot.attach_registry(deep);
	add_material_instance();
	put("other.prefab.desc", prefab_with(mesh_component(R"("memory://t/b.mat.desc")")));
	add_instance_of(0xc7, "other.prefab.desc");
	const entt::entity first = deep_mesh();
	const entt::entity other = scn::node_index::get(deep).find(std::vector<std::uint64_t>{ 0xc7, MESH_ID });
	BOOST_REQUIRE(deep.valid(first));
	BOOST_REQUIRE(deep.valid(other));
	deep.get<scn::material_desc_component>(first).dirty = false;
	deep.get<scn::material_desc_component>(other).dirty = false;
	const auto other_before = deep.get<scn::material_desc_component>(other).mlt_desc.get_sync();

	put("a.mat.desc", R"({ "__type": "material_desc", "defines": ["FROM_BASE"] })");
	rs->signal_changed(tag_of("a.mat.desc"));
	pump();
	hot.tick();

	BOOST_TEST(deep.get<scn::material_desc_component>(first).dirty);
	BOOST_TEST(!deep.get<scn::material_desc_component>(other).dirty);
	BOOST_TEST((deep.get<scn::material_desc_component>(other).mlt_desc.get_sync() == other_before));
}

// Deleted or moved away (a branch switch): the entity keeps the material it had, as for every other hot reload.
BOOST_AUTO_TEST_CASE(WithTheHotReloadManager_ADeletedMaterialFile_KeepsTheMaterialOfTheEntity)
{
	scn::hot_reload_manager hot(*assembler, *rs);
	hot.attach_registry(deep);
	add_material_instance();
	const entt::entity mesh = deep_mesh();
	const auto before = deep.get<scn::material_desc_component>(mesh).mlt_desc.get_sync();
	BOOST_REQUIRE(before);
	deep.get<scn::material_desc_component>(mesh).dirty = false;

	BOOST_REQUIRE(ram->erase(tag_of("a.mat.desc")));
	rs->signal_changed(tag_of("a.mat.desc"));
	pump();
	hot.tick();

	BOOST_TEST((deep.get<scn::material_desc_component>(mesh).mlt_desc.get_sync() == before));
	BOOST_TEST(!deep.get<scn::material_desc_component>(mesh).dirty);
}

BOOST_AUTO_TEST_CASE(WithTheHotReloadManager_DetachingTheRegistry_ReleasesTheMaterialTag)
{
	scn::hot_reload_manager hot(*assembler, *rs);
	hot.attach_registry(deep);
	add_material_instance();
	BOOST_TEST(hot.watched_count() >= 2u);
	hot.detach_registry(deep);
	BOOST_TEST(hot.watched_count() == 0u);
}


// A file that does not load as a material: the entity keeps the material it had.
void expect_material_kept_after(patch_fixture& f, std::string_view broken)
{
	scn::hot_reload_manager hot(*f.assembler, *f.rs);
	hot.attach_registry(f.deep);
	f.add_material_instance();
	const entt::entity mesh = f.deep_mesh();
	const auto before = f.deep.get<scn::material_desc_component>(mesh).mlt_desc.get_sync();
	BOOST_REQUIRE(before);
	f.deep.get<scn::material_desc_component>(mesh).dirty = false;

	f.put("a.mat.desc", broken);
	f.rs->signal_changed(f.tag_of("a.mat.desc"));
	f.pump();
	hot.tick();

	BOOST_TEST((f.deep.get<scn::material_desc_component>(mesh).mlt_desc.get_sync() == before));
	BOOST_TEST(!f.deep.get<scn::material_desc_component>(mesh).dirty);
}

BOOST_AUTO_TEST_CASE(WithTheHotReloadManager_AMaterialFileThatIsNoJson_KeepsTheMaterialOfTheEntity)
{
	expect_material_kept_after(*this, R"({ "__type": "material_desc", )");
}

// It loads as a desc, not as a material: the early return of the material's own load.
BOOST_AUTO_TEST_CASE(WithTheHotReloadManager_AMaterialFileOfAnotherType_KeepsTheMaterialOfTheEntity)
{
	expect_material_kept_after(*this, R"({ "__type": "camera_desc" })");
}

// #1623: more uv rects than samplers.
BOOST_AUTO_TEST_CASE(WithTheHotReloadManager_AMaterialFileWithTooManyUvRects_KeepsTheMaterialOfTheEntity)
{
	expect_material_kept_after(*this,
		R"({ "__type": "material_desc", "samplers": [], "sampler_uv_rects": [[0, 0, 0.5, 0.5]] })");
}

// The same without a change of the material's own file: its parent gains rects for a longer list of samplers.
BOOST_AUTO_TEST_CASE(WithTheHotReloadManager_AParentThatGainsMoreUvRectsThanTheChildHasSamplers_KeepsTheChild)
{
	scn::hot_reload_manager hot(*assembler, *rs);
	hot.attach_registry(deep);
	add_material_instance();
	const entt::entity mesh = deep_mesh();
	const auto held = [&] { return deep.get<scn::material_desc_component>(mesh).mlt_desc.get_sync(); };
	put("base.mat.desc", R"({ "__type": "material_desc", "samplers": ["memory://t/a.png", "memory://t/b.png"] })");
	put("a.mat.desc", R"({ "__type": "material_desc", "__parent": "memory://t/base.mat.desc", "samplers": ["memory://t/a.png"] })");
	rs->signal_changed(tag_of("a.mat.desc"));
	pump();
	hot.tick();
	const auto before = held();
	BOOST_REQUIRE(before);
	BOOST_REQUIRE(before->samplers_textures.size() == 1u);
	deep.get<scn::material_desc_component>(mesh).dirty = false;

	put("base.mat.desc", R"({ "__type": "material_desc", "samplers": ["memory://t/a.png", "memory://t/b.png"],
		"sampler_uv_rects": [[0, 0, 0.5, 1], [0.5, 0, 0.5, 1]] })");
	rs->signal_changed(tag_of("base.mat.desc"));
	pump();
	hot.tick();
	BOOST_TEST((held() == before));
	BOOST_TEST(!deep.get<scn::material_desc_component>(mesh).dirty);

	// With rects of its own the child follows its files again.
	put("a.mat.desc", R"({ "__type": "material_desc", "__parent": "memory://t/base.mat.desc", "samplers": ["memory://t/a.png"],
		"sampler_uv_rects": [[0, 0, 0.25, 1]] })");
	rs->signal_changed(tag_of("a.mat.desc"));
	pump();
	hot.tick();
	BOOST_REQUIRE(held());
	BOOST_TEST((held() != before));
	BOOST_TEST(held()->sampler_uv_rects.size() == 1u);
}

// Every attached registry is told, and the material is loaded once for all of them: every entity gets the same object.
BOOST_AUTO_TEST_CASE(WithTheHotReloadManager_TwoRegistries_GetOneLoadOfTheChangedMaterial)
{
	// Declared before the manager, which disconnects from it when it goes.
	entt::registry second;
	scn::hot_reload_manager hot(*assembler, *rs);
	hot.attach_registry(deep);
	hot.attach_registry(second);
	add_material_instance();
	add_instance_of(0xc7, "model.prefab.desc");
	scn::spawn_world(*assembler, second, second.create(), scene.world_descs[0], "w0", res::tag{});
	pump();
	const auto mesh_of = [](entt::registry& from, std::uint64_t inst) {
		return scn::node_index::get(from).find(std::vector<std::uint64_t>{ inst, MESH_ID });
	};
	const std::vector<std::pair<entt::registry*, entt::entity>> meshes = { { &deep, mesh_of(deep, INST_ID) },
		{ &deep, mesh_of(deep, 0xc7) }, { &second, mesh_of(second, INST_ID) }, { &second, mesh_of(second, 0xc7) } };
	for (const auto& [reg, mesh] : meshes) BOOST_REQUIRE(reg->valid(mesh));

	put("a.mat.desc", R"({ "__type": "material_desc", "defines": ["FROM_BASE"] })");
	rs->signal_changed(tag_of("a.mat.desc"));
	pump();
	hot.tick();

	const auto first = deep.get<scn::material_desc_component>(meshes[0].second).mlt_desc.get_sync();
	BOOST_REQUIRE(first);
	BOOST_TEST(first->defines == std::vector<std::string>{ "FROM_BASE" }, boost::test_tools::per_element());
	for (const auto& [reg, mesh] : meshes) {
		BOOST_TEST((reg->get<scn::material_desc_component>(mesh).mlt_desc.get_sync() == first));
		BOOST_TEST(reg->get<scn::material_desc_component>(mesh).dirty);
	}
}

BOOST_AUTO_TEST_CASE(WithTheHotReloadManager_AnEntityDestroyedBeforeTheTick_IsSkipped)
{
	scn::hot_reload_manager hot(*assembler, *rs);
	hot.attach_registry(deep);
	add_material_instance();
	add_instance_of(0xc7, "model.prefab.desc");
	const entt::entity gone = deep_mesh();
	const entt::entity kept = scn::node_index::get(deep).find(std::vector<std::uint64_t>{ 0xc7, MESH_ID });
	BOOST_REQUIRE(deep.valid(kept));

	put("a.mat.desc", R"({ "__type": "material_desc", "defines": ["FROM_BASE"] })");
	rs->signal_changed(tag_of("a.mat.desc"));
	pump();
	deep.destroy(gone);
	hot.tick();

	BOOST_TEST(!deep.valid(gone));
	const auto after = deep.get<scn::material_desc_component>(kept).mlt_desc.get_sync();
	BOOST_REQUIRE(after);
	BOOST_TEST(after->defines == std::vector<std::string>{ "FROM_BASE" }, boost::test_tools::per_element());
}

// A material tag someone also watches through watch_resource: its callback runs and the entities still take the change.
BOOST_AUTO_TEST_CASE(WithTheHotReloadManager_AMaterialTagWithAnExternalWatch_StillReachesTheEntity)
{
	scn::hot_reload_manager hot(*assembler, *rs);
	hot.attach_registry(deep);
	add_material_instance();
	int calls = 0;
	hot.watch_resource(tag_of("a.mat.desc"), [&calls](const res::tag&) { ++calls; });

	put("a.mat.desc", R"({ "__type": "material_desc", "defines": ["FROM_BASE"] })");
	rs->signal_changed(tag_of("a.mat.desc"));
	pump();
	hot.tick();

	BOOST_TEST(calls == 1);
	const auto after = deep.get<scn::material_desc_component>(deep_mesh()).mlt_desc.get_sync();
	BOOST_REQUIRE(after);
	BOOST_TEST(after->defines == std::vector<std::string>{ "FROM_BASE" }, boost::test_tools::per_element());
	hot.unwatch_resource(tag_of("a.mat.desc"));
}

BOOST_AUTO_TEST_SUITE_END()
