#include <snk/game/gs_engine_frame_stages.h>
#include <snk/window/wnd_window_system.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/window/wnd_gamepad_source.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/level/scn_display_resize.h>
#include <snk/scene/scn_localization.h>
#include <snk/game/gs_input_actions.h>
#include <snk/game/gs_input_replay.h>
#include <snk/game/gs_input_routing.h>
#include <snk/game/gs_setting_delivery.h>
#include <snk/input/inp_ecs_input_manager.h>
#include <snk/input/inp_input_router.h>
#include <snk/render/rnd_frame_assembler.h>
#include <snk/render/rnd_frame_context.h>
#include <snk/render/rnd_render_system.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/render/text/rnd_text_services.h>
#include <snk/driver/rnd_swapchain_interface.h>
#include <snk/application/app_loop_service_interface.h>
#include <snk/common/eng_profiler.h>
#include <snk/config/cfg_variables.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/ui/scn_ui_text_input.h>
#include <memory>
#include <optional>
#include <utility>

// What a UI unit of the game's screen displays{resize} is multiplied by. 0, or what is no scale: the scale of the window's monitor
// (scn::system_ui_scale; 1 in the editor). Set it for pictures compared between machines, or to look at 150 % on a monitor of 100 %.
CFG_VAR_DEF_FLOAT(cfg_ui_system_scale, "ui/system_scale", 0.f);

namespace
{
	void deliver_strings_change(loc::localization& localization, scn::context_manager& contexts, gs::input_tape* tape)
	{
		localization.update();
		loc::strings_changed event;
		if (!localization.take_change(event)) return;
		if (tape) tape->strings_changed(event.language);
		contexts.for_each_set([&](scn::context_set& set) {
			if (tape && tape->keeps_strings_from(set.name())) return;
			set.for_each([&](scn::world_context& world) {
				contexts.emit<loc::strings_changed>(set.name(), world.get_name(), event);
			});
		});
	}
}

void gs::register_scene_frame_stages(app::frame_stage_registry& registry)
{
	registry.set_body(app::builtin_stage::update, [captured = false](app::stage_context& c) mutable {
		auto& contexts = c.storage.require<scn::context_manager>();
		float ui_scale = 1.f;
		{
			const auto window = contexts.follows_monitor_scale() && c.storage.has_value<wnd::window_system>()
				? c.storage.require<wnd::window_system>().get_active_window() : nullptr;
			ui_scale = scn::system_ui_scale(cfg_ui_system_scale, window ? window->get_content_scale() : 1.f);
		}
		// Kept for the frame: what ends a recording or a replay may empty the slot meanwhile.
		const std::shared_ptr<gs::input_tape> tape = c.storage.has_value<gs::input_tape_slot>() ? c.storage.require<gs::input_tape_slot>().tape : nullptr;
		std::optional<glm::ivec2> window_size;
		if (c.storage.has_value<wnd::window_system>()) {
			if (const auto window = c.storage.require<wnd::window_system>().get_active_window()) window_size = window->get_backbuffer_size();
		}
		// Bindings come from the panels of the previous ui stage; they are rebuilt every frame.
		if (c.storage.has_value<inp::input_router>()) {
			auto& router = c.storage.require<inp::input_router>();
			std::shared_ptr<const inp::action_map> actions;
			if (c.storage.has_value<gs::input_actions>()) {
				auto& project_actions = c.storage.require<gs::input_actions>();
				project_actions.update(c.storage);
				actions = project_actions.map();
			}
			gs::display_routing displays;
			if (tape) {
				gs::tape_frame frame{ c.dt, std::move(actions), window_size.value_or(glm::ivec2{ 0 }), ui_scale };
				tape->begin_frame(frame);
				actions = std::move(frame.actions);
				ui_scale = frame.ui_scale;
				if (window_size || frame.window != glm::ivec2{ 0 }) window_size = frame.window;
			}
			contexts.set_system_ui_scale(ui_scale);
			displays.window_size = window_size.value_or(glm::ivec2{ 0 });
			if (c.storage.has_value<rnd::render_system>()) {
				auto& textures = c.storage.require<rnd::render_system>().get_texture_manager();
				displays.target_size = [&textures](const res::tag& target) -> std::optional<glm::ivec2> {
					const rnd::texture_id id = textures.id_of(target);
					if (!id.is_valid() || !textures.is_described_target(id) || !textures.is_ready(id)) return std::nullopt;
					const auto& extent = textures.info(id).data.extent;
					return glm::ivec2{ static_cast<int>(extent.width), static_cast<int>(extent.height) };
				};
			}
			gs::route_input(router, contexts, actions, displays);
			if (router.cursor_held() != captured && c.storage.has_value<wnd::window_system>()) {
				if (const auto window = c.storage.require<wnd::window_system>().get_active_window()) {
					captured = router.cursor_held();
					window->set_cursor_mode(captured ? wnd::CURSOR_MODE::DISABLE : wnd::CURSOR_MODE::NORMAL);
					if (auto input = c.storage.require_shared<inp::ecs_input_manager>()) input->forget_cursor();
				}
			}
			router.clear_bindings();
		} else {
			contexts.set_system_ui_scale(ui_scale);
		}
		if (c.storage.has_value<gs::setting_delivery>()) c.storage.require<gs::setting_delivery>().deliver(contexts);
		if (window_size) scn::resize_displays(contexts, *window_size);
		if (c.storage.has_value<loc::localization>()) deliver_strings_change(c.storage.require<loc::localization>(), contexts, tape.get());
		contexts.update(c.dt);
		if (tape) tape->end_frame();
		// After everything that reads this frame, the tape too: the editor's Play stops on it, taking its worlds.
		if (contexts.deliver_quit_requests()) c.storage.require<app::app_loop_service_interface>().request_stop();
	});
	registry.set_body(app::builtin_stage::post_update, [](app::stage_context& c) {
		if (auto ecs_input = c.storage.require_shared<inp::ecs_input_manager>()) {
			ecs_input->reset_frame_deltas();
		}
	});
}

void gs::register_platform_frame_stages(app::frame_stage_registry& registry)
{
	registry.add_init_hook([](ds::app_data_storage& storage) {
		storage.require<wnd::window_system>().init_windows_frame_time();
		if (storage.has_value<inp::ecs_input_manager>()) {
			auto& windows = storage.require<wnd::window_system>();
			storage.require<inp::ecs_input_manager>().set_clipboard_reader([&windows, &storage] {
				// The clipboard is read only for a text field.
				bool editing = false;
				if (storage.has_value<scn::context_manager>()) {
					storage.require<scn::context_manager>().for_each(
						[&editing](const scn::world_context& world) { editing = editing || scn::ui_edits_text(world.state()); });
				}
				if (!editing) return std::string{};
				const auto window = windows.get_active_window();
				return window ? window->get_clipboard_text() : std::string{};
			});
			storage.require<inp::ecs_input_manager>().set_clipboard_writer([&windows](std::string_view text) {
				if (const auto window = windows.get_active_window()) window->set_clipboard_text(text);
			});
		}
	});
	registry.set_body(app::builtin_stage::input, [](app::stage_context& c) {
		PROFILE_SCOPE("PollEvents");
		c.storage.require<wnd::window_system>().pool_events();
		if (c.storage.has_value<wnd::gamepad_source>() && c.storage.has_value<inp::ecs_input_manager>()) {
			inp::gamepad_state pad;
			c.storage.require<wnd::gamepad_source>().poll(pad);
			const inp::gamepad_config config = c.storage.has_value<gs::input_actions>()
				? c.storage.require<gs::input_actions>().gamepad_config() : inp::gamepad_config{};
			core::inp::apply_dead_zone(pad, config.deadzone);
			c.storage.require<inp::ecs_input_manager>().set_gamepad(pad, config.press_threshold);
		}
	});
	// begin_frame injects the render managers into the frame_context before the extractors read
	// them (EPIC-49 US-49-6).
	registry.set_body(app::builtin_stage::extract, [](app::stage_context& c) {
		auto& frame = c.storage.require<rnd::frame_context>();
		c.storage.require<rnd::render_system>().begin_frame(frame);
		if (c.storage.has_value<rnd::text_services>()) {
			auto& text = c.storage.require<rnd::text_services>();
			text.tick();
			text.flush_glyph_uploads();
		}
		if (const auto window = c.storage.require<wnd::window_system>().get_active_window()) {
			frame.backbuffer_size = window->get_backbuffer_size();
		}
		c.storage.require<rnd::frame_assembler>().build_frame(frame);
	});
	registry.set_body(app::builtin_stage::render, [](app::stage_context& c) {
		c.storage.require<rnd::render_system>().render_frame(c.storage.require<rnd::frame_context>());
	});
	registry.set_body(app::builtin_stage::present, [](app::stage_context& c) {
		PROFILE_SCOPE("SwapBuffers");
		auto& windows = c.storage.require<wnd::window_system>();
		windows.process_windows();
		c.storage.require<rnd::driver::swapchain_interface>().present();
		if (windows.is_stop_running()) {
			c.storage.require<app::app_loop_service_interface>().request_stop();
		}
	});
	// The frame_context carries per-frame data (possibly frame-allocator memory): drop it here,
	// before the next `begin` resets the allocator.
	registry.add_stage("frame_end", app::builtin_stage::present, app::stage_side::after, [](app::stage_context& c) {
		c.storage.require<rnd::frame_context>() = rnd::frame_context{};
	});
}
