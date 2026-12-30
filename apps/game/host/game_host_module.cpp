#include "game_host_module.h"
#include <snk/application/app_deterministic_time.h>
#include <snk/application/app_frame_stage.h>
#include <snk/application/app_loop_service_interface.h>
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/config/cfg_variables.h>
#include <snk/desc/desc_system.h>
#include <snk/game/gs_audio_frame_stage.h>
#include <snk/game/gs_first_picture.h>
#include <snk/game/gs_input_actions.h>
#include <snk/game/gs_user_settings_file.h>
#include <snk/project/prj_project.h>
#include <snk/resource/res_pack.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_start_level.h>
#include <snk/window/wnd_null_window_system.h>
#include <snk/window/wnd_window_system.h>
#if SNK_HAS_ASSIMP
#include <snk/model_import/mdl_model_adapter.h>
#endif
#if SNK_HAS_FREETYPE
#include <snk/font_rasterizer/fnt_font_support.h>
#include <snk/font_rasterizer/fnt_glyph_rasterizer.h>
#include <snk/render/text/rnd_text_services.h>
#endif
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace {
	// A name here under game/ goes into k_host_names of gs_settings.cpp too, or the player's file could set it (#1902).

	// Empty: the project's start_scene.
	CFG_VAR_DEF_STRING(cfg_game_start_level, "game/start_level", "");
	// CI: the run ends with 0 right after the start level loaded.
	CFG_VAR_DEF_BOOL(cfg_game_exit_after_level_loaded, "game/exit_after_level_loaded", false);

	// The longest a level may keep its first picture back while it loads (gs::first_picture), 0: it is shown at once. Below 0: the
	// project's first_picture_wait, else k_first_picture_wait.
	CFG_VAR_DEF_FLOAT(cfg_game_first_picture_wait, "game/first_picture_wait_seconds", -1.f);
	constexpr float k_first_picture_wait = 5.f;

	constexpr std::string_view k_start_level_stage = "game_start_level";

	// Below user://, beside the saves/ of gs::saves and the logs/ of the host.
	constexpr std::string_view k_player_settings_folder = "settings";

	// The files of what the player chose (#1902, #1910); without user:// (no project was opened) it stays in memory.
	void keep_player_choices(ds::app_data_storage& data)
	{
		const std::vector<std::filesystem::path> roots = data.require<res::resource_system>().mount_roots(res::tag::user);
		if (roots.empty()) {
			return;
		}
		const std::filesystem::path folder = roots.back() / k_player_settings_folder;
		if (data.has_value<gs::input_actions>()) {
			data.require<gs::input_actions>().set_user_folder(folder / "input_bindings");
		}
		if (data.has_value<gs::user_settings>()) {
			data.require<gs::user_settings>().set_file(folder / "user_settings.json");
		}
	}

	struct start_level_state
	{
		std::optional<scn::start_level_loader> loader;
		bool built = false;
		bool done = false;
	};

	void stop(ds::app_data_storage& data, int exit_code)
	{
		data.require<snk::game_host::run_outcome>().exit_code = exit_code;
		data.require<app::app_loop_service_interface>().request_stop();
	}

	std::chrono::duration<float> first_picture_wait(const ds::app_data_storage& data)
	{
		if (const float set = *cfg_game_first_picture_wait; set >= 0.f) return std::chrono::duration<float>(set);
		const auto project = data.has_value<prj::project_context>() ? data.require<prj::project_context>().first_picture_wait : std::nullopt;
		return std::chrono::duration<float>(project.value_or(k_first_picture_wait));
	}

	// Nobody looks at a game without a window, one that ends with its level or one in deterministic time, which has to run at once.
	bool shows_pictures(ds::app_data_storage& data)
	{
		const bool has_window = dynamic_cast<const wnd::null_window_system*>(&data.require<wnd::window_system>()) == nullptr;
		const bool deterministic = data.has_value<app::deterministic_time>() && data.require<app::deterministic_time>().enabled();
		return has_window && !deterministic && !cfg_game_exit_after_level_loaded;
	}

	void hold_pictures(ds::app_data_storage& data)
	{
		if (!shows_pictures(data) || !(first_picture_wait(data).count() > 0.f)) return;
		auto& contexts = data.require<scn::context_manager>();
		data.construct<gs::first_picture>(contexts, data.require<res::resource_system>(), data.require<ds::task_system>());
		contexts.set_on_level_switched([&data](scn::context_set& set) { data.require<gs::first_picture>().wait_for(set, first_picture_wait(data)); });
	}

	void step_start_level(start_level_state& state, ds::app_data_storage& data)
	{
		if (state.done) {
			return;
		}
		if (!state.loader) {
			// Held back for its engine version: run() reports it and exits with its code.
			if (data.has_value<prj::held_project>()) {
				state.done = true;
				data.require<app::app_loop_service_interface>().request_stop();
				return;
			}
			// On the first frame, not in init: the project's game modules are loaded after the host's own, and the level
			// may use their types.
			const auto level = scn::resolve_start_level(data, *cfg_game_start_level);
			if (!level) {
				egLOG_ERROR("game", "no start level: the project names no start_scene and game/start_level is not set");
				state.done = true;
				stop(data, snk::game_host::k_exit_no_start_level);
				return;
			}
			state.loader.emplace(data.require<scn::context_manager>(), data.require<res::resource_system>(),
				data.require<ds::task_system>());
			state.loader->begin(*level);
			hold_pictures(data);
		}
		using loading = scn::start_level_loader::state;
		const loading now = state.loader->poll();
		if ((now == loading::settling || now == loading::loaded) && !std::exchange(state.built, true) && data.has_value<gs::first_picture>()) {
			data.require<gs::first_picture>().wait_for(data.require<scn::context_manager>().level_set(), first_picture_wait(data));
		}
		switch (now) {
		case scn::start_level_loader::state::loaded:
			state.done = true;
			data.require<snk::game_host::run_outcome>().started = true;
			// The level's handle came from the game layer, which may be a module's: let it go now, not when the stage
			// is removed after that layer is gone (#657).
			state.loader.reset();
			if (cfg_game_exit_after_level_loaded) {
				egLOG_INFO("app", "exit after the level loaded (game/exit_after_level_loaded)");
				data.require<app::app_loop_service_interface>().request_stop();
			}
			break;
		case scn::start_level_loader::state::failed:
			state.done = true;
			state.loader.reset();
			stop(data, snk::game_host::k_exit_level_failed);
			break;
		case scn::start_level_loader::state::idle:
		case scn::start_level_loader::state::loading:
		case scn::start_level_loader::state::settling:
			break;
		}
	}

	std::filesystem::path pack_path_for(const std::filesystem::path& executable)
	{
		if (executable.empty()) {
			return {};
		}
		std::filesystem::path pack = executable;
		std::string extension = fs_paths::utf8_of(executable.extension());
		std::ranges::transform(extension, extension.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
		if (extension == ".exe") {
			pack.replace_extension();
		}
		pack += res::k_pack_extension;
		return pack;
	}
}

std::filesystem::path snk::game_host::pack_beside(const std::filesystem::path& executable)
{
	std::filesystem::path pack = pack_path_for(executable);
	std::error_code ec;
	return std::filesystem::exists(pack, ec) ? pack : std::filesystem::path{};
}

std::string snk::game_host::no_project_reason(const std::filesystem::path& executable, bool headless)
{
	if (headless) {
		return "no project given: --headless needs --project <project.snkproj or its directory>";
	}
	const std::filesystem::path pack = pack_path_for(executable);
	return pack.empty() ? std::string{ "the game's resource file is missing" }
		: std::format("the game's resource file is missing: {}", fs_paths::utf8_of(pack));
}

void snk::game_host::game_host_module::register_services(ds::app_data_storage& data)
{
	data.construct<run_outcome>();
	// Before `update`: the set "level" is built before the frame steps it.
	auto state = std::make_shared<start_level_state>();
	data.require<app::frame_stage_registry>().add_stage(std::string{ k_start_level_stage }, app::builtin_stage::update,
		app::stage_side::before, [state](app::stage_context& c) { step_start_level(*state, c.storage); });
	gs::register_first_picture_stage(data.require<app::frame_stage_registry>());
	gs::register_mute_in_background_stage(data.require<app::frame_stage_registry>());
}

void snk::game_host::game_host_module::initialize_services(ds::app_data_storage& data)
{
	if (data.has_value<prj::project_context>()) {
		data.require<wnd::window_system>().get_active_window()->set_title(data.require<prj::project_context>().data.name);
	}
#if SNK_HAS_ASSIMP
	// Levels name .glb/.gltf/.obj/.fbx models directly; the editor registers the same adapter for itself.
	mdl::register_model_adapter(data.require<res::resource_system>(), data.require<desc::desc_system>());
#else
	egLOG_WARN("game", "built without assimp (SNK_WITH_ASSIMP=OFF): levels that name models cannot show them");
#endif
#if SNK_HAS_FREETYPE
	// *.font.desc as rnd::font_resource and the glyphs of its text, as the editor does (#1721).
	fnt::register_font_support(data.require<res::resource_system>(), data.require<desc::desc_system>());
	if (data.has_value<rnd::text_services>() && data.has_value<ds::task_system>()) {
		auto& text = data.require<rnd::text_services>();
		text.set_glyph_rasterizer(std::make_shared<fnt::freetype_glyph_rasterizer>(), text.worker_port(data.require<ds::task_system>()));
	} else {
		egLOG_WARN("game", "no text services or task system: glyphs are not rasterized, text is not drawn");
	}
#else
	egLOG_WARN("game", "built without FreeType (SNK_WITH_FREETYPE=OFF): text is not drawn");
#endif
	keep_player_choices(data);
}

void snk::game_host::game_host_module::shutdown_services(ds::app_data_storage& data)
{
	data.require<app::frame_stage_registry>().remove_stage(k_start_level_stage);
	gs::remove_first_picture_stage(data.require<app::frame_stage_registry>());
	if (data.has_value<gs::first_picture>()) {
		data.require<scn::context_manager>().set_on_level_switched(nullptr);
		data.destruct<gs::first_picture>();
	}
#if SNK_HAS_ASSIMP
	data.require<res::resource_system>().unregistrate_adapter(mdl::model_adapter::INFO);
#endif
#if SNK_HAS_FREETYPE
	// Rasterizer first, then the font adapter, for clarity: batches in flight hold the rasterizer and the font by shared_ptr and
	// their dones check the feeder's m_alive, so either order is safe. render_term (engine) destroys text_services later.
	if (data.has_value<rnd::text_services>()) {
		data.require<rnd::text_services>().set_glyph_rasterizer(nullptr, {});
	} else {
		egLOG_WARN("game", "no text services at shutdown: no glyph rasterizer to take away");
	}
	fnt::unregister_font_support(data.require<res::resource_system>());
#endif
	data.destruct<run_outcome>();
}
