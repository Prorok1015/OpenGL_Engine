#include <snk/engine/engine_module.h>
#include <snk/audio/aud_audio_system.h>
#include <snk/audio/aud_sound_resource.h>
#include <snk/render/rnd_material_instance_cache.h>
#include <snk/render/rnd_render_service_init.h>
#include <snk/render/rnd_render_system.h>
#include <snk/gui/gui_gui_service_init.h>
#include <snk/input/inp_input_service_init.h>
#include <snk/input/inp_input_system.h>
#include <snk/window/wnd_window_system.h>
#include <snk/scene/scn_scene_service_init.h>
#include <snk/scene/scn_ecs_assembler.h>
#include <snk/render/skinning/rnd_skinning_manager.h>
#include <snk/application/app_frame_stage.h>
#include <snk/application/app_loop_service.h>
#include <snk/common/engine_assert.h>
#include <snk/common/logger/engine_log.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/game/gs_capture_on_settled.h>
#include <snk/game/gs_engine_frame_stages.h>
#include <snk/game/gs_audio_frame_stage.h>
#include <snk/game/gs_audio_settings.h>
#include <snk/game/gs_game_module.h>
#include <snk/game/gs_input_actions.h>
#include <snk/game/gs_saves.h>
#include <snk/resource/res_save_service.h>
#include <snk/game/gs_game_settings_registry.h>
#include <snk/game/gs_package_assets.h>
#include <snk/game/gs_setting_delivery.h>
#include <snk/game/gs_user_settings_file.h>
#include <snk/game/gs_input_bindings_file.h>
#include <snk/game/gs_player_bindings.h>
#include <snk/scene/level/scn_world_snapshot.h>
#include <snk/scene/scn_localization.h>
#include <snk/desc/desc_system.h>
#include <snk/resource/res_system.h>
#include <snk/gui/gui_system.h>
#include <snk/input/inp_input_consumable_listener.h>
#include <snk/core_input/inp_keyboard_event.hpp>

namespace {
	class content_scale_forwarder final : public inp::input_event_consumable_listener_interface
	{
	public:
		explicit content_scale_forwarder(::gui::gui_system& gui) : m_gui(gui) {}

		bool on_handle_event(wnd::handle, const inp::input_event& evt) override
		{
			if (const auto* scale = evt.get_payload<core::inp::content_scale_changed>()) {
				m_gui.on_content_scale_changed(scale->scale.x);
			}
			return false;
		}

	private:
		::gui::gui_system& m_gui;
	};
}

void engine::engine_module::register_services(ds::app_data_storage& data)
{
	input::input_reg(data);// engine
	render::render_init(data);// engine
	gui::gui_init(data);//engine
	scn::scene_init(data);//engine
	aud::register_sound_descs(data.require<desc::desc_system>());
	aud::register_sound_support(data.require<res::resource_system>(), data.require<desc::desc_system>());
	data.construct<aud::audio_system>(data.require<res::resource_system>(), data.require<ds::task_system>());
	data.construct<gs::input_actions>(data.require<res::resource_system>()).set_desc_system(&data.require<desc::desc_system>());
	data.construct<gs::player_bindings>(data.require<gs::input_actions>());
	data.construct<gs::saves>(data.require<res::save_service>());
	data.construct<gs::user_settings>(&data.require<desc::desc_system>());
	data.construct<gs::setting_delivery>();
	data.construct<gs::game_settings_registry>();
	data.construct<gs::audio_settings>();
	data.construct<gs::package_assets>();
	loc::open_language_setting();
	data.construct<loc::localization>(data.require<res::resource_system>(), res::tag{ loc::k_manifest }, loc::system_language());
	data.require<loc::localization>().set_save([&settings = data.require<gs::user_settings>()] { settings.save_if_changed(); });
	// Game modules (layered()) get their layer from here (MODULE_LAYER.md).
	data.construct<app::modules::module_layer_factory, gs::game_layer_factory>(data.require<scn::context_manager>(), &data.require<ds::task_system>());
	auto& stages = data.require<app::frame_stage_registry>();
	gs::register_scene_frame_stages(stages);
	gs::register_audio_frame_stage(stages);
	gs::register_platform_frame_stages(stages);
	gs::register_capture_on_settled(stages);
	if (data.require<app::deterministic_time>().enabled()) {
		// The editor/game builds its worlds synchronously once the level desc is loaded, which is also
		// when the animation controllers start counting.
		auto* loop_impl = dynamic_cast<app::loop_service*>(&data.require<app::app_loop_service_interface>());
		ASSERT_MSG(loop_impl, "engine_module: the frame loop is not app::loop_service");
		if (loop_impl) {
			loop_impl->set_ready_probe([](ds::app_data_storage& storage) {
				return storage.require<scn::context_manager>().level_set().size() > 0;
			});
		}
	}
	m_scene_types.emplace(scn::register_scene_types(
		data.require<desc::desc_system>(),
		data.require<scn::ecs_assembler>(),
		data.require<rnd::skinning_manager>()));
}

void engine::engine_module::initialize_services(ds::app_data_storage& data)
{
	auto input_service = data.require_shared<inp::input_system>();
	auto& win_service = data.require<wnd::window_system>();
	if (input_service) {
		win_service.add_event_listener(input_service);
		// HACK! first init window size in input system. 
		// Because window created in window system constructor before input system subscribe
		auto window = win_service.get_active_window();
		input_service->on_window_created(window.get());
		input_service->on_window_resize(window.get(), window->get_size().x, window->get_size().y);
		m_content_scale_listener = std::make_shared<content_scale_forwarder>(data.require<::gui::gui_system>());
		input_service->push_consumable_listener(m_content_scale_listener);
	}
	input::input_init(data);
	gs::choose_sound_output(data);
	// EPIC-58 section 7.2: a format of the player's written at another version than its steps lead to would read back as
	// newer (bindings never saved again) or go through a step it needs not.
	const auto& descs = data.require<desc::desc_system>();
	for (const std::string& problem : { gs::user_bindings_version_problem(descs), gs::user_settings_version_problem(descs), scn::world_snapshot_version_problem(descs) }) {
		if (problem.empty()) continue;
		egLOG_ERROR("desc/error", "{}", problem);
		ASSERT_FAIL("{}", problem);
	}
}

void engine::engine_module::shutdown_services(ds::app_data_storage& data)
{
	auto input_service = data.require_shared<inp::input_system>();
	if (input_service) {
		auto& win_service = data.require<wnd::window_system>();
		win_service.remove_event_listener(input_service);
		if (m_content_scale_listener) {
			input_service->pop_consumable_listener(m_content_scale_listener);
		}
	}
	m_content_scale_listener.reset();

	// A load still in flight would deserialize into a type that is gone (#653).
	scn::stop_scene_loads(data);
	data.destruct<loc::localization>();
	m_scene_types.reset();
	data.destruct<app::modules::module_layer_factory>();
	data.destruct<gs::saves>();
	data.destruct<gs::package_assets>();
	data.destruct<gs::audio_settings>();
	data.destruct<gs::game_settings_registry>();
	data.destruct<gs::setting_delivery>();
	data.destruct<gs::user_settings>();
	data.destruct<gs::player_bindings>();
	data.destruct<gs::input_actions>();
	// The layers go with the scene, before the renderer.
	if (data.has_value<rnd::render_system>()) {
		data.require<rnd::render_system>().material_instances().release_instances();
	}
	scn::scene_term(data);
	data.require<aud::audio_system>().log_summary();
	data.destruct<aud::audio_system>();
	aud::unregister_sound_support(data.require<res::resource_system>());
	aud::unregister_sound_descs(data.require<desc::desc_system>());
	gui::gui_term(data);
	render::render_term(data);
	input::input_term(data);
}