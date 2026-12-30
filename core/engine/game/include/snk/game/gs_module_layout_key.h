#pragma once
#include <cstdint>
#include <initializer_list>
#include <type_traits>
#include <boost/json/value.hpp>
#include <boost/version.hpp>
#include <entt/config/version.h>
#include <entt/entity/registry.hpp>
#include <glm/mat4x4.hpp>
#include <snk/application/app_module_interface.h>
#include <snk/application/app_module_layer.h>
#include <snk/audio/aud_audio.h>
#include <snk/audio/aud_audio_source.h>
#include <snk/command/cmd_types.h>
#include <snk/common/ds/ds_store.hpp>
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/common/deprecated_use.h>
#include <snk/desc/desc_base.hpp>
#include <snk/desc/desc_dynamic.h>
#include <snk/desc/desc_schema.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/driver/rnd_bind_group.h>
#include <snk/driver/rnd_buffer_interface.h>
#include <snk/driver/rnd_buffer_layout.h>
#include <snk/driver/rnd_driver_interface.h>
#include <snk/driver/rnd_render_pass.h>
#include <snk/driver/rnd_shader_interface.h>
#include <snk/driver/rnd_texture_interface.h>
#include <snk/driver/rnd_vertex_array_interface.h>
#include <snk/ecs/ecs_bus.hpp>
#include <snk/ecs/ecs_channel.hpp>
#include <snk/ecs/ecs_command_buffer.hpp>
#include <snk/ecs/ecs_component_registry.hpp>
#include <snk/ecs/ecs_entity_changer.hpp>
#include <snk/ecs/ecs_event.hpp>
#include <snk/ecs/ecs_random.hpp>
#include <snk/ecs/ecs_signal.hpp>
#include <snk/ecs/ecs_system_access.hpp>
#include <snk/ecs/ecs_system_interface.hpp>
#include <snk/ecs/ecs_system_registry.hpp>
#include <snk/game/gs_input_stack_handle.h>
#include <snk/game/gs_module_layout.h>
#include <snk/game/gs_settings.h>
#include <snk/game/gs_saves.h>
#include <snk/gui/gui_theme_desc.h>
#include <snk/input/inp_action_state.h>
#include <snk/input/inp_ecs_input_manager.h>
#include <snk/input/inp_events.hpp>
#include <snk/input/inp_input_stack.h>
#include <snk/input/inp_user_bindings.h>
#include <snk/model_codec/res_desc_binary_codec.h>
#include <snk/model_codec/res_tag.h>
#include <snk/model_codec/rnd_geometry_encode.h>
#include <snk/render/geom/rnd_geometry_desc.h>
#include <snk/render/rnd_bindings.h>
#include <snk/render/rnd_gpu_blocks.h>
#include <snk/render/rnd_material_desc.h>
#include <snk/render/rnd_pipeline_pass.h>
#include <snk/render/rnd_render_context.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/rnd_render_pass_interface.h>
#include <snk/render/rnd_shader_desc.h>
#include <snk/render/rnd_shader_problem.h>
#include <snk/render/shader/rnd_material_compiler.h>
#include <snk/render/shader/rnd_shader_config_cache.h>
#include <snk/render/texture/rnd_render_targets.h>
#include <snk/render/texture/rnd_texture_desc.h>
#include <snk/render/texture/rnd_texture_id.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/resource/adapters/res_adapter_interface.hpp>
#include <snk/resource/adapters/res_dependencies.hpp>
#include <snk/resource/resolvers/res_control_block.hpp>
#include <snk/resource/resources/res_resource_base.h>
#include <snk/resource/resources/res_resource_handle.hpp>
#include <snk/scene/level/scn_level_desc.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_override_record.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/level/scn_world_desc.h>
#include <snk/scene/scn_anchor_desc.h>
#include <snk/scene/scn_animated_node_desc.h>
#include <snk/scene/scn_animation.h>
#include <snk/scene/scn_animation_collection_desc.h>
#include <snk/scene/scn_blackboard_catalog.h>
#include <snk/scene/scn_bone_desc.h>
#include <snk/scene/scn_camera_desc.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_debug_draw.h>
#include <snk/scene/scn_directional_light_desc.h>
#include <snk/scene/scn_local_lights.h>
#include <snk/scene/scn_ecs_assembler.h>
#include <snk/scene/scn_engine_component_list.h>
#include <snk/scene/scn_event_subscriptions.h>
#include <snk/scene/scn_input_actions_desc.h>
#include <snk/scene/scn_mesh_node_desc.h>
#include <snk/scene/scn_mesh_nodes.hpp>
#include <snk/scene/scn_object_desc.h>
#include <snk/scene/scn_screen_anchor_desc.h>
#include <snk/scene/scn_camera_pipeline_desc.h>
#include <snk/scene/level/scn_world_display_desc.h>
#include <snk/scene/level/scn_display_input_desc.h>
#include <snk/scene/level/scn_display_fit_desc.h>
#include <snk/scene/ui/scn_ui_pointer.h>
#include <snk/scene/level/scn_embedded_world.h>
#include <snk/scene/ui/scn_ui_grid.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/ui/scn_ui_text_input.h>
#include <snk/scene/ui/scn_ui_style.h>
#include <snk/scene/scn_skin_weights_desc.h>
#include <snk/scene/scn_skinning_desc.h>
#include <snk/scene/scn_skybox_desc.h>
#include <snk/scene/scn_spatial.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/scn_text_effects.h>
#include <snk/scene/scn_particles.h>
#include <snk/scene/scn_text_key.h>
#include <snk/scene/scn_localization.h>
#include <snk/scene/scn_strings_desc.h>
#include <snk/scene/scn_time.h>
#include <snk/scene/scn_timeline_binding.h>
#include <snk/scene/scn_timeline_desc.h>
#include <snk/scene/scn_material_params_override.h>
#include <snk/scene/scn_timeline_player.h>
#include <snk/scene/scn_timeline_player_desc.h>
#include <snk/scene/scn_tween.h>
#include <snk/window/wnd_window.h>
#include <snk/window/wnd_gamepad_source.h>
#include <snk/window/wnd_window_system.h>

// The type list of the module layout key (gs_module_layout.h, which says what belongs in it). Its includes are heavy, so
// only the two places that produce a key take this header: the file of a module that declares it (SNK_DECLARE_MODULE,
// SNK_DECLARE_EDITOR_MODULE) and the engine's gs_module_layout.cpp. Other module code stays with gs_module_layout.h.
namespace gs
{
	namespace detail
	{
		// Every engine interface whose vtable module code calls inline or fills with an override. A change of its bases or
		// virtual functions raises its revision: tools/ci/check_vtable_pins.py fails the change that does not (#922).
		using interface_abi_revisions = layout_values<app::modules::module_interface_abi_revision,
			app::modules::module_layer_abi_revision, app::modules::module_layer_factory_abi_revision,
			res::resource_entry_abi_revision, desc::desc_base_abi_revision, core::res::adapter_interface_abi_revision,
			ecs::batch_interface_abi_revision, ecs::detail::bus_slot_abi_revision,
			ecs::detail::bus_journal_source_abi_revision, ecs::detail::bus_type_abi_revision,
			ecs::detail::channel_slot_abi_revision, ecs::detail::channel_type_abi_revision,
			ds::detail::task_state_base_abi_revision, desc::entity_remap_abi_revision, ecs::system_interface_abi_revision,
			rnd::render_context_abi_revision, wnd::window_abi_revision, rnd::driver::gl_surface_abi_revision,
			wnd::window_system_abi_revision, wnd::window_listener_interface_abi_revision, wnd::gamepad_source_abi_revision,
			rnd::driver::driver_interface_abi_revision, rnd::driver::shader_interface_abi_revision,
			rnd::driver::vertex_array_interface_abi_revision, rnd::driver::buffer_interface_abi_revision,
			rnd::render_pass_interface_abi_revision, rnd::material_compiler_interface_abi_revision,
			rnd::texture_resolver_abi_revision, rnd::view_context_abi_revision, rnd::pass_instance_abi_revision,
			rnd::pipeline_pass_type_abi_revision>;

		// Module code instantiates EnTT, Boost.JSON and glm from the headers it was built with (on MSVC it links a
		// Boost.JSON of its own): another version may change what crosses the boundary without changing a listed size.
		using third_party_versions = layout_values<ENTT_VERSION_MAJOR, ENTT_VERSION_MINOR, ENTT_VERSION_PATCH, BOOST_VERSION,
			GLM_VERSION_MAJOR, GLM_VERSION_MINOR, GLM_VERSION_PATCH>;

		// The one list of the key, in order. A scn::type_list mixes in as its types written out (layout_part), so naming
		// the list leaves the key as it was.
		SNK_DEPRECATED_USE_BEGIN
		using module_layout_types = scn::type_list<
			// register_system builds the parts of an entry in module code: the desc, the access list and the instance its
			// factory makes. The entry and the registry's map node are the engine's (system_registry::add, #785).
			ecs::system_desc, ecs::system_instance, ecs::access_entry,
			// bus_type_impl<T> makes the slot of an event type of the module; writers and readers are its system
			// arguments. Their members do not depend on T, so <int> stands for every T.
			ecs::detail::bus_slot_impl<int>, ecs::event_writer<int>, ecs::event_reader<int>,
			// The engine makes every resource block (pin_block, #758), but the handle reads it inline (is_ready, has_error);
			// require<T> builds the handle the module keeps (in components the engine reads), make_dep<T> the dependency.
			// The handle's members do not depend on T.
			core::res::res_resource_block, core::res::res_handle<int>, res::res_dep,
			// component_catalog::add<T> builds the entry, desc::bind_described<T> the schema binding, its field ops and its
			// schema with the fields (described_schema<T>).
			scn::component_entry, desc::schema_binding, desc::field_ops, desc::type_schema, desc::field_schema,
			desc::field_range,
			// A module reads a component without a C++ type through find_schema_component and may build one to hand to
			// emplace_schema_component (a const reference: the world keeps the engine's copy, #785).
			desc::dyn_blob,
			// A module's desc types derive from desc_base (schema_desc<T>) and are created by its factories.
			desc::desc_base,
			// module_context::subscribe/observe build the filter, the slot and the connection the engine keeps.
			scn::event_filter, scn::observer_slot, ecs::connection,
			// module_context::run takes the task's description from module code.
			ds::task_desc,
			// module_context::input_stack hands the module an input_stack_handle by value; the module builds the layers it
			// passes (stack_layer_desc), and a system that takes input_stack_control& gets it made in module code by
			// ecs_invoker's reg.ctx().emplace<T>(), so the module allocates and destroys it.
			gs::input_stack_handle, inp::stack_layer_desc, inp::input_stack_control, inp::stack_command, inp::action, inp::action_binding,
			// Its constructor is inline: a module that makes one allocates it.
			inp::ecs_input_manager,
			// game_module::add_command takes the command a module describes.
			cmd::command_desc,
			// A module's systems walk view<T>/storage<T> of the engine's components inline, a step of sizeof(T) each.
			scn::engine_component_types,
			// What the public containers of those components hold: module code walks and grows them inline too.
			res::tag, scn::tracked_component_info, scn::prefab_desc::prefab_node, scn::prefab_desc::prefab_comp_node,
			scn::prefab_desc::comp_edit, scn::override_record,
			// ctx resources a module's system takes by reference from registry.ctx() and reads or writes inline, with the
			// elements of their lists. ctx().emplace<event<T>>() runs in module code; its members do not depend on T.
			scn::delta_time, scn::fixed_time, scn::update_alpha, scn::world_time, scn::unscaled_delta_time, scn::world_run_mode,
			ecs::rng, ecs::entity_changer,
			ecs::entity_spawner, inp::action_state, inp::fixed_action_state, inp::action_map_ref, inp::action_trace,
			inp::action_trace::edge, inp::action_input, inp::action_reach, inp::action_injection, inp::injected_edge,
			inp::input_capture, inp::text_input, inp::text_event, inp::gamepad_state, inp::cursor_request, scn::node_index, ecs::event<int>,
			// Passed by value to and from the exports of scn::spatial_world and the raycast functions; a module builds a shape for
			// overlap_shape (#1328).
			scn::ray, scn::ray_filter, scn::ray_hit, scn::ray_request, scn::ray_result, scn::ray_batch, scn::shape, scn::point_hit, scn::shape_hit, scn::shapecast_result,
			// By reference into the exports of scn::debug_draw (#566).
			scn::debug_draw::style,
			// Engine events a module's event_reader<T> copies out of the bus.
			inp::action_event, scn::animation_finished, scn::timeline_event, scn::timeline_finished,
			// #1634: the pointer events of UI elements and the ctx of a world a screen display gives input.
			scn::ui_pointer_event, scn::ui_text_event, scn::ui_text_kind, scn::ui_pointer_kind, scn::display_cursor, scn::ui_focus, scn::ui_drag,
			// The module constructs and moves it, so its size stays in the key; its logic is behind exports since #922 PR 3.
			ds::app_data_storage,
			// register_desc_spawner builds the pair and inserts it into the assembler's map in module code;
			// component_registry is inline too.
			scn::ecs_assembler, scn::ecs_assembler::spawner_pair, ecs::component_registry,
			// A module sends and reads set mail through outbox<T>/inbox<T>; channel_type_impl<T>::make_slot makes the
			// slot of its message type in module code. <int> stands for every T, whose own size the key does not see.
			ecs::address, ecs::entity_ref, ecs::envelope<int>, ecs::outbox<int>, ecs::inbox<int>,
			ecs::detail::channel_slot_impl<int>,
			// Passed by value between a module and the engine's exports or callbacks.
			desc::override_failure, desc::read_context, cmd::call, cmd::result, cmd::describe_refused, desc::enum_item, desc::enum_schema, desc::resolved_field,
			scn::blackboard_type,
			// task_system::run makes the task's state in module code and then_main hands its callback the result.
			// task_result<void> is an explicit specialization: <int> stands for the primary template.
			ds::task_result<void>, ds::task_result<int>, ds::detail::task_state<void>,
			// game_module::run returns the handle by value: module code builds, copies and destroys it.
			ds::task_handle_base, ds::task_handle<void>,
			// Module code copies them: gs::input_actions' exports return them by value or by reference.
			inp::gamepad_config, inp::user_bindings,
			// The handles and the meta of gs::game_settings (#1170): plain data a module builds, passes and reads inline.
			gs::setting_meta, gs::setting_bool, gs::setting_int, gs::setting_float, gs::setting_text, gs::setting_info, gs::setting_changed,
			// gs::saves (#1489): the module reads and builds these plain results; they hold no pointer, string or container.
			gs::save_ticket, gs::save_outcome, gs::load_outcome,
			// Returned by value from the exports of user_bindings; rng::save and rng::load are inline.
			inp::rebind_result, inp::binding_conflict, ecs::rng::position,
			// A module may make, copy or assign a geometry_desc (inline since #1068 PR5, with its binary state as a member).
			rnd::geometry_desc,
			// In geometry_desc's binary state; the desc binary exports (to_json, binary_range_from_json, encode) pass it by value.
			res::binary_range,
			// The geometry writers (encode_geometry_files, write_geometry_arrays) take a view and options a module builds.
			rnd::geometry_view, rnd::geometry_file_options,
			// A module may make or copy a shader_desc: its constructors are implicit and inline, and pin_resource<T> allocates it
			// in the caller (#1203). stages_for returns the stages by value.
			rnd::shader_desc, rnd::shader_stage_sources,
			// The elements of shader_desc::parameters and samplers and of material_desc::uniforms (#1461).
			rnd::shader_parameter, rnd::shader_sampler, rnd::material_uniform,
			// The element of shader_desc::passes, the shader's pass modes (#1620).
			rnd::shader_pass_entry,
			// The engine's other public descs (#1449): copy_to_same copies them inline, schema_desc's schema_generator builds a
			// T{}, pin_resource<T> allocates one in the caller; require<T> does not (the engine's factory makes it). The game
			// key lists theme_desc too: engine_api hands a module the gui headers.
			rnd::material_desc, rnd::texture_desc, scn::prefab_desc, scn::world_desc, scn::level_desc, scn::object_desc,
			scn::mesh_node_desc, scn::camera_desc, scn::camera_viewport, scn::directional_light_desc, scn::point_light_desc, scn::spot_light_desc, scn::screen_anchor_desc, scn::skybox_desc, scn::camera_pipeline_desc,
			scn::camera_refresh, scn::ortho_rect, scn::world_display_desc, scn::display_output, scn::display_anchors, scn::display_camera_path,
			scn::display_input_desc, scn::display_input_mode, scn::display_fit_desc, scn::display_fit_mode,
			scn::input_actions_desc, scn::bone_desc, scn::skinning_desc, scn::skin_weights_desc,
			scn::animation_collection_desc, scn::animation_collection_desc::entry, scn::animation_clip_ref, scn::animated_node_desc, scn::scene_anchor_desc,
			scn::timeline_desc, scn::timeline_player_desc, desc::dynamic_desc, gui::theme_desc,
			// #1630: the desc of an embedded world; context_set::embedded_world_problems hands out its rows by reference.
			scn::embedded_world_desc, scn::embedded_world_problem, scn::world_time_scale,
			// #1635: the UI layout descs and the world ctx a module reads (the components come with engine_component_types).
			scn::ui_root_desc, scn::ui_anchor_desc, scn::ui_capture_desc, scn::ui_layout_state, scn::ui_layout_problems,
			// #1636: a UI picture or panel and the clip of a scroll container.
			scn::ui_clip_desc, scn::ui_image_desc,
			// #1637: the desc of a scrolling grid.
			scn::ui_grid_desc, scn::ui_line_desc, scn::ui_scroll_area_desc, scn::ui_text_input_desc, scn::ui_style_desc, scn::ui_state_look,
			// #1655: the text desc, its enums and what scn::measure_text takes and returns by value or reference (the
			// component comes with engine_component_types).
			scn::text_desc, scn::text_wrap, scn::text_overflow, scn::text_align_h, scn::text_align_v,
			scn::text_render_mode,
			scn::text_measure_request, scn::text_measure,
			scn::text_effects_desc,
			// aud::play takes the parameters by reference and returns the id by value (#1972).
			aud::audio_source_desc, aud::play_params, aud::voice_id,
			// #2040: the emitter desc and its shape (the components come with engine_component_types).
			scn::particle_emitter_desc, scn::particles::emitter_shape, scn::particles::blend_mode,
			// What scn::params_of returns by value and what a module reads of a world's live particles.
			scn::particles::emitter_params, scn::particles::look, scn::particles::burst_on_death, scn::particles::particle,
			// #1964: the text key and string table descs, and the elements of their lists and of scn::text_key's arguments.
			scn::text_key_desc, loc::argument, loc::string_table_desc, loc::string_entry, loc::localization_desc,
			loc::localization_language,
			// #1965: the event a module reads.
			loc::strings_changed,
			// What their fields hold, where the desc's own size does not show it (a container's size is not its element's):
			// the input action entries, a world's input stack; input_action_list and input_gamepad_settings a module builds for their json_codec. Already listed:
			// res::tag, res_handle<int> (every res_handle member), driver::texture_header, prefab_node and its parts,
			// override_record, inp::gamepad_config, desc::dyn_blob, desc::schema_binding, glm::mat4, boost::json::value.
			scn::input_action_list,
			scn::input_action_entry, scn::input_binding_entry, scn::input_gamepad_settings, scn::input_stack_desc,
			// A material's sampler list and their uv rects (the types of their json_codecs); a timeline's tracks, events and the parts of their codecs.
			rnd::material_texture_list, rnd::material_uv_rect_list, scn::timeline_track, scn::timeline_marker, scn::timeline_interp, scn::timeline_interp_list,
			scn::timeline_event_data, scn::timeline_wrap, scn::timeline_player_wrap, scn::timeline_value_type, scn::timeline_interp_kind,
			// scn::timeline_problems returns a vector of them; the timeline binding's exports take the context by reference and
			// hand out the errors.
			scn::timeline_problem, scn::timeline_bind_context, scn::timeline_bind_error,
			// The player's exports (#1472 PR 3a) take and return them by value or by reference.
			scn::timeline_services, scn::timeline_crossing, scn::timeline_crossings, scn::timeline_frame,
			scn::timeline_frame_output, scn::timeline_player_problem,
			// A tween's value, id and ease are passed by value to and from scn::tween (#1472 PR 3b).
			scn::tween_value, scn::tween_id, scn::tween_ease,
			// object_param_place_of returns it by value; a draw's own material parameters and the ObjectData block they reach
			// the shaders in (#1473). A module's render pass walks a packet's draws by value: the packet, its draws and the
			// element types of its lists are frozen by size. render_system::material_params hands out its state by reference.
			rnd::object_param_place, rnd::object_params, rnd::object_data, rnd::material_params_state,
			rnd::render_packet_t, rnd::draw_call_t, rnd::camera_render_data_t, rnd::scene_lights_t,
			rnd::scene_lights_t::directional_light_t, rnd::scene_lights_t::point_light_t, rnd::skybox_draw_t, rnd::debug_draw_data_t, rnd::debug_line_t, rnd::debug_glyph_t,
			rnd::bone_palette_t,
			// #1623: the elements of the packet's per_draw table and of the frame's vertex stream.
			rnd::per_draw_params, rnd::stream_vertex,
			// #1625: the elements of the packet's overlays.
			rnd::view_overlay,
			// A module's render pass builds it for driver_interface::create_pipeline.
			rnd::driver::pipeline_desc,
			// #1627: what a module's code pass builds for the driver and the renderer or reads from them by value.
			rnd::driver::shader_ref, rnd::driver::render_pass_desc, rnd::driver::attachment_desc, rnd::driver::buffer_desc,
			rnd::driver::bind_group_layout_desc, rnd::driver::binding_decl, rnd::driver::bind_group_desc, rnd::driver::binding_res,
			rnd::driver::binding_table, rnd::driver::texture_region, rnd::driver::shader_header, rnd::driver::shader_build_log,
			rnd::driver::shader_stage_log, rnd::driver::BufferLayout, rnd::driver::BufferElement,
			rnd::global_params, rnd::lights_params, rnd::set_layouts, rnd::render_targets::sampling,
			rnd::shader_config::shader_program_data, rnd::variant_id,
			// find_stale_records returns a vector of them; set_spawn_limits takes and returns the limits by value.
			scn::stale_override, scn::spawn_limits,
			// Passed by value or reference through render_system's exports and the pinned render interfaces (#1312):
			// texture_manager's ids and bindings, the material cache's ids and compiled materials, the shader problems and
			// a texture's header.
			rnd::texture_id, rnd::texture_binding, rnd::material_instance_id, rnd::compiled_material, rnd::shader_problem,
			rnd::driver::texture_header,
			// texture_manager::stats returns it by value (#1606); largest() and its entries are the engine's own.
			rnd::texture_stats,
			// register_image / register_pixels take it by value (#1610): 8 bytes, a new field takes bytes of its `reserved`.
			rnd::runtime_image_options,
			// material_compiler_interface::compile returns a shader_config by value; its constant_data holds the declared
			// MaterialParams block (#1461).
			rnd::shader_config, rnd::shader_config::constant_data, rnd::material_block, rnd::material_block_member,
			// The third-party types every module holds or passes: the registry of a world, a JSON value, a transform.
			entt::registry, boost::json::value, glm::mat4,
			interface_abi_revisions, third_party_versions>;
		SNK_DEPRECATED_USE_END

		template<class T, class List>
		struct list_contains : std::false_type
		{
		};

		// Over an array, not a fold: a fold of this many types is past the nesting limit of older clang (#2037).
		template<class T, class... Types>
		consteval bool is_one_of()
		{
			for (const bool matches : { std::is_same_v<T, Types>... }) {
				if (matches) return true;
			}
			return false;
		}

		template<class T, class... Types>
		struct list_contains<T, scn::type_list<Types...>> : std::bool_constant<is_one_of<T, Types...>()>
		{
		};

		// The parts added by #922 must stay in the key: dropping one would pass every other test.
		static_assert(list_contains<interface_abi_revisions, module_layout_types>::value
			&& list_contains<third_party_versions, module_layout_types>::value
			&& list_contains<entt::registry, module_layout_types>::value
			&& list_contains<boost::json::value, module_layout_types>::value
			&& list_contains<glm::mat4, module_layout_types>::value,
			"the module layout key must mix in the interface ABI revisions, the third-party versions and their types");
	}

	// Evaluated in whichever binary includes this header.
	constexpr std::uint64_t module_layout_key() noexcept
	{
		return detail::layout_of<detail::module_layout_types>();
	}

	namespace detail
	{
		// What SNK_DETAIL_MODULE_LAYOUT_KEY reads.
		template<>
		struct listed_layout<void>
		{
			static constexpr std::uint64_t key = module_layout_key();
		};
	}
}
