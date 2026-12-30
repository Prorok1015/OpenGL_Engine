#include "edt_editor_system.h"
#include "../settings/edt_project_settings_commands.h"
#include "edt_timeline_commands.h"
#include "edt_timeline_edit.h"
#include "edt_instance_material.h"
#include "edt_font_status.h"
#include "edt_text_commands.h"
#include "edt_agent_log_filter.h"
#include "edt_level_load_component.h"
#include "edt_level_disk_banner.h"
#include "edt_asset_component.h"
#include "edt_reimport_impact.h"
#include "edt_asset_open_component.h"
#include "edt_asset_ops.h"
#include "edt_asset_database.h"
#include "edt_asset_index.h"
#include "edt_asset_picker.h"
#include "edt_document_creator.h"
#include "edt_asset_problems.h"
#include "edt_asset_usages.h"
#include "edt_startup_component.h"
#include "edt_game_layer_component.h"
#include <memory>
#include <algorithm>
#include <map>
#include <chrono>
#if SNK_HAS_FREETYPE
#include <snk/font_rasterizer/fnt_font_support.h>
#include <snk/font_rasterizer/fnt_glyph_rasterizer.h>
#endif
#include <snk/render/text/rnd_text_services.h>
#include <snk/editor/edt_editor_context.h>
#include <snk/editor/edt_search_sources.h>
#include "edt_asset_search.h"
#include "edt_scene_search.h"
#include <snk/audio/aud_audio_system.h>
#include <snk/common/eng_frame_metrics.h>
#include <snk/common/engine_assert.h>
#include <snk/common/fs_paths.h>
#include <snk/common/text_escape.h>
#include "edt_selection_wiring.h"
#include "edt_modeller_component.h"
#include "edt_shader_check.h"
#include "edt_shader_editor_component.h"
#include "edt_prefab_document.h"
#include "edt_prefab_editor_component.h"
#include "edt_prefab_file_edit.h"
#include "edt_agent_camera_commands.h"
#include "edt_editor_camera.h"
#include <snk/common/mem_allocator.h>
#include <snk/editor/edt_document_manager.h>

#include "edt_editor_layer.h"
#include "edt_scene_hierarchy_panel.h"
#include "edt_inspector_panel.h"
#include "edt_override_edit.h"
#include "edt_viewport_panel.h"
#include "edt_game_view_panel.h"
#include "edt_console_panel.h"
#include "edt_panels_component.h"
#include "edt_shape_parameters_component.h"
#include "edt_particle_preview_component.h"
#include "edt_timeline_preview_component.h"
#include "edt_problems_component.h"
#include "edt_project_links.h"
#include "edt_problems_panel.h"
#include "edt_blackboard_panel.h"
#include "edt_input_actions_panel.h"
#include "edt_asset_browser_panel.h"
#include "edt_code_section.h"
#include <snk/platform/plt_shell_open.h>
#include "edt_data_document_host.h"
#include "edt_component_renderers.h"
#include "edt_builtin_asset_kinds.h"
#include "edt_font_import.h"
#include "edt_image_import.h"
#include "edt_import_component.h"
#include "edt_input_target.h"
#include "edt_edit_menu.h"
#include "edt_file_menu_component.h"
#include "edt_help_pages.h"
#include "edt_template_ids.h"
#include "edt_scene_commands.h"
#include "edt_shape_menu_model.h"
#include "edt_code_commands.h"
#include "edt_desc_file_commands.h"
#include "edt_mesh_shape_commands.h"
#include "edt_migration_commands.h"
#include "edt_migration_component.h"
#include "edt_module_problems.h"
#include "edt_project_upgrade.h"
#include "edt_migration_window_model.h"
#include "edt_migration_panel.h"
#include "edt_migration_startup.h"
#include "edt_game_build_component.h"
#include "edt_game_package_component.h"
#include "edt_game_package_ports.h"
#include <snk/game/gs_package_assets.h>
#include "edt_game_builder.h"
#include "edt_game_reloader.h"
#include "edt_build_jobs.h"
#include "edt_build_settings_model.h"
#include "edt_build_settings_panel.h"
#include "edt_git_panel.h"
#include "edt_world_systems_panel.h"
#include "edt_vcs_component.h"
#include "edt_live_mode_component.h"
#include "edt_live_consent.h"
#include "edt_project_trust_service.h"
#include "edt_agent_policy.h"
#include "edt_settings.h"
#include "edt_play_breaks_panel.h"
#include "edt_play_component.h"
#include "edt_play_session.h"
#include "edt_editor_mode.h"
#include <snk/core/core_project_modules.h>
#include "edt_main_menu.h"
#include "edt_agent_access.h"
#include "edt_agent_model_guard.h"
#include "edt_agent_server.h"
#include "edt_agent_server_settings.h"
#include "edt_agent_component.h"
#include "edt_agent_ui_component.h"
#include "../audio/edt_audio_component.h"
#include "../settings/edt_theme_settings_component.h"
#include "../search/edt_reveal_highlight.h"
#include <snk/gui/gui_theme.h>
#include "../search/edt_search_commands.h"
#include "../search/edt_search_popup.h"
#include "../settings/edt_editor_settings_panel.h"
#include "../autosave/edt_autosave_component.h"
#include "../localization/edt_strings_exchange_commands.h"
#include "../autosave/edt_autosave_settings.h"
#include "../autosave/edt_autosave_recovery.h"
#include "../modeller/edt_modeller_settings.h"
#include "../autosave/edt_autosave_restore_ports.h"
#include "edt_data_document.h"
#include "edt_mesh_documents.h"
#include <snk/gui/gui_theme_service.h>
#include "edt_editor_quit.h"
#include "edt_data_protocol.h"
#include "edt_engine_version_prompt.h"
#include "edt_recent_projects.h"
#include "edt_document_cast.h"
#include "edt_state_commands.h"
#include <snk/application/app_deterministic_time.h>
#include <snk/application/app_loop_service_interface.h>
#include <snk/command/cmd_registry.h>
#include <snk/desc/desc_base.hpp>
#include <snk/desc/desc_system.h>
#include <snk/game/gs_game_settings_registry.h>
#include <snk/game/gs_user_settings_file.h>
#include <snk/game/gs_input_replay.h>
#include <snk/game/gs_saves.h>
#include <snk/resource/res_save_service.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_start_level.h>
#include <snk/scene/scn_localization.h>
#include <snk/project/prj_create.h>
#include <snk/project/prj_json_text.h>
#include <snk/project/prj_project.h>
#include <snk/resource/res_desc_binary_hash_cache.h>
#include <snk/project_migration/pmg_apply.h>
#include <snk/project_migration/pmg_asset_steps.h>
#include <snk/project_migration/pmg_assets.h>
#include <snk/platform/plt_process.h>
#include <snk/platform/plt_stdio.h>
#include <snk/editor/edt_dialog_service.h>
#include <snk/editor/edt_problem_list.h>
#include <snk/render/rnd_capture_service.h>
#include <snk/render/rnd_pipeline_desc.h>
#include <snk/render/rnd_render_system.h>
#include <snk/render/rnd_shader_desc.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/gui/gui_system.h>
#include <snk/input/inp_input_router.h>
#include <snk/scene/level/scn_level_desc.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_world.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/window/wnd_window_system.h>
#include <snk/resource/resources/res_resource_text.h>
#include <snk/config/cfg_variables.h>
#include <imgui.h>
#include <snk/ecs/ecs_system.h>
#include <entt/entt.hpp>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// --headless (edt_editor_init.cpp).
CFG_VAR_EXT_BOOL(cfg_edt_headless);
// Set by --replay (cfg_api.cpp, #567).
CFG_VAR_DEF_STRING(cfg_replay_file, "editor/replay_file", "");
// --trust-project (#921), also read by main.cpp: known here before live mode at open is decided.
CFG_VAR_DEF_BOOL(cfg_edt_trust_project, "project/trust", false);

namespace {
	// The scope of the source "desc" for an outside change of the level file that does not load as a level (#1188).
	constexpr std::string_view k_level_disk_scope = "level file";

	// The configuration files the editor read its settings from (--config, else the one beside the executable, with its
	// whole extends chain, #1090), and the one beside the executable: an agent's checkout or pull must not change them,
	// import/decoder_sandbox is a person's (#1076). Links are guarded as links and as their targets.
	std::vector<std::filesystem::path> editor_config_files()
	{
		std::vector<std::filesystem::path> files = cfg::loaded_config_files();
		if (const std::filesystem::path program = platform::current_executable(); !program.empty()) {
			// The next start without --config reads this one and its chain.
			for (std::filesystem::path& file : cfg::config_files_of(program.parent_path() / ".." / "config" / "editor.cfg")) {
				files.push_back(std::move(file));
			}
		}
		return edt::config_files_to_guard(files);
	}


	// Play locks the document: what would add to the scene is refused where the person sees it, not only in the log.
	bool refused_during_play(const edt::play_session* play, edt::dialog_service& dialogs, std::string text)
	{
		if (!play || !play->active()) return false;
		egLOG_WARN("play", "{}", text);
		dialogs.message(edt::message_level::warning, std::move(text));
		return true;
	}

	// The run ends with 0 once the first loaded level settled (#669; CI: the headless run proves the level loaded).
	CFG_VAR_DEF_BOOL(cfg_exit_after_level_loaded, "editor/exit_after_level_loaded", false);
	// The Play report of a module reload (.cache/hot_reload/last_play_snapshot.json) holds every world's whole state too.
	CFG_VAR_DEF_BOOL(cfg_hot_reload_dump_snapshot, "hot_reload/dump_snapshot", false);
	// Read like the window service does: "null" is a run without a display (--headless sets it).
	CFG_VAR_DEF_STRING(cfg_window_system, "window/system", "glfw");
	CFG_VAR_DEF_STRING(cfg_build_configuration, "build/configuration", "debuggame");
	// A debug setting (EPIC-79 section 7): false skips SHA-256 of a geometry's binary file on a load from one root.
	CFG_VAR_DEF_BOOL(cfg_verify_desc_binary_hash, "resource/verify_desc_binary_hash", true);
	constexpr std::chrono::seconds k_desc_binary_cache_write_interval{ 5 };


}

edt::editor_system::editor_system(desc::desc_system& desc_system_, res::resource_system& res_sys, rnd::render_system& rnd_sys, gui::gui_system& gui_sys)
	: m_scene_editor(m_state, m_services)
	, m_world_ctrl(m_state, m_services)
	, m_level_ctrl(m_state, m_services, m_scene_editor, m_world_ctrl)
	, desc_system(desc_system_)
	, m_res(res_sys)
	, m_rnd(rnd_sys)
	, m_gui(gui_sys)
{
}

std::vector<edt::document_tab> edt::editor_system::document_tabs_now() const
{
	return m_file_menu->document_tabs_now();
}

edt::editor_system::~editor_system()
{
	// Stop is about to run below: a flagged level must not be reloaded while the editor goes.
	m_play_stopped.disconnect();
	m_level_ctrl.load_in_progress = nullptr;
	m_level_ctrl.person_is_editing = nullptr;
	m_level_ctrl.on_disk_problem = nullptr;
	if (m_desc_binary_cache) {
		m_res.set_desc_binary_hash_cache(nullptr);
		if (!m_desc_binary_cache_write.done()) m_desc_binary_cache_write.wait();
		m_desc_binary_cache->flush();
		m_desc_binary_cache.reset();
	}
	if (m_agent) m_agent->shutdown();
	if (m_import) m_import->shutdown();
	// The layer may outlive this system: no game layout drawn through it any more.
	if (editor_layer) {
		editor_layer->set_game_layout(nullptr, nullptr, nullptr, nullptr);
		editor_layer->set_loading_screen(nullptr, nullptr);
		editor_layer->set_modal_probe(nullptr);
		editor_layer->set_frame_hook(nullptr);
	}
	if (m_play_component) {
		// Callbacks during Stop see no session, as with the owning pointer before; the abandoned one stays reachable.
		m_play = nullptr;
		m_modes = nullptr;
		m_play_component->shutdown(m_context_alive.lock() != nullptr);
		m_play = m_play_component->play();
	}
	// The layer may outlive this system; its menu bar must not reach live mode any more.
	if (editor_layer) {
		editor_layer->set_menu_bar_status(nullptr);
		editor_layer->set_tabs_bar(nullptr);
		editor_layer->set_panel_help(nullptr);
	}
	// The context (and its document_manager) outlives this system, which owns the scene document: let go of it first.
	// Gone already (storage torn down without editor_term): its destructor stopped the jobs and let go of the document.
	if (const std::shared_ptr<edt::editor_context> context = m_context_alive.lock()) {
		// Jobs run the importer and exporter of this system: none may be left running when they are destroyed.
		context->jobs().cancel_all_and_wait();
		// A clean exit: no autosave is left to recover. Before the documents go, after the writes stopped.
		if (m_autosave) m_autosave->shutdown();
		if (m_asset_open) m_asset_open->shutdown_windows();
		if (m_audio) m_audio->shutdown();
		context->documents().shutdown();
	}
	// Its "prefab" listener of document_closed reaches the problems component, which is declared before it and goes after it.
	if (m_prefab) {
		m_prefab->detach_document();
		m_prefab.reset();
	}
	if (m_modeller) {
		m_modeller->detach_document();
		m_modeller.reset();
	}
	if (m_shader_editor) {
		m_shader_editor->detach_document();
		m_shader_editor.reset();
	}
	if (auto ctx_mgr = m_services.ctx_manager.lock()) {
		ctx_mgr->set_on_game_layer_change(nullptr);
		ctx_mgr->set_on_reload_result(nullptr);
		ctx_mgr->set_on_level_switched(nullptr);
	}
#if SNK_HAS_FREETYPE
	// Last: the jobs and Play that may load a font are over. The handles that keep the fonts loaded go before the adapter that made them;
	// with the context gone its problem list is gone too (the handles only).
	if (m_glyph_services) {
		m_glyph_services->set_glyph_rasterizer(nullptr, {});
		m_glyph_services = nullptr;
	}
	if (m_font_support) {
		if (m_problems) m_problems->forget_fonts(m_context_alive.lock() != nullptr);
		fnt::unregister_font_support(m_res);
		m_font_support = false;
	}
#endif
}

std::string edt::editor_system::show_search_offer(const search_offers::offer& offer)
{
	const std::optional<search_hit> hit = m_context->search().find(offer.source, offer.id);
	if (!hit) return "It is gone: ask the agent to search again.";
	if (result_title(hit->result) != offer.title || result_path(hit->result) != offer.path) return "The object changed since the agent found it.";
	const bool shown = go_to_result(*hit, go_to_ports{ .run_command = {}, .focus_window = [this](const std::string& title) { m_search_popup->focus_window(title); } });
	return shown ? std::string{} : std::string("The editor could not go there.");
}

void edt::editor_system::init(ds::app_data_storage& data)
{
	m_rnd.get_texture_manager().generate(res::tag(res::tag::memory, "__black"), {1,1}, rnd::driver::texture_header::TYPE::RGB8, {0, 0, 0});
	m_rnd.get_texture_manager().generate(res::tag(res::tag::memory, "__red"),   {1,1}, rnd::driver::texture_header::TYPE::RGB8, {255, 0, 0});

	m_res.warmup<res::text_resource>(res::tag("edt://templates/level.desc"));
	m_res.warmup<res::text_resource>(res::tag("edt://templates/level_linear.desc"));
	m_res.warmup<res::text_resource>(res::tag("edt://templates/world.desc"));

	editor_layer = std::make_shared<edt::editor_layer>();
	m_gui.push_layer(editor_layer);

	// Resolve services from data storage -> editor_services (the controllers were built on it already)
	m_services.ctx_manager = data.require_shared<scn::context_manager>();
	m_tasks = &data.require<ds::task_system>();
	// The editor puts its cameras back itself after a restore; a snapshot leaves them out. The base outlives an editor,
	// so a second editor on the same services finds them registered.
	edt::register_camera_components(m_services.ctx_manager.lock()->catalog());
	// The editor scene is authored, not played: only run_in_edit systems tick (transforms, camera, animation preview).
	m_services.ctx_manager.lock()->level_set().set_mode(ecs::run_mode::edit);
	m_services.base_descs     = &desc_system;
	m_services.base_resources = &m_res;
	m_services.base_sfactory  = &data.require<ecs::system_factory>();
	m_services.base_assembler = &data.require<scn::ecs_assembler>();
	ASSERT_MSG(!data.has_value<edt::editor_context>(), "editor_system::init called twice: editor_context is already registered");
	// Filled in below, once the agent policy exists; job.*, dialog.list and problems.list ask it on every call (#935).
	const cmd::log_read_filter* agent_filter = data.has_value<cmd::log_read_filter>() ? &data.require<cmd::log_read_filter>() : nullptr;
	m_context = &data.construct<edt::editor_context>(m_res, m_rnd, m_gui, m_services,
		data.require<ds::task_system>(), data.require<cmd::command_registry>(), m_state, agent_filter);
	m_context->adopt(register_state_commands(m_context->actions().commands(), state_command_sources{
		m_context->documents(), m_context->selection(), m_services, m_context->asset_kinds(),
		[&res = m_res] { return res.get_resource_layers(); } }));
	m_context_alive = data.require_shared<edt::editor_context>();
#if SNK_HAS_FREETYPE
	// *.font.desc as rnd::font_resource (#1652): the editor loads the fonts of the project to say which ones are broken (the source "fonts.files").
	fnt::register_font_support(m_res, desc_system);
	m_font_support = true;
	if (data.has_value<rnd::text_services>() && data.has_value<ds::task_system>()) {
		auto& text = data.require<rnd::text_services>();
		text.set_glyph_rasterizer(std::make_shared<fnt::freetype_glyph_rasterizer>(), text.worker_port(data.require<ds::task_system>()));
		m_glyph_services = &text;
	}
#endif
	editor_layer->set_context(*m_context);
	// What an image import or re-import wrote, told to the asset database as made or as changed.
	const auto report_import_changes = [this](const std::vector<res::tag>& tags, res::change_kind kind) {
		if (!m_asset_component) return;
		std::vector<res::file_change> changes;
		changes.reserve(tags.size());
		for (const res::tag& tag : tags) {
			res::file_change change;
			change.tag = tag;
			change.kind = kind;
			changes.push_back(std::move(change));
		}
		m_asset_component->database().report_self_change(changes);
	};
	m_import = std::make_unique<import_component>(import_component::ports{ .context = *m_context, .resources = m_res, .desc = desc_system,
		.tasks = data.require<ds::task_system>(), .layer = *editor_layer,
		.play = [this]() -> const play_session* { return m_play; },
		.exported = [this](const res::tag& tag) {
			if (m_state.editor_tag.is_valid()) m_asset_open->add_exported_to_scene(tag);
		},
		.write_blocker = [this] { return project_write_blocker(); },
		.assets_written = [report_import_changes](const std::vector<res::tag>& tags) {
			report_import_changes(tags, res::change_kind::created);
		},
		.assets_rewritten = [report_import_changes](const std::vector<res::tag>& tags) {
			report_import_changes(tags, res::change_kind::modified);
		},
		.open_with_unsaved_changes = [this](const res::tag& tag) {
			const res::tag& editor_copy = m_state.editor_tag;
			// A link of the file (EPIC-82) is busy too when its chain or what hangs below it is unsaved.
			return edt::is_open_with_unsaved_changes(m_context->documents(), tag,
				editor_copy.is_valid() && editor_copy.relative() == tag.relative());
		},
		.unsaved_edits_holder = [this](const res::tag& tag) {
			return edt::unsaved_edits_holder(m_context->documents(), tag);
		},
		.project_open = [&data] { return data.has_value<prj::project_context>(); },
		.sound_is_damaged = [this](const res::tag& file) { if (m_problems) m_problems->sound_is_damaged(file); },
		// A copy: the export's job asks it off the main thread.
		.guid_paths = [this]() -> paths_of_guid_fn {
			if (!m_asset_component) return {};
			const asset_database& database = m_asset_component->database();
			// The first walk has no records yet: "nobody holds it" would be a guess.
			if (database.scanning()) {
				return [](const res::asset_id&) { return guid_holders{ {}, std::string(k_guid_index_pending) }; };
			}
			auto holders = std::make_shared<std::multimap<res::asset_id, res::tag>>();
			for (const auto& [key, record] : database.records()) {
				if (record.id) holders->emplace(*record.id, record.path);
			}
			for (const asset_orphan& orphan : database.orphans()) {
				if (orphan.id) holders->emplace(*orphan.id, orphan.meta_path);
			}
			return [holders](const res::asset_id& guid) {
				guid_holders out;
				const auto [first, last] = holders->equal_range(guid);
				for (auto it = first; it != last; ++it) out.paths.push_back(it->second);
				return out;
			};
		},
		.reimport_impact = [this](const res::tag& prefab, const std::vector<std::byte>& planned,
			const std::vector<res::tag>& rewritten) -> std::string {
			scn::ecs_assembler* assembler = m_services.assembler();
			res::resource_system* writable = m_services.writable_resources();
			if (!m_asset_component || !assembler || !writable) {
				return "The project's other files were not checked for edits that lose their nodes.";
			}
			usage_index usages;
			const reimport_impact::referrers referrers = reimport_impact::collect_referrers(prefab, [&](const res::tag& asset) {
				return usages.find(m_asset_component->database(), m_services.descs(), { asset, std::nullopt });
			});
			reimport_impact::report found = reimport_impact::find_losses(*assembler, *writable,
				{ prefab, planned, referrers.files, rewritten });
			found.complete = found.complete && referrers.complete;
			return reimport_impact::describe(found);
		} });
	m_context->dialogs().set_registrar([this](std::string_view id, std::function<bool()> draw) {
		editor_layer->register_implicit(id, std::move(draw));
	});
	const bool headless = cfg_edt_headless || *cfg_window_system == "null";
	if (headless) {
		data.require<cmd::command_registry>().set_headless(true);
		// Nobody answers a dialog: it is dismissed at once instead of waiting forever (dialog.answer is not for agents).
		dialog_auto_answer nobody;
		nobody.cancel_all = true;
		nobody.warn_headless = true;
		m_context->dialogs().set_auto_answer(nobody);
	}
	// #921: main's trust_library of the project's modules finds it in the storage; build.* and live mode ask it.
	if (!data.has_value<project_trust_service>()) {
		const std::optional<std::string> trust_key = data.has_value<prj::project_context>()
			? canonical_project_settings_key(data.require<prj::project_context>().root) : std::nullopt;
		data.construct<project_trust_service>(m_res, trust_key, static_cast<bool>(cfg_edt_trust_project));
	}
	m_trust = data.require_shared<project_trust_service>();
	m_registrations.push_back(m_context->actions().add({ .id = "project.trust", .label = "Trust Project Modules...",
		.menu_path = "Project", .disabled_tooltip = "Open a project first",
		.execute = no_args([this] { m_live->ask_trust(nullptr); }),
		.expose_as_tool = false,
		.enabled = [this] {
			const auto trust = m_trust.lock();
			return trust && trust->has_project();
		},
		// Only the person grants trust: an agent never sees or answers this question.
		.category = cmd::agent_category::not_for_agents }));
	// The panels own input routing: whichever scene image is hovered feeds its context, nothing else does.
	m_input_router = &data.require<inp::input_router>();
	m_input_router->set_default_target(std::nullopt);

	// What the Problems panel shows (#1004): before the panels, the prefab editor and the loads that report into it.
	m_problems = std::make_unique<problems_component>(problems_component::ports{ .context = *m_context, .state = m_state,
		.services = m_services, .worlds = m_world_ctrl,
		.assets = [this] { return m_asset_component.get(); },
		.open_asset = [this](const res::tag& tag, bool quiet) { return m_asset_open->open(tag, quiet); },
		.play_active = [this] { return m_play && m_play->active(); },
		.open_file = [](const std::filesystem::path& file) { return platform::open_in_shell(file); },
		.open_shader_source = [this](const res::tag& tag, int line) { return m_shader_editor && m_shader_editor->open(tag, line); },
		.select_node = [this](const std::vector<std::uint64_t>& path, const std::vector<std::uint64_t>& target) {
			return m_panels && m_panels->hierarchy() && m_panels->hierarchy()->select_path(path, target);
		},
		.open_prefab_node = [this](const res::tag& tag, const std::vector<std::uint64_t>& path) {
			if (m_prefab) m_prefab->open_node(tag, path);
		},
		.open_field = [this](const res::tag& tag, std::string pointer) {
			return m_asset_open && m_asset_open->open(tag, false) && m_asset_open->data_documents().reveal(tag, std::move(pointer));
		},
		.reveal_field = [this](std::uint64_t node_id, std::string component, std::string pointer) {
			if (m_panels && m_panels->inspector()) m_panels->inspector()->reveal_field(node_id, std::move(component), std::move(pointer));
		},
		.rebuild_modules = [this] { if (m_rebuild) m_rebuild->start(); },
		.code_dir = [&data]() -> std::optional<std::filesystem::path> {
			if (!data.has_value<prj::project_context>()) return std::nullopt;
			return data.require<prj::project_context>().code_dir();
		} });

	// A link in code/ that leaves the project: the project opens, the person is told (#1300).
	if (data.has_value<prj::project_context>()) {
		m_context->problems().set(k_project_problem_source, code_link_problems(data.require<prj::project_context>()));
	}

	m_audio = std::make_unique<audio_component>(audio_component::ports{ .context = *m_context, .resources = m_res,
		.audio = [held = std::weak_ptr<aud::audio_system>(data.require_shared<aud::audio_system>())] { return held.lock().get(); },
		.play_active = [this] { return m_play && m_play->active(); },
		.log_filter = agent_filter });

	const auto asset_catalog = [this]() -> const picker::catalog* { return m_asset_component ? &m_asset_component->catalog() : nullptr; };
	// Create panels
	m_panels = std::make_unique<panels_component>(panels_component::ports{ .context = *m_context, .services = m_services, .state = m_state,
		.scene = m_scene_editor, .level_ctrl = m_level_ctrl, .worlds = m_world_ctrl, .resources = m_res, .rnd = m_rnd, .gui = m_gui, .input_router = m_input_router,
		.problems = *m_problems,
		.capture = data.has_value<rnd::capture_service>() ? &data.require<rnd::capture_service>() : nullptr,
		// Load order, absolute paths and timings in the log text differ between runs and would show in screenshots.
		.capture_log = !(data.has_value<app::deterministic_time>() && data.require<app::deterministic_time>().enabled()),
		.asset_catalog = asset_catalog,
		.project_root = [&data]() -> std::optional<std::filesystem::path> {
			if (!data.has_value<prj::project_context>()) return std::nullopt;
			return data.require<prj::project_context>().root;
		},
		.project_cache_dir = [&data]() -> std::optional<std::filesystem::path> {
			if (!data.has_value<prj::project_context>()) return std::nullopt;
			return data.require<prj::project_context>().cache_dir();
		},
		.project_trusted = [this] {
			const auto trust = m_trust.lock();
			return trust && trust->trusted();
		},
		.input_actions = [&data]() -> gs::input_actions* {
			return data.has_value<gs::input_actions>() ? &data.require<gs::input_actions>() : nullptr;
		},
		.game_settings = [&data]() -> const gs::game_settings_registry* {
			return data.has_value<gs::game_settings_registry>() ? &data.require<gs::game_settings_registry>() : nullptr;
		},
		.game_settings_file = [&data] {
			return data.has_value<gs::user_settings>() && !data.require<gs::user_settings>().file().empty();
		},
		.default_configuration = *cfg_build_configuration,
		.manual_build_running = [this] { return m_build && m_build->builder().is_manual_build_running(); },
		.stop_live_build = [this] { stop_live_build(); },
		.project_settings = project_settings_ports(data),
		.play_active = [this] { return m_play && m_play->active(); },
		.agent = &m_agent_camera,
		.memory = data.has_value<ds::frame_metrics>() ? &data.require<ds::frame_metrics>().memory() : nullptr });
	for (auto& renderer : register_desc_component_renderers(m_context->inspectors())) m_registrations.push_back(std::move(renderer));

	// Wire all controller + panel callbacks
	wire_controller_callbacks();
	// During Play the selected entity is the one of the play twin, which the views show.
	m_context->selection().set_registry_provider([this](const std::string& world) -> entt::registry* {
		scn::context_set* set = view_set(m_services);
		scn::world_context* found = set ? set->find(world) : nullptr;
		return found ? &found->state() : nullptr;
	});
	m_selection_connections = wire_selection(
		m_context->events(), m_context->selection(), m_state, m_scene_editor, m_world_ctrl,
		*m_panels->hierarchy(), *m_panels->inspector(),
		[this](ecs::entity ent) { m_panels->viewport()->set_selected_entity(ent); });
	m_panels->viewport()->set_selected_resolver([this] { return m_context->selection().entity(); });
	register_agent_camera_commands(m_context->actions().commands(), agent_camera_ports{ .camera = m_agent_camera, .documents = m_context->documents(),
		.commands = m_context->actions().commands(),
		.registry_of = [this](const std::string& world) -> entt::registry* {
			scn::context_set* set = view_set(m_services);
			scn::world_context* found = set ? set->find(world) : nullptr;
			return found ? &found->state() : nullptr;
		},
		.select = [this](const std::string& world, const std::vector<std::uint64_t>& path, const std::vector<std::uint64_t>& target) {
			const std::string* active = m_state.active_world_name();
			return active != nullptr && *active == world && m_panels->hierarchy()->select_path(path, target);
		},
		.log_filter = agent_filter,
		.select_lock = [this] {
			if (m_play && m_play->active()) return std::string{ "Play is running: stop it to change the selection" };
			if (m_context->dialogs().pending() > 0) return std::string{ "a question of the editor waits for the person" };
			return std::string{};
		},
		.now = [] { return agent_camera::now_seconds(); } }, m_registrations);
	m_registrations.push_back(edt::add_schema_field_search_source(m_context->search(), [this] { return m_services.descs(); }));
	m_registrations.push_back(edt::add_scene_search_source(m_context->search(), scene_search_ports{
		.generation = [this] { return m_state.generation(); },
		.visit = [this](const std::function<void(const scene_search_node&)>& visit) { visit_scene_nodes(m_state, visit); },
		.unavailable = [this] { return m_play && m_play->active() ? std::string{ "scene search is off during Play" } : std::string{}; },
		.reveal = [this](const scene_search_node& node) {
			const std::string* world = m_state.active_world_name();
			return world && *world == node.world && m_panels->hierarchy()->select_path(node.path, {});
		} }));

	// Prefab editor (EPIC-25, #1004): after wire_selection, whose Inspector hand-over its selection listener follows.
	m_prefab = std::make_unique<prefab_editor_component>(prefab_editor_component::ports{
		*m_context, m_services, m_state, m_rnd, m_gui, m_input_router, *m_panels->inspector(), m_problems->desc(),
		[this] { return m_asset_open->desc_layout(); },
		[this](std::string_view id, std::function<bool()> poll) { editor_layer->register_implicit(id, std::move(poll)); },
		[this] { return person_is_editing(); } });

	// The mesh modeller (EPIC-77, #1011).
	m_modeller = std::make_unique<modeller_component>(modeller_component::ports{
		.context = *m_context, .services = m_services, .rnd = m_rnd, .gui = m_gui, .input_router = m_input_router,
		.desc_layout = [this] { return m_asset_open->desc_layout(); },
		.edits_locked = [this] { return m_play && m_play->active(); } });

	// The GLSL editor (#1202).
	m_shader_editor = std::make_unique<shader_editor_component>(shader_editor_component::ports{
		.context = *m_context,
		.desc_layout = [this] { return m_asset_open->desc_layout(); },
		.edits_locked = [this] { return m_play && m_play->active(); },
		.open_is_quiet = [this] { return m_asset_open && m_asset_open->open_is_quiet(); },
		.check_source = [this](const res::tag& source) { return check_shader_source_now(source); } });

	m_audio->preview().set_ui_probe(m_panels->probe());
	m_panels->inspector()->set_sound_preview(&m_audio->preview());
	m_panels->inspector()->set_field_menu([this](std::string_view component, std::string_view pointer) {
		if (m_asset_open) m_asset_open->data_documents().draw_animate_menu(component, pointer);
	});
	m_panels->inspector()->set_font_status_source([&data](std::string_view font_tag) { return font_status_of(data, font_tag); });
	m_panels->inspector()->set_instance_hooks(instance_overrides_hooks{
		.open_prefab = [this](const res::tag& tag) { m_prefab->open(tag); },
		.apply_to_prefab = [this](const res::tag& tag, const std::vector<scn::override_record>& records) {
			std::string error = apply_override_records(m_services, m_asset_open->desc_layout(), tag, records, m_prefab->dirty_for(tag));
			if (error.empty()) m_state.reset_history();
			return error;
		},
		.instances_in_level = [this](const res::tag& tag) { return override_edit::count_instances(m_state.world_descs, tag); },
		.can_apply = [this] { return !m_prefab->owns_inspector(); },
		.open_material = [this](std::uint64_t owner, const std::vector<std::uint64_t>& target, const std::string& key) {
			std::string why;
			if (m_prefab->owns_inspector()) {
				if (std::optional<prefab_material_request> request = prefab_material_request_of(m_prefab->inspector_shown(), target, key, why)) {
					m_asset_open->open_prefab_instance_material(request->prefab, std::move(request->site), false, why);
				}
				return why;
			}
			instance_material_site site;
			site.instance = instance_path_of(m_state, owner);
			if (site.instance.empty()) return std::string{ "the instance node is not in the active world" };
			site.target = target;
			site.component = key;
			m_asset_open->open_instance_material(std::move(site), false, why);
			return why;
		} });

	asset_open_component::ports open_ports{ .context = *m_context, .services = m_services, .layer = *editor_layer, .resources = m_res,
		.state = m_state, .scene = m_scene_editor, .level_ctrl = m_level_ctrl, .desc_problems = m_problems->desc(),
		.browser = *m_panels->asset_browser(),
		.open_prefab = [this](const res::tag& tag) { m_prefab->open(tag); },
		.show_prefab = [this] { m_prefab->show(); },
		.play_active = [this] { return m_play && m_play->active(); },
		.refused_during_play = [this](std::string text) { return refused_during_play(m_play, m_context->dialogs(), std::move(text)); },
		.write_blocker = [this] { return project_write_blocker(); },
		.asset_index_wait = [this] { return asset_index_wait(m_asset_component ? m_asset_component->index() : nullptr); },
		.asset_catalog = asset_catalog,
		.agent_filter = agent_filter,
		.open_prefab_quietly = [this](const res::tag& tag) { return m_prefab->open_quietly(tag); },
		.open_mesh_quietly = [this](const res::tag& tag) { return m_modeller->open_quietly(tag); },
		.open_shader_source_quietly = [this](const res::tag& tag) { return m_shader_editor->open_quietly(tag); },
		.asset_users = [this](const res::tag& asset) -> std::optional<std::size_t> {
			if (!m_asset_component) return std::nullopt;
			const usage_answer answer = m_asset_component->usages_of(asset);
			return answer.ready ? std::optional<std::size_t>(answer.count) : std::nullopt;
		},
		.open_sound_file = [this](const res::tag& file) { m_audio->open_file(file); },
		.open_level = [this](const res::tag& level) { if (m_file_menu) m_file_menu->open_level(level); } };
	m_asset_open = std::make_unique<asset_open_component>(std::move(open_ports));
	m_asset_open->install(m_registrations);
	m_asset_open->data_documents().set_text_services([&data]() -> const rnd::text_services* {
		return data.has_value<rnd::text_services>() ? &data.require<rnd::text_services>() : nullptr;
	});
	m_asset_open->data_documents().set_sound_preview(&m_audio->preview());
	m_asset_open->data_documents().set_shown_prefab([this] {
		const prefab_document* shown = m_prefab ? m_prefab->shown_prefab() : nullptr;
		return shown ? shown->id() : document_id{};
	});
	m_asset_open->data_documents().set_shown_mesh([this] { return m_modeller ? m_modeller->shown_id() : document_id{}; });
	m_asset_open->data_documents().set_input_router(m_input_router);
	m_asset_open->data_documents().set_usages([this](const res::tag& asset) -> std::optional<usage_answer> {
		if (!m_asset_component) return std::nullopt;
		return m_asset_component->usages_of(asset);
	});
	m_asset_open->texture_viewers().set_input_router(m_input_router);
	m_asset_open->data_documents().set_shown_shader_source([this] { return m_shader_editor ? m_shader_editor->shown_id() : document_id{}; });
	m_asset_open->data_documents().set_shown_strings([this] { return m_strings ? m_strings->shown_id() : document_id{}; });
	m_shape_parameters = std::make_unique<shape_parameters_component>(shape_parameters_component::ports{
		*m_context, m_services, m_state, m_res, *m_panels->inspector(), [this] { return m_asset_open->desc_layout(); },
		[this] { return m_prefab->shown_prefab(); } });
	m_timeline_preview = std::make_unique<timeline_preview_component>(timeline_preview_component::ports{
		*m_context, m_services, m_state, *m_panels->inspector(), [this] { return m_prefab && m_prefab->owns_inspector(); } });
	m_particle_preview = std::make_unique<particle_preview_component>(particle_preview_component::ports{
		m_context->selection(), m_services, m_state, *m_panels->inspector(), [this] { return m_prefab && m_prefab->owns_inspector(); } });
	m_panels->hierarchy()->set_on_add_effect([this](const res::tag& tag, const std::string& name) { m_asset_open->add_to_scene(tag, name); });

	// The asset browser's "Import Image..." (#1193): the native file picker, then a window over the importer.
	if (image_importer* images = m_import->image_import()) {
		const auto pick = [this](std::function<void(const std::filesystem::path&)> picked) {
			pick_file_options options;
			options.title = "Import Image";
			options.start_path = std::filesystem::current_path();
			options.extensions = { ".png", ".jpg", ".jpeg" };
			m_context->dialogs().pick_file(std::move(options), std::move(picked));
		};
		m_panels->asset_browser()->set_image_importer(images, pick);
	}
	// "Import Font..." (#1652): the same, over the font importer (nothing without FreeType).
	if (font_importer* fonts = m_import->font_import()) {
		const auto pick = [this](std::function<void(const std::filesystem::path&)> picked) {
			pick_file_options options;
			options.title = "Import Font";
			options.start_path = std::filesystem::current_path();
			options.extensions = { ".ttf", ".otf" };
			m_context->dialogs().pick_file(std::move(options), std::move(picked));
		};
		m_panels->asset_browser()->set_font_importer(fonts, pick);
	}
	m_panels->asset_browser()->set_sound_importer(m_import->sound_import(), [this](std::function<void(const std::filesystem::path&)> picked) {
		pick_file_options options;
		options.title = "Import Sound";
		options.start_path = std::filesystem::current_path();
		options.extensions = { ".wav", ".ogg" };
		m_context->dialogs().pick_file(std::move(options), std::move(picked));
	});

	// Registration order is the render order and the View menu order (panels_component::install).
	m_panels->install(m_registrations, [this] {
		m_prefab->install(m_registrations);
		m_modeller->install(m_registrations);
		m_shader_editor->install(m_registrations);
	});

	auto& wnd_sys = data.require<wnd::window_system>();
	m_exit_action = [&wnd_sys] {
		if (auto win = wnd_sys.get_active_window())
			win->shutdown();
	};
	if (cfg_exit_after_level_loaded) {
		m_stop_after_level_loaded = [&data] { data.require<app::app_loop_service_interface>().request_stop(); };
	}

	m_state.set_file_exists([this](const res::tag& tag) { return m_res.exists(tag); });
	m_state.set_save_handlers(
		[this] { return m_level_ctrl.quick_save_level(); },
		[this](const res::tag& target) { return m_level_ctrl.save_level_as(std::string(target.relative())); });

	level_load_component::ports level_ports{ .context = *m_context, .layer = *editor_layer, .level_ctrl = m_level_ctrl, .services = m_services,
		.resources = m_res, .state = m_state, .desc_problems = m_problems->desc(), .tasks = m_tasks,
		.stop_play = [this] { if (m_play && m_play->active()) m_play->stop(); },
		.refresh_world_problems = [this] { m_problems->refresh_world(); },
		.stop_after_level_loaded = m_stop_after_level_loaded };
	m_level_load = std::make_unique<level_load_component>(std::move(level_ports));
	// #1188: the banner over the viewport and the question of a Save while the level file changed on disk.
	m_level_disk = std::make_unique<level_disk_banner>(m_state, m_level_ctrl, m_context->dialogs());
	m_panels->viewport()->set_disk_banner(m_level_disk.get());
	m_game_layer = std::make_unique<game_layer_component>(game_layer_component::ports{ .services = m_services, .level_ctrl = m_level_ctrl,
		.level_load = *m_level_load, .prefab = *m_prefab, .asset_open = *m_asset_open,
		.stop_play = [this] { if (m_play && m_play->active()) m_play->stop(play_reason::user); },
		.meshes_before = [this] {
			m_modeller->park_for_layer_change();
			m_asset_open->release_previews();
		},
		.meshes_after = [this] {
			m_modeller->restore_after_layer_change();
			m_asset_open->rebuild_previews();
		} });

	m_file_menu = std::make_unique<file_menu_component>(file_menu_component::ports{ .context = *m_context, .resources = m_res, .state = m_state,
		.level_ctrl = m_level_ctrl, .level_load = *m_level_load, .prefab = *m_prefab, .asset_open = *m_asset_open, .problems = *m_problems,
		.import = *m_import,
		.project_manifest = data.has_value<prj::project_context>()
			? std::optional<std::filesystem::path>{ data.require<prj::project_context>().manifest_file } : std::nullopt,
		.projects_path = data.has_value<prj::project_context>() ? data.require<prj::project_context>().root.parent_path()
			: std::filesystem::current_path(),
		.exit = m_exit_action,
		.stop_play = [this] { if (m_play && m_play->active()) m_play->stop(); },
		.migration_blocker = [this] { return migration_blocker(); },
		.migration_stopped_reason = [this]() -> std::optional<std::string> { return m_migration ? m_migration->stopped_reason() : std::nullopt; },
		.startup_pending = [this] { return m_modes && m_modes->startup_pending(); },
		.assets = [this] { return m_asset_component.get(); },
		.meshes_dirty = [this] { return m_modeller->dirty(); },
		.save_meshes = [this] { return m_modeller->save_dirty(); },
		.discard_meshes = [this] { m_modeller->drop_dirty(); },
		.show_mesh = [this](document_id id) { m_modeller->show(id); },
		.request_close_mesh = [this](document_id id) { m_modeller->request_close(id); },
		.shaders_dirty = [this] { return m_shader_editor->dirty(); },
		.save_shaders = [this] { return m_shader_editor->save_dirty(); },
		.discard_shaders = [this] { m_shader_editor->drop_dirty(); },
		.show_shader_source = [this](document_id id) { m_shader_editor->show(id); },
		.save_focused_shader = [this] { return m_shader_editor->save_active(); },
		.request_close_shader_source = [this](document_id id) { m_shader_editor->request_close(id); },
		.strings_dirty = [this] { return m_strings && m_strings->dirty(); },
		.save_strings = [this] { return !m_strings || m_strings->save_dirty(); },
		.discard_strings = [this] { if (m_strings) m_strings->drop_dirty(); },
		.show_strings = [this] { if (m_strings) m_strings->show(); },
		.save_focused_strings = [this] { return m_strings && m_strings->save_active(); },
		.request_close_strings = [this] { if (m_strings) m_strings->request_close(); },
		.level_disk = m_level_disk.get() });
	m_file_menu->install(m_registrations);
	m_panels->asset_browser()->set_model_reimport([this](const res::tag& prefab) {
		m_file_menu->reimport_model(prefab);
	});
	const auto check_prefab = [this](std::string_view folder, std::string_view name) { return m_prefab->check_new_file(folder, name); };
	m_panels->asset_browser()->set_prefab_creator(check_prefab, [this](const std::string& folder, const std::string& name) {
		const cmd::result made = m_context->actions().invoke("prefab.create", boost::json::object{ { "folder", folder }, { "name", name } });
		return made.ok ? std::string{} : made.error;
	});
	m_panels->hierarchy()->set_prefab_creator(check_prefab,
		[this](const std::vector<std::uint64_t>& path, const std::string& folder, const std::string& name) {
			const std::string* world = m_state.active_world_name();
			if (!world) return std::string{ "the level has no world" };
			const cmd::result made = m_context->actions().invoke("prefab.create_from_node",
				boost::json::object{ { "ref", mesh::node_ref(*world, path) }, { "folder", folder }, { "name", name } });
			if (!made.ok) return made.error;
			egLOG_INFO("editor", "{}", std::string_view(made.value.at("message").as_string()));
			return std::string{};
		});
	m_level_load->install(m_registrations);
	m_file_menu->install_edit_actions(m_registrations);
	// A5 (#291): the agent's edits of the scene. Offered over MCP by the agent policy (scene_edit: allowed by default).
	// #968: until the asset index is complete, an agent's guid is answered `busy` rather than judged against it.
	for (auto& command : register_scene_commands(m_context->actions().commands(),
			{ m_context->documents(), m_context->selection(), m_services, [this] { return person_is_editing(); },
				[this] { return asset_index_wait(m_asset_component ? m_asset_component->index() : nullptr); },
				[this](std::string_view folder, std::string_view name, const scn::prefab_desc& content, const cmd::call& call) {
					return m_prefab->create_file(folder, name, content, call.from.kind != cmd::origin_kind::ui);
				},
				data.has_value<prj::project_context>() ? data.require<prj::project_context>().prefab_limits.nesting_depth
					: scn::spawn_limits{}.nesting_depth })) {
		m_registrations.push_back(std::move(command));
	}
	// A7 (#451): the agent's edits of code/ through code://; without a code folder they answer no_project.
	const code_commands_deps code_deps{ m_res, &m_context->events(), nullptr };
	for (auto& command : register_code_commands(m_context->actions().commands(), code_deps)) {
		m_registrations.push_back(std::move(command));
	}
	// #550: the agent's reads and writes of the desc files of res/, checked against the schemas first.
	{
		edt::desc_file_deps desc_files{ m_res, desc_system };
		desc_file_layout layout = m_asset_open->desc_layout();
		desc_files.layer_descs = [this] { return m_services.descs(); };
		desc_files.top_layer = std::move(layout.top_layer);
		desc_files.layers = std::move(layout.layers);
		desc_files.open_level_files = std::move(layout.open_level_files);
		desc_files.write_blocker = std::move(layout.write_blocker);
		desc_files.asset_index_wait = std::move(layout.asset_index_wait);
		desc_files.events = &m_context->events();
		desc_files.document_names = m_asset_open->document_names();
		for (auto& command : register_desc_file_commands(m_context->actions().commands(), std::move(desc_files))) {
			m_registrations.push_back(std::move(command));
		}
	}
	for (auto& item : register_strings_exchange(m_context->actions(), { .resources = m_res, .descs = desc_system,
			.dialogs = m_context->dialogs(), .events = m_context->events(),
			.layout = [this] { return m_asset_open->desc_layout(); },
			.project_root = [&data] {
				return data.has_value<prj::project_context>() ? data.require<prj::project_context>().root : std::filesystem::path{};
			},
			.has_unsaved = [this](const res::tag& file) {
				bool unsaved = false;
				m_context->documents().for_each([&](document& open) { unsaved = unsaved || (open.is_dirty() && open.source() == file); });
				return unsaved || (m_strings && m_strings->has_unsaved(file));
			} })) {
		m_registrations.push_back(std::move(item));
	}
	for (auto& item : register_project_settings_commands(m_context->actions(), project_settings_ports(data))) {
		m_registrations.push_back(std::move(item));
	}
	// #1993: timeline.* over the open .anim.desc documents.
	{
		timeline_command_ports timeline_ports{ .services = m_services, .layout = m_asset_open->desc_layout() };
		timeline_ports.open = [this](const res::tag& source, std::string& why) -> data_document* {
			document_manager& documents = m_context->documents();
			document* open = documents.find_by_source(source);
			if (!open) {
				const open_outcome outcome = m_asset_open->open_for_agent(source);
				why = outcome.why;
				open = documents.find_by_source(source);
			}
			auto* data = dynamic_cast<data_document*>(open);
			if (!data && why.empty()) why = "the file is not open as a data document";
			return data;
		};
		timeline_ports.gesture_active = [this] { return person_is_editing(); };
		timeline_ports.person_is_typing = [this](const data_document& clip) { return m_asset_open->data_documents().person_is_typing_in(clip.id()); };
		timeline_ports.locked = [this] { return m_play && m_play->active(); };
		timeline_ports.session_edit = [this](data_document& clip, const cmd::origin& from, const std::function<bool()>& edit) {
			return m_agent ? m_agent->edit_document(clip, from, edit, &timeline_edit::problems_of) : edit();
		};
		timeline_ports.log_filter = data.has_value<cmd::log_read_filter>() ? &data.require<cmd::log_read_filter>() : nullptr;
		timeline_ports.events = &m_context->events();
		for (auto& command : register_timeline_commands(m_context->actions().commands(), std::move(timeline_ports))) {
			m_registrations.push_back(std::move(command));
		}
	}
	m_strings = std::make_unique<strings_component>(strings_component::ports{ .context = *m_context, .descs = desc_system, .resources = m_res,
		.layout = [this] { return m_asset_open->desc_layout(); },
		.edited_elsewhere = [this](const res::tag& file) {
			bool unsaved = false;
			m_context->documents().for_each([&](document& open) { unsaved = unsaved || (open.is_dirty() && open.source() == file); });
			return unsaved;
		},
		.show_manifest = [this](const res::tag& manifest) {
			m_asset_open->data_documents().open(manifest, false, data_window_kind::generic);
		},
		.project_root = [&data] {
			return data.has_value<prj::project_context>() ? data.require<prj::project_context>().root : std::filesystem::path{};
		},
		.creator = [this]() -> const document_creator* { return m_asset_open->document_names().get(); } });
	m_strings->install(m_registrations);
	// #746: parametric shapes (shape.create, shape.rebuild) as .poly.desc + .geom.desc files of res/.
	mesh::shape_command_deps shape_deps{ m_res, desc_system, m_asset_open->desc_layout(), m_context->actions().commands(), &m_context->events() };
	shape_deps.scene_blocker = [this]() -> std::string { return m_state.edits_locked() ? "the scene is playing: stop play first" : std::string{}; };
	for (auto& command : mesh::register_shape_commands(m_context->actions().commands(), std::move(shape_deps))) {
		m_registrations.push_back(std::move(command));
	}
	// EPIC-58 (#759, #761): the migration commands, the Project Migration window and the offer to roll an unfinished migration
	// back. Refused while Play, a load, a build or a module reload, an import, the export dialog or a git write runs, or (not the
	// rollback) before the asset index is ready (busy), and with an uncommitted edit or any dirty document (needs_input).
	const auto unsaved_reason = [this]() -> std::optional<std::string> {
		if (person_is_editing()) return std::string{ "a person is editing a value (an inspector field or a gizmo drag): commit it first" };
		if (m_state.is_dirty()) return std::string{ "the level has unsaved changes: save or discard them first" };
		std::optional<std::string> dirty;
		m_context->documents().for_each([&dirty](document& open) {
			if (!dirty && open.is_dirty()) dirty = std::format("'{}' has unsaved changes: save or discard them first", open.title());
		});
		return dirty;
	};
	m_migration = std::make_unique<migration_component>(migration_component::ports{
		.context = *m_context, .services = m_services, .resources = m_res, .layer = *editor_layer, .level_ctrl = m_level_ctrl,
		.state = m_state, .prefab = *m_prefab, .asset_open = *m_asset_open, .level_load = *m_level_load,
		.project = data.has_value<prj::project_context>() ? &data.require<prj::project_context>() : nullptr,
		.project_held = data.has_value<prj::held_project>(),
		.headless = headless,
		.log_filter = data.has_value<cmd::log_read_filter>() ? &data.require<cmd::log_read_filter>() : nullptr,
		.busy_reason = [this]() -> std::optional<std::string> {
			if (m_play && m_play->active()) return std::string{ "Play is running: stop it first" };
			if (m_modes && m_modes->startup_pending()) return std::string{ "the start level is loading" };
			if (auto loading = load_in_progress()) return loading;
			if (m_build && m_build->builder().is_building()) return std::string{ "a game build is running" };
			if (m_package && m_package->running()) return std::string{ "a game is being packaged" };
			if (editor_layer->has_implicit_prefix(game_reloader::k_reload_frame_id) || editor_layer->has_implicit_prefix(live_mode::k_reload_frame_id)) {
				return std::string{ "a reload of the game module is waiting" };
			}
			if (m_import->agent_import_running()) return std::string{ "a model import asked for by an agent is running" };
			if (m_import->dialog_open()) return std::string{ "the asset export dialog is open" };
			if (m_vcs && m_vcs->writes_running()) return std::string{ "a git operation (pull, checkout, commit...) is running" };
			if (m_import->person_import_running()) return std::string{ "a model import is running" };
			return std::nullopt;
		},
		.index_wait = [this] { return asset_index_wait(m_asset_component ? m_asset_component->index() : nullptr); },
		.unsaved_reason = unsaved_reason,
		.unloaded_modules = [this, &data] { return unloaded_runtime_modules(data); },
		.game_layer_generation = [this] { return m_game_layer ? m_game_layer->generation() : std::uint64_t{ 0 }; },
		.approved_internally = [this](std::string_view ticket) {
			return m_agent != nullptr && m_agent->access() != nullptr && m_agent->access()->confirmations().approved_internally(ticket);
		},
		.rebuild_assets = [this] {
			if (m_asset_component) m_asset_component->rebuild();
		},
		.startup_pending = [this] { return m_modes && m_modes->startup_pending(); } });
	m_migration->install(m_registrations, [this](const std::shared_ptr<panel_base>& panel) { m_panels->add(m_registrations, panel, dock_slot::floating, false); });
	m_file_menu->attach_window_close(wnd_sys);

	game_build_component::ports build_ports{ .context = *m_context, .layer = *editor_layer, .settings_panel = *m_panels->build_settings(),
		.swap_gate = m_game_layer->swap_gate(), .trust = m_trust,
		.project = data.has_value<prj::project_context>() ? &data.require<prj::project_context>() : nullptr,
		.default_configuration = *cfg_build_configuration,
		.module_host = [&data]() -> core::project_module_host* {
			return data.has_value<core::project_module_host>() ? &data.require<core::project_module_host>() : nullptr;
		},
		.ask_trust = [this](std::function<void()> then) { m_live->ask_trust(std::move(then)); },
		.migration_blocker = [this] { return package_or_migration_blocker(); },
		.load_in_progress = [this] { return m_package && m_package->blocker() ? m_package->blocker() : load_in_progress(); },
		.level_switch_pending = [this] {
			const auto contexts = m_services.ctx_manager.lock();
			return contexts && contexts->level_switch_pending();
		},
		.prefab_has_unapplied_edits = [this] { return m_prefab->dirty() || m_modeller->dirty(); },
		.live_mode_enabled = [this] { return m_live && m_live->enabled(); },
		.play = [this] { return m_play; },
		.modules_refused = [this](const std::vector<std::string>& modules) { if (m_module_problems) m_module_problems->refused(modules); } };
	m_build = std::make_unique<game_build_component>(std::move(build_ports));
	m_module_host = [&data]() -> core::project_module_host* {
		return data.has_value<core::project_module_host>() ? &data.require<core::project_module_host>() : nullptr;
	};
	create_game_package(data, *editor_layer, unsaved_reason);

	m_live = std::make_unique<live_mode_component>(live_mode_component::ports{
		.context = *m_context, .resources = m_res, .layer = *editor_layer, .trust = m_trust, .builder = m_build->builder(),
		.reloader = m_build->reloader(), .build_settings = *m_panels->build_settings(), .problems = *m_panels->problems(),
		.project = data.has_value<prj::project_context>() ? &data.require<prj::project_context>() : nullptr,
		.module_host = [&data]() -> core::project_module_host* {
			return data.has_value<core::project_module_host>() ? &data.require<core::project_module_host>() : nullptr;
		},
		.migration_blocker = [this] { return migration_blocker(); },
		.load_in_progress = [this] { return load_in_progress(); },
		.play_active = [this] { return m_play && m_play->active(); },
		.tools_changed = [this] { if (m_agent) m_agent->notify_tools_changed(); },
		.modules_refused = [this](const std::vector<std::string>& modules) { if (m_module_problems) m_module_problems->refused(modules); } });
	m_live->install();
	create_play_session(data);
	// A flagged level that is clean once Play stopped takes its file then (#1188).
	m_play_stopped = m_context->events().play_state_changed.subscribe([this](play_state state, play_reason reason) {
		if (state != play_state::stopped) return;
		m_level_ctrl.on_play_stopped(reason == play_reason::stopped_for_reload);
		if (m_preview_language) m_preview_language->on_play_stopped();
	});

	m_build->install(m_registrations);

	vcs_component::ports vcs_ports{ *m_context, *m_panels->git() };
	vcs_ports.project_root = [&data]() -> std::optional<std::filesystem::path> {
		if (!data.has_value<prj::project_context>()) return std::nullopt;
		return data.require<prj::project_context>().root;
	};
	vcs_ports.live_mode_on = [this] { return m_live && m_live->enabled(); };
	m_vcs = std::make_unique<vcs_component>(std::move(vcs_ports));
	if (data.has_value<prj::project_context>()) {
		const prj::project_context& project = data.require<prj::project_context>();
		asset_component::ports asset_ports{ *m_context, m_res, *m_panels->asset_browser(), project };
		asset_ports.vcs_busy = [this] { return m_vcs && m_vcs->writes_running(); };
		asset_ports.git_dir = [this]() -> std::optional<std::filesystem::path> {
			return m_vcs ? m_vcs->git_dir() : std::nullopt;
		};
		asset_ports.descs = [this]() -> const desc::desc_system* { return m_services.descs(); };
		asset_ports.game_layer_generation = [this] { return m_game_layer ? m_game_layer->generation() : std::uint64_t{ 0 }; };
		asset_ports.write_blocker = [this] { return project_write_blocker(); };
		asset_ports.manifest_data = &data.require<prj::project_context>().data;
		asset_ports.is_open_with_unsaved_changes = [this](const res::tag& tag) {
			const res::tag& editor_copy = m_state.editor_tag;
			return (m_strings && m_strings->has_unsaved(tag)) || edt::is_open_with_unsaved_changes(
				m_context->documents(), tag, editor_copy.is_valid() && editor_copy.relative() == tag.relative());
		};
		m_asset_component = std::make_unique<asset_component>(std::move(asset_ports));
		m_asset_component->install(m_registrations);
		m_registrations.push_back(edt::add_asset_search_source(m_context->search(), m_asset_component->database(),
			[this](const res::tag& tag) {
				if (!m_asset_component->database().find(tag)) return false;
				m_context->panels().set_open("asset_browser", true);
				return m_panels->asset_browser()->reveal(tag);
			}));
		m_desc_binary_cache = std::make_shared<res::file_desc_binary_hash_cache>(project.root);
		m_res.set_desc_binary_hash_cache(m_desc_binary_cache);
		m_desc_binary_cache_written = std::chrono::steady_clock::now();
	}
	const bool verify_desc_binary_hash = static_cast<bool>(cfg_verify_desc_binary_hash);
	m_res.set_verify_desc_binary_hash(verify_desc_binary_hash);
	if (!verify_desc_binary_hash) {
		egLOG_WARN("resource/desc_binary", "resource/verify_desc_binary_hash is off (a debug setting): the SHA-256 of binary "
			"files beside descs is not checked on a load from one root");
	}
	m_vcs->install(m_registrations);

	m_startup = std::make_unique<startup_component>(startup_component::ports{ .context = *m_context, .layer = *editor_layer,
		.level_load = *m_level_load,
		.held = data.has_value<prj::held_project>() ? &data.require<prj::held_project>() : nullptr,
		.trust = m_trust, .headless = headless,
		.start_level_name = [&data](const std::string& configured) { return scn::start_level_name(data, configured); },
		.modes = [this] { return m_modes; },
		.ask_trust = [this](std::function<void()> on_trusted) { m_live->ask_trust(std::move(on_trusted)); },
		.exit = m_exit_action, .stop_after_level_loaded = m_stop_after_level_loaded,
		.replay = cfg_replay_file->empty() ? std::function<void()>{} : [this, &data] {
			replay_and_exit(*cfg_replay_file, [&data] { data.require<app::app_loop_service_interface>().request_stop(); });
		} });
	m_startup->install_start_level();

	m_migration->install_startup();

	m_startup->install_trust_check();

	const auto upgrade_ports_of = [this, &data] {
		project_upgrade::ports upgrade_ports;
		upgrade_ports.can_build = [this] { return m_build->builder().disabled_reason().empty(); };
		upgrade_ports.declined = [this] {
			const auto trust = m_trust.lock();
			return trust && !trust->trusted() && trust->current_answer() == trust_answer::refused;
		};
		upgrade_ports.unloaded = [this, &data] { return unloaded_runtime_modules(data); };
		upgrade_ports.build = [this](std::function<void(const build_outcome&)> done) { m_build->builder().build_for_upgrade(std::move(done)); };
		upgrade_ports.reload = [this](const std::string& module, std::function<void(const core::reload_report&)> done) {
			m_build->reloader().reload_quiet_when_ready(module, std::move(done));
		};
		upgrade_ports.open_migration = [this] { m_migration->open_window(); };
		upgrade_ports.stopped = [this](const std::string& why) {
			m_context->dialogs().message(message_level::warning, std::format("The modules of the project were not rebuilt: {}.\n"
				"No data file of the project was changed; the errors of the build are in Problems.", why));
		};
		return upgrade_ports;
	};
	m_upgrade = std::make_unique<project_upgrade>(upgrade_ports_of());
	m_migration->install_open_on_start([this] { m_upgrade->start(); });

	m_module_problems = std::make_unique<module_problem_publisher>(m_context->problems(), [&data](const std::string& module) {
		return data.has_value<core::project_module_host>() && data.require<core::project_module_host>().is_current(module);
	});
	// The host loads the modules after init: its report is there on the first frame.
	editor_layer->register_implicit("edt/module_problems", [this, &data, taken = false, next = std::chrono::steady_clock::time_point{}]() mutable {
		if (!taken && data.has_value<core::project_modules_report>()) {
			taken = true;
			m_module_problems->refused(data.require<core::project_modules_report>().refused);
		}
		// is_current looks at the files.
		if (const auto now = std::chrono::steady_clock::now(); now >= next) {
			next = now + std::chrono::seconds(1);
			m_module_problems->refresh();
		}
		return true;
	});
	project_upgrade::ports rebuild_ports = upgrade_ports_of();
	rebuild_ports.open_migration = [] {};
	// The person's own click: a build that cannot start says why, and the trust question is theirs to answer again.
	rebuild_ports.can_build = [] { return true; };
	rebuild_ports.declined = nullptr;
	m_rebuild = std::make_unique<project_upgrade>(std::move(rebuild_ports));

	{
		agent_component::ports agent_ports{ .context = *m_context, .resources = m_res, .commands = data.require<cmd::command_registry>(),
			.tasks = data.require<ds::task_system>(), .layer = *editor_layer, .vcs = *m_vcs, .headless = headless };
		if (data.has_value<cmd::log_read_filter>()) agent_ports.log_filter = &data.require<cmd::log_read_filter>();
		if (data.has_value<prj::project_context>()) agent_ports.project_root = data.require<prj::project_context>().root;
		if (data.has_value<platform::protocol_stdout>()) {
			agent_ports.stdio_write = [fd = data.require<platform::protocol_stdout>().fd](std::string_view line) {
				return platform::write_all(fd, line);
			};
		}
		agent_ports.live_enabled = [this] { return m_live != nullptr && m_live->enabled(); };
		agent_ports.any_unsaved = [this] {
			return any_unsaved([this](const std::function<void(document&)>& visit) { m_context->documents().for_each(visit); });
		};
		agent_ports.discard_changes = [this] {
			m_state.mark_clean();
			m_prefab->close_dirty();
			m_modeller->drop_dirty();
			m_shader_editor->drop_dirty();
		};
		agent_ports.document_busy = [this](const data_document& document) {
			return person_is_editing() || m_asset_open->data_documents().person_is_typing_in(document.id());
		};
		agent_ports.request_stop = [&data] { data.require<app::app_loop_service_interface>().request_stop(); };
		// The guard is in place before the server can take a call.
		m_vcs->guard_config_files(editor_config_files());
		m_agent = std::make_unique<agent_component>(std::move(agent_ports));
		m_agent->install(m_registrations);
		m_agent_ui = std::make_unique<agent_ui_component>(agent_ui_component::ports{ .context = *m_context, .layer = *editor_layer,
			.commands = data.require<cmd::command_registry>(), .agent = *m_agent, .headless = headless,
			.offers = &m_search_offers, .show_offer = [this](const search_offers::offer& offer) { return show_search_offer(offer); } });
		m_agent_ui->install(m_registrations);
	}
	// After register_data_protocol: the person's choice and presets are in edt://.
	m_theme_settings = std::make_unique<theme_settings_component>(theme_settings_component::ports{ .context = *m_context,
		.layer = *editor_layer, .resources = m_res, .descs = desc_system,
		.themes = data.has_value<::gui::theme_service>() ? &data.require<::gui::theme_service>() : nullptr });
	m_theme_settings->install(m_registrations);
	m_reveal_highlight = std::make_unique<reveal_highlight>();
	m_theme_settings->settings_panel().set_highlight(m_reveal_highlight.get());
	m_search_popup = std::make_unique<search_popup>(search_popup::ports{ .index = m_context->search(),
		.colors = [this]() -> const gui::theme_semantic_colors& { return m_context->colors(); },
		.run_command = [this](const std::string& id) { return m_context->actions().activate(id); } });
	editor_layer->register_implicit("edt/agent_camera", [this] {
		// Frame-temporary: gone with the frame allocator at the next frame start.
		std::pmr::vector<entt::registry*> registries(ds::frame_allocator());
		registries.reserve(16);
		if (const auto contexts = m_services.ctx_manager.lock()) {
			contexts->for_each_set([&registries](scn::context_set& set) {
				set.for_each([&registries](scn::world_context& world) { registries.push_back(&world.state()); });
			});
		}
		m_agent_camera.tick(view_registry(m_services, m_state), registries, agent_camera::now_seconds());
		if (m_agent_camera.take_slept()) {
			for (const std::string_view name : agent_camera::k_target_names) m_rnd.get_texture_manager().remove(res::tag(res::tag::memory, name));
		}
		return true;
	});
	register_search_commands(m_context->actions().commands(), search_command_ports{ .index = m_context->search(),
		.log_filter = agent_filter,
		.lock_reason = [this] {
			if (m_play && m_play->active()) return std::string{ "Play is running: stop it to bring a window forward" };
			if (m_context->dialogs().pending() > 0) return std::string{ "a question of the editor waits for the person" };
			return std::string{};
		},
		.go_to = go_to_ports{ .run_command = {}, .focus_window = [this](const std::string& title) { m_search_popup->focus_window(title); } },
		.offers = &m_search_offers }, m_registrations);
	register_text_commands(m_context->actions().commands(), data, m_registrations);
	editor_layer->register_implicit("edt/search_popup", [this] {
		m_search_popup->draw();
		return true;
	});
	m_search_offers_closed = m_context->events().agent_session_closed.subscribe([this](const std::string& session) { m_search_offers.drop_session(session); });
	m_registrations.push_back(m_context->actions().add({ .id = "search.open", .label = "Search...", .menu_path = "Edit",
		.shortcut = "Ctrl+K", .yields_to_text_input = true,
		.execute = no_args([this] { m_search_popup->open(); }),
		.expose_as_tool = false, .category = cmd::agent_category::not_for_agents }));

	// #1186: the dirty documents into the project's cache://autosave/; the settings are a section of Editor Settings.
	m_autosave = std::make_unique<autosave_component>(autosave_component::ports{ .documents = m_context->documents(),
		.events = m_context->events(), .resources = m_res, .jobs = &m_context->jobs(),
		.gesture_active = [this] { return person_is_editing(); }, .problems = &m_context->problems() });
	m_autosave->set_settings(load_autosave_settings(m_res));
	m_autosave->set_allowed(autosave_allowed_by_config());
	m_state.set_autosave_capture([this] { return m_level_ctrl.capture_autosave(); });
	m_theme_settings->settings_panel().set_autosave(autosave_settings_port{
		.get = [this] { return m_autosave ? m_autosave->settings() : autosave_settings{}; },
		.set = [this](const autosave_settings& settings) -> std::string {
			if (!m_autosave) return "autosave is not available";
			m_autosave->set_settings(settings);
			return save_autosave_settings(m_res, settings) ? std::string{}
				: std::string{ "The settings could not be written: they apply until the editor closes." };
		},
		.blocked = [this]() -> std::string {
			if (!m_autosave) return {};
			if (!m_autosave->allowed()) return "Off for this run: cfg editor/autosave is false.";
			if (m_autosave->cache_root().empty()) return "No project is open: autosave has nowhere to write.";
			return {};
		} });
	m_preview_language = std::make_unique<preview_language>(preview_language::ports{ .resources = m_res,
		.localization = [&data]() -> loc::localization* {
			return data.has_value<loc::localization>() ? &data.require<loc::localization>() : nullptr;
		},
		.persisted = !headless });
	m_registrations.push_back(register_preview_language_command(m_context->actions(), *m_preview_language));
	m_panels->viewport()->set_preview_language(m_preview_language.get());
	m_modeller_settings = load_modeller_settings(m_res);
	if (m_modeller) m_modeller->set_settings_source([this] { return m_modeller_settings; });
	m_theme_settings->settings_panel().set_modeller(modeller_settings_port{
		.get = [this] { return m_modeller_settings; },
		.set = [this](const modeller_settings& settings) -> std::string {
			m_modeller_settings = clamped(settings);
			return save_modeller_settings(m_res, m_modeller_settings) ? std::string{}
				: std::string{ "The settings could not be written: they apply until the editor closes." };
		} });
	m_timeline_settings = load_timeline_settings(m_res);
	const auto set_timeline_snap = [this](float step) -> std::string {
		m_timeline_settings.snap = step;
		return save_timeline_settings(m_res, m_timeline_settings) ? std::string{}
			: std::string{ "The settings could not be written: they apply until the editor closes." };
	};
	m_asset_open->data_documents().set_timeline_snap([this] { return m_timeline_settings.snap; }, set_timeline_snap);
	m_asset_open->data_documents().set_timeline_sizes([this] { return m_timeline_settings; },
		[this](const timeline_settings& sizes) -> std::string {
			m_timeline_settings.names_width = sizes.names_width;
			m_timeline_settings.panel_width = sizes.panel_width;
			m_timeline_settings.panel_height = sizes.panel_height;
			return save_timeline_settings(m_res, m_timeline_settings) ? std::string{}
				: std::string{ "The settings could not be written: they apply until the editor closes." };
		});
	m_theme_settings->settings_panel().set_timeline(timeline_settings_port{ .get = [this] { return m_timeline_settings; }, .set_snap = set_timeline_snap });
	install_autosave_recovery(headless);
	if (m_asset_component) {
		asset_component::startup_ports startup;
		startup.register_frame = [this](std::string_view id, std::function<bool()> poll) { editor_layer->register_implicit(id, std::move(poll)); };
		startup.settled = [this] { return !m_migration || m_migration->start_level_settled(); };
		startup.choose = [this](std::string title, std::string text, std::vector<std::string> options, std::function<void(std::optional<std::size_t>)> answer) {
			m_context->dialogs().choose(std::move(title), std::move(text), std::move(options), std::move(answer));
		};
		startup.message = [this](message_level level, std::string text) { m_context->dialogs().message(level, std::move(text)); };
		startup.headless = headless;
		m_asset_component->install_startup(std::move(startup));
	}
}

void edt::editor_system::install_autosave_recovery(bool headless)
{
	// #1187: the autosaves other editor runs left behind, offered once the start level settled.
	autosave_recovery::ports ports;
	ports.cache_root = [this] { return autosave_cache_root(m_res); };
	ports.res_roots = [this] { return m_res.mount_roots(res::tag::default_protocol()); };
	ports.own_session = [this] { return m_autosave ? m_autosave->session() : std::string{}; };
	ports.ensure_own_session = [this] { return m_autosave && m_autosave->ensure_session(); };
	ports.adopt = [this](document_id id, std::uint64_t generation, const std::string& file) {
		if (m_autosave) m_autosave->adopt(id, generation, file);
	};
	ports.settled = [this] { return !m_migration || m_migration->start_level_settled(); };
	ports.register_frame = [this](std::string_view id, std::function<bool()> poll) { editor_layer->register_implicit(id, std::move(poll)); };
	ports.headless = headless;
	ports.jobs = &m_context->jobs();
	ports.events = &m_context->events();
	ports.choose = [this](std::string title, std::string text, std::vector<std::string> options, std::function<void(std::optional<std::size_t>)> answer) {
		m_context->dialogs().choose(std::move(title), std::move(text), std::move(options), std::move(answer));
	};
	ports.message = [this](std::string text) { m_context->dialogs().message(message_level::error, std::move(text)); };
	ports.is_document_type = [this](std::string_view type) {
		for (const std::string& known : desc_system.document_types()) {
			if (known == type) return true;
		}
		return false;
	};
	ports.host_name = [] { return this_host_name(); };
	restore_openers openers;
	openers.load_level = [this](const autosave_recovery::restore_request& request, std::function<void(std::string error)> loaded) {
		if (m_state.is_dirty()) {
			loaded("the open level has unsaved changes: save or discard them, then restore again at the next start");
			return;
		}
		load_level_copy(request.source, std::vector<std::byte>(*request.bytes), std::move(loaded));
	};
	openers.open_prefab = [this](const res::tag& tag) { m_prefab->open(tag); };
	openers.prefab_opening = [this](const res::tag& tag) { return m_prefab->opening(tag); };
	openers.prefab = [this](const res::tag& tag) { return m_prefab->open_document(tag); };
	openers.open_mesh = [this](const res::tag& tag) {
		m_modeller->open(tag);
		return mesh_of_source(m_context->documents(), tag);
	};
	openers.open_data = [this](const res::tag& tag) {
		m_asset_open->data_documents().open(tag, true);
		data_document* data = nullptr;
		m_context->documents().for_each([&data, &tag](document& open) {
			if (auto* found = dynamic_cast<data_document*>(&open); found && found->source() == tag) data = found;
		});
		return data;
	};
	openers.open_shader = [this](const res::tag& tag) { return m_shader_editor && m_shader_editor->open(tag, 0, true); };
	install_restore_ports(ports, m_state, m_level_ctrl, m_context->documents(), m_services, std::move(openers), m_recovery_alive);
	ports.restore_strings = [this](const autosave_recovery::restore_request& request,
		std::function<void(autosave_recovery::restore_outcome)> done) {
		if (!m_strings) return done({ "the string table window is not there", {}, 0 });
		strings_component::restore_result restored = m_strings->restore(*request.bytes);
		autosave_recovery::restore_outcome outcome{ std::move(restored.error), restored.document, restored.generation };
		if (outcome.error.empty()) {
			outcome.content = std::make_shared<const std::vector<std::byte>>(std::move(restored.content));
		}
		done(std::move(outcome));
	};
	m_recovery = std::make_unique<autosave_recovery>(std::move(ports));
	m_recovery->install();
}

void edt::editor_system::tick_autosave()
{
	if (m_autosave && m_context) m_autosave->tick();
}

edt::agent_server* edt::editor_system::agent_server_object()
{
	return m_agent ? m_agent->server() : nullptr;
}

edt::agent_access* edt::editor_system::agent_access_object()
{
	return m_agent ? m_agent->access() : nullptr;
}

void edt::editor_system::tick_live_mode()
{
	if (m_live) m_live->tick();
}

void edt::editor_system::tick_repository_watcher()
{
	if (m_vcs && m_context) m_vcs->tick();
}

edt::asset_database* edt::editor_system::assets()
{
	return m_asset_component ? &m_asset_component->database() : nullptr;
}

void edt::editor_system::tick_asset_problems()
{
	if (m_asset_component && m_context) {
		m_asset_component->tick();
	}
}

void edt::editor_system::load_level_copy(const res::tag& source, std::optional<std::vector<std::byte>> bytes, std::function<void(std::string error)> loaded)
{
	// Another load's watch would take our `ended` (a taken implicit id is not registered again).
	if (m_level_load->in_progress() || editor_layer->has_implicit_prefix("edt/load_level")) {
		loaded("another level is loading");
		return;
	}
	auto copy = std::make_shared<res::tag>();
	auto ended = [this, loaded, copy, source](bool done) {
		if (!done) {
			loaded("the level did not load");
		} else if (!(m_state.editor_tag == *copy) || !(m_state.level_tag == source)) {
			loaded("another level was loaded instead");
		} else {
			loaded({});
		}
	};
	if (!m_level_load->begin_and_watch(source, std::move(ended), std::move(bytes))) {
		loaded("it is not a level file");
		return;
	}
	*copy = m_level_load->loading_copy();
}

void edt::editor_system::open_level_of_recording(const res::tag& level, std::optional<std::vector<std::byte>> bytes, std::function<void(std::string error)> done)
{
	// Any document, not only the level: a replay runs what is in the files, so what is not saved would not be in it either.
	std::string unsaved;
	m_context->documents().for_each([&unsaved](document& open) {
		if (open.is_dirty()) unsaved += (unsaved.empty() ? "'" : ", '") + open.title() + "'";
	});
	if (!unsaved.empty()) {
		done(std::format("there are unsaved changes in {}: save or discard them first", unsaved));
		return;
	}
	const bool a_copy = bytes.has_value();
	load_level_copy(level, std::move(bytes), [this, a_copy, done](std::string error) {
		if (error.empty() && a_copy) {
			m_state.commit("Level of a recording", commit_mode::state_only);
			// Someone else's copy: a Save must not put it over the person's file without a question.
			m_level_ctrl.raise_conflict();
		}
		done(std::move(error));
	});
}

void edt::editor_system::replay_and_exit(const std::string& file, const std::function<void()>& stop)
{
	const auto refuse = [&](std::string_view why) {
		egLOG_ERROR("replay", "--replay: {}", why);
		stop();
	};
	play_replay* replay = m_play_component ? m_play_component->replay() : nullptr;
	if (!replay) {
		refuse("Play is not available");
		return;
	}
	const std::string error = replay->start(fs_paths::path_from_utf8(file), true, [this, stop](const play_replay::replay_state& ended) {
		using phase = play_replay::phase;
		if (ended.at == phase::matched) m_replay_exit_code = k_exit_replay_matched;
		else if (ended.at == phase::diverged || ended.at == phase::stuck) m_replay_exit_code = k_exit_replay_diverged;
		stop();
	});
	if (!error.empty()) refuse(error);
}

int edt::editor_system::replay_exit_code() const
{
	return cfg_replay_file->empty() ? 0 : m_replay_exit_code;
}

void edt::editor_system::tick_desc_binary_cache()
{
	if (!m_desc_binary_cache || !m_tasks || !m_desc_binary_cache_write.done() || !m_desc_binary_cache->dirty()) return;
	const auto now = std::chrono::steady_clock::now();
	if (now - m_desc_binary_cache_written < k_desc_binary_cache_write_interval) return;
	m_desc_binary_cache_written = now;
	m_desc_binary_cache_write = m_tasks->run(ds::lane::io, ds::task_desc{ "Write the checked binary files", "resource", false },
		[cache = m_desc_binary_cache](ds::task_context&) { cache->flush(); });
}

void edt::editor_system::create_help()
{
	m_help = std::make_unique<help_pages>(help_pages::ports{
		.file_of = [this](std::string_view page) -> std::optional<std::filesystem::path> {
			const auto found = m_res.disk_file_of(res::tag{ std::format("edt://help/{}", page) });
			return found ? std::optional{ found->file } : std::nullopt;
		},
		.open = [](const std::filesystem::path& file) { return platform::open_in_shell(file); },
		.report = [this](const std::string& why) { m_context->dialogs().message(message_level::warning, why); } });
	m_registrations.push_back(m_context->actions().add({ .id = "help.documentation", .label = "Documentation", .menu_path = "Help",
		.disabled_tooltip = "The installed editor carries the user guide; this one runs from a build. It is docs/editor and docs/guides of the repository",
		.execute = no_args([this] { m_help->open_contents(); }),
		.expose_as_tool = false,
		.enabled = [this] { return m_help->available(); },
		// It starts a program on the person's computer.
		.category = cmd::agent_category::not_for_agents }));
	if (m_help->available()) editor_layer->set_panel_help([this](const std::string& panel) { m_help->open_window(panel); });
}

void edt::editor_system::stop_live_build()
{
	// Not cancel(): that drops the person's request waiting for the live build and gives live mode no outcome.
	if (m_build) m_build->builder().stop_background();
}

void edt::editor_system::create_play_session(ds::app_data_storage& data)
{
	m_play_component = std::make_unique<play_component>(play_component::ports{
		.context = *m_context, .services = m_services, .level = m_state, .worlds = m_world_ctrl, .resources = m_res,
		.input_router = m_input_router, .layer = *editor_layer, .swap_gate = m_game_layer->swap_gate(), .hierarchy = *m_panels->hierarchy(),
		.inspector = *m_panels->inspector(), .viewport = *m_panels->viewport(), .game_view = *m_panels->game_view(),
		.problems = *m_panels->problems(),
		.before_start = [this] { if (m_asset_open) m_asset_open->data_documents().end_timeline_previews("Play started"); },
		.preflight = m_problems->play_preflight(),
		.project = data.has_value<prj::project_context>() ? &data.require<prj::project_context>() : nullptr,
		.module_host = [&data]() -> core::project_module_host* {
			return data.has_value<core::project_module_host>() ? &data.require<core::project_module_host>() : nullptr;
		},
		.frame_commands = data.has_value<app::frame_command_registrations>() && data.has_value<app::frame_control>()
			? &data.require<app::frame_command_registrations>() : nullptr,
		.frame_control = data.has_value<app::frame_command_registrations>() && data.has_value<app::frame_control>()
			? &data.require<app::frame_control>() : nullptr,
		.report_full_snapshot = cfg_hot_reload_dump_snapshot,
		.start_blocker = [this] {
			if (auto migrating = migration_blocker()) return migrating;
			return load_in_progress();
		},
		.person_is_editing = [this] { return person_is_editing(); },
		.agent_mode_of = [this](std::string_view command_id) {
			// No agent server: no agent can call at all.
			if (!agent_access_object()) return cmd::policy_mode::allow;
			const cmd::command_desc* command = m_context->actions().find(command_id);
			return command ? agent_access_object()->policy().effective(*command).mode : cmd::policy_mode::deny;
		},
		.finish_user_writes = [&data] {
			edt::finish_user_saves(data.has_value<res::save_service>() ? &data.require<res::save_service>() : nullptr,
				data.has_value<gs::saves>() ? &data.require<gs::saves>() : nullptr);
		},
		.set_tape = [&data](std::shared_ptr<gs::input_tape> tape) {
			if (!data.has_value<gs::input_tape_slot>()) data.construct<gs::input_tape_slot>();
			data.require<gs::input_tape_slot>().tape = std::move(tape);
		},
		.shown_language = [&data] {
			return data.has_value<loc::localization>() ? data.require<loc::localization>().language() : std::string{};
		},
		.replay_language = [&data](const std::optional<std::string>& code) {
			if (!data.has_value<loc::localization>()) return;
			auto& localization = data.require<loc::localization>();
			if (code) localization.override_language(*code);
			else localization.end_override();
		},
		.language_settled = [&data] {
			return !data.has_value<loc::localization>() || data.require<loc::localization>().settled();
		},
		.has_language = [&data](const std::string& code) {
			if (!data.has_value<loc::localization>()) return false;
			if (code == loc::k_pseudo_language) return true;
			const auto& languages = data.require<loc::localization>().languages();
			return std::ranges::find(languages, code, &loc::language_info::code) != languages.end();
		},
		.strings = [&data]() -> loc::localization* {
			return data.has_value<loc::localization>() ? &data.require<loc::localization>() : nullptr;
		},
		.unfinished = [this](const scn::context_set& play) {
			const auto contexts = m_services.ctx_manager.lock();
			return contexts && m_tasks ? gs::unfinished_work(*contexts, play, m_res, *m_tasks) : std::size_t{ 0 };
		},
		.unsaved_level_text = [this]() -> std::optional<std::string> {
			const autosave_snapshot snapshot = m_level_ctrl.capture_autosave();
			if (!snapshot.error.empty()) return std::nullopt;
			const std::vector<std::byte> bytes = autosave_bytes(snapshot);
			return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
		},
		.level_hash = [this] { return m_level_ctrl.disk_version(); },
		.open_level = [this](const res::tag& level, std::optional<std::vector<std::byte>> bytes, std::function<void(std::string)> done) {
			open_level_of_recording(level, std::move(bytes), std::move(done));
		},
		.log_filter = data.has_value<cmd::log_read_filter>() ? &data.require<cmd::log_read_filter>() : nullptr });
	m_play_component->install(m_registrations);
	m_audio->install(m_registrations);
	m_panels->game_view()->set_sound_button({ .is_muted = [this] { return m_audio->game_sound().is_muted(); },
		.set_muted = [this](bool muted) { m_audio->game_sound().set_muted(muted); } });
	m_panels->add(m_registrations, std::make_shared<play_breaks_panel>([this] { return m_play_component ? m_play_component->play() : nullptr; }),
		dock_slot::floating, false);
	m_play = m_play_component->play();
	m_modes = m_play_component->modes();
	// The start level of --game (#518). Also off once its load's implicit callback is gone, so the screen never outlives it.
	editor_layer->set_loading_screen(
		[this] { return m_modes && m_modes->startup_pending() && editor_layer->has_implicit_prefix("edt/load_level"); },
		[this] { draw_loading_screen(loading_screen_text(m_modes->startup_level_label()), m_context->colors()); });
	// The Input Actions panel waiting for a key is a modal too: Ctrl+S and the rest must not fire under the player's key (#470).
	// So is the model import's settings window.
	editor_layer->set_modal_probe([this] {
		const bool capturing = m_panels->input_actions() && m_panels->input_actions()->capturing();
		return m_context->dialogs().pending() > 0 || capturing || m_import->settings_open();
	});
	// Bindings two actions share and the shaders that did not build are Problems (sources "input", "shader"), whether or not
	// the panel is open.
	editor_layer->set_frame_hook([this, &data] {
		// Before the shortcuts of the frame: Ctrl+Z goes to the document of the window the person is in.
		if (m_asset_open) {
			m_asset_open->data_documents().follow_focus();
			m_asset_open->data_documents().follow_parents();
			m_asset_open->data_documents().tick();
			if (m_strings) m_strings->tick();
		}
		m_audio->tick();
		if (m_context) m_problems->follow_shaders();
		if (m_context) m_problems->follow_pipelines();
		if (m_context) m_problems->follow_timelines();
		if (m_context) m_problems->follow_embedded_worlds();
		if (m_context) m_problems->follow_ui_layout();
		if (m_context) m_problems->follow_fonts();
		if (m_context) m_problems->follow_sounds(data.has_value<aud::audio_system>() ? &data.require<aud::audio_system>() : nullptr);
		if (m_context && data.has_value<rnd::text_services>()) m_problems->follow_atlas(data.require<rnd::text_services>());
		if (m_context) m_problems->follow_texts();
		if (m_context) m_problems->follow_localization();
		// A once clip previewed to its end turns its preview off (#1539), so the Inspector shows it.
		if (scn::context_set* level = m_services.level_set()) end_finished_previews(*level);
		if (m_particle_preview) m_particle_preview->tick();
		if (!m_context || !data.has_value<gs::input_actions>()) return;
		const auto& actions = data.require<gs::input_actions>();
		m_problems->follow_input_actions(actions);
	});
	m_level_ctrl.on_worlds_replaced = [this] { m_problems->refresh_world(); };
	m_level_ctrl.project_pipeline = [&data] {
		return data.has_value<prj::project_context>() ? data.require<prj::project_context>().default_pipeline : std::string{};
	};
	m_problems->install();
	// Popups and dialog_service modals are seen by ImGui; the agent's question is an ordinary window.
	m_panels->game_view()->set_input_blocked([this] {
		return m_context->dialogs().pending() > 0 || (agent_access_object() && !agent_access_object()->confirmations().pending().empty());
	});

	create_help();
	editor_layer->set_ui_probe(m_panels->probe());
	editor_layer->set_tabs_bar([this] { m_file_menu->draw_document_tabs(); });
	editor_layer->set_menu_bar_status([this] {
		// Left of the others, which place themselves at the right edge. Nothing at all unless an agent can connect or a policy waits.
		if (m_agent_ui) m_agent_ui->draw_status();
		m_play_component->draw_status();
		m_file_menu->draw_status();
		m_file_menu->draw_unsaved_indicator();
		if (const auto trust = m_trust.lock()) {
			if (const auto held = held_modules_status(trust->held_modules())) {
				ImGui::TextColored(m_context->colors().warning, "%s", held->c_str());
			}
		}
		m_live->draw_status();
	});
}

void edt::editor_system::wire_controller_callbacks()
{
	// on_before_modify and on_world_switched go through the selection service (edt_selection_wiring.cpp).
	const auto save_camera = [this](entt::registry& reg) { save_camera_state(reg, m_state.camera); };
	const auto inject_editor_camera = [this](entt::registry& reg) { inject_camera(reg, m_state.camera); };
	m_scene_editor.on_save_camera = save_camera;
	m_scene_editor.on_inject_camera = inject_editor_camera;

	m_world_ctrl.on_save_camera = save_camera;
	m_world_ctrl.on_inject_camera = inject_editor_camera;

	m_level_ctrl.on_editor_world_reloaded = [] {
		egLOG("Editor", "Editor world reloaded");
	};
	// #1188: an outside change of the level file waits while a level loads (the load reads the file itself).
	m_level_ctrl.load_in_progress = [this] { return level_load_in_progress(); };
	m_level_ctrl.person_is_editing = [this] { return person_is_editing(); };
	m_level_ctrl.on_disk_problem = [this](const std::string& reason) {
		if (!m_problems) return;
		if (reason.empty()) {
			m_problems->desc().clear(m_context->problems(), k_level_disk_scope);
			return;
		}
		res::diagnostic item;
		item.severity = res::diagnostic_severity::error;
		item.kind = "level_file_changed";
		item.resource = m_state.level_tag.string();
		item.reason = "the file changed on disk and does not load as a level, the editor keeps the level it has: " + reason;
		m_problems->desc().report(m_context->problems(), std::string(k_level_disk_scope), { item }, {}, m_state.level_tag);
	};
	const auto report_level = [this](const res::res_handle<scn::level_desc>& handle) {
		m_problems->desc().report(m_context->problems(), "level", diagnostics_of(handle), m_state.editor_tag, m_state.level_tag,
			level_locator(handle, m_state.editor_tag, m_state.level_tag));
	};
	m_level_ctrl.on_level_rebuilt = [this, report_level](const res::res_handle<scn::level_desc>& handle) {
		if (!m_problems) return;
		report_level(handle);
		// The last check before Play judged the level by the types of the layer that went (#1936).
		m_problems->play_preflight().publish(m_context->problems(), {});
	};
	if (auto ctx_mgr = m_services.ctx_manager.lock()) {
		ctx_mgr->set_on_reload([this] { m_level_ctrl.resync_worlds_after_reload(); });
		// Also a reload that failed: its errors stay in Problems until a clean one replaces them.
		ctx_mgr->set_on_reload_result([report_level](const res::tag&, const res::res_handle<scn::level_desc>& handle) { report_level(handle); });
		// The set "level" is the edited document: a game's request_level only ever replaces the worlds of Play (#564).
		ctx_mgr->set_level_set_switchable(false);
		ctx_mgr->set_on_level_switched([this](scn::context_set& set) {
			if (set.name() == k_play_set && m_play) m_play->on_level_switched();
		});
	}
}

// ─── Level load ─────────────────────────────────────────────────────────────

void edt::editor_system::run_implicit_callbacks()
{
	if (editor_layer) editor_layer->process_implicit();
}

bool edt::editor_system::begin_level_load(const res::tag& original_tag)
{
	return m_level_load->begin(original_tag);
}

bool edt::editor_system::level_load_in_progress() const
{
	return m_level_load && m_level_load->in_progress();
}

void edt::editor_system::tick_level_settle()
{
	if (m_level_load) m_level_load->tick_settle();
	// Outside the UI: no panel holds a registry of the worlds a reload rebuilds (#1188).
	m_level_ctrl.tick_disk_change();
	if (m_level_disk) m_level_disk->run_pending();
}

void edt::editor_system::go_to_problem(const std::string& source, const problem& item)
{
	m_problems->go_to_problem(source, item);
}

std::optional<std::string> edt::editor_system::package_or_migration_blocker() const
{
	if (m_package) {
		if (auto packaging = m_package->blocker()) return packaging;
	}
	return migration_blocker();
}

void edt::editor_system::create_game_package(ds::app_data_storage& data, edt::editor_layer& layer,
	std::function<std::optional<std::string>()> unsaved_reason)
{
	const prj::project_context* project = data.has_value<prj::project_context>() ? &data.require<prj::project_context>() : nullptr;
	game_package_component::ports ports{ .jobs = m_context->jobs(), .problems = m_context->problems(),
		.dialogs = m_context->dialogs(), .actions = m_context->actions() };
	if (project) ports.project_root = project->root;
	ports.disabled_reason = [this, project]() -> std::string {
		if (!project) return "Open a project first";
		return m_build->builder().disabled_reason();
	};
	ports.trusted = [this] {
		const auto trust = m_trust.lock();
		return trust && trust->trusted();
	};
	ports.ask_trust = [this](std::function<void()> then) { if (m_live) m_live->ask_trust(std::move(then)); };
	ports.unsaved_reason = std::move(unsaved_reason);
	ports.busy_reason = [this]() -> std::optional<std::string> {
		// Any build, a live one too: two CMake runs would write into one build/.
		if (m_build->builder().is_building()) {
			return std::string{ "a game build is running: wait for it, or turn Live mode off, and package again" };
		}
		if (auto migrating = migration_blocker()) return migrating;
		if (auto loading = load_in_progress()) return loading;
		// What would refuse the module's reload after it was built.
		if (std::string reason = m_build->reloader().defer_reason(); !reason.empty()) return reason;
		return std::nullopt;
	};
	ports.precheck = [project](const std::filesystem::path& output) -> std::variant<std::shared_ptr<void>, std::string> {
		std::string why;
		auto lock = lock_packaging(project->root, why);
		if (!lock) return why;
		const package_tools tools = configured_package_tools();
		auto made = make_package_request(*project, res::resource_system::configured_engine_base(), tools.sdk_dir, output);
		if (const std::string* error = std::get_if<std::string>(&made)) return *error;
		const package_request request = std::get<package_request>(std::move(made));
		if (why = package_refusal(request, make_package_ports(request, tools).is_running); !why.empty()) return why;
		return std::shared_ptr<void>(std::make_shared<platform::file_lock>(std::move(*lock)));
	};
	ports.sources = [project] { return source_stamp(project->root / "code"); };
	ports.build_module = [project](std::stop_token stop, std::vector<problem>& problems) {
		return build_preset(project->root, module_preset(*project), configured_package_tools(), stop, &problems);
	};
	ports.started = [this] {
		if (m_asset_open) m_asset_open->data_documents().clear_reveals();
	};
	ports.post_main = [&tasks = data.require<ds::task_system>()](std::function<void()> fn) { tasks.post_main(std::move(fn)); };
	ports.save_all = [this] {
		if (const auto outcome = m_context->actions().invoke("file.save_all", boost::json::object{}); !outcome.ok) {
			egLOG_WARN("project/package", "Save All: {}", outcome.error);
		}
	};
	const auto post_main = ports.post_main;
	ports.prepare = [this, &data, project, post_main](const std::filesystem::path& output, const std::string& sources)
		-> std::variant<game_package_component::package_work, std::string> {
		const package_tools tools = configured_package_tools();
		auto made = make_package_request(*project, res::resource_system::configured_engine_base(), tools.sdk_dir, output);
		if (const std::string* why = std::get_if<std::string>(&made)) return *why;
		if (std::string why = load_built_modules(*project); !why.empty()) return why;
		package_request request = std::get<package_request>(std::move(made));
		request.sources_before = sources;
		package_ports ports = make_package_ports(request, tools);
		std::vector<gck::declared_asset> declared;
		for (const gs::package_assets::entry& entry : data.require<gs::package_assets>().all()) {
			declared.push_back({ entry.module, entry.tag });
		}
		// The layer stays while the job runs: no module is built or reloaded meanwhile (blocker).
		const desc::desc_system* descs = m_services.descs();
		res::resource_system* resources = m_services.resources();
		const scn::ecs_assembler* assembler = m_services.assembler();
		ports.cook = [request, declared = std::move(declared), descs, resources, assembler, post_main](
			const std::filesystem::path& pack, std::stop_token stop) {
			gck::cook_context context{ *descs, {}, stop };
			context.resources = resources;
			context.assembler = assembler;
			context.on_main = main_thread_hops(post_main, std::move(stop));
			return gck::cook_project({ request.root, request.engine_resources, pack, declared, false, {} }, context);
		};
		return game_package_component::package_work(
			[request, ports, tools](std::stop_token stop, const std::function<void(package_stage)>& on_stage) mutable {
				const auto log_stage = ports.on_stage;
				ports.on_stage = [log_stage, &on_stage](package_stage stage) {
					log_stage(stage);
					on_stage(stage);
				};
				std::vector<problem> problems;
				ports.build_host = [&request, &problems, tools](std::stop_token token) {
					return build_shipping_host(request.root, request.runtime_modules.front(), tools, token, &problems);
				};
				package_result result = package_game(request, ports, stop);
				result.build_problems = std::move(problems);
				return result;
			});
	};
	ports.show_window = [&layer](std::string_view id, std::function<bool()> draw) { layer.register_implicit(id, std::move(draw)); };
	m_package = std::make_unique<game_package_component>(std::move(ports));
}

std::string edt::editor_system::load_built_modules(const prj::project_context& project)
{
	core::project_module_host* host = m_module_host ? m_module_host() : nullptr;
	if (!host) return "the editor did not load the project's modules";
	for (const auto& module : project.data.modules) {
		if (!host->build_output(module.name)) continue;
		const core::reload_report report = m_build->reloader().reload_quiet(module.name);
		if (report.status != core::reload_status::reloaded) {
			return std::format("'{}' was not loaded: {}. End what it names (stop Play, apply the prefab) and package again",
				module.name, report.message);
		}
	}
	return {};
}

void edt::editor_system::leave_application()
{
	if (m_game_layer) m_game_layer->leave();
}

std::optional<std::string> edt::editor_system::migration_blocker() const
{
	return m_migration ? m_migration->blocker() : std::nullopt;
}

std::vector<std::string> edt::editor_system::unloaded_runtime_modules(ds::app_data_storage& data) const
{
	std::vector<std::string> out;
	if (!data.has_value<prj::project_context>()) return out;
	core::project_module_host* host = data.has_value<core::project_module_host>() ? &data.require<core::project_module_host>() : nullptr;
	for (const auto& ref : data.require<prj::project_context>().data.modules) {
		if (ref.kind != prj::module_kind::runtime || (host && host->is_current(ref.name))) continue;
		if (ref.optional && (!host || !host->build_output(ref.name))) continue;
		out.push_back(ref.name);
	}
	return out;
}

namespace
{
	constexpr std::string_view k_bloom_variable = "render/bloom";
}

edt::project_settings::ports edt::editor_system::project_settings_ports(ds::app_data_storage& data)
{
	return {
		.project_root = [&data]() -> std::optional<std::filesystem::path> {
			if (!data.has_value<prj::project_context>()) return std::nullopt;
			return data.require<prj::project_context>().root;
		},
		.exists = [this](const std::string& tag) { return m_res.exists(res::tag{ tag }); },
		.apply = [this, &data](const std::string& tag) {
			if (data.has_value<prj::project_context>()) data.require<prj::project_context>().default_pipeline = tag;
			m_rnd.set_default_pipeline(tag.empty() ? res::tag{} : res::tag{ tag });
		},
		.drawn = [&data] {
			return data.has_value<prj::project_context>() ? data.require<prj::project_context>().default_pipeline : std::string{};
		},
		.forced = [] {
			const cfg::variable_base* launch = cfg::find_variable("render/default_pipeline");
			return launch && !launch->text().empty();
		},
		.bloom_of = [this](const std::string& pipeline) -> std::optional<project_settings::bloom_range> {
			if (pipeline.empty()) return std::nullopt;
			const auto read = m_res.require_sync<rnd::pipeline_desc>(res::tag{ pipeline }).get_sync();
			if (!read) return std::nullopt;
			for (const auto& [name, setting] : read->settings) {
				if (setting.key == k_bloom_variable) return project_settings::bloom_range{ setting.min, setting.max, setting.default_value };
			}
			return std::nullopt;
		},
		.draw_bloom = [&data](std::optional<float> strength) {
			if (data.has_value<prj::project_context>()) data.require<prj::project_context>().bloom = strength;
			rnd::set_project_bloom(strength);
		},
		.drawn_bloom = [&data] {
			return data.has_value<prj::project_context>() ? data.require<prj::project_context>().bloom : std::nullopt;
		},
		.bloom_forced = [] {
			const cfg::variable_base* launch = cfg::find_variable(std::string(k_bloom_variable));
			return launch && !launch->text().empty();
		},
		.write_blocker = [this] { return project_write_blocker(); },
		.apply_start_level = [&data](const std::string& tag) {
			if (data.has_value<prj::project_context>()) data.require<prj::project_context>().data.start_scene = tag;
		},
		.start_level = [&data] {
			return data.has_value<prj::project_context>() ? data.require<prj::project_context>().data.start_scene : std::string{};
		},
	};
}

std::optional<std::string> edt::editor_system::project_write_blocker()
{
	return m_migration ? m_migration->project_write_blocker() : std::nullopt;
}

std::optional<std::string> edt::editor_system::load_in_progress() const
{
	if (m_level_load && m_level_load->in_progress()) return std::string{ "a level is loading" };
	if (m_asset_open && m_asset_open->adding_to_scene()) return std::string{ "an asset is being added to the scene" };
	return std::nullopt;
}

bool edt::editor_system::person_is_editing() const
{
	// A text field that only has the keyboard is no gesture; a typed value not yet committed is the inspector's pending commit.
	return (ImGui::IsAnyItemActive() && !ImGui::GetIO().WantTextInput) || (m_panels && m_panels->inspector() && m_panels->inspector()->has_pending_commit())
		|| (m_panels && m_panels->viewport() && m_panels->viewport()->is_dragging_gizmo());
}

std::string edt::editor_system::check_shader_source_now(const res::tag& source)
{
	const desc_file_layout files = m_asset_open->desc_layout();
	std::vector<std::filesystem::path> layers = files.layers ? files.layers() : std::vector<std::filesystem::path>{};
	if (layers.empty() && files.top_layer) layers.push_back(files.top_layer());
	const shader_check_ports ports{
		.files_of = [this](const res::tag& desc) {
			auto handle = m_context->resources().require_sync<rnd::shader_desc>(desc);
			const std::shared_ptr<rnd::shader_desc> read = handle.is_ready() ? handle.get_sync() : nullptr;
			rnd::driver::driver_interface* driver = m_context->render().get_driver();
			if (!read || !driver) return std::vector<res::tag>{};
			return rnd::shader_config::load(read->config().cdata, m_context->resources(), driver->bindings(), rnd::shader_config::load_options{ true }).files;
		},
		.check = [this](const res::tag& desc, std::string* program) {
			return m_context->render().check_shader_program(desc, nullptr, program);
		} };
	const shader_check_report report = check_shader_source(source, shader_descs_in(layers), ports);
	m_problems->show_shader_check(report.problems);
	return report.summary;
}
