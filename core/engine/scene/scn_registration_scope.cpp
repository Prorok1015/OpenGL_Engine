#include <snk/scene/scn_registration_scope.h>
#include <snk/scene/scn_particles.h>
#include "level/scn_prefab_spawning.h"
#include <algorithm>
#include <string_view>
#include <utility>
#include <snk/common/deprecated_use.h>
#include <snk/desc/desc_describe.h>
#include <snk/scene/level/scn_level_desc.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/level/scn_prefab_layer.h>
#include <snk/scene/level/scn_world_desc.h>
#include <snk/scene/scn_anchor_desc.h>
#include <snk/scene/scn_animated_node_desc.h>
#include <snk/scene/scn_animation_collection_desc.h>
#include <snk/scene/scn_bone_desc.h>
#include <snk/scene/scn_camera_desc.h>
#include <snk/scene/scn_clip_timeline.h>
#include <snk/scene/scn_directional_light_desc.h>
#include <snk/scene/scn_local_lights.h>
#include <snk/scene/scn_input_actions_desc.h>
#include <snk/scene/scn_strings_desc.h>
#include <snk/scene/scn_text_key.h>
#include <snk/scene/scn_material_desc.h>
#include <snk/render/rnd_material_migration.h>
#include <snk/scene/scn_mesh_node_desc.h>
#include <snk/scene/scn_object_desc.h>
#include <snk/scene/scn_screen_anchor_desc.h>
#include <snk/scene/scn_camera_pipeline_desc.h>
#include <snk/scene/level/scn_world_display_desc.h>
#include <snk/scene/level/scn_display_input_desc.h>
#include <snk/scene/level/scn_display_fit_desc.h>
#include <snk/scene/level/scn_embedded_world.h>
#include <snk/scene/scn_skin_weights_desc.h>
#include <snk/scene/scn_skinning_desc.h>
#include <snk/scene/scn_skybox_desc.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/scn_text_effects.h>
#include <snk/scene/scn_timeline_desc.h>
#include <snk/scene/scn_timeline_player_desc.h>
#include <snk/scene/ui/scn_ui_grid.h>
#include <snk/scene/ui/scn_ui_style.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/ui/scn_ui_line.h>
#include <snk/scene/ui/scn_ui_text_input.h>
#include <snk/audio/aud_audio_source.h>

scn::registration_scope::registration_scope(desc::desc_system& desc_sys, ecs_assembler& assembler)
	: m_desc_sys(&desc_sys)
	, m_assembler(&assembler)
{
}

scn::registration_scope::~registration_scope()
{
	release();
}

scn::registration_scope::registration_scope(registration_scope&& other) noexcept
	: m_desc_sys(other.m_desc_sys)
	, m_assembler(other.m_assembler)
	, m_entries(std::move(other.m_entries))
{
	other.m_entries.clear();
}

scn::registration_scope& scn::registration_scope::operator=(registration_scope&& other) noexcept
{
	if (this != &other) {
		release();
		m_desc_sys = other.m_desc_sys;
		m_assembler = other.m_assembler;
		m_entries = std::move(other.m_entries);
		other.m_entries.clear();
	}
	return *this;
}

void scn::registration_scope::spawner(std::string_view type,
									  ecs_assembler::desc_spawner_fn spawn,
									  ecs_assembler::desc_patcher_fn patch,
									  spawner_category category)
{
	m_assembler->register_desc_spawner(type, std::move(spawn), std::move(patch), category);
	m_entries.push_back({ entry_kind::spawner, std::string{ type } });
}

void scn::registration_scope::schema(desc::type_schema schema, std::vector<desc::enum_schema> enums)
{
	for (desc::enum_schema& enumeration : enums) {
		m_desc_sys->schemas().add_enum(std::move(enumeration));
	}
	std::string name = schema.name;
	if (m_desc_sys->register_schema(std::move(schema))) {
		m_entries.push_back({ entry_kind::desc, std::move(name) });
	}
}

void scn::registration_scope::structural_spawner(std::string_view type, ecs_assembler::desc_structural_fn spawn)
{
	m_assembler->register_structural_spawner(type, std::move(spawn));
	m_entries.push_back({ entry_kind::spawner, std::string{ type } });
}

void scn::registration_scope::release()
{
	for (auto it = m_entries.rbegin(); it != m_entries.rend(); ++it) {
		if (it->kind == entry_kind::spawner) {
			m_assembler->unregister_desc_spawner(it->type);
		} else if (it->kind == entry_kind::migration) {
			m_desc_sys->unregister_migrations(it->type);
		} else {
			m_desc_sys->unregister_desc(it->type);
		}
	}
	m_entries.clear();
}

namespace {

// Registers a spawner that forwards to `assemble(reg, e, <T>, name)`.
template<class T, class Fn>
void simple_spawner(scn::registration_scope& scope, std::string_view type, Fn assemble)
{
	scope.spawner(type, [assemble](entt::registry& reg, entt::entity e, const desc::desc_base& base, const std::string_view name) {
		assemble(reg, e, static_cast<const T&>(base), name);
	});
}

// The systems of the old skeleton player are gone (#1474): the timeline pair takes the place of the first of them.
void migrate_world_v5(json::object& world)
{
	constexpr std::string_view old_systems[] = { "scn::animation_controller_update", "scn::animation_system_node" };
	constexpr std::string_view timeline_systems[] = { "scn::timeline", "scn::timeline_trs" };
	json::value* value = world.if_contains("systems");
	if (!value || !value->is_array()) return;
	const json::array& listed = value->as_array();
	const auto names = [](const json::value& item, std::string_view system) {
		return item.is_string() && std::string_view{ item.as_string() } == system;
	};
	const auto is_old = [&](const json::value& item) {
		return std::ranges::any_of(old_systems, [&](std::string_view system) { return names(item, system); });
	};

	json::array systems;
	bool replaced = false;
	for (const json::value& item : listed) {
		if (!is_old(item)) {
			systems.push_back(item);
			continue;
		}
		if (std::exchange(replaced, true)) continue;
		for (const std::string_view system : timeline_systems) {
			if (std::ranges::none_of(listed, [&](const json::value& other) { return names(other, system); })) systems.emplace_back(system);
		}
	}
	if (replaced) *value = std::move(systems);
}

}

scn::registration_scope scn::register_scene_types(desc::desc_system& desc_sys, ecs_assembler& assembler, rnd::skinning_manager& skinning)
{
	registration_scope scope{ desc_sys, assembler };

	scope.desc<material_desc>("material_desc");
	// A document (#1196): the editor opens it in the material window. `samplers` is a custom field, described by its json_codec.
	desc_sys.mark_document("material_desc", desc::schema_generator<material_desc>::codec_fields());
	scope.desc<prefab_desc>("prefab_desc");
	// Every write of a prefab over its `__parent` goes through the layer writer (#972): it keeps format v2 or refuses.
	desc_sys.set_layer_writer("prefab_desc", [](desc::desc_system& descs, res::resource_system& resources, const desc::desc_base& desc, json::object& body) -> std::string {
		const auto* prefab = dynamic_cast<const prefab_desc*>(&desc);
		return prefab ? write_prefab_layer(descs, resources, *prefab, body) : std::string{ "not a prefab" };
	});
	scope.desc<world_desc>(world_desc::__type);
	scope.desc<level_desc>("level_desc");
	scope.desc<scene_anchor_desc>("anchor_desc");
	scope.desc<camera_desc>(camera_desc::__type, true);
	scope.desc<directional_light_desc>(directional_light_desc::__type, true);
	scope.desc<point_light_desc>(point_light_desc::__type, true);
	scope.desc<spot_light_desc>(spot_light_desc::__type, true);
	scope.desc<screen_anchor_desc>(screen_anchor_desc::__type, true);
	scope.desc<camera_pipeline_desc>(camera_pipeline_desc::__type, true);
	scope.desc<world_display_desc>(world_display_desc::__type, true);
	scope.desc<display_input_desc>(display_input_desc::__type, true);
	scope.desc<display_fit_desc>(display_fit_desc::__type, true);
	scope.desc<embedded_world_desc>(embedded_world_desc::__type, true);
	scope.desc<ui_root_desc>(ui_root_desc::__type, true);
	scope.desc<ui_anchor_desc>(ui_anchor_desc::__type, true);
	scope.desc<ui_capture_desc>(ui_capture_desc::__type, true);
	scope.desc<ui_text_input_desc>(ui_text_input_desc::__type, true);
	scope.desc<ui_line_desc>(ui_line_desc::__type, true);
	scope.desc<ui_clip_desc>(ui_clip_desc::__type, true);
	scope.desc<ui_scroll_area_desc>(ui_scroll_area_desc::__type, true);
	scope.desc<ui_image_desc>(ui_image_desc::__type, true);
	scope.desc<ui_grid_desc>(ui_grid_desc::__type, true);
	scope.desc<ui_style_desc>(ui_style_desc::__type, true);
	scope.desc<text_desc>(text_desc::__type, true);
	scope.desc<text_key_desc>(text_key_desc::__type, true);
	scope.desc<text_effects_desc>(text_effects_desc::__type, true);
	scope.desc<aud::audio_source_desc>(aud::audio_source_desc::__type, true);
	scope.desc<particle_emitter_desc>(particle_emitter_desc::__type, true);
	scope.desc<skybox_desc>(skybox_desc::__type, true);
	scope.desc<mesh_node_desc>(mesh_node_desc::__type);
	scope.desc<object_desc>(object_desc::__type);
	scope.desc<bone_desc>(bone_desc::__type);
	scope.desc<skinning_desc>(skinning_desc::__type);
	scope.desc<skin_weights_desc>(skin_weights_desc::__type);
	SNK_DEPRECATED_USE_BEGIN
	scope.desc<animated_node_desc>(animated_node_desc::__type);
	SNK_DEPRECATED_USE_END
	scope.desc<animation_collection_desc>(animation_collection_desc::__type);
	scope.desc<input_actions_desc>(input_actions_desc::__type);
	scope.schema(desc::schema_generator<loc::localization_language>::make("localization_language", 1, desc::schema_kind::structure));
	scope.desc<loc::localization_desc>(loc::localization_desc::__type);
	scope.desc<loc::string_table_desc>(loc::string_table_desc::__type);
	// Documents, so the editor creates and opens them; `strings` is a custom field, described by its json_codec.
	desc_sys.mark_document(loc::localization_desc::__type, desc::schema_generator<loc::localization_desc>::codec_fields());
	desc_sys.mark_document(loc::string_table_desc::__type, desc::schema_generator<loc::string_table_desc>::codec_fields());
	// A document (#1472): the editor opens a .anim.desc as data. The schemas of its list elements come first, and their
	// custom fields (interp, data) are described by their codecs.
	scope.schema(desc::schema_generator<timeline_track>::make("timeline_track", 1, desc::schema_kind::structure),
		desc::schema_generator<timeline_track>::enums());
	scope.schema(desc::schema_generator<timeline_marker>::make("timeline_marker", 1, desc::schema_kind::structure));
	scope.schema(desc::schema_generator<ortho_rect>::make("ortho_rect", 1, desc::schema_kind::structure));
	scope.schema(desc::schema_generator<display_anchors>::make("display_anchors", 1, desc::schema_kind::structure));
	scope.schema(desc::schema_generator<ui_state_look>::make("ui_state_look", 1, desc::schema_kind::structure));
	scope.desc<timeline_desc>(timeline_desc::__type);
	desc_sys.mark_document(timeline_desc::__type, k_timeline_codec_fields);
	scope.desc<timeline_player_desc>(timeline_player_desc::__type, true);

	const auto v1 = [](json::object& obj, desc::migration_context&) { migrate_prefab_v1(obj); };
	const auto v2 = [](json::object& obj, desc::migration_context&) { migrate_prefab_v2(obj); };
	const auto v3 = [](json::object& obj, desc::migration_context& context) { migrate_prefab_v3(obj, context); };
	constexpr std::string_view v1_summary = "children become an array of nodes with __id and name";
	constexpr std::string_view v2_summary = "the override layer of a nested instance becomes override records";
	constexpr std::string_view v3_summary = "a camera takes the transform of its node (a partial camera pose override is dropped)";
	// The world is a prefab, so it shares the steps.
	scope.migration("prefab_desc", 1, v1_summary, v1);
	scope.migration(world_desc::__type, 1, v1_summary, v1);
	scope.migration("prefab_desc", 2, v2_summary, v2);
	scope.migration(world_desc::__type, 2, v2_summary, v2);
	// Parent first: the node step runs before the camera objects below it are visited, and stamps them v2.
	scope.migration("prefab_desc", 3, v3_summary, v3);
	scope.migration(world_desc::__type, 3, v3_summary, v3);
	// A step sees only its own file, not the prefab an instance instantiates, so it cannot tell the type an override record
	// edits: the editor stamps the version of a record without one when it loads the document (#1255).
	constexpr std::string_view v4_summary = "an override record names the version of its component's type (old ones get it in the editor)";
	const auto v4 = [](json::object&, desc::migration_context&) {};
	scope.migration("prefab_desc", 4, v4_summary, v4);
	scope.migration(world_desc::__type, 4, v4_summary, v4);
	scope.migration(world_desc::__type, 5, "the systems of the old skeleton player become scn::timeline and scn::timeline_trs",
		[](json::object& obj, desc::migration_context&) { migrate_world_v5(obj); });
	scope.migration(animation_collection_desc::__type, 1, "a clip inside the collection is kept under \"inline\" until it has a .anim.desc of its own",
		[](json::object& obj, desc::migration_context&) { migrate_animation_collection_v1(obj); });
	scope.migration(camera_desc::__type, 1, "a camera outside a node drops its pose (the node's transform is the pose)",
		[](json::object& obj, desc::migration_context& context) { migrate_camera_v1(obj, context); });
	scope.migration("level_desc", 1, "nothing: the worlds are typed objects and migrate on their own",
		[](json::object&, desc::migration_context&) {});
	scope.migration("material_desc", 1, "the shader stage tags become a reference to one of the engine's .shader.desc files",
		[](json::object& obj, desc::migration_context& context) { rnd::migrate_material_v1(obj, context); });
	// The keys stay: the phong shaders declare albedo, emissive, shininess and alpha_cutoff, the names "uniforms" had. What a
	// key means is the shader's "parameters" now, which a step cannot read (#1461).
	scope.migration("material_desc", 2, "nothing: \"uniforms\" are values by name of the shader's \"parameters\"",
		[](json::object&, desc::migration_context&) {});

	// The assembler that runs it: a prefab spawned in a layer builds its components with the layer's.
	auto prefab_spawn = [](const ecs_assembler& running, entt::registry& reg, entt::entity e, const desc::desc_base& base, const std::string_view name) {
		const auto& prefab = static_cast<const prefab_desc&>(base);
		assemble_prefab(running, reg, e, prefab, name, prefab.get_tag());
	};
	scope.structural_spawner("prefab_desc", prefab_spawn);
	// Every world built from its desc (a level load, a reload, Play's start, a module swap) names the assembler that
	// built it for spawn_prefab: after a module reload the new layer's, never the unloaded one's (#551).
	scope.structural_spawner(world_desc::__type, [prefab_spawn](const ecs_assembler& running, entt::registry& reg, entt::entity e,
		const desc::desc_base& base, const std::string_view name) {
		prefab_spawn(running, reg, e, base, name);
		detail::bind_world_root(reg, running, e);
	});

	simple_spawner<scene_anchor_desc>(scope, "anchor_desc", assemble_scene_anchor);
	simple_spawner<camera_desc>(scope, camera_desc::__type, assemble_camera);
	simple_spawner<camera_pipeline_desc>(scope, camera_pipeline_desc::__type, assemble_camera_pipeline);
	simple_spawner<world_display_desc>(scope, world_display_desc::__type, assemble_world_display);
	simple_spawner<display_input_desc>(scope, display_input_desc::__type, assemble_display_input);
	simple_spawner<display_fit_desc>(scope, display_fit_desc::__type, assemble_display_fit);
	simple_spawner<directional_light_desc>(scope, directional_light_desc::__type, assemble_directional_light);
	simple_spawner<point_light_desc>(scope, point_light_desc::__type, assemble_point_light);
	simple_spawner<spot_light_desc>(scope, spot_light_desc::__type, assemble_spot_light);
	simple_spawner<screen_anchor_desc>(scope, screen_anchor_desc::__type, assemble_screen_anchor);
	simple_spawner<embedded_world_desc>(scope, embedded_world_desc::__type, assemble_embedded_world);
	simple_spawner<ui_root_desc>(scope, ui_root_desc::__type, assemble_ui_root);
	simple_spawner<ui_anchor_desc>(scope, ui_anchor_desc::__type, assemble_ui_anchor);
	simple_spawner<ui_capture_desc>(scope, ui_capture_desc::__type, assemble_ui_capture);
	simple_spawner<ui_text_input_desc>(scope, ui_text_input_desc::__type, assemble_ui_text_input);
	simple_spawner<ui_line_desc>(scope, ui_line_desc::__type, assemble_ui_line);
	simple_spawner<ui_clip_desc>(scope, ui_clip_desc::__type, assemble_ui_clip);
	simple_spawner<ui_scroll_area_desc>(scope, ui_scroll_area_desc::__type, assemble_ui_scroll_area);
	simple_spawner<ui_image_desc>(scope, ui_image_desc::__type, assemble_ui_image);
	simple_spawner<ui_grid_desc>(scope, ui_grid_desc::__type, assemble_ui_grid);
	simple_spawner<ui_style_desc>(scope, ui_style_desc::__type, assemble_ui_style);
	simple_spawner<text_desc>(scope, text_desc::__type, assemble_text);
	simple_spawner<text_key_desc>(scope, text_key_desc::__type, assemble_text_key);
	simple_spawner<text_effects_desc>(scope, text_effects_desc::__type, assemble_text_effects);
	simple_spawner<aud::audio_source_desc>(scope, aud::audio_source_desc::__type, aud::assemble_audio_source);
	simple_spawner<particle_emitter_desc>(scope, particle_emitter_desc::__type, assemble_particle_emitter);
	simple_spawner<skybox_desc>(scope, skybox_desc::__type, assemble_skybox);
	simple_spawner<mesh_node_desc>(scope, mesh_node_desc::__type, assemble_mesh_node);
	simple_spawner<object_desc>(scope, object_desc::__type, assemble_object);
	simple_spawner<bone_desc>(scope, bone_desc::__type, assemble_bone);
	simple_spawner<skinning_desc>(scope, skinning_desc::__type, assemble_skinning);
	SNK_DEPRECATED_USE_BEGIN
	simple_spawner<animated_node_desc>(scope, animated_node_desc::__type, assemble_animated_node);
	SNK_DEPRECATED_USE_END
	simple_spawner<animation_collection_desc>(scope, animation_collection_desc::__type, assemble_animation_collection);
	scope.spawner(timeline_player_desc::__type,
		[](entt::registry& reg, entt::entity e, const desc::desc_base& base, const std::string_view name) {
			assemble_timeline_player(reg, e, static_cast<const timeline_player_desc&>(base), name);
		},
		[](entt::registry& reg, entt::entity e, const desc::desc_base& base) {
			patch_timeline_player(reg, e, static_cast<const timeline_player_desc&>(base));
		});

	scope.spawner(skin_weights_desc::__type, [&skinning](entt::registry& reg, entt::entity e, const desc::desc_base& base, const std::string_view name) {
		assemble_skin_weights(skinning, reg, e, static_cast<const skin_weights_desc&>(base), name);
	});

	return scope;
}
