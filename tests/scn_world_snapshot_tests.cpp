#include <boost/test/unit_test.hpp>
#include <boost/json/serialize.hpp>
#include "test_scene_env.hpp"
#include <snk/common/logger/engine_log_sinks.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/scn_text_key.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/level/scn_world_snapshot.h>
#include <snk/desc/desc_migrations.h>
#include <snk/scene/scn_blackboard_catalog.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_component_schema.h>
#include <snk/scene/scn_geometry_holds.h>
#include <snk/render/geom/rnd_geometry_desc.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_animation_collection_desc.h>
#include <snk/scene/scn_animation_collection_desc.h>
#include <snk/scene/scn_material_desc.h>
#include <snk/scene/scn_skybox_desc.h>
#include <snk/scene/scn_transform_system.h>
#include <snk/ecs/ecs_channel.hpp>
#include <snk/ecs/ecs_system.h>
#include <memory>
#include <snk/ecs/ecs_random.hpp>
#include <entt/entt.hpp>
#include <cstdint>
#include <cstring>
#include <format>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Snapshot and restore of a live world (#599, HOT_RELOAD_PLAY.md sections 4 and 6): every saved component comes back
// field by field, entity references point at the restored entities, runtime entities without a node path come back
// too, time and the random stream continue where they stood, and what cannot be saved is reported.

namespace snapshot_test
{
	// A module's runtime entity: no node path, a reference to another entity, an id the test finds it by.
	struct bullet
	{
		int id = 0;
		entt::entity owner = entt::null;
		float speed = 0.f;
	};
	BOOST_DESCRIBE_STRUCT(bullet, (), (id, owner, speed))

	struct score
	{
		int points = 0;
	};
	BOOST_DESCRIBE_STRUCT(score, (), (points))

	struct scratch
	{
		int value = 0;
	};

	struct no_schema
	{
		int value = 0;
	};

	struct editor_marker
	{
	};

	template<typename T>
	std::shared_ptr<const desc::schema_binding> schema_of(std::string_view name)
	{
		return desc::bind_described<T>(name, 1, desc::schema_kind::component);
	}

	// Components whose fields hold entities: compared through the mapping, the rest as JSON.
	const std::set<std::string, std::less<>> k_entity_fields = { "scn.parent", "scn.children", "scn.skinning", "test.bullet" };

	struct snapshot_fixture : test_util::scene_env
	{
		snapshot_fixture()
			: layer{ &catalog }
		{
			scn::register_engine_components(catalog);
			layer.add<bullet>("test.bullet", schema_of<bullet>("test.bullet"));
			layer.add_ctx<score>("test.score", schema_of<score>("test.score"));
			layer.add<no_schema>("test.no_schema", nullptr);
			layer.add_editor_only<editor_marker>("test.editor_marker");
		}

		void spawn(entt::registry& reg)
		{
			const auto tag = put("snap.prefab.desc", R"({"__type":"prefab_desc","__version":5,"children":[
				{"__id":"00000000000000b1","name":"Cam","transform":{"position":[0,2,5]},
					"components":{"camera":{"__type":"camera_desc","__version":2,"fov":70}}},
				{"__id":"00000000000000b2","name":"Sun","components":{"light":{"__type":"directional_light_desc"}}},
				{"__id":"00000000000000b3","name":"Body","transform":{"position":[1,0,0]},"components":{
					"mesh":{"__type":"mesh_node_desc","vx_begin":4,"vx_end":10,"ind_begin":0,"ind_end":12},
					"skin":{"__type":"skinning_desc","bone_count":3}},
					"children":[{"__id":"00000000000000b4","name":"Hand","transform":{"rotation":[0,45,0]},
						"components":{"bone":{"__type":"bone_desc"}}}]},
				{"__id":"00000000000000b5","name":"Animator","components":{"player":{"__type":"timeline_player_desc"}}}
			]})");
			const entt::entity root = reg.create();
			scn::assemble_prefab(*assembler, reg, root, *load<scn::prefab_desc>(tag), "level", tag);
		}

		entt::entity find_named(const entt::registry& reg, std::string_view name) const
		{
			for (const auto [entity, named] : reg.view<scn::name_component>().each()) {
				if (named.name == name) {
					return entity;
				}
			}
			return entt::null;
		}

		// The restored entity of `entity`: by node path, else by the bullet id.
		entt::entity counterpart(const entt::registry& from, entt::entity entity, entt::registry& to) const
		{
			if (entity == entt::null) {
				return entt::null;
			}
			if (const auto* path = from.try_get<scn::node_id_component>(entity); path && !path->path.empty()) {
				return scn::node_index::get(to).find(path->path);
			}
			if (const auto* named = from.try_get<scn::name_component>(entity)) {
				return find_named(to, named->name);
			}
			if (const auto* shot = from.try_get<bullet>(entity)) {
				for (const auto [other, restored] : to.view<bullet>().each()) {
					if (restored.id == shot->id) {
						return other;
					}
				}
			}
			return entt::null;
		}

		json::object value_of(const scn::component_entry& entry, const entt::registry& reg, entt::entity entity) const
		{
			json::object out;
			entry.write(*entry.schema, reg, entity, out);
			return out;
		}

		desc::read_context read_context() const
		{
			desc::read_context ctx;
			ctx.system = descs.get();
			return ctx;
		}

		scn::component_catalog catalog;
		scn::component_catalog layer;
	};

	void erase_versions(json::value& value)
	{
		if (json::object* object = value.if_object()) {
			object->erase("__version");
			for (auto& member : *object) erase_versions(member.value());
		} else if (json::array* array = value.if_array()) {
			for (json::value& element : *array) erase_versions(element);
		}
	}

	// As capture_world without a desc system wrote it before module API 5.0; a game may keep such snapshots in its saves.
	json::object without_versions(json::object snapshot)
	{
		erase_versions(snapshot.at("ctx"));
		erase_versions(snapshot.at("entities"));
		snapshot.erase("typed_versions");
		snapshot.erase("component_versions");
		return snapshot;
	}
}

using namespace snapshot_test;

BOOST_FIXTURE_TEST_SUITE(WorldSnapshot, snapshot_fixture)

BOOST_AUTO_TEST_CASE(EverySavedComponentComesBackFieldByField)
{
	scn::world_context source{ 1, "main" };
	entt::registry& from = source.state();
	spawn(from);
	const entt::entity body = find_named(from, "Body");
	BOOST_REQUIRE(body != entt::null);
	const entt::entity first = from.create();
	from.emplace<bullet>(first, bullet{ 1, body, 4.5f });
	const entt::entity second = from.create();
	from.emplace<bullet>(second, bullet{ 2, first, 9.f });
	from.ctx().emplace<score>(score{ 17 });

	scn::snapshot_report captured;
	const json::object snapshot = scn::capture_world(source, layer, *descs, captured);
	BOOST_TEST(captured.unsaved.empty());

	scn::world_context target{ 1, "main" };
	entt::registry& to = target.state();
	scn::snapshot_report restored;
	BOOST_REQUIRE(scn::restore_world(target, snapshot, layer, read_context(), restored));
	BOOST_TEST(restored.unknown.empty());
	BOOST_TEST(restored.partial.empty());
	BOOST_TEST(restored.entities == captured.entities);

	std::size_t compared = 0;
	for (const entt::entity entity : *std::as_const(from).storage<entt::entity>()) {
		if (!from.valid(entity)) {
			continue;
		}
		const entt::entity copy = counterpart(from, entity, to);
		BOOST_REQUIRE_MESSAGE(copy != entt::null, "an entity was not restored");
		layer.for_each([&](const scn::component_entry& entry) {
			if (entry.category != scn::component_category::data || !entry.saved() || !entry.contains(from, entity)) {
				return;
			}
			BOOST_REQUIRE_MESSAGE(entry.contains(to, copy), entry.name << " was not restored");
			++compared;
			if (k_entity_fields.contains(entry.name)) {
				return;
			}
			// Parenthesised: Boost.Test would compare json::object as a collection, which MSVC cannot instantiate.
			const json::object before = value_of(entry, from, entity);
			const json::object after = value_of(entry, to, copy);
			BOOST_TEST((before == after), entry.name << " differs after the restore: " << json::serialize(before) << " vs " << json::serialize(after));
		});

		if (const auto* parent = from.try_get<scn::parent_component>(entity)) {
			BOOST_TEST((to.get<scn::parent_component>(copy).parent == counterpart(from, parent->parent, to)));
		}
		if (const auto* children = from.try_get<scn::children_component>(entity)) {
			const auto& restored_children = to.get<scn::children_component>(copy).children;
			BOOST_REQUIRE_EQUAL(restored_children.size(), children->children.size());
			for (std::size_t i = 0; i < restored_children.size(); ++i) {
				BOOST_TEST((restored_children[i] == counterpart(from, children->children[i], to)));
			}
		}
		if (const auto* skin = from.try_get<scn::skinning_component>(entity)) {
			BOOST_TEST((to.get<scn::skinning_component>(copy).skeleton_entity == counterpart(from, skin->skeleton_entity, to)));
			BOOST_TEST(to.get<scn::skinning_component>(copy).skinning_tag.view() == skin->skinning_tag.view());
		}
		if (const auto* shot = from.try_get<bullet>(entity)) {
			const auto& copy_shot = to.get<bullet>(copy);
			BOOST_TEST(copy_shot.id == shot->id);
			BOOST_TEST(copy_shot.speed == shot->speed);
			BOOST_TEST((copy_shot.owner == counterpart(from, shot->owner, to)));
		}
	}
	BOOST_TEST(compared > 20u);
	BOOST_TEST(to.ctx().get<score>().points == 17);
	BOOST_TEST(scn::node_index::get(to).size() == scn::node_index::get(from).size());
}

BOOST_AUTO_TEST_CASE(DerivedComponentsAreRebuiltForTheFirstFrame)
{
	scn::world_context source{ 1, "main" };
	spawn(source.state());
	scn::snapshot_report report;
	const json::object snapshot = scn::capture_world(source, layer, *descs, report);
	for (const auto& entity : snapshot.at("entities").as_array()) {
		const auto& components = entity.as_object().at("components").as_object();
		BOOST_TEST(!components.contains("scn.world_transform"));
		BOOST_TEST(!components.contains("scn.bone_matrices"));
	}

	scn::world_context target{ 1, "main" };
	entt::registry& to = target.state();
	BOOST_REQUIRE(scn::restore_world(target, snapshot, layer, read_context(), report));
	for (const auto entity : to.view<scn::local_transform>()) {
		BOOST_TEST(to.all_of<scn::world_transform>(entity));
	}
	BOOST_TEST(to.ctx().get<ecs::event<scn::transform_updated>>().size() == to.view<scn::local_transform>().size());
	bool skeleton_seen = false;
	for (const auto [entity, skeleton] : to.view<scn::skeleton_component>().each()) {
		skeleton_seen = true;
		BOOST_TEST(to.get<scn::bone_matrices_component>(entity).matrices.size() == static_cast<std::size_t>(skeleton.bone_count));
	}
	BOOST_TEST(skeleton_seen);
}

// #2241: the skeleton a mesh is skinned to stands on its own model, and a restore must not mix two up.
BOOST_AUTO_TEST_CASE(TwoModelsUnderOneNode_ComeBackWithASkeletonEach)
{
	scn::world_context source{ 1, "main" };
	entt::registry& from = source.state();
	const auto node = [&from](entt::entity parent, std::string name) {
		const entt::entity entity = from.create();
		from.emplace<scn::name_component>(entity).name = std::move(name);
		from.emplace<scn::local_transform>(entity);
		if (parent != entt::null) {
			from.emplace<scn::parent_component>(entity, parent);
			from.get_or_emplace<scn::children_component>(parent).children.push_back(entity);
		}
		return entity;
	};
	const res::tag tag{ "memory://t/hero.prefab.desc" };
	const entt::entity group = node(entt::null, "group");
	for (const std::string side : { "left", "right" }) {
		const entt::entity model = node(group, side);
		from.emplace<scn::prefab_instance>(model, scn::prefab_instance{ tag, {}, res::tag{ "memory://t/level.world.desc" } });
		from.emplace<scn::skeleton_component>(model, scn::skeleton_component{ .skinning_tag = tag, .bone_count = 1 });
		from.emplace<scn::skinning_component>(node(model, side + " mesh"), scn::skinning_component{ tag, model });
	}

	scn::snapshot_report report;
	const json::object snapshot = scn::capture_world(source, layer, *descs, report);
	scn::world_context target{ 1, "main" };
	entt::registry& to = target.state();
	BOOST_REQUIRE(scn::restore_world(target, snapshot, layer, read_context(), report));

	for (const std::string side : { "left", "right" }) {
		const entt::entity model = find_named(to, side);
		const entt::entity mesh = find_named(to, side + " mesh");
		BOOST_REQUIRE((model != entt::null && mesh != entt::null));
		BOOST_TEST((to.get<scn::skinning_component>(mesh).skeleton_entity == model));
		BOOST_TEST(to.get<scn::bone_matrices_component>(model).matrices.size() == 1u);
	}
}

BOOST_AUTO_TEST_CASE(ATranslatedStringIsNotSaved)
{
	scn::world_context source{ 1, "main" };
	const entt::entity label = source.state().create();
	source.state().emplace<scn::text_key>(label).key = "play";
	source.state().emplace<scn::localized_text>(label).text = "translated";
	scn::snapshot_report report;
	const std::string saved = json::serialize(scn::capture_world(source, layer, *descs, report));
	BOOST_TEST(saved.find("scn.text_key") != std::string::npos);
	BOOST_TEST(saved.find("scn.localized_text") == std::string::npos);
	BOOST_TEST(saved.find("translated") == std::string::npos);
}

BOOST_AUTO_TEST_CASE(TimeAndRandomStreamContinueWhereTheyStood)
{
	scn::world_context source{ 3, "main" };
	source.seed(42);
	source.set_mode(ecs::run_mode::play);
	source.begin_frame(std::chrono::duration<float>(0.0371f));
	auto& stream = source.state().ctx().get<ecs::rng>();
	(void)stream.next_u32();
	(void)stream.next_u32();

	scn::snapshot_report report;
	const json::object snapshot = scn::capture_world(source, layer, *descs, report);
	scn::world_context target{ 3, "main" };
	BOOST_REQUIRE(scn::restore_world(target, snapshot, layer, read_context(), report));

	BOOST_TEST(target.state().ctx().get<scn::world_time>().seconds == source.state().ctx().get<scn::world_time>().seconds);
	BOOST_TEST(target.stepper().accumulator() == source.stepper().accumulator());
	auto& continued = target.state().ctx().get<ecs::rng>();
	BOOST_TEST(continued.seed() == stream.seed());
	for (int i = 0; i < 5; ++i) {
		BOOST_TEST(continued.next_u32() == stream.next_u32());
	}

	target.set_mode(ecs::run_mode::play);
	source.begin_frame(std::chrono::duration<float>(0.02f));
	target.begin_frame(std::chrono::duration<float>(0.02f));
	BOOST_TEST(target.fixed_steps() == source.fixed_steps());
}

BOOST_AUTO_TEST_CASE(RunStateOfTheSetIsRestored)
{
	scn::context_set set("play", nullptr);
	set.step(5);
	set.restore_run_state(1234, 3);
	BOOST_TEST(set.frames_run() == 1234u);
	BOOST_TEST(set.pending_steps() == 3u);

	scn::context_set paused("play", nullptr);
	paused.set_mode(ecs::run_mode::pause);
	paused.restore_run_state(7, 3);
	BOOST_TEST(paused.frames_run() == 7u);
	BOOST_TEST(paused.pending_steps() == 0u);
}

BOOST_AUTO_TEST_CASE(WhatCannotBeSavedOrPlacedIsReported)
{
	scn::world_context source{ 1, "main" };
	entt::registry& from = source.state();
	const entt::entity kept = from.create();
	from.emplace<no_schema>(kept);
	from.emplace<scratch>(kept);
	from.emplace<bullet>(kept, bullet{ 5 });
	const entt::entity editor_camera = from.create();
	from.emplace<editor_marker>(editor_camera);

	scn::snapshot_report captured;
	const json::object snapshot = scn::capture_world(source, layer, *descs, captured);
	BOOST_TEST(captured.entities == 1u);
	BOOST_TEST(captured.unsaved.at("test.no_schema") == 1u);
	BOOST_TEST(captured.unsaved.size() == 2u); // and the storage of `scratch`, which the catalog does not know

	scn::world_context target{ 1, "main" };
	scn::snapshot_report restored;
	BOOST_REQUIRE(scn::restore_world(target, snapshot, catalog, read_context(), restored)); // the engine's only
	BOOST_TEST(restored.unknown.at("test.bullet") == 1u);
}

// #600 (HOT_RELOAD_PLAY.md 4.4): a blackboard value comes back when its type is registered with a schema; any other is
// reported as lost. Registering is optional and engine types are not affected.
BOOST_AUTO_TEST_CASE(BlackboardValuesWithASchemaComeBack_OthersAreReported)
{
	scn::blackboard_catalog types;
	BOOST_REQUIRE(types.add<score>("test.score", schema_of<score>("test.score")));
	BOOST_TEST(!types.add<scratch>("test.scratch", nullptr)); // only with a schema
	ecs::blackboard_data board;
	board.write("hud.score", entt::type_hash<score>::value(), entt::type_name<score>::value(), std::make_shared<const score>(score{ 17 }), 0);
	board.write("hud.scratch", entt::type_hash<scratch>::value(), entt::type_name<scratch>::value(), std::make_shared<const scratch>(scratch{ 3 }), 0);
	board.commit();

	scn::snapshot_report captured;
	const json::array saved = scn::capture_blackboard(board, types, captured);
	BOOST_REQUIRE(saved.size() == 1u);
	BOOST_TEST(captured.unsaved.at(std::string{ entt::type_name<scratch>::value() }) == 1u);

	ecs::blackboard_data restored_board;
	scn::snapshot_report restored;
	scn::restore_blackboard(restored_board, saved, types, read_context(), restored);
	const ecs::blackboard_reader reader{ &restored_board };
	const score* value = reader.find(ecs::bb_key<score>{ "hud.score" });
	BOOST_REQUIRE(value != nullptr);
	BOOST_TEST(value->points == 17);
	BOOST_TEST(restored_board.committed().size() == 1u);
	BOOST_TEST(restored.unknown.empty());
	BOOST_TEST(restored.partial.empty());

	const scn::blackboard_catalog none;
	ecs::blackboard_data forgotten;
	scn::snapshot_report unknown;
	scn::restore_blackboard(forgotten, saved, none, read_context(), unknown);
	BOOST_TEST(unknown.unknown.at("test.score") == 1u);
	BOOST_TEST(forgotten.committed().empty());

	json::array changed = saved;
	changed.at(0).as_object().at("value").as_object()["points"] = "many";
	ecs::blackboard_data defaulted;
	scn::snapshot_report partial;
	scn::restore_blackboard(defaulted, changed, types, read_context(), partial);
	BOOST_TEST(partial.partial.at("test.score") == 1u);
	const score* kept_default = ecs::blackboard_reader{ &defaulted }.find(ecs::bb_key<score>{ "hud.score" });
	BOOST_REQUIRE(kept_default != nullptr);
	BOOST_TEST(kept_default->points == 0);
}

// #1238: Play hands restore_blackboard a desc system and no owner (edt_play_session), as it does restore_world. An
// inline desc in a value is read under a stood-in owner, so it comes back instead of keeping an empty handle.
BOOST_AUTO_TEST_CASE(AnInlineDescInABlackboardValueComesBack)
{
	const auto sky_tag = put("board.sky.desc", R"({"__type":"skybox_desc","material":{"__type":"material_desc","queue":"transparent",
		"shader":"res://shaders/sky.shader.desc"}})");
	const auto sky = std::dynamic_pointer_cast<scn::skybox_desc>(require_loaded<desc::desc_base>(sky_tag).get_sync());
	BOOST_REQUIRE(sky && sky->material.is_valid());
	scn::blackboard_catalog types;
	BOOST_REQUIRE(types.add<scn::material_desc_component>("test.material", catalog.find("scn.material_desc")->schema));
	ecs::blackboard_data board;
	board.write("sky.material", entt::type_hash<scn::material_desc_component>::value(), entt::type_name<scn::material_desc_component>::value(),
		std::make_shared<const scn::material_desc_component>(scn::material_desc_component{ sky->material, false }), 0);
	board.commit();

	scn::snapshot_report report;
	const json::array saved = scn::capture_blackboard(board, types, report);
	BOOST_REQUIRE(saved.size() == 1u);
	ecs::blackboard_data restored_board;
	scn::restore_blackboard(restored_board, saved, types, read_context(), report);
	BOOST_TEST(report.partial.empty());
	pump();

	const auto* restored = ecs::blackboard_reader{ &restored_board }.find(ecs::bb_key<scn::material_desc_component>{ "sky.material" });
	BOOST_REQUIRE(restored != nullptr);
	BOOST_TEST(desc::is_override_tag(restored->mlt_desc.get_tag().view()));
	BOOST_REQUIRE(restored->mlt_desc.get_sync());
	BOOST_TEST((restored->mlt_desc.get_sync()->queue == scn::pass_queue::TRANSPARENT));
	BOOST_TEST(restored->mlt_desc.get_sync()->shader.get_tag().string() == "res://shaders/sky.shader.desc");
}

// #1238 after #1236: the inline desc of a blackboard value is written with the version of its type, so restoring it does
// not run a step of that type over data of the current format.
BOOST_AUTO_TEST_CASE(AnInlineDescInABlackboardValueIsNotMigratedAgain)
{
	const auto sky_tag = put("board.steps.sky.desc", R"({"__type":"skybox_desc","material":{"__type":"material_desc","queue":"transparent",
		"shader":"res://shaders/sky.shader.desc"}})");
	const auto sky = std::dynamic_pointer_cast<scn::skybox_desc>(require_loaded<desc::desc_base>(sky_tag).get_sync());
	BOOST_REQUIRE(sky && sky->material.is_valid());
	// From here the format of material_desc has one more step; what is loaded is of the format before it.
	descs->register_migration("material_desc", descs->current_version("material_desc"), [](json::object& o) { o["queue"] = "opaque"; });
	scn::blackboard_catalog types;
	BOOST_REQUIRE(types.add<scn::material_desc_component>("test.material", catalog.find("scn.material_desc")->schema));
	ecs::blackboard_data board;
	board.write("sky.material", entt::type_hash<scn::material_desc_component>::value(), entt::type_name<scn::material_desc_component>::value(),
		std::make_shared<const scn::material_desc_component>(scn::material_desc_component{ sky->material, false }), 0);
	board.commit();

	scn::snapshot_report report;
	const json::array saved = scn::capture_blackboard(board, types, report);
	BOOST_REQUIRE(saved.size() == 1u);
	const std::string text = json::serialize(saved);
	BOOST_TEST(text.find(std::format(R"("__type":"material_desc","__version":{})", descs->current_version("material_desc"))) != std::string::npos, text);
	ecs::blackboard_data restored_board;
	scn::restore_blackboard(restored_board, saved, types, read_context(), report);
	pump();

	const auto* restored = ecs::blackboard_reader{ &restored_board }.find(ecs::bb_key<scn::material_desc_component>{ "sky.material" });
	BOOST_REQUIRE(restored != nullptr);
	BOOST_REQUIRE(restored->mlt_desc.get_sync());
	BOOST_TEST((restored->mlt_desc.get_sync()->queue == scn::pass_queue::TRANSPARENT));
}

BOOST_AUTO_TEST_CASE(AFieldThatChangedItsTypeIsReportedAsPartial)
{
	scn::world_context source{ 1, "main" };
	const entt::entity shot = source.state().create();
	source.state().emplace<bullet>(shot, bullet{ 7 });
	scn::snapshot_report report;
	json::object snapshot = scn::capture_world(source, layer, *descs, report);
	snapshot.at("entities").as_array().at(0).as_object().at("components").as_object().at("test.bullet").as_object()["speed"] = "fast";

	scn::world_context target{ 1, "main" };
	scn::snapshot_report restored;
	BOOST_REQUIRE(scn::restore_world(target, snapshot, layer, read_context(), restored));
	BOOST_TEST(restored.partial.at("test.bullet") == 1u);
	const auto view = target.state().view<bullet>();
	BOOST_REQUIRE(view.size() == 1u);
	BOOST_TEST(view.get<bullet>(view.front()).id == 7);
	BOOST_TEST(view.get<bullet>(view.front()).speed == 0.f);
}

// #1233: a snapshot records the version of each saved type. A module reload that raised it with a step brings the
// value through the step before the read, so a renamed field keeps its value instead of being dropped as removed.
BOOST_AUTO_TEST_CASE(AComponentOfAnOlderVersion_GoesThroughTheStepsOfItsType)
{
	scn::world_context source{ 1, "main" };
	source.state().emplace<bullet>(source.state().create(), bullet{ 7, entt::null, 2.5f });
	source.state().ctx().emplace<score>(score{ 40 });
	scn::snapshot_report report;
	json::object snapshot = scn::capture_world(source, layer, *descs, report);
	BOOST_TEST(snapshot.at("component_versions").at("test.bullet").as_int64() == 1);
	BOOST_TEST(snapshot.at("component_versions").at("test.score").as_int64() == 1);
	// As the module before the reload wrote them: the fields under their old names.
	json::object& shot = snapshot.at("entities").as_array().at(0).as_object().at("components").as_object().at("test.bullet").as_object();
	json::value speed = shot.at("speed");
	shot.erase("speed");
	shot["velocity"] = std::move(speed);
	json::object& points = snapshot.at("ctx").as_object().at("test.score").as_object();
	json::value total = points.at("points");
	points.erase("points");
	points["total"] = std::move(total);
	descs->register_migration("test.bullet", 1, [](json::object& o) { desc::migrations::rename(o, "/velocity", "/speed"); });
	descs->register_migration("test.score", 1, [](json::object& o) { desc::migrations::rename(o, "/total", "/points"); });

	scn::world_context target{ 1, "main" };
	scn::snapshot_report restored;
	BOOST_REQUIRE(scn::restore_world(target, snapshot, layer, read_context(), restored));
	BOOST_TEST(restored.removed_fields.empty());
	BOOST_TEST(restored.unknown.empty());
	const auto view = target.state().view<bullet>();
	BOOST_REQUIRE(view.size() == 1u);
	BOOST_TEST(view.get<bullet>(view.front()).id == 7);
	BOOST_TEST(view.get<bullet>(view.front()).speed == 2.5f);
	BOOST_REQUIRE(target.state().ctx().contains<score>());
	BOOST_TEST(target.state().ctx().get<score>().points == 40);
}

// A version newer than the type has now (a reload to an older module) is not read by a schema it was not written for.
BOOST_AUTO_TEST_CASE(AComponentOfANewerVersion_IsNotRestored)
{
	scn::world_context source{ 1, "main" };
	source.state().emplace<bullet>(source.state().create(), bullet{ 7 });
	scn::snapshot_report report;
	json::object snapshot = scn::capture_world(source, layer, *descs, report);
	snapshot.at("component_versions").as_object()["test.bullet"] = 3;

	scn::world_context target{ 1, "main" };
	scn::snapshot_report restored;
	BOOST_REQUIRE(scn::restore_world(target, snapshot, layer, read_context(), restored));
	BOOST_TEST(restored.unknown.at("test.bullet") == 1u);
	BOOST_TEST(target.state().view<bullet>().size() == 0u);
}

// A capture from before module API 5.0 may record no versions: its values are read as they are, as before #1233.
BOOST_AUTO_TEST_CASE(ASnapshotWithoutVersions_IsReadAsBefore)
{
	scn::world_context source{ 1, "main" };
	source.state().emplace<bullet>(source.state().create(), bullet{ 7, entt::null, 2.5f });
	scn::snapshot_report report;
	const json::object snapshot = without_versions(scn::capture_world(source, layer, *descs, report));
	BOOST_TEST(!snapshot.contains("component_versions"));
	descs->register_migration("test.bullet", 1, [](json::object& o) { o["speed"] = 0.0; });

	scn::world_context target{ 1, "main" };
	scn::snapshot_report restored;
	BOOST_REQUIRE(scn::restore_world(target, snapshot, layer, read_context(), restored));
	const auto view = target.state().view<bullet>();
	BOOST_REQUIRE(view.size() == 1u);
	BOOST_TEST(view.get<bullet>(view.front()).speed == 2.5f);
}

// #1474: the clips of such a snapshot are gone with its controllers, so play_animation would find none.
BOOST_AUTO_TEST_CASE(ASnapshotWithAnimationControllers_SaysHowToMoveTheModelsAgain)
{
	scn::world_context source{ 1, "main" };
	source.state().emplace<bullet>(source.state().create(), bullet{ 7 });
	scn::snapshot_report report;
	json::object snapshot = scn::capture_world(source, layer, *descs, report);
	snapshot.at("entities").as_array().at(0).as_object().at("components").as_object()["scn.animation_controller"] =
		json::object{ { "current_time", 0.5 }, { "playing", true } };

	std::vector<std::string> warnings;
	const engine::log_sink_handle sink = engine::add_log_sink([&warnings](std::string_view, engine::log_level level, std::string_view text) {
		if (level == engine::log_level::warn && text.find("animation controller") != std::string_view::npos) warnings.emplace_back(text);
	});
	scn::world_context target{ 1, "main" };
	scn::snapshot_report restored;
	BOOST_REQUIRE(scn::restore_world(target, snapshot, layer, read_context(), restored));
	BOOST_TEST(target.state().view<bullet>().size() == 1u);
	BOOST_REQUIRE(warnings.size() == 1u);
	BOOST_TEST(warnings[0].find("until the game calls scn::play_timeline") != std::string::npos, warnings[0]);
	BOOST_TEST(warnings[0].find("scn::play_animation finds none") != std::string::npos, warnings[0]);
}

// #601 (HOT_RELOAD_PLAY.md 7): a field the schema no longer has is dropped, and the report says which type lost one.
BOOST_AUTO_TEST_CASE(AFieldTheSchemaNoLongerHasIsReportedAsRemoved)
{
	scn::world_context source{ 1, "main" };
	source.state().emplace<bullet>(source.state().create(), bullet{ 7 });
	scn::snapshot_report report;
	json::object snapshot = scn::capture_world(source, layer, *descs, report);
	snapshot.at("entities").as_array().at(0).as_object().at("components").as_object().at("test.bullet").as_object()["spin"] = 3;

	scn::world_context target{ 1, "main" };
	scn::snapshot_report restored;
	BOOST_REQUIRE(scn::restore_world(target, snapshot, layer, read_context(), restored));
	BOOST_TEST(restored.removed_fields.at("test.bullet") == 1u);
	BOOST_TEST(restored.partial.empty());
	const auto view = target.state().view<bullet>();
	BOOST_REQUIRE(view.size() == 1u);
	BOOST_TEST(view.get<bullet>(view.front()).id == 7);
}

BOOST_AUTO_TEST_CASE(DescReferencesComeBackThroughTheDescSystem)
{
	const auto material_tag = put("plain.material.desc", R"({"__type":"material_desc","queue":"transparent"})");
	const auto sky_tag = put("sky.desc", R"({"__type":"skybox_desc","material":{"__type":"material_desc","queue":"transparent",
		"shader":"res://shaders/sky.shader.desc"}})");
	const scn::animation_clip_ref run = clip("Run", 2.0f);
	const auto sky = std::dynamic_pointer_cast<scn::skybox_desc>(require_loaded<desc::desc_base>(sky_tag).get_sync());
	BOOST_REQUIRE(sky && sky->material.is_valid());
	BOOST_REQUIRE(desc::is_override_tag(sky->material.get_tag().view()));

	scn::world_context source{ 1, "main" };
	entt::registry& from = source.state();
	const auto named = [&](std::string_view name) {
		const entt::entity entity = from.create();
		from.emplace<scn::name_component>(entity, scn::name_component{ std::string{ name } });
		return entity;
	};
	from.emplace<scn::material_desc_component>(named("Tagged"), scn::material_desc_component{ require_loaded<scn::material_desc>(material_tag), false });
	from.emplace<scn::material_desc_component>(named("Inline"), scn::material_desc_component{ sky->material, false });
	from.emplace<scn::animation_collection_component>(named("Animator"), scn::animation_collection_component{ { run } });
	scn::prefab_instance instance;
	instance.source_prefab = tag_of("p.prefab.desc");
	instance.local_overrides.name = "Root";
	instance.content_of = tag_of("outer.prefab.desc");
	scn::prefab_desc::prefab_node child;
	child.name = "Child";
	child.node_id = 0x42;
	instance.local_overrides.children.push_back(child);
	from.emplace<scn::prefab_instance>(named("Instance"), instance);

	scn::snapshot_report report;
	const json::object snapshot = scn::capture_world(source, layer, *descs, report);
	scn::world_context target{ 1, "main" };
	entt::registry& to = target.state();
	BOOST_REQUIRE(scn::restore_world(target, snapshot, layer, read_context(), report));
	BOOST_TEST(report.partial.empty());
	pump();

	const auto& tagged = to.get<scn::material_desc_component>(find_named(to, "Tagged"));
	BOOST_TEST((tagged.mlt_desc.get_tag() == material_tag));
	BOOST_TEST(tagged.dirty); // compiled again
	BOOST_REQUIRE(tagged.mlt_desc.get_sync());
	BOOST_TEST((tagged.mlt_desc.get_sync()->queue == scn::pass_queue::TRANSPARENT));

	const auto& inline_material = to.get<scn::material_desc_component>(find_named(to, "Inline"));
	BOOST_TEST(desc::is_override_tag(inline_material.mlt_desc.get_tag().view()));
	BOOST_TEST(inline_material.dirty);
	BOOST_REQUIRE(inline_material.mlt_desc.get_sync());
	BOOST_TEST(inline_material.mlt_desc.get_sync()->shader.get_tag().string() == "res://shaders/sky.shader.desc");

	const auto& restored_clips = to.get<scn::animation_collection_component>(find_named(to, "Animator")).clips;
	BOOST_REQUIRE_EQUAL(restored_clips.size(), 1u);
	BOOST_TEST(restored_clips[0].name == "Run");
	BOOST_TEST((restored_clips[0].timeline.get_tag() == run.timeline.get_tag()));

	const auto& restored_instance = to.get<scn::prefab_instance>(find_named(to, "Instance"));
	BOOST_TEST((restored_instance.source_prefab == instance.source_prefab));
	BOOST_TEST((restored_instance.content_of == instance.content_of));
	BOOST_TEST(restored_instance.local_overrides.name == "Root");
	BOOST_REQUIRE_EQUAL(restored_instance.local_overrides.children.size(), 1u);
	BOOST_TEST(restored_instance.local_overrides.children[0].name == "Child");
}

// Review of #1231: an inline desc goes into the snapshot with the version of its type, so restore_world, which runs the
// snapshot through the steps, does not run data of the current format through them again.
BOOST_AUTO_TEST_CASE(AnInlineDescOfATypeWithSteps_ComesBackUnchanged)
{
	const auto sky_tag = put("steps.sky.desc", R"({"__type":"skybox_desc","material":{"__type":"material_desc","queue":"transparent",
		"shader":"res://shaders/sky.shader.desc"}})");
	const auto sky = std::dynamic_pointer_cast<scn::skybox_desc>(require_loaded<desc::desc_base>(sky_tag).get_sync());
	BOOST_REQUIRE(sky && sky->material.is_valid());
	// From here the format of material_desc has one more step; what is loaded is of the format before it.
	descs->register_migration("material_desc", descs->current_version("material_desc"), [](json::object& o) { o["queue"] = "opaque"; });

	scn::world_context source{ 1, "main" };
	const entt::entity entity = source.state().create();
	source.state().emplace<scn::name_component>(entity, scn::name_component{ "Inline" });
	source.state().emplace<scn::material_desc_component>(entity, scn::material_desc_component{ sky->material, false });
	scn::snapshot_report report;
	const json::object snapshot = scn::capture_world(source, layer, *descs, report);
	const std::string text = json::serialize(snapshot);
	BOOST_TEST(text.find(std::format(R"("__type":"material_desc","__version":{})", descs->current_version("material_desc"))) != std::string::npos, text);
	BOOST_TEST(snapshot.at("typed_versions").as_bool());

	scn::world_context target{ 1, "main" };
	BOOST_REQUIRE(scn::restore_world(target, snapshot, layer, read_context(), report));
	pump();
	const auto& restored = target.state().get<scn::material_desc_component>(find_named(target.state(), "Inline"));
	BOOST_REQUIRE(restored.mlt_desc.get_sync());
	BOOST_TEST((restored.mlt_desc.get_sync()->queue == scn::pass_queue::TRANSPARENT));
}

// A capture from before module API 5.0 may hold no versions inside: restore_world brings up only an older root then, so an inline
// desc of a type with steps comes back as it was, not run through them as version 1.
BOOST_AUTO_TEST_CASE(ASnapshotWithoutVersionsInside_ComesBackUnchanged)
{
	const auto sky_tag = put("plain.sky.desc", R"({"__type":"skybox_desc","material":{"__type":"material_desc","queue":"transparent",
		"shader":"res://shaders/sky.shader.desc"}})");
	const auto sky = std::dynamic_pointer_cast<scn::skybox_desc>(require_loaded<desc::desc_base>(sky_tag).get_sync());
	BOOST_REQUIRE(sky && sky->material.is_valid());
	descs->register_migration("material_desc", descs->current_version("material_desc"), [](json::object& o) { o["queue"] = "opaque"; });

	scn::world_context source{ 1, "main" };
	const entt::entity entity = source.state().create();
	source.state().emplace<scn::name_component>(entity, scn::name_component{ "Inline" });
	source.state().emplace<scn::material_desc_component>(entity, scn::material_desc_component{ sky->material, false });
	scn::snapshot_report report;
	const json::object snapshot = without_versions(scn::capture_world(source, layer, *descs, report));
	BOOST_TEST(!snapshot.contains("typed_versions"));

	scn::world_context target{ 1, "main" };
	BOOST_REQUIRE(scn::restore_world(target, snapshot, layer, read_context(), report));
	pump();
	const auto& restored = target.state().get<scn::material_desc_component>(find_named(target.state(), "Inline"));
	BOOST_REQUIRE(restored.mlt_desc.get_sync());
	BOOST_TEST((restored.mlt_desc.get_sync()->queue == scn::pass_queue::TRANSPARENT));
}

BOOST_AUTO_TEST_CASE(TheFirstFrameAfterARestoreComputesTheSameTransforms)
{
	ecs::system_factory systems;
	scn::init_transform_system(systems);
	const auto world_of = [&](scn::context_set& set) -> scn::world_context& {
		auto& world = set.create_context("main", 0);
		set.add_systems(world, { "scn::depth_system", "scn::transform_system" }, systems);
		return world;
	};
	scn::context_set source_set("play", nullptr);
	scn::world_context& source = world_of(source_set);
	spawn(source.state());
	source_set.update(std::chrono::duration<float>(0.016f));

	scn::snapshot_report report;
	const json::object snapshot = scn::capture_world(source, layer, *descs, report);
	scn::context_set target_set("play", nullptr);
	scn::world_context& target = world_of(target_set);
	BOOST_REQUIRE(scn::restore_world(target, snapshot, layer, read_context(), report));
	target_set.update(std::chrono::duration<float>(0.016f));

	const entt::registry& from = source.state();
	entt::registry& to = target.state();
	std::size_t checked = 0;
	for (const auto [entity, world] : from.view<scn::world_transform>().each()) {
		const entt::entity copy = counterpart(from, entity, to);
		BOOST_REQUIRE(copy != entt::null);
		BOOST_REQUIRE(to.all_of<scn::world_transform>(copy));
		BOOST_TEST(std::memcmp(&to.get<scn::world_transform>(copy).world, &world.world, sizeof(glm::mat4)) == 0);
		if (const auto* depth = from.try_get<scn::depth_level>(entity)) {
			BOOST_REQUIRE(to.all_of<scn::depth_level>(copy));
			BOOST_TEST(to.get<scn::depth_level>(copy).value == depth->value);
		}
		++checked;
	}
	BOOST_TEST(checked >= 5u);
	// What the render extractor draws: a mesh with its geometry, transform and the renderable mark.
	const entt::entity body = find_named(to, "Body");
	BOOST_TEST((to.all_of<scn::renderable, scn::mesh_component, scn::world_transform>(body)));
}

// #1021: a world of a context set holds the geometry a restored mesh draws, as an assembled one does, so the first
// frame after a restore does not read it again.
BOOST_AUTO_TEST_CASE(ARestoredMesh_HoldsItsGeometry)
{
	descs->register_desc<rnd::geometry_desc>("geometry_desc");
	const res::tag geometry = put("restored.geom.desc",
		R"({"__type":"geometry_desc","layout":{"position":"vec3"},"indices":[0,1,2],"vertices":[]})");
	scn::world_context source{ 1, "main" };
	const entt::entity mesh = source.state().create();
	source.state().emplace<scn::geometry_component>(mesh, scn::geometry_component{ .geom_tag = geometry });
	scn::snapshot_report captured;
	const json::object snapshot = scn::capture_world(source, layer, *descs, captured);

	auto hot_reload = std::make_shared<scn::hot_reload_manager>(*assembler, *rs);
	scn::context_set set("play", hot_reload);
	scn::world_context& target = set.create_context("main", 0);
	scn::snapshot_report restored;
	BOOST_REQUIRE(scn::restore_world(target, snapshot, layer, read_context(), restored));
	pump();

	const scn::geometry_holds& holds = scn::geometry_holds::of(target.state());
	BOOST_REQUIRE(holds.size() == 1u);
	const auto view = target.state().view<scn::geometry_component>();
	BOOST_REQUIRE(view.size() == 1u);
	const auto* held = holds.find(view.front());
	BOOST_REQUIRE(held);
	BOOST_TEST(held->get_tag() == geometry);
	BOOST_TEST(held->is_ready());
}

BOOST_AUTO_TEST_CASE(OnlyAnEmptyWorldTakesASnapshot)
{
	scn::world_context source{ 1, "main" };
	scn::snapshot_report report;
	const json::object snapshot = scn::capture_world(source, layer, *descs, report);

	scn::world_context busy{ 1, "main" };
	(void)busy.state().create();
	BOOST_TEST(!scn::restore_world(busy, snapshot, layer, read_context(), report));

	scn::world_context empty{ 1, "main" };
	json::object other = snapshot;
	other["__type"] = "level_desc";
	BOOST_TEST(!scn::restore_world(empty, other, layer, read_context(), report));
}

// #766 (EPIC-58 section 7.2): an older snapshot is brought up by the steps of the world's desc system; a newer one is
// refused and the world stays empty.
BOOST_AUTO_TEST_CASE(AnOlderSnapshotIsMigrated_ANewerOneRefused)
{
	scn::world_context source{ 1, "main" };
	source.state().ctx().emplace<score>(score{ 17 });
	scn::snapshot_report captured;
	const json::object snapshot = scn::capture_world(source, layer, *descs, captured);

	// The format moves to 2 in this test: its step sets the time the restored world shows.
	descs->register_migration("world_snapshot", 1, [](json::object& o) { o["time"].as_object()["world_time"] = 42.0; });
	scn::world_context migrated{ 1, "main" };
	scn::snapshot_report report;
	BOOST_REQUIRE(scn::restore_world(migrated, snapshot, layer, read_context(), report));
	BOOST_TEST(migrated.state().ctx().get<scn::world_time>().seconds == 42.0);
	BOOST_TEST(snapshot.at("__version").as_int64() == 1); // the caller's copy is not changed

	json::object newer = snapshot;
	newer["__version"] = 3;
	scn::world_context refused{ 1, "main" };
	BOOST_TEST(!scn::restore_world(refused, newer, layer, read_context(), report));
	const auto* entities = std::as_const(refused.state()).storage<entt::entity>();
	BOOST_TEST((entities == nullptr || entities->size() == 0u));
}

// Review of #1231: a snapshot of the current version is still looked into; a typed object newer than this engine reads
// inside it refuses the snapshot.
BOOST_AUTO_TEST_CASE(ASnapshotOfTheCurrentVersion_WithANewerObjectInside_IsRefused)
{
	scn::world_context source{ 1, "main" };
	scn::snapshot_report captured;
	json::object snapshot = scn::capture_world(source, layer, *descs, captured);
	snapshot["later"] = json::object{ { "__type", "world_snapshot" }, { "__version", 7 } };
	scn::world_context refused{ 1, "main" };
	scn::snapshot_report report;
	BOOST_TEST(!scn::restore_world(refused, snapshot, layer, read_context(), report));
}

BOOST_AUTO_TEST_CASE(TheVersionWritten_MustBeWhereTheStepsLead)
{
	BOOST_TEST(scn::world_snapshot_version_problem(*descs).empty());
	descs->register_migration("world_snapshot", 1, [](json::object&) {});
	const std::string problem = scn::world_snapshot_version_problem(*descs);
	BOOST_TEST(problem.find("written at version 1") != std::string::npos, problem);
	BOOST_TEST(problem.find("lead to version 2") != std::string::npos, problem);
}

BOOST_AUTO_TEST_SUITE_END()
