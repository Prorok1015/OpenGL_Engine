#include "edt_play_component.h"
#include "edt_bus_commands.h"
#include "edt_code_commands.h"
#include "edt_editor_layer.h"
#include "edt_editor_mode_commands.h"
#include "edt_game_view_panel.h"
#include "edt_inspector_panel.h"
#include "edt_input_target.h"
#include "edt_agent_camera.h"
#include "edt_module_swap_gate.h"
#include "edt_play_commands.h"
#include "edt_play_preflight.h"
#include "edt_play_replay_commands.h"
#include "edt_play_input.h"
#include "edt_play_input_commands.h"
#include "edt_problems_panel.h"
#include "edt_runtime_commands.h"
#include "edt_scene_document.h"
#include "edt_scene_hierarchy_panel.h"
#include "edt_viewport_panel.h"
#include "edt_world_controller.h"
#include <snk/core/core_project_modules.h>
#include <snk/application/app_frame_control.h>
#include <snk/ecs/ecs_system.h>
#include <snk/editor/edt_editor_context.h>
#include <snk/project/prj_project.h>
#include <snk/project/prj_version.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/gui/gui_theme.h>
#include <snk/gui/gui_ui_font.h>
#include <imgui.h>
#include <algorithm>
#include <format>
#include <span>
#include <fstream>
#include <vector>
#include <utility>

edt::play_component::play_component(ports from)
	: m_ports(std::move(from))
{
	play_session_options options;
	options.input = m_ports.input_router;
	// user:// is the project's test profile; Play gets a fresh one of its own every start.
	if (const auto user_roots = m_ports.resources.mount_roots(res::tag::user); !user_roots.empty() && m_ports.project != nullptr) {
		options.profile_resources = &m_ports.resources;
		options.finish_user_writes = m_ports.finish_user_writes;
		options.play_profile = m_ports.project->play_profile_dir();
		options.editor_profile = user_roots;
	}
	if (m_ports.project != nullptr) options.project_root = m_ports.project->root;
	options.report_full_snapshot = m_ports.report_full_snapshot;
	if (m_ports.project != nullptr) options.breaks_file = m_ports.project->snk_dir() / "play_breaks.json";
	// The problems list, not a dialog: live mode reloads on every build, and a dialog each time would be in the way.
	// Never from inside the swap: the host refuses a revert while a reload runs, so it waits for the next UI frame.
	options.revert_module = [this](const std::string& module) {
		m_ports.layer.register_implicit("edt/revert_game_module", [this, module] {
			if (!m_play) return false;
			core::project_module_host* host = m_ports.module_host();
			m_play->run_revert(
				[&] {
					return host ? host->revert(module, m_ports.swap_gate.hooks())
						: core::reload_report{ core::reload_status::refused, "the editor did not load the project's modules" };
				},
				[&] {
					if (host) host->forget_revert(module);
				});
			return false;
		});
	};
	options.notify = [this](const std::string& message) {
		if (message.empty()) {
			m_ports.context.problems().clear("hot_reload");
			return;
		}
		problem item;
		item.severity = problem_severity::warning;
		item.message = message;
		item.notes = { "details: .cache/hot_reload/last_play_snapshot.json" };
		m_ports.context.problems().set("hot_reload", { std::move(item) });
	};
	options.restore_selection = [this](const selection& value) { return m_ports.hierarchy.select_path(value.path, value.target); };
	// The document changes once these land: Play would be built from the old one and the new one land under it.
	options.start_blocker = m_ports.start_blocker;
	options.each_frame = [this](const std::string& id, std::function<bool()> poll) { m_ports.layer.register_implicit(id, std::move(poll)); };
	options.preflight = [this] {
		play_preflight_services services;
		const ecs::system_factory* factory = m_ports.services.sfactory();
		services.systems = factory ? &factory->registry() : nullptr;
		services.descs = m_ports.services.descs();
		services.resources = m_ports.services.resources();
		services.assembler = m_ports.services.assembler();
		auto found = run_play_preflight(m_ports.level, services);
		m_ports.preflight.publish(m_ports.context.problems(), found);
		return found;
	};
	options.before_start = [this] {
		if (m_ports.before_start) m_ports.before_start();
		if (m_replay) m_replay->before_play_start();
	};
	options.before_worlds_go = [this](play_reason reason) { if (m_replay) m_replay->before_stop(reason); };
	options.paused_by_break = [this] { if (m_replay) m_replay->paused_by_break(); };
	options.breaks_are_off = [this] { return m_replay && m_replay->replaying(); };
	options.forget_runtime_entities = [this] {
		m_ports.game_view.forget_runtime_entities();
		m_ports.viewport.forget_runtime_entities();
	};
	m_play = std::make_unique<play_session>(m_ports.level, m_ports.services, m_ports.worlds, m_ports.context.selection(), m_ports.context.events(), std::move(options));
	m_ports.game_view.set_notice([this] {
		return m_play && m_play->reloading() ? std::format("Reloading... ({} resources)", m_play->reloading_resources()) : std::string{};
	});
	m_ports.game_view.set_banner([this] {
		const auto& pause = m_play ? m_play->paused_by() : std::nullopt;
		if (!pause) return std::string{};
		return std::format("Paused by the {} at frame {}: {}", play_reason_name(pause->by), pause->frame, pause->reason);
	});
	m_ports.swap_gate.set_play_hooks([this] {
		if (m_replay) m_replay->before_module_swap();
		if (m_play) m_play->before_module_swap();
	}, [this](const core::reload_report& report) {
		if (m_play) m_play->after_module_swap(report);
		if (m_modes) m_modes->after_module_swap();
	});

	create_replay();

	const auto locked = [this] { return m_ports.level.edits_locked(); };
	m_ports.hierarchy.set_edits_locked(locked);
	m_ports.inspector.set_edits_locked(locked);
	m_ports.viewport.set_edits_locked(locked);
}

edt::play_component::~play_component() = default;

namespace
{
	std::string hash_of_file(const std::filesystem::path& file)
	{
		std::ifstream in(file, std::ios::binary);
		if (!in) return {};
		edt::code_version_hasher hasher;
		std::vector<char> part(1024 * 1024);
		while (in) {
			in.read(part.data(), static_cast<std::streamsize>(part.size()));
			hasher.update(std::as_bytes(std::span{ part.data(), static_cast<std::size_t>(in.gcount()) }));
		}
		return hasher.finish();
	}
}

gs::recording_header edt::play_component::describe_run()
{
	gs::recording_header out;
	out.engine = prj::to_string(prj::current_engine_version());
	out.build = replay_build_name();
	out.project = m_ports.project->data.name;
	if (m_ports.level.level_tag.is_valid()) out.level = std::string{ m_ports.level.level_tag.view() };
	out.level_hash = m_ports.level_hash();
	if (m_ports.shown_language) out.language = m_ports.shown_language();
	if (const std::string* world = m_ports.level.active_world_name()) out.camera_world = *world;
	if (const core::project_module_host* host = m_ports.module_host()) {
		for (const prj::module_ref& module : m_ports.project->data.modules) {
			if (module.kind != prj::module_kind::runtime) continue;
			const auto library = host->loaded_library(module.name);
			if (!library) continue;
			const auto [hash, fresh] = m_module_hashes.try_emplace(*library);
			if (fresh) hash->second = hash_of_file(*library);
			out.modules.push_back({ module.name, hash->second });
		}
	}
	if (!out.level.empty() && m_ports.level.is_dirty()) {
		if (std::optional<std::string> text = m_ports.unsaved_level_text()) out.documents.push_back({ out.level, std::move(*text) });
		else out.not_recorded.push_back(std::format("the unsaved changes of the level '{}'", out.level));
	}
	return out;
}

void edt::play_component::create_replay()
{
	if (!m_ports.set_tape || !m_ports.input_router || !m_ports.project) return;
	play_replay::ports to{ .play = [this] { return m_play.get(); }, .contexts = [this] { return m_ports.services.ctx_manager.lock(); },
		.router = *m_ports.input_router, .set_tape = m_ports.set_tape, .unfinished = m_ports.unfinished,
		.person_types = [] { return ImGui::GetCurrentContext() && ImGui::GetIO().WantTextInput; }, .describe = [this] { return describe_run(); }, .open_level = m_ports.open_level,
		.activate_world = [this](const std::string& world) {
			const auto& names = m_ports.level.world_names;
			const auto it = std::ranges::find(names, world);
			if (it == names.end()) return false;
			const int index = static_cast<int>(it - names.begin());
			return index == m_ports.level.active_world_idx || m_ports.worlds.switch_to_world(index);
		},
		.each_frame = [this](const std::string& id, std::function<bool()> poll) { m_ports.layer.register_implicit(id, std::move(poll)); },
		.notify = [this](const std::string& message) {
			if (message.empty()) {
				m_ports.context.problems().clear("replay");
				return;
			}
			problem item;
			item.severity = problem_severity::warning;
			item.message = message;
			m_ports.context.problems().set("replay", { std::move(item) });
		},
		.set_language = m_ports.replay_language,
		.language_settled = m_ports.language_settled, .has_language = m_ports.has_language, .strings = m_ports.strings,
		.project_root = m_ports.project->root };
	m_replay = std::make_unique<play_replay>(std::move(to));
	// Play takes a changed file at once (hot reload), and nothing of it is in the recording.
	m_ports.resources.subscribe_changes(res::tag::default_protocol(), m_replay.get(), [this](std::span<const res::file_change> changes) {
		for (const res::file_change& change : changes) {
			if (m_replay && !change.is_directory) m_replay->mark(std::format("'{}' changed on the disk", change.tag.view()));
		}
	});
	m_replay_follows_play = m_ports.context.events().play_state_changed.subscribe([this](play_state state, play_reason reason) {
		if (m_replay) m_replay->on_play_state(state, reason);
	});
}

void edt::play_component::install(std::vector<registration>& out)
{
	// The Play menu and the agent's play.* (US-63-C, #491). The lambdas check m_play: shutdown() lets go of it before the
	// registrations of editor_system go.
	for (auto& command : register_play_commands(m_ports.context.actions(),
			{ .play = [this] { return m_play.get(); }, .person_is_editing = m_ports.person_is_editing,
				.replaying = [this] { return m_replay && m_replay->replaying(); }, .dialogs = &m_ports.context.dialogs(), .show_problems = [this] {
					m_ports.context.panels().set_open(m_ports.problems.get_id(), true);
					ImGui::SetWindowFocus(m_ports.problems.get_title().c_str());
				}, .log_filter = m_ports.log_filter })) {
		out.push_back(std::move(command));
	}
	if (m_replay) {
		for (auto& command : register_play_replay_commands(m_ports.context.actions(), { .replay = [this] { return m_replay.get(); },
				.project_root = m_ports.project->root, .dialogs = &m_ports.context.dialogs() })) {
			out.push_back(std::move(command));
		}
	}
	create_input(out);
	const auto play_set = [this]() -> scn::context_set* {
		const auto manager = m_ports.services.ctx_manager.lock();
		return manager ? manager->find_set(k_play_set) : nullptr;
	};
	// runtime.query / runtime.get (#552): the live entities of Play, read-only.
	for (auto& command : register_runtime_commands(m_ports.context.actions().commands(),
			{ .play = [this] { return m_play.get(); }, .play_set = play_set })) {
		out.push_back(std::move(command));
	}
	// world.events / input.actions (#605): the bus journal and the actions of Play, read-only.
	for (auto& command : register_bus_commands(m_ports.context.actions().commands(),
			{ .play = [this] { return m_play.get(); }, .play_set = play_set,
				.input = [this]() -> const inp::input_router* { return m_ports.input_router; } })) {
		out.push_back(std::move(command));
	}
	// app.advance / app.resume step the editor's whole frame loop: an agent gets them only during Play.
	if (m_ports.frame_commands != nullptr && m_ports.frame_control != nullptr) {
		play_frame_commands frame_commands = register_play_frame_commands(*m_ports.frame_commands,
			m_ports.context.actions().commands(), *m_ports.frame_control, [this] { return m_play && m_play->active(); },
			m_ports.context.events());
		out.push_back(std::move(frame_commands.commands.advance));
		out.push_back(std::move(frame_commands.commands.resume));
		m_play_hold_release = std::move(frame_commands.release_on_stop);
	}

	// Game mode (#294): F11 / View > Game Mode / editor.mode.toggle. The layer draws the Game view full-window instead
	// of the dockspace; the docked panel keeps its open state, so editor mode is drawn exactly as without it.
	// Headless (set by init before this): no layout, so a Stop leaves the mode alone.
	m_modes = std::make_unique<editor_mode_controller>(*m_play, m_ports.context.events(), !m_ports.context.actions().commands().headless());
	for (auto& command : register_editor_mode_commands(m_ports.context.actions(), { .modes = [this] { return m_modes.get(); },
			.play = [this] { return m_play.get(); }, .person_is_editing = m_ports.person_is_editing,
			.agent_mode_of = m_ports.agent_mode_of })) {
		out.push_back(std::move(command));
	}
	m_ports.layer.set_game_layout([this] { return m_modes && m_modes->mode() == editor_mode::game; },
		[this] {
			m_ports.viewport.suspend_camera();
			m_ports.game_view.render_fullscreen();
		},
		is_game_mode_shortcut,
		[this] { m_ports.game_view.bind_fullscreen_input(); });
	m_mode_changed = m_ports.context.events().editor_mode_changed.subscribe([this](editor_mode mode) {
		if (mode == editor_mode::editor) m_ports.viewport.resume_camera();
	});
}

void edt::play_component::shutdown(bool context_alive)
{
	m_mode_changed.disconnect();
	m_modes.reset();
	if (!m_play) return;
	// Stop brings the level back and reports through the context: only while the context is there.
	if (context_alive) {
		m_play.reset();
	} else {
		m_play->abandon();
		if (m_replay) m_replay->abandon();
		if (m_input) m_input->stop("the editor is closing");
	}
	m_replay_follows_play.disconnect();
	if (m_replay && context_alive) m_ports.resources.unsubscribe_changes(m_replay.get());
	m_input_session_closed.disconnect();
	m_input_play_changed.disconnect();
	m_input.reset();
	m_replay.reset();
}

void edt::play_component::create_input(std::vector<registration>& out)
{
	if (!m_ports.input_router) return;
	m_input = std::make_unique<play_input>(play_input::ports{ .router = *m_ports.input_router,
		.target = [this]() -> std::optional<std::string> {
			if (!m_play || m_play->state() != play_state::playing || (m_replay && m_replay->replaying())) return std::nullopt;
			const auto target = active_play_input_target(m_ports.services, m_ports.level);
			return target ? std::optional{ target->context } : std::nullopt;
		},
		.picture = [this]() -> std::optional<glm::ivec2> {
			if (!m_ports.game_view.capture_target(agent_camera::now_seconds())) return std::nullopt;
			return m_ports.game_view.picture_size();
		},
		.person_acted = [this] {
			const bool game = m_ports.game_view.take_person_acted();
			const bool scene = m_ports.viewport.take_person_acted();
			return game || scene;
		} });
	m_ports.game_view.set_note([this] { return m_input && m_input->shown() ? std::string{ "An agent is playing the game" } : std::string{}; });
	m_input_play_changed = m_ports.context.events().play_state_changed.subscribe([this](play_state state, play_reason reason) {
		const play_state was = std::exchange(m_input_saw, state);
		if (!m_input) return;
		if (state == play_state::playing) {
			// A Play the person starts gives the agents their turn back.
			if (was == play_state::stopped && reason == play_reason::user) m_input->allow_again();
		} else if (reason == play_reason::user) {
			m_input->take_over("the person paused or stopped Play");
		} else {
			// At once: a Stop and a Start in one frame must not carry the steps into the new worlds.
			m_input->stop("Play stopped or paused");
		}
	});
	m_input_session_closed = m_ports.context.events().agent_session_closed.subscribe([this](const std::string& session) {
		if (m_input && m_input->session() == session) m_input->stop("the agent went away");
	});
	out.push_back(register_play_input_command(m_ports.context.actions(), { .input = *m_input, .jobs = m_ports.context.jobs(),
		.events = &m_ports.context.events(),
		.refusal = [this]() -> std::optional<std::string> {
			if (!m_play || m_play->state() != play_state::playing) return std::string{ "Play is not running" };
			if (m_replay && m_replay->replaying()) return std::string{ "a replay drives Play" };
			if (m_ports.frame_control && m_ports.frame_control->holding()) return std::string{ "app.advance holds the game's time: app.resume first" };
			return m_ports.input_refusal ? m_ports.input_refusal() : std::string{ "nothing may send input to the game here" };
		},
		.follow = [this] {
			m_ports.layer.register_implicit("edt/play_input", [this] { return m_input && m_input->tick(); });
		} }));
}

void edt::play_component::draw_status() const
{
	// Stopped: nothing at all, so the menu bar is what it is without Play.
	if (!m_play || !m_play->active()) return;
	const bool paused = m_play->state() == play_state::paused;
	const gui::theme_semantic_colors& colors = m_ports.context.colors();
	std::string text = paused ? "Play: paused" : "Play: playing";
	if (m_replay && m_replay->replaying()) {
		const play_replay::replay_state replay = m_replay->state();
		text = std::format("Play: replay {}/{}", replay.frames, replay.frames_total);
	} else if (m_replay && m_replay->recording()) {
		text += ", recording";
	}
	if (m_input && m_input->shown()) text += ", an agent is playing";
	const ImVec4& color = paused ? colors.warning : colors.success;
	if (gui::ui_font_has_icons()) {
		ImGui::TextColored(color, "%s %s", paused ? gui::icon::pause : gui::icon::play, text.c_str());
	} else {
		ImGui::TextColored(color, "%s", text.c_str());
	}
}
