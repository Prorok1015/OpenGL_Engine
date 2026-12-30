#pragma once
#include <snk/audio/aud_audio_source.h>
#include <snk/scene/level/scn_embedded_world.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/level/scn_screen_anchor.h>
#include <snk/scene/level/scn_world_display.h>
#include <snk/scene/level/scn_display_input.h>
#include <snk/scene/level/scn_display_fit.h>
#include <snk/scene/scn_animated_trs.h>
#include <snk/scene/scn_animation_collection_desc.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_camera_controller_component.hpp>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_ecs_assembler.h>
#include <snk/scene/scn_local_lights.h>
#include <snk/scene/scn_material_params_override.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_particles.h>
#include <snk/scene/scn_spatial.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/scn_text_effects.h>
#include <snk/scene/scn_text_key.h>
#include <snk/scene/scn_timeline_player.h>
#include <snk/scene/ui/scn_ui_grid.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/ui/scn_ui_line.h>
#include <snk/scene/ui/scn_ui_text_input.h>
#include <snk/scene/ui/scn_ui_state.h>
#include <snk/scene/ui/scn_ui_style.h>

namespace scn
{
	template<class...>
	struct type_list
	{
	};

	// Every component scn::register_engine_components puts in the base catalog, in its order (#922). Module code walks
	// their storages inline, so the module layout key (gs_module_layout.h) takes their sizes from this list: a component
	// registered there and not listed here, or the reverse, fails the EngineComponentCatalog test.
	using engine_component_types = type_list<
		local_transform, name_component, node_id_component, parent_component, children_component, object_component,
		renderable, scene_anchor_component, world_root_component, spawned_root_component, directional_light,
		mouse_controller_component, screen_anchor_component, spatial_layers,
		world_transform, depth_level, screen_anchor_result, bone_matrices_component,
		mesh_component, geometry_component, material_desc_component, skeleton_component, skinning_component,
		bone_component, sky_component, camera_component,
		animation_collection_component, animated_node_component, prefab_instance,
		component_tracker, animated_trs, timeline_player, material_params_override, embedded_world,
		ui_root, ui_anchor, ui_capture, ui_rect, text_component, camera_pipeline,
		ui_clip, ui_clip_rect, ui_image, hidden_component, ui_grid, ui_scroll, ui_item, world_display,
		display_input, display_fit, ui_state, ui_style, text_effects, aud::audio_source, text_key, localized_text,
		particle_emitter, particle_runtime, point_light, spot_light, ui_text_input, ui_text_edit, ui_line,
		ui_scroll_area>;
}
