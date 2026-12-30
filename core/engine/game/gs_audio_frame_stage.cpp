#include <snk/game/gs_audio_frame_stage.h>
#include <snk/audio/aud_audio_source.h>
#include <snk/audio/aud_command_queue.h>
#include <snk/audio/aud_device_output.h>
#include <snk/audio/aud_queued_output.h>
#include <snk/audio/aud_sound_device.h>
#include <snk/application/app_deterministic_time.h>
#include <snk/common/ds/ds_store.hpp>
#include <snk/common/eng_profiler.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/text_escape.h>
#include <snk/config/cfg_variables.h>
#include <snk/input/inp_input_system.h>
#include <snk/game/gs_audio_settings.h>
#include <snk/game/gs_game_settings_registry.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/window/wnd_null_window_system.h>
#include <snk/window/wnd_window_system.h>
#include <algorithm>
#include <cstddef>
#include <memory>
#include <utility>

CFG_VAR_DEF_INT(cfg_audio_pcm_budget_mb, "audio/pcm_budget_mb", 64);
CFG_VAR_DEF_INT(cfg_audio_max_streams, "audio/max_streams", 8);
CFG_VAR_DEF_STRING(cfg_audio_backend, "audio/backend", "auto");
#ifdef __EMSCRIPTEN__
// How much sound is made ahead of the frame: less answers sooner, more bears longer frames.
CFG_VAR_DEF_INT(cfg_audio_web_ahead_ms, "audio/web_ahead_ms", aud::queued_output::k_ahead_ms);
#endif

namespace
{
	bool has_focus(ds::app_data_storage& data)
	{
		return !data.has_value<inp::input_system>() || data.require<inp::input_system>().get_focused_window() != nullptr;
	}
}

void gs::audio_frame::run(scn::context_manager& contexts, aud::audio_system* audio, float seconds)
{
	if (!audio) {
		contexts.for_each_set([&](scn::context_set& set) { set.sounds().take(m_dropped); });
		return;
	}
	audio->begin_frame();
	const bool played = std::exchange(m_plays, false);
	contexts.for_each_set([&](scn::context_set& set) {
		if (set.mode() == ecs::run_mode::edit) return;
		m_plays = true;
		const auto state_of = [](const scn::world_context& world) {
			const auto* port = world.state().ctx().find<aud::sound_port>();
			return aud::world_sound_state{ port ? port->world : 0, world.time_mode() == scn::world_time_scale::unscaled };
		};
		m_worlds.clear();
		set.for_each([&](const scn::world_context& world) { m_worlds.push_back(state_of(world)); });
		audio->update_set({ .set = set.serial(), .queue = &set.sounds(), .running = set.active() && set.mode() == ecs::run_mode::play,
			.time_stands = set.time_scale() == 0.f, .worlds = m_worlds });
		set.for_each([&](const scn::world_context& world) {
			const aud::world_sound_state state = state_of(world);
			for (const auto [entity, source] : world.state().view<const aud::audio_source>().each()) {
				audio->update_source(state, entity, source);
			}
		});
	});
	m_begins = m_plays && !played;
	audio->end_frame(seconds);
}

void gs::register_audio_frame_stage(app::frame_stage_registry& registry)
{
	registry.add_stage("audio", app::builtin_stage::update, app::stage_side::after,
		[frame = std::make_shared<audio_frame>()](app::stage_context& c) {
			PROFILE_SCOPE("Audio");
			aud::audio_system* audio = c.storage.has_value<aud::audio_system>() ? &c.storage.require<aud::audio_system>() : nullptr;
			if (audio) {
				constexpr int k_most_mb = 1024;
				audio->set_pcm_budget(static_cast<std::size_t>(std::clamp<int>(cfg_audio_pcm_budget_mb, 1, k_most_mb)) << 20);
				constexpr int k_most_streams = 32;
				audio->set_focused(has_focus(c.storage));
				audio->set_max_streams(static_cast<std::size_t>(std::clamp<int>(cfg_audio_max_streams, 1, k_most_streams)));
			}
			const bool has_settings = audio && c.storage.has_value<gs::audio_settings>() && c.storage.has_value<gs::game_settings_registry>();
			if (has_settings) {
				auto& settings = c.storage.require<gs::audio_settings>();
				settings.update(c.storage.require<gs::game_settings_registry>());
				audio->set_volumes(settings.volumes());
			}
			frame->run(c.storage.require<scn::context_manager>(), audio, c.dt.count());
			if (has_settings && frame->begins_to_play() && c.storage.require<gs::audio_settings>().volumes().master == 0.f) {
				egLOG_INFO("audio", "the sound is off: game/audio/master is 0");
			}
		});
}

bool gs::opens_sound_device(std::string_view backend, bool has_window, const app::deterministic_time& time)
{
	if (backend != "auto" && backend != "null") {
		egLOG_WARN("audio", "audio/backend is 'auto' or 'null', not '{}': 'auto' is taken", text_escape::escaped_text(backend, 64));
	}
	return backend != "null" && has_window && !time.enabled();
}

void gs::choose_sound_output(ds::app_data_storage& data)
{
	const bool has_window = dynamic_cast<const wnd::null_window_system*>(&data.require<wnd::window_system>()) == nullptr;
	if (!opens_sound_device(*cfg_audio_backend, has_window, data.require<app::deterministic_time>())) return;
#ifdef __EMSCRIPTEN__
	constexpr int k_most_ahead_ms = 1000;
	const auto ahead = static_cast<std::uint32_t>(std::clamp<int>(cfg_audio_web_ahead_ms, 0, k_most_ahead_ms));
	data.require<aud::audio_system>().set_output(std::make_unique<aud::queued_output>(aud::make_page_sound(), ahead));
#else
	data.require<aud::audio_system>().set_output(std::make_unique<aud::device_output>(aud::make_sound_device(aud::device_backend::system)));
#endif
}

void gs::register_mute_in_background_stage(app::frame_stage_registry& registry)
{
	registry.add_stage("mute_in_background", app::builtin_stage::update, app::stage_side::before, [](app::stage_context& c) {
		if (!c.storage.has_value<aud::audio_system>()) return;
		const bool mutes = !c.storage.has_value<gs::audio_settings>() || c.storage.require<gs::audio_settings>().mutes_in_background();
		c.storage.require<aud::audio_system>().set_muted(mutes && !has_focus(c.storage));
	});
}
