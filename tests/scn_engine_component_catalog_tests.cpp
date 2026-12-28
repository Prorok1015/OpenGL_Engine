#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include <snk/scene/scn_timeline_player.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/desc/desc_node_id.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_camera_controller_component.hpp>
#include <snk/scene/scn_camera_pipeline_desc.h>
#include <snk/scene/level/scn_world_display_desc.h>
#include <snk/scene/level/scn_display_input_desc.h>
#include <snk/scene/level/scn_display_fit_desc.h>
#include <snk/scene/scn_ecs_assembler.h>
#include <snk/scene/scn_engine_component_list.h>
#include <snk/scene/level/scn_screen_anchor.h>
#include <boost/json.hpp>
#include <entt/entt.hpp>
#include <algorithm>
#include <type_traits>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Every runtime component the engine creates is in the base catalog with a schema, or marked derived / editor-only
// (#599, HOT_RELOAD_PLAY.md section 4.3). A world is spawned through the production spawners with a node per scene desc
// (k_every_desc), and every non-empty storage must be known: a component one of these spawners adds without registering
// it makes the walk report it, which fails the test. EverySpawnerAloneMakesOnlyCatalogComponents covers every desc type
// with a spawner, not only those of the prefab (#620): each is spawned alone and must make a component, all of them in
// the catalog. Components made outside the spawners are checked in the sources by tools/ci/check_engine_components.py.

namespace
{
	// A prefab with one node per scene desc; a skinning node with bones adds the skeleton and the bone matrices to the
	// root.
	constexpr const char* k_every_desc = R"json({"__type":"prefab_desc","__version":5,"children":[
				{"__id":"00000000000000a1","name":"Cam","components":{"camera":{"__type":"camera_desc","__version":2},
					"view":{"__type":"camera_pipeline_desc"}}},
				{"__id":"00000000000000a2","name":"Sun","components":{"light":{"__type":"directional_light_desc"},"lamp":{"__type":"point_light_desc"},"torch":{"__type":"spot_light_desc"}}},
				{"__id":"00000000000000a3","name":"Marker","components":{"marker":{"__type":"screen_anchor_desc"},"display":{"__type":"world_display_desc"},"input":{"__type":"display_input_desc"},"fit":{"__type":"display_fit_desc"}}},
				{"__id":"00000000000000a4","name":"Sky","components":{"sky":{"__type":"skybox_desc"}}},
				{"__id":"00000000000000a5","name":"Mesh","components":{"mesh":{"__type":"mesh_node_desc"},
					"skin":{"__type":"skinning_desc","bone_count":2}}},
				{"__id":"00000000000000a6","name":"Object","components":{"object":{"__type":"object_desc"},"sound":{"__type":"audio_source_desc"}}},
				{"__id":"00000000000000a7","name":"Bone","components":{"bone":{"__type":"bone_desc"}}},
				{"__id":"00000000000000a8","name":"Animator","components":{"clips":{"__type":"animation_collection_desc"}}},
				{"__id":"00000000000000a9","name":"Animated","components":{"node":{"__type":"animated_node_desc"}}},
				{"__id":"00000000000000ad","name":"Smoke","components":{"smoke":{"__type":"particle_emitter_desc"}}},
				{"__id":"00000000000000ac","name":"Player","components":{"player":{"__type":"timeline_player_desc"}}},
				{"__id":"00000000000000aa","name":"Anchor","components":{"anchor":{"__type":"anchor_desc"}},
					"children":[{"__id":"00000000000000ab","name":"Child","components":{"object":{"__type":"object_desc"}}}]}
			]})json";

	// Desc types with a spawner that make no component of their own when spawned alone, and why. Those that are still
	// spawned as a node's component are checked like the others, only not required to make one: if they start to, what
	// they make must be in the catalog.
	struct not_spawned
	{
		std::string_view type;
		std::string_view why;
		bool spawned = true;
	};
	constexpr not_spawned k_not_spawned[] = {
		{ "prefab_desc", "structural: the prefab itself, whose nodes are the other descs", false },
		{ "world_desc", "structural: a world is a prefab, spawned like prefab_desc", false },
		{ "skin_weights_desc", "creates no component: it registers the weights in rnd::skinning_manager", true },
	};

	// The desc k_every_desc gives `type` in the components of one of its nodes (with the fields it needs), else none.
	std::optional<boost::json::object> find_component_desc(const boost::json::array& nodes, std::string_view type)
	{
		for (const boost::json::value& node : nodes) {
			const auto& object = node.as_object();
			if (const auto* components = object.if_contains("components")) {
				for (const auto& component : components->as_object()) {
					const auto& desc = component.value().as_object();
					if (desc.at("__type").as_string() == type) return desc;
				}
			}
			if (const auto* children = object.if_contains("children")) {
				if (auto found = find_component_desc(children->as_array(), type)) return found;
			}
		}
		return std::nullopt;
	}

	std::vector<entt::id_type> non_empty_storages(const entt::registry& reg)
	{
		std::vector<entt::id_type> ids;
		for (const auto [id, storage] : reg.storage()) {
			if (!storage.empty()) ids.push_back(id);
		}
		return ids;
	}

	struct catalog_fixture : test_util::scene_env
	{
		// The engine's desc types only: the test-only stat_desc of scene_env is no engine spawner.
		catalog_fixture() : test_util::scene_env(test_util::test_descs::without) { scn::register_engine_components(catalog); }

		// A prefab of one node holding `desc` (none: a bare node).
		void spawn_one(entt::registry& reg, const std::optional<boost::json::object>& desc, std::string_view name)
		{
			boost::json::object components;
			if (desc) components["c"] = *desc;
			const boost::json::object prefab{ { "__type", "prefab_desc" }, { "__version", 4 },
				{ "children", boost::json::array{ boost::json::object{ { "__id", "00000000000000c1" }, { "name", "Node" },
					{ "components", std::move(components) } } } } };
			const auto tag = put(std::format("one_{}.prefab.desc", name), boost::json::serialize(prefab));
			scn::assemble_prefab(*assembler, reg, reg.create(), *load<scn::prefab_desc>(tag), "one", tag);
		}

		entt::entity spawn_every_desc(entt::registry& reg)
		{
			const auto tag = put("all.prefab.desc", k_every_desc);
			const entt::entity root = reg.create();
			scn::assemble_prefab(*assembler, reg, root, *load<scn::prefab_desc>(tag), "all", tag);
			return root;
		}

		scn::component_catalog catalog;
	};

	struct unregistered_component
	{
		int value = 0;
	};

	bool has_storage(const entt::registry& reg, entt::id_type id)
	{
		const auto* storage = reg.storage(id);
		return storage && !storage->empty();
	}

	struct listed_type
	{
		entt::id_type id = 0;
		std::string_view name;
	};

	// The catalog's id of each type of the list (component_entry::id) with entt's name of it.
	template<class... Types>
	std::vector<listed_type> listed_types(scn::type_list<Types...>)
	{
		return { listed_type{ entt::type_hash<Types>::value(), entt::type_name<Types>::value() }... };
	}
}

BOOST_FIXTURE_TEST_SUITE(EngineComponentCatalog, catalog_fixture)

BOOST_AUTO_TEST_CASE(EveryComponentOfASpawnedWorldIsInTheCatalog)
{
	entt::registry reg;
	spawn_every_desc(reg);

	for (const auto& missing : scn::unregistered_storages(reg, catalog)) {
		BOOST_ERROR("a spawned world holds '" << missing.type << "', which is not in the engine's component catalog");
	}
	// The walk saw the components the prefab is meant to produce.
	BOOST_TEST(has_storage(reg, entt::type_hash<scn::camera_component>::value()));
	BOOST_TEST(has_storage(reg, entt::type_hash<scn::bone_matrices_component>::value()));
	BOOST_TEST(has_storage(reg, entt::type_hash<scn::parent_component>::value()));
	BOOST_TEST(has_storage(reg, entt::type_hash<scn::children_component>::value()));
	BOOST_TEST(has_storage(reg, entt::type_hash<scn::scene_anchor_component>::value()));
	BOOST_TEST(has_storage(reg, entt::type_hash<scn::renderable>::value()));
	BOOST_TEST(has_storage(reg, entt::type_hash<scn::directional_light>::value()));
	BOOST_TEST(has_storage(reg, entt::type_hash<scn::screen_anchor_component>::value()));
	BOOST_TEST(has_storage(reg, entt::type_hash<scn::skeleton_component>::value()));
	BOOST_TEST(has_storage(reg, entt::type_hash<scn::animated_node_component>::value()));
	BOOST_TEST(has_storage(reg, entt::type_hash<scn::mesh_component>::value()));
	BOOST_TEST(has_storage(reg, entt::type_hash<scn::animation_collection_component>::value()));
	BOOST_TEST(has_storage(reg, entt::type_hash<scn::object_component>::value()));
	BOOST_TEST(has_storage(reg, entt::type_hash<scn::sky_component>::value()));
	BOOST_TEST(has_storage(reg, entt::type_hash<scn::bone_component>::value()));
}

// Every desc type with a spawner, a new one included, is spawned alone in a world of its own (with the fields k_every_desc
// gives it, else empty): it must make a component a bare node does not have, and all it makes must be in the catalog.
BOOST_AUTO_TEST_CASE(EverySpawnerAloneMakesOnlyCatalogComponents)
{
	entt::registry bare;
	spawn_one(bare, std::nullopt, "bare");
	std::vector<entt::id_type> node_storages = non_empty_storages(bare);
	// The assembler keeps one per spawned component: it says nothing of the type.
	node_storages.push_back(entt::type_hash<scn::component_tracker>::value());

	const boost::json::array nodes = boost::json::parse(k_every_desc).as_object().at("children").as_array();
	std::size_t checked = 0;
	for (const std::string& type : assembler->spawner_types()) {
		const auto* excuse = std::find_if(std::begin(k_not_spawned), std::end(k_not_spawned),
			[&](const not_spawned& entry) { return entry.type == type; });
		if (excuse != std::end(k_not_spawned) && !excuse->spawned) continue;
		++checked;
		std::optional<boost::json::object> desc = find_component_desc(nodes, type);
		if (!desc) desc = boost::json::object{ { "__type", type } };
		entt::registry reg;
		spawn_one(reg, desc, type);
		const bool made = std::ranges::any_of(non_empty_storages(reg),
			[&](entt::id_type id) { return std::ranges::find(node_storages, id) == node_storages.end(); });
		BOOST_CHECK_MESSAGE(made || excuse != std::end(k_not_spawned), "desc type '" << type << "' spawned alone made no "
			"component: give it the fields it needs in k_every_desc, or list it in k_not_spawned with the reason");
		for (const auto& missing : scn::unregistered_storages(reg, catalog)) {
			BOOST_ERROR("desc type '" << type << "' makes '" << missing.type << "', which is not in the engine's component catalog: "
				"register it in scn::register_engine_components");
		}
	}
	BOOST_TEST(checked > 0u);
	// An excuse for a type that has no spawner any more is stale.
	for (const not_spawned& entry : k_not_spawned) {
		BOOST_CHECK_MESSAGE(assembler->has_spawner(entry.type), "k_not_spawned names '" << entry.type << "', which has no spawner: remove it");
	}
}

BOOST_AUTO_TEST_CASE(EveryEngineEntryHasASchemaOrIsMarked)
{
	catalog.for_each([](const scn::component_entry& entry) {
		const bool marked = entry.category == scn::component_category::derived || entry.category == scn::component_category::editor_only;
		BOOST_TEST((entry.schema || marked), entry.name << " has no schema and is not marked derived or editor-only");
	});
}

// #922: the module layout key takes the engine components from scn::engine_component_types, so the list and the
// catalog must name the same types.
BOOST_AUTO_TEST_CASE(TheComponentListAndTheCatalogHoldTheSameTypes)
{
	const std::vector<listed_type> listed = listed_types(scn::engine_component_types{});
	std::size_t registered = 0;
	catalog.for_each([&](const scn::component_entry& entry) {
		++registered;
		const bool in_list = std::any_of(listed.begin(), listed.end(), [&](const listed_type& type) { return type.id == entry.id; });
		BOOST_CHECK_MESSAGE(in_list, "'" << entry.name << "' is registered in the engine's component catalog and missing "
			"from scn::engine_component_types (scn_engine_component_list.h)");
	});
	for (const listed_type& type : listed) {
		BOOST_CHECK_MESSAGE(catalog.find(type.id) != nullptr, "'" << type.name << "' is in scn::engine_component_types and not "
			"registered in scn::register_engine_components");
		const auto same = std::count_if(listed.begin(), listed.end(), [&](const listed_type& other) { return other.id == type.id; });
		BOOST_CHECK_MESSAGE(same == 1, "'" << type.name << "' is listed " << same << " times in scn::engine_component_types");
	}
	BOOST_TEST(registered == listed.size());
}

BOOST_AUTO_TEST_CASE(AComponentOutsideTheCatalogIsReported)
{
	entt::registry reg;
	const entt::entity root = spawn_every_desc(reg);
	reg.emplace<unregistered_component>(root);

	const auto missing = scn::unregistered_storages(reg, catalog);
	BOOST_REQUIRE_EQUAL(missing.size(), 1u);
	BOOST_TEST(missing.front().id == entt::type_hash<unregistered_component>::value());
	BOOST_TEST(missing.front().type.find("unregistered_component") != std::string::npos);

	// A storage whose components are all gone is not a component of the world any more.
	reg.remove<unregistered_component>(root);
	BOOST_TEST(scn::unregistered_storages(reg, catalog).empty());
}

BOOST_AUTO_TEST_CASE(DescribingAComponentKeepsItsLayout)
{
	// The schemas are described from outside: the components keep their size (no member, base or vtable added).
	BOOST_TEST(sizeof(scn::local_transform) == sizeof(glm::mat4));
	BOOST_TEST(sizeof(scn::parent_component) == sizeof(entt::entity));
	BOOST_TEST(std::is_empty_v<scn::renderable>);
	BOOST_TEST(!std::is_polymorphic_v<scn::name_component>);
	BOOST_TEST(std::is_aggregate_v<scn::mouse_controller_component>);
}

BOOST_AUTO_TEST_CASE(ALayerSeesTheEngineComponents)
{
	scn::component_catalog layer{ &catalog };
	BOOST_REQUIRE(layer.find("scn.local_transform"));
	BOOST_TEST(layer.find(entt::type_hash<scn::local_transform>::value())->saved());
	BOOST_TEST(!layer.add<unregistered_component>("scn.local_transform", nullptr));
}

BOOST_AUTO_TEST_CASE(Batch2ComponentsRoundTripWithoutResources)
{
	entt::registry source;
	const entt::entity skeleton = source.create();
	const entt::entity mesh = source.create();
	scn::camera_component camera;
	camera.fov = 60.f;
	camera.layer = 2;
	camera.clear = scn::camera_clear::depth;
	camera.projection = scn::camera_projection::ortho;
	camera.color_targets.push_back(res::tag{ "memory://rt/main" });
	source.emplace<scn::camera_component>(mesh, camera);
	source.emplace<scn::mesh_component>(mesh, scn::mesh_component{ scn::mesh_view{ 3, 9, 12, 30 } });
	source.emplace<scn::skinning_component>(mesh, scn::skinning_component{ res::tag{ "memory://skin" }, skeleton });
	scn::timeline_player player;
	player.clip = res::tag{ "memory://run.anim.desc" };
	player.playing = true;
	player.speed = 2.f;
	player.time = 1.25;
	player.wrap = scn::timeline_player_wrap::once;
	source.emplace<scn::timeline_player>(mesh, player);
	scn::component_tracker tracker;
	tracker.tracked_components["camera"] = scn::tracked_component_info{ "camera_desc", res::tag{ "memory://cam.desc" }, json::object{ { "fov", 60 } } };
	source.emplace<scn::component_tracker>(mesh, tracker);

	entt::registry target;
	(void)target.create();
	const entt::entity skeleton_restored = target.create();
	const entt::entity mesh_restored = target.create();
	struct remap final : desc::entity_remap
	{
		std::uint32_t from = 0, to = 0;
		std::optional<std::uint32_t> find(std::uint32_t saved) const override { return saved == from ? std::optional{ to } : std::nullopt; }
	} ids;
	ids.from = static_cast<std::uint32_t>(entt::to_integral(skeleton));
	ids.to = static_cast<std::uint32_t>(entt::to_integral(skeleton_restored));
	desc::read_context ctx;
	ctx.entities = &ids;

	for (std::string_view name : { "scn.camera", "scn.mesh", "scn.skinning", "scn.timeline_player", "scn.component_tracker" }) {
		const scn::component_entry* entry = catalog.find(name);
		BOOST_REQUIRE(entry && entry->schema);
		json::object data;
		BOOST_REQUIRE(entry->write(*entry->schema, source, mesh, data));
		entry->read(*entry->schema, target, mesh_restored, data, ctx);
	}

	const auto& cam = target.get<scn::camera_component>(mesh_restored);
	BOOST_TEST(cam.fov == 60.f);
	BOOST_TEST(cam.layer == 2);
	BOOST_TEST((cam.clear == scn::camera_clear::depth));
	BOOST_TEST((cam.projection == scn::camera_projection::ortho));
	BOOST_REQUIRE_EQUAL(cam.color_targets.size(), 1u);
	BOOST_TEST(cam.color_targets[0].view() == "memory://rt/main");
	const auto& view = target.get<scn::mesh_component>(mesh_restored).mesh;
	BOOST_TEST(view.vx_begin == 3u);
	BOOST_TEST(view.vx_end == 9u);
	BOOST_TEST(view.ind_begin == 12u);
	BOOST_TEST(view.ind_end == 30u);
	const auto& skin = target.get<scn::skinning_component>(mesh_restored);
	BOOST_TEST(skin.skinning_tag.view() == "memory://skin");
	BOOST_TEST(entt::to_integral(skin.skeleton_entity) == entt::to_integral(skeleton_restored));
	const auto& anim = target.get<scn::timeline_player>(mesh_restored);
	BOOST_TEST(anim.clip.view() == "memory://run.anim.desc");
	BOOST_TEST(anim.time == 1.25);
	BOOST_TEST(anim.speed == 2.f);
	BOOST_TEST(anim.playing);
	BOOST_TEST((anim.wrap == scn::timeline_player_wrap::once));
	const auto& tracked = target.get<scn::component_tracker>(mesh_restored).tracked_components;
	BOOST_REQUIRE(tracked.contains("camera"));
	BOOST_TEST(tracked.at("camera").type_name == "camera_desc");
	BOOST_TEST(tracked.at("camera").source_desc.view() == "memory://cam.desc");
	BOOST_TEST(tracked.at("camera").local_overrides.at("fov").to_number<int>() == 60);
}

BOOST_AUTO_TEST_CASE(Batch2ResourceFreeComponentsRoundTripFieldByField)
{
	entt::registry source;
	const entt::entity node = source.create();
	glm::mat4 offset{ 1.0f };
	offset[3] = glm::vec4{ 1.5f, -2.f, 0.25f, 1.f };
	source.emplace<scn::geometry_component>(node, scn::geometry_component{ res::tag{ "memory://mesh.geom" } });
	source.emplace<scn::skeleton_component>(node, scn::skeleton_component{ res::tag{ "memory://skin" }, 12, true });
	source.emplace<scn::sky_component>(node, scn::sky_component{ { res::tag{ "memory://px" }, res::tag{ "memory://nx" } }, 0.5f, 0.75f });
	source.emplace<scn::bone_component>(node, scn::bone_component{ offset, 7 });
	source.emplace<scn::animated_node_component>(node, scn::animated_node_component{ "Spine" });
	source.emplace<scn::skinning_component>(node, scn::skinning_component{ res::tag{ "memory://skin" }, entt::null });
	scn::camera_component camera;
	camera.m_viewport = scn::viewport{ glm::ivec4{ 10, 20, 640, 480 } };
	source.emplace<scn::camera_component>(node, camera);
	scn::component_tracker tracker;
	tracker.tracked_components["zeta"] = scn::tracked_component_info{ "b_desc", res::tag{ "memory://b.desc" }, {} };
	tracker.tracked_components["alpha"] = scn::tracked_component_info{ "a_desc", res::tag{ "memory://a.desc" }, {} };
	source.emplace<scn::component_tracker>(node, tracker);

	struct no_ids final : desc::entity_remap
	{
		std::optional<std::uint32_t> find(std::uint32_t) const override { return std::nullopt; }
	} ids;
	desc::read_context ctx;
	ctx.entities = &ids;
	entt::registry target;
	const entt::entity restored = target.create();
	for (std::string_view name : { "scn.geometry", "scn.skeleton", "scn.sky", "scn.bone", "scn.animated_node", "scn.skinning", "scn.camera", "scn.component_tracker" }) {
		const scn::component_entry* entry = catalog.find(name);
		BOOST_REQUIRE(entry && entry->schema);
		json::object data;
		BOOST_REQUIRE(entry->write(*entry->schema, source, node, data));
		if (name == "scn.component_tracker") {
			const auto& tracked = data.at("tracked_components").as_object();
			BOOST_REQUIRE_EQUAL(tracked.size(), 2u);
			BOOST_TEST(tracked.begin()->key() == "alpha"); // written in name order
		}
		BOOST_TEST(entry->read(*entry->schema, target, restored, data, ctx), name);
	}

	BOOST_TEST(target.get<scn::geometry_component>(restored).geom_tag.view() == "memory://mesh.geom");
	const auto& skeleton = target.get<scn::skeleton_component>(restored);
	BOOST_TEST(skeleton.skinning_tag.view() == "memory://skin");
	BOOST_TEST(skeleton.bone_count == 12);
	BOOST_TEST(skeleton.show_skeleton);
	BOOST_TEST(target.get<scn::sky_component>(restored).ambient == 0.5f);
	BOOST_TEST(target.get<scn::sky_component>(restored).reflection == 0.75f);
	const auto& sky = target.get<scn::sky_component>(restored).cube_map;
	BOOST_REQUIRE_EQUAL(sky.size(), 2u);
	BOOST_TEST(sky[1].view() == "memory://nx");
	const auto& bone = target.get<scn::bone_component>(restored);
	BOOST_TEST(std::memcmp(&bone.offset, &offset, sizeof(glm::mat4)) == 0);
	BOOST_TEST(bone.index == 7);
	BOOST_TEST(target.get<scn::animated_node_component>(restored).node_name == "Spine");
	BOOST_TEST((target.get<scn::skinning_component>(restored).skeleton_entity == entt::null));
	const glm::ivec4 viewport = target.get<scn::camera_component>(restored).m_viewport;
	BOOST_TEST((viewport == glm::ivec4{ 10, 20, 640, 480 }));
	const auto& tracked = target.get<scn::component_tracker>(restored).tracked_components;
	BOOST_TEST(tracked.at("zeta").type_name == "b_desc");
	BOOST_TEST(tracked.at("alpha").source_desc.view() == "memory://a.desc");
}

BOOST_AUTO_TEST_CASE(ACameraPipelineDescReadsItsForms)
{
	const auto read = [this](std::string_view text) {
		auto desc = std::dynamic_pointer_cast<scn::camera_pipeline_desc>(descs->create_instance("camera_pipeline_desc", res::tag{}));
		BOOST_REQUIRE(desc);
		desc->deserialize(*descs, boost::json::parse(text).as_object());
		return desc;
	};

	const auto full = read(R"({"pipeline":"res://p.pipeline.desc","cull_mask":5,"refresh":"on_request",
		"rect":{"left":1,"right":3,"top":2,"bottom":4}})");
	BOOST_TEST(full->pipeline.view() == "res://p.pipeline.desc");
	BOOST_TEST(full->cull_mask == 5u);
	BOOST_TEST((full->refresh == scn::camera_refresh::on_request));
	BOOST_REQUIRE(full->rect.has_value());
	BOOST_TEST((*full->rect == scn::ortho_rect{ 1.f, 3.f, 2.f, 4.f }));

	const auto by_guid = read(R"({"pipeline":{"guid":"3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f","path":"res://p.pipeline.desc"},"rect":null})");
	BOOST_TEST(by_guid->pipeline.view() == "res://p.pipeline.desc");
	BOOST_TEST(!by_guid->rect.has_value());

	const auto wrong = read(R"({"pipeline":7,"cull_mask":"x","refresh":"sometimes","rect":5})");
	BOOST_TEST(!wrong->pipeline.is_valid());
	BOOST_TEST(wrong->cull_mask == ~std::uint32_t{ 0 });
	BOOST_TEST((wrong->refresh == scn::camera_refresh::every_frame));
	BOOST_TEST(!wrong->rect.has_value());

	boost::json::object written;
	read("{}")->serialize(written);
	for (const auto& member : written) BOOST_TEST(std::string_view(member.key()) == "__type");

	entt::registry reg;
	const auto entity = reg.create();
	scn::assemble_camera_pipeline(reg, entity, *read(R"({"rect":{"left":0,"right":0,"top":0,"bottom":0}})"), "cam");
	BOOST_TEST(!reg.get<scn::camera_pipeline>(entity).rect.has_value());
}

BOOST_AUTO_TEST_CASE(ACameraPipelineRoundTripsWithoutTheRedrawRequest)
{
	entt::registry source;
	const entt::entity node = source.create();
	source.emplace<scn::camera_pipeline>(node, scn::camera_pipeline{ res::tag{ "res://p.pipeline.desc" },
		scn::spatial_mask::from_raw(5), scn::camera_refresh::on_request, true, scn::ortho_rect{ 1.f, 3.f, 2.f, 4.f } });

	const scn::component_entry* entry = catalog.find("scn.camera_pipeline");
	BOOST_REQUIRE(entry && entry->schema);
	boost::json::object data;
	BOOST_REQUIRE(entry->write(*entry->schema, source, node, data));
	entt::registry target;
	const entt::entity restored = target.create();
	BOOST_REQUIRE(entry->read(*entry->schema, target, restored, data, desc::read_context{}));

	const auto& view = target.get<scn::camera_pipeline>(restored);
	BOOST_TEST(view.pipeline.view() == "res://p.pipeline.desc");
	BOOST_TEST(view.cull_mask.raw() == 5u);
	BOOST_TEST((view.refresh == scn::camera_refresh::on_request));
	BOOST_TEST(!view.redraw);
	BOOST_REQUIRE(view.rect.has_value());
	BOOST_TEST((*view.rect == scn::ortho_rect{ 1.f, 3.f, 2.f, 4.f }));
}

BOOST_AUTO_TEST_CASE(AWorldDisplayDescReadsItsForms)
{
	const auto read = [this](std::string_view text) {
		auto desc = std::dynamic_pointer_cast<scn::world_display_desc>(descs->create_instance("world_display_desc", res::tag{}));
		BOOST_REQUIRE(desc);
		desc->deserialize(*descs, boost::json::parse(text).as_object());
		return desc;
	};

	const auto full = read(R"({"world":"hud","camera":["00000000000000a1","fedcba9876543210"],"output":"screen","z":10,"uv_rect":[0.5,0,0.5,1],
		"anchors":{"min":[0,0.5],"max":[0.5,1],"offset_min":[8,0],"offset_max":[0,-8]}})");
	BOOST_TEST(full->world == "hud");
	BOOST_TEST(full->camera.ids == (std::vector<std::uint64_t>{ 0xa1, 0xfedcba9876543210 }), boost::test_tools::per_element());
	boost::json::object full_text;
	full->serialize(full_text);
	BOOST_TEST(boost::json::serialize(full_text.at("camera")) == R"(["00000000000000a1","fedcba9876543210"])");
	BOOST_TEST((full->output == scn::display_output::screen));
	BOOST_TEST(full->z == 10);
	BOOST_REQUIRE(full->uv_rect.has_value());
	BOOST_TEST((*full->uv_rect == glm::vec4{ 0.5f, 0.f, 0.5f, 1.f }));
	BOOST_REQUIRE(full->anchors.has_value());
	BOOST_TEST((*full->anchors == scn::display_anchors{ { 0.f, 0.5f }, { 0.5f, 1.f }, { 8.f, 0.f }, { 0.f, -8.f } }));

	const auto wrong = read(R"({"output":"sideways","uv_rect":"all","anchors":3})");
	BOOST_TEST((wrong->output == scn::display_output::object));
	BOOST_TEST(!wrong->uv_rect.has_value());
	BOOST_TEST(!wrong->anchors.has_value());

	auto cleared = std::dynamic_pointer_cast<scn::world_display_desc>(descs->create_instance("world_display_desc", res::tag{}));
	BOOST_REQUIRE(cleared);
	cleared->anchors.emplace();
	cleared->uv_rect.emplace(1.f);
	cleared->camera.ids = { 7 };
	cleared->deserialize(*descs, boost::json::parse(R"({"anchors":null,"uv_rect":null,"camera":null})").as_object());
	BOOST_TEST(!cleared->anchors.has_value());
	BOOST_TEST(!cleared->uv_rect.has_value());
	BOOST_TEST(cleared->camera.ids.empty());

	boost::json::object written;
	read("{}")->serialize(written);
	for (const auto& member : written) BOOST_TEST(std::string_view(member.key()) == "__type");

	entt::registry reg;
	const auto entity = reg.create();
	scn::assemble_world_display(reg, entity, *full, "monitor");
	BOOST_TEST((reg.get<scn::world_display>(entity) == scn::world_display{ full->world, full->camera.ids, full->output, full->z, full->anchors, full->uv_rect }));
	scn::assemble_world_display(reg, entity, *read(R"({"uv_rect":[0,0,0,1]})"), "monitor");
	BOOST_TEST(!reg.get<scn::world_display>(entity).uv_rect.has_value());

	scn::world_display_desc endless;
	endless.anchors.emplace();
	endless.anchors->offset_max.y = std::numeric_limits<float>::infinity();
	scn::assemble_world_display(reg, entity, endless, "monitor");
	BOOST_TEST(!reg.get<scn::world_display>(entity).anchors.has_value());
}

// A path that is dropped would show the first camera of the world instead of the named one.
BOOST_AUTO_TEST_CASE(AWrongCameraPathOfADisplayNamesNoCamera)
{
	const auto camera = [this](std::string_view text) {
		auto desc = std::dynamic_pointer_cast<scn::world_display_desc>(descs->create_instance("world_display_desc", res::tag{}));
		BOOST_REQUIRE(desc);
		desc->deserialize(*descs, boost::json::object{ { "camera", boost::json::parse(text) } });
		return desc->camera.ids;
	};
	using ids = std::vector<std::uint64_t>;
	BOOST_TEST((camera(R"(["00000000000000a1",7])") == ids{ 0xa1, desc::invalid_node_id }));
	BOOST_TEST((camera(R"(["a1"])") == ids{ desc::invalid_node_id }));
	BOOST_TEST((camera(R"("00000000000000a1")") == ids{ desc::invalid_node_id }));
	BOOST_TEST((camera(R"(["0000000000000000"])") == ids{ desc::invalid_node_id }));
	BOOST_TEST(camera("[]").empty());
}

BOOST_AUTO_TEST_CASE(ADisplayInputDescReadsAndRoundTrips)
{
	const auto read = [this](std::string_view text) {
		auto desc = std::dynamic_pointer_cast<scn::display_input_desc>(descs->create_instance("display_input_desc", res::tag{}));
		BOOST_REQUIRE(desc);
		desc->deserialize(*descs, boost::json::parse(text).as_object());
		return desc;
	};

	const auto full = read(R"({"mode":"none","modal_to_world":true})");
	entt::registry source;
	const entt::entity node = source.create();
	scn::assemble_display_input(source, node, *full, "monitor");
	const scn::display_input shown{ scn::display_input_mode::none, true };
	BOOST_TEST((source.get<scn::display_input>(node) == shown));

	const auto wrong = read(R"({"mode":"sideways"})");
	BOOST_TEST((wrong->mode == scn::display_input_mode::pointer));
	BOOST_TEST(!wrong->modal_to_world);
	boost::json::object written;
	read("{}")->serialize(written);
	for (const auto& member : written) BOOST_TEST(std::string_view(member.key()) == "__type");

	const scn::component_entry* entry = catalog.find("scn.display_input");
	BOOST_REQUIRE(entry && entry->schema);
	boost::json::object data;
	BOOST_REQUIRE(entry->write(*entry->schema, source, node, data));
	entt::registry target;
	const entt::entity restored = target.create();
	BOOST_REQUIRE(entry->read(*entry->schema, target, restored, data, desc::read_context{}));
	BOOST_TEST((target.get<scn::display_input>(restored) == shown));
}

BOOST_AUTO_TEST_CASE(ADisplayFitDescReadsItsFields)
{
	auto desc = std::dynamic_pointer_cast<scn::display_fit_desc>(descs->create_instance("display_fit_desc", res::tag{}));
	BOOST_REQUIRE(desc);
	desc->deserialize(*descs, boost::json::parse(R"({"mode":"resize","reference_height":720,"player_scale":1.5})").as_object());
	entt::registry reg;
	const entt::entity node = reg.create();
	scn::assemble_display_fit(reg, node, *desc, "monitor");
	BOOST_TEST((reg.get<scn::display_fit>(node) == scn::display_fit{ scn::display_fit_mode::resize, 720.f, 1.5f }));
	BOOST_REQUIRE(catalog.find("scn.display_fit"));

	// A file from before the field (#1827) follows the monitor and is written as it was.
	boost::json::object written;
	desc->serialize(written);
	BOOST_TEST(!written.contains("system_scale"));
	desc->deserialize(*descs, boost::json::parse(R"({"mode":"resize","system_scale":false})").as_object());
	scn::assemble_display_fit(reg, node, *desc, "monitor");
	BOOST_TEST(!reg.get<scn::display_fit>(node).system_scale);
}

BOOST_AUTO_TEST_CASE(AWorldDisplayRoundTrips)
{
	const scn::world_display shown{ "hud", { 7, 0xfedcba9876543210 }, scn::display_output::screen, -2,
		scn::display_anchors{ { 0.f, 0.5f }, { 0.5f, 1.f }, { 8.f, 0.f }, { 0.f, -8.f } }, glm::vec4{ 0.5f, 0.f, 0.5f, 1.f } };
	entt::registry source;
	const entt::entity node = source.create();
	source.emplace<scn::world_display>(node, shown);

	const scn::component_entry* entry = catalog.find("scn.world_display");
	BOOST_REQUIRE(entry && entry->schema);
	boost::json::object data;
	BOOST_REQUIRE(entry->write(*entry->schema, source, node, data));
	entt::registry target;
	const entt::entity restored = target.create();
	BOOST_REQUIRE(entry->read(*entry->schema, target, restored, data, desc::read_context{}));
	BOOST_TEST((target.get<scn::world_display>(restored) == shown));

	source.replace<scn::world_display>(node);
	boost::json::object plain;
	BOOST_REQUIRE(entry->write(*entry->schema, source, node, plain));
	const entt::entity untouched = target.create();
	BOOST_REQUIRE(entry->read(*entry->schema, target, untouched, plain, desc::read_context{}));
	BOOST_TEST((target.get<scn::world_display>(untouched) == scn::world_display{}));
}

BOOST_AUTO_TEST_SUITE_END()
