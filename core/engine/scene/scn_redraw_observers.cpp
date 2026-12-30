#include "scn_redraw_observers.h"
#include <snk/scene/ui/scn_ui_line.h>
#include <snk/scene/level/scn_world_display.h>
#include <snk/scene/scn_particles.h>
#include <snk/scene/scn_particle_system.h>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_local_lights.h>
#include <snk/scene/scn_material_params_override.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_spatial.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/scn_text_effects.h>
#include <snk/scene/scn_text_key.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/ui/scn_ui_state.h>
#include <snk/scene/ui/scn_ui_style.h>
#include <entt/entity/registry.hpp>

namespace
{
	void ask(entt::registry& world, entt::entity)
	{
		scn::request_redraw(world);
	}

	void ask_itself(entt::registry& world, entt::entity camera)
	{
		world.get<scn::camera_pipeline>(camera).redraw = true;
	}

	template<class... Shown>
	void observe(entt::registry& world)
	{
		(world.on_construct<Shown>().template connect<&ask>(), ...);
		(world.on_update<Shown>().template connect<&ask>(), ...);
		(world.on_destroy<Shown>().template connect<&ask>(), ...);
	}
}

void scn::detail::attach_redraw_observers(entt::registry& world)
{
	// Made here: a destroyed entity is taken out of the storages one after the other, and none may be added meanwhile.
	(void)world.storage<camera_pipeline>();
	// A replaced one would lose the request that the old one held.
	world.on_construct<camera_pipeline>().connect<&ask_itself>();
	world.on_update<camera_pipeline>().connect<&ask_itself>();
	observe<renderable, hidden_component, spatial_layers, mesh_component, geometry_component, material_desc_component,
		material_params_override, sky_component, directional_light, point_light, spot_light, ui_image, text_component, localized_text, text_effects, world_display,
		ui_capture, ui_state, ui_style, ui_line, particle_emitter>(world);
	keep_particles_of_removed_emitters(world);
}
