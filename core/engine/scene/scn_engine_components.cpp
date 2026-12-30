#include "scn_engine_components_detail.h"
#include <snk/scene/scn_component_schema.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_spatial.h>
#include <snk/scene/scn_camera_controller_component.hpp>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_screen_anchor.h>
#include <snk/scene/level/scn_embedded_world.h>
#include <snk/scene/ui/scn_ui_grid.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/ui/scn_ui_line.h>
#include <snk/scene/ui/scn_ui_text_input.h>
#include <snk/scene/ui/scn_ui_state.h>
#include <snk/scene/ui/scn_ui_style.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/scn_local_lights.h>
#include <snk/scene/scn_text_effects.h>
#include <snk/audio/aud_audio_source.h>
#include <snk/scene/scn_text_key.h>
#include <snk/scene/scn_particles.h>

// The engine's runtime components in the base catalog (HOT_RELOAD_PLAY.md section 4.3). Each schema is described next
// to its registration, from outside the component: no member, base or virtual function is added to it. The render and
// the animation components are in scn_engine_components_render.cpp and scn_engine_components_animation.cpp.
// A component the engine creates on a world and does not register here fails CI (#620): the catalog test for the desc
// spawners, tools/ci/check_engine_components.py for the sources.

namespace aud
{
	BOOST_DESCRIBE_STRUCT(audio_source, (), (sound, playing, volume))
}

namespace scn
{
	BOOST_DESCRIBE_STRUCT(local_transform, (), (local))
	BOOST_DESCRIBE_STRUCT(name_component, (), (name))
	BOOST_DESCRIBE_STRUCT(node_id_component, (), (path))
	BOOST_DESCRIBE_STRUCT(parent_component, (), (parent))
	BOOST_DESCRIBE_STRUCT(children_component, (), (children))
	BOOST_DESCRIBE_STRUCT(object_component, (), ())
	BOOST_DESCRIBE_STRUCT(renderable, (), ())
	BOOST_DESCRIBE_STRUCT(scene_anchor_component, (), ())
	BOOST_DESCRIBE_STRUCT(world_root_component, (), ())
	BOOST_DESCRIBE_STRUCT(spawned_root_component, (), ())
	BOOST_DESCRIBE_STRUCT(directional_light, (), (direction, diffuse, ambient, specular, cast_shadows, shadow_distance))
	BOOST_DESCRIBE_STRUCT(point_light, (), (color, intensity, range))
	BOOST_DESCRIBE_STRUCT(spot_light, (), (color, intensity, range, inner_angle, outer_angle))
	BOOST_DESCRIBE_STRUCT(mouse_controller_component, (), (movement_speed, rotating_speed, distance, rotation, position,
		last_mouse_pos, is_moving, is_rotating, input_enabled))
	BOOST_DESCRIBE_STRUCT(screen_anchor_component, (), (target, offset))
	BOOST_DESCRIBE_STRUCT(spatial_layers, (), (mask))
	BOOST_DESCRIBE_STRUCT(embedded_world, (), (content, name, systems, input_layer, time))
	BOOST_DESCRIBE_STRUCT(ui_root, (), (size))
	BOOST_DESCRIBE_STRUCT(ui_anchor, (), (min, max, offset_min, offset_max, pivot))
	BOOST_DESCRIBE_STRUCT(ui_capture, (), (keyboard, disabled, focusable, draggable))
	BOOST_DESCRIBE_STRUCT(ui_text_input, (), (value, max_length))
	BOOST_DESCRIBE_STRUCT(ui_text_edit, (), (cursor, anchor, scroll))
	BOOST_DESCRIBE_STRUCT(ui_line, (), (points, width, color))
	BOOST_DESCRIBE_STRUCT(ui_style, (), (disabled, pressed, hovered, focused))
	BOOST_DESCRIBE_STRUCT(hidden_component, (), ())
	BOOST_DESCRIBE_STRUCT(ui_clip, (), ())
	BOOST_DESCRIBE_STRUCT(ui_scroll_area, (), (content, offset, max))
	BOOST_DESCRIBE_STRUCT(ui_grid, (), (item_prefab, item_size, spacing, count, columns))
	BOOST_DESCRIBE_STRUCT(ui_scroll, (), (offset, max))
	BOOST_DESCRIBE_STRUCT(ui_item, (), (index))
	BOOST_DESCRIBE_STRUCT(ui_image, (), (texture, uv_rect, color, border, uv_border, premultiplied, size))
	BOOST_DESCRIBE_STRUCT(text_component, (), (text, font, size, color, align_h, align_v, box, wrap, overflow,
		max_lines, line_spacing, render_mode, pixel_snap))
	BOOST_DESCRIBE_STRUCT(text_effects, (), (outline_width, outline_color, glow_radius, glow_color, shadow_offset, shadow_softness,
		shadow_color))
	BOOST_DESCRIBE_STRUCT(text_key, (), (key, args))
	BOOST_DESCRIBE_STRUCT(particle_emitter, (), (playing, rate, burst, duration, loop, max_particles, shape, extent, cone_angle,
		speed, lifetime, gravity, drag, size, color_start, color_end, death_burst, death_speed, death_lifetime, death_size,
		death_color_start, death_color_end, seed, prewarm, follow_node, texture, blend, glow, elapsed, burst_fired))
}

void scn::register_engine_components(component_catalog& catalog)
{
	using detail::add_engine_component;
	using detail::add_engine_derived;
	add_engine_component<local_transform>(catalog, "scn.local_transform");
	add_engine_component<name_component>(catalog, "scn.name");
	add_engine_component<node_id_component>(catalog, "scn.node_id");
	add_engine_component<parent_component>(catalog, "scn.parent");
	add_engine_component<children_component>(catalog, "scn.children");
	add_engine_component<object_component>(catalog, "scn.object");
	add_engine_component<renderable>(catalog, "scn.renderable");
	add_engine_component<scene_anchor_component>(catalog, "scn.scene_anchor");
	add_engine_component<world_root_component>(catalog, "scn.world_root");
	add_engine_component<spawned_root_component>(catalog, "scn.spawned_root");
	add_engine_component<directional_light>(catalog, "scn.directional_light");
	add_engine_component<mouse_controller_component>(catalog, "scn.mouse_controller");
	add_engine_component<screen_anchor_component>(catalog, "scn.screen_anchor");
	add_engine_component<spatial_layers>(catalog, "scn.spatial_layers");
	add_engine_component<embedded_world>(catalog, "scn.embedded_world");
	add_engine_component<ui_root>(catalog, "scn.ui_root");
	add_engine_component<ui_anchor>(catalog, "scn.ui_anchor");
	add_engine_component<ui_capture>(catalog, "scn.ui_capture");
	add_engine_component<ui_text_input>(catalog, "scn.ui_text_input");
	add_engine_component<ui_text_edit>(catalog, "scn.ui_text_edit");
	add_engine_component<ui_line>(catalog, "scn.ui_line");
	add_engine_component<text_component>(catalog, "scn.text");
	add_engine_component<text_effects>(catalog, "scn.text_effects");
	add_engine_component<hidden_component>(catalog, "scn.hidden");
	add_engine_component<ui_clip>(catalog, "scn.ui_clip");
	add_engine_component<ui_scroll_area>(catalog, "scn.ui_scroll_area");
	add_engine_component<ui_image>(catalog, "scn.ui_image");
	add_engine_component<ui_grid>(catalog, "scn.ui_grid");
	add_engine_component<ui_scroll>(catalog, "scn.ui_scroll");
	add_engine_component<ui_item>(catalog, "scn.ui_item");
	add_engine_component<ui_style>(catalog, "scn.ui_style");
	add_engine_component<aud::audio_source>(catalog, "aud.source");
	add_engine_component<text_key>(catalog, "scn.text_key");
	add_engine_component<particle_emitter>(catalog, "scn.particle_emitter");
	add_engine_component<point_light>(catalog, "scn.point_light");
	add_engine_component<spot_light>(catalog, "scn.spot_light");

	add_engine_derived<world_transform>(catalog, "scn.world_transform");
	add_engine_derived<depth_level>(catalog, "scn.depth_level");
	add_engine_derived<screen_anchor_result>(catalog, "scn.screen_anchor_result");
	add_engine_derived<bone_matrices_component>(catalog, "scn.bone_matrices");
	add_engine_derived<particle_runtime>(catalog, "scn.particle_runtime");
	add_engine_derived<ui_rect>(catalog, "scn.ui_rect");
	add_engine_derived<ui_clip_rect>(catalog, "scn.ui_clip_rect");
	add_engine_derived<ui_state>(catalog, "scn.ui_state");
	add_engine_derived<localized_text>(catalog, "scn.localized_text");

	detail::register_render_components(catalog);
	detail::register_animation_components(catalog);
}
