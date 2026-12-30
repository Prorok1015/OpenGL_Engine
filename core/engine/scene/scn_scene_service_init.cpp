#include <snk/scene/scn_scene_service_init.h>
#include <snk/project/prj_project.h>
#include <snk/scene/adapters/scn_worldwrap_adapter.h>
#include <snk/ecs/ecs_system.h>
#include <snk/scene/level/scn_hot_reload_manager.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/common/deprecated_use.h>
#include <snk/common/eng_frame_metrics.h>
#include <snk/input/inp_action_state.h>
#include <snk/resource/res_system.h>
#include <snk/scene/scn_animation.h>
#include <snk/scene/scn_animation_job.h>
#include <snk/scene/scn_camera_controller_system.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_component_memory.h>
#include <snk/scene/scn_ecs_assembler.h>
#include <snk/scene/scn_localization.h>
#include <snk/scene/scn_text_key.h>
#include <snk/scene/scn_setting_changed.h>
#include <snk/scene/scn_timeline_player.h>
#include <snk/scene/scn_transform_system.h>
#include <snk/scene/ui/scn_ui_grid.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/ui/scn_ui_text_input.h>
#include <snk/scene/ui/scn_ui_pointer.h>


#include <snk/scene/level/scn_render_data_extractor.h>
#include <snk/render/text/rnd_text_services.h>
#include <snk/render/rnd_frame_assembler.h>
#include <snk/render/skinning/rnd_skinning_manager.h>
#include <snk/render/rnd_render_system.h>

namespace {
// The rows of the worlds in the memory report (#1816); its own type, as the storage keeps one entry a type.
struct scene_memory {
  ds::memory_registration components;
};
}

void scn::register_engine_event_types(scn::context_manager &contexts) {
  contexts.add_event<inp::action_event>({}, &inp::action_event_json);
  SNK_DEPRECATED_USE_BEGIN
  contexts.add_event<scn::animation_finished>({}, &scn::animation_finished_json);
  SNK_DEPRECATED_USE_END
  contexts.add_event<scn::timeline_event>({}, &scn::timeline_event_json);
  contexts.add_event<scn::timeline_finished>({}, &scn::timeline_finished_json);
  contexts.add_event<scn::ui_pointer_event>({}, &scn::ui_pointer_event_json);
  contexts.add_event<scn::ui_text_event>({}, &scn::ui_text_event_json);
  contexts.add_event<loc::strings_changed>({}, &loc::strings_changed_json);
  contexts.add_event<gs::setting_changed>({}, [](const gs::setting_changed& event) {
    return std::string{ R"({"name":")" } + event.name + R"("})";
  });
}

scn::spawn_limits scn::project_spawn_limits(const ds::app_data_storage &store) {
  if (!store.has_value<prj::project_context>()) {
    return {};
  }
  const prj::prefab_spawn_limits &limits = store.require<prj::project_context>().prefab_limits;
  return {limits.nesting_depth, limits.nodes_per_spawn};
}

void scn::scene_init(ds::app_data_storage &store) {
  scn::set_spawn_limits(project_spawn_limits(store));
  auto &desc_sys = store.require<desc::desc_system>();
  auto &sfactory = store.require<ecs::system_factory>();
  auto &resource = store.require<res::resource_system>();

  auto &assembler = store.construct<scn::ecs_assembler>(desc_sys, resource);
  init_animation_system(sfactory);
  init_timeline_system(sfactory);
  init_transform_system(sfactory);
  auto &localization = store.construct<loc::localization>(
      resource, res::tag{loc::k_manifest}, loc::system_language());
  init_localize_text_system(sfactory, localization);
  init_ui_grid_system(sfactory);
  init_ui_layout_system(sfactory);
  init_ui_pointer_system(sfactory);
  init_ui_text_input_system(sfactory, store);
  init_mouse_controller_system(sfactory);
  store.construct<scn::hot_reload_manager>(store.require<scn::ecs_assembler>(),
                                           resource);

  auto &contexts = store.construct<scn::context_manager>(
      resource, assembler, sfactory,
      store.require_shared<scn::hot_reload_manager>());
  scn::register_engine_components(contexts.catalog());
  scn::register_engine_event_types(contexts);
  // Engine event types go into register_engine_event_types, above this line: a layer takes the base's types as they
  // are when it is created, and add_event refuses once a layer exists.
  // The game worlds always live in a layer, empty until a game module fills it (MODULE_LAYER.md).
  contexts.set_game_layer(&contexts.create_layer());
  store.construct<rnd::skinning_manager>();
  resource.registrate_adapter<scn::worldwrap_adapter>(
      scn::worldwrap_adapter::INFO, resource, desc_sys);

  auto &frame_assembler = store.construct<rnd::frame_assembler>();
  // render_data_extractor builds per-camera packet.lights consumed by the passes;
  // the former standalone light_extractor wrote a global scene_lights_t that nothing read.
  rnd::text_services* text = store.has_value<rnd::text_services>() ? &store.require<rnd::text_services>() : nullptr;
  frame_assembler.add_extractor(std::make_shared<scn::render_data_extractor>(
      store.require<scn::context_manager>(), text, &resource,
      store.has_value<ds::task_system>() ? &store.require<ds::task_system>() : nullptr));

  auto& render_system = store.require<rnd::render_system>();
  render_system.set_skinning_manager(&store.require<rnd::skinning_manager>());
  contexts.set_material_params(&render_system.material_params());
  contexts.set_shader_object_reads(&render_system.shader_object_reads());
  if (store.has_value<ds::frame_metrics>()) {
    contexts.set_metrics(&store.require<ds::frame_metrics>());
    store.construct<scene_memory>().components = store.require<ds::frame_metrics>().memory().add(
        "scene", [&contexts](ds::memory_rows& rows) { scn::report_component_memory(contexts, rows); });
  }
}

void scn::stop_scene_loads(ds::app_data_storage &store) {
  store.require<scn::context_manager>().stop_layer_loads();
  store.require<res::resource_system>().stop_loading();
}

void scn::scene_term(ds::app_data_storage &store) {
  if (store.has_value<scene_memory>()) {
    store.destruct<scene_memory>();
  }
	store.destruct<rnd::frame_assembler>();
  store.destruct<scn::hot_reload_manager>();
  store.destruct<rnd::skinning_manager>();
  auto &resource = store.require<res::resource_system>();
  resource.unregistrate_adapter(scn::worldwrap_adapter::INFO);
  // Shared (require_shared): a holder may keep the manager past the render system, whose state its worlds point at.
  store.require<scn::context_manager>().set_material_params(nullptr);
  store.require<scn::context_manager>().set_shader_object_reads(nullptr);
  store.require<scn::context_manager>().set_metrics(nullptr);
  store.destruct<scn::context_manager>();
  // The engine module destructs it earlier, a host of scene_init alone here.
  if (store.has_value<loc::localization>()) store.destruct<loc::localization>();
  [[maybe_unused]] auto &sfactory = store.require<ecs::system_factory>();
  store.destruct<scn::ecs_assembler>();
}