#include "edt_viewport_pick_apply.h"
#include "edt_panels_component.h"
#include "edt_level_controller.h"
#include "edt_placement.h"
#include "edt_agent_camera.h"
#include "edt_asset_browser_panel.h"
#include "edt_blackboard_panel.h"
#include "edt_build_settings_panel.h"
#include "edt_code_commands.h"
#include "edt_code_section.h"
#include "edt_console_panel.h"
#include "edt_game_view_panel.h"
#include "edt_git_panel.h"
#include "edt_game_settings_panel.h"
#include "edt_input_actions_panel.h"
#include "edt_project_settings_panel.h"
#include "edt_input_target.h"
#include "edt_inspector_panel.h"
#include "edt_override_edit.h"
#include "edt_problems_component.h"
#include "edt_problems_panel.h"
#include "edt_scene_document.h"
#include "edt_scene_editor.h"
#include "edt_scene_hierarchy_panel.h"
#include "edt_shape_request.h"
#include "edt_thumbnail_cache.h"
#include "edt_thumbnail_service.h"
#include "edt_ui_probe.h"
#include "edt_viewport_panel.h"
#include <snk/editor/edt_selection_service.h>
#include "edt_world_controller.h"
#include "edt_history_memory.h"
#include "edt_metrics_panel.h"
#include "edt_task_list_panel.h"
#include "edt_world_systems_panel.h"
#include <snk/common/logger/engine_log.h>
#include <snk/config/cfg_variables.h>
#include <snk/editor/edt_editor_context.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/editor/edt_panel_registry.h>
#include <snk/gui/gui_system.h>
#include <snk/platform/plt_shell_open.h>
#include <snk/project/prj_project.h>
#include <snk/render/rnd_capture_service.h>
#include <snk/render/texture/rnd_render_targets.h>
#include <boost/json/value.hpp>
#include <snk/render/rnd_render_system.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_world.h>
#include <glm/vec3.hpp>
#include <chrono>
#include <imgui.h>
#include <format>
#include <span>
#include <utility>

namespace
{
	// Opens the Game view at startup (automation); otherwise it is toggled from the View menu.
	CFG_VAR_DEF_BOOL(cfg_show_game_view, "editor/show_game_view", false);
	// Logs the screen rectangle of the probed items (Editor/UiProbe), so a headless smoke script finds one by name.
	CFG_VAR_DEF_BOOL(cfg_ui_probe, "editor/ui_probe", false);
}

edt::panels_component::panels_component(ports from)
	: m_ports(std::move(from))
{
	if (cfg_ui_probe)
		m_ui_probe = std::make_shared<edt::ui_probe>();
	m_hierarchy = std::make_shared<scene_hierarchy_panel>();
	m_hierarchy->set_ui_probe(m_ui_probe);
	m_inspector = std::make_shared<inspector_panel>();
	m_inspector->set_inspector_registry(&m_ports.context.inspectors());
	m_console = std::make_shared<console_panel>();
	m_asset_browser = std::make_shared<asset_browser_panel>();
	m_asset_browser->set_layers(m_ports.resources.get_resource_layers());
	m_asset_browser->set_asset_kinds(&m_ports.context.asset_kinds());
	m_thumbnails = make_thumbnail_service();
	m_asset_browser->set_thumbnails(m_thumbnails.get());
	m_asset_browser->set_ui_probe(m_ui_probe);
	if (const project_settings::ports& settings = m_ports.project_settings; settings.start_level) {
		m_asset_browser->set_start_level_port({ settings.start_level, [settings](const std::string& tag) {
			project_settings::model manifest{ settings };
			manifest.reload();
			return manifest.set_start_level(tag);
		} });
	}
	if (const auto code_roots = m_ports.resources.mount_roots(prj::k_code_protocol); !code_roots.empty()) {
		code_actions actions{ m_ports.resources, code_tree_model{ code_roots.back() },
			[](const std::filesystem::path& file) { return platform::open_in_shell(file); } };
		m_asset_browser->set_code_section(std::make_shared<code_section>(m_ports.resources, std::move(actions)));
	}
	if (m_ports.capture_log) {
		auto console_weak = std::weak_ptr<console_panel>(m_console);
		m_log_sink = engine::add_log_sink([console_weak](std::string_view category, engine::log_level level, std::string_view message) {
			auto panel = console_weak.lock();
			if (!panel) return;
			edt::log_level edt_level = edt::log_level::info;
			if (level == engine::log_level::warn)  edt_level = edt::log_level::warning;
			if (level == engine::log_level::error) edt_level = edt::log_level::error;
			panel->add_log(edt_level, std::format("[{}] {}", category, message));
		});
	}

	m_inspector->set_desc_source([this] { return m_ports.services.descs(); });
	m_inspector->set_asset_source(m_ports.asset_catalog);
	{
		// One composed view of the instances for the inspector and the hierarchy; edits and pushes invalidate it.
		auto view_cache = std::make_shared<override_edit::view_cache>(m_ports.services, m_ports.state);
		m_inspector->set_view_cache(view_cache);
		m_hierarchy->set_view_cache(std::move(view_cache));
	}
	// "Changed by agent" (AI_INTEGRATION.md §3.4): nodes of the active world an agent's edits changed, not saved or accepted.
	const auto changed_by_agent = [this](std::uint64_t node_id) {
		return m_ports.state.has_active_world()
			&& m_ports.state.agent_changes().contains({ static_cast<std::size_t>(m_ports.state.active_world_idx), node_id });
	};
	m_hierarchy->set_agent_marks(changed_by_agent);
	m_inspector->set_agent_marks(changed_by_agent);

	m_viewport = std::make_shared<viewport_panel>(m_ports.rnd, m_ports.gui);
	m_viewport->set_ui_probe(m_ui_probe);
	m_viewport->set_registry_getter([this]() -> entt::registry* { return view_registry(m_ports.services, m_ports.state); });
	m_viewport->set_agent_camera(m_ports.agent);
	m_viewport->set_input_router(m_ports.input_router, [this] { return active_input_target(m_ports.services, m_ports.state); });
	m_viewport->set_on_asset_dropped([this](const std::string& res_rel_path, const std::optional<pick_point>& under_mouse) {
		if (!m_ports.state.editor_tag.is_valid()) return;
		const res::tag tag = res::tag::make(res_rel_path);
		entt::registry* world = view_registry(m_ports.services, m_ports.state);
		if (world && under_mouse) {
			if (const auto position = placement_position(*world, *under_mouse)) m_ports.level_ctrl.set_drop_position(tag, *position);
		}
		m_ports.context.asset_kinds().drop_into_scene(m_ports.context, tag);
	});
	wire_placement();
	wire_scene_callbacks();
	if (m_ports.memory) {
		m_memory = m_ports.memory->add("editor", [this](ds::memory_rows& rows) {
			const thumbnail_service::held_pixels waiting = m_thumbnails->waiting_pixels();
			rows.cpu("thumbnails to upload", waiting.bytes, waiting.count);
			report_history_memory(m_ports.context.documents(), rows);
		});
	}
}

edt::panels_component::~panels_component()
{
	if (m_inspector) m_inspector->set_on_node_preview(nullptr);
	m_ports.scene.placement = nullptr;
	m_ports.level_ctrl.on_asset_added = nullptr;
	if (m_asset_browser)
		m_asset_browser->set_thumbnails(nullptr);
}

namespace {

// The cache a thumbnail job was started with, for the decode port that runs inside it on the worker: the job must not look
// at the panels' current cache, which may be another project's by then.
class bound_thumbnail_cache
{
public:
	explicit bound_thumbnail_cache(std::shared_ptr<edt::thumbnail_disk_cache> cache) { slot() = std::move(cache); }
	~bound_thumbnail_cache() { slot().reset(); }
	bound_thumbnail_cache(const bound_thumbnail_cache&) = delete;
	bound_thumbnail_cache& operator=(const bound_thumbnail_cache&) = delete;
	static const std::shared_ptr<edt::thumbnail_disk_cache>& current() { return slot(); }

private:
	static std::shared_ptr<edt::thumbnail_disk_cache>& slot()
	{
		thread_local std::shared_ptr<edt::thumbnail_disk_cache> cache;
		return cache;
	}
};

}

std::unique_ptr<edt::thumbnail_service> edt::panels_component::make_thumbnail_service()
{
	thumbnail_service::ports ports;
	ports.dispatch = [this](std::function<thumbnail_decoded()> work, std::function<void(thumbnail_decoded)> done) {
		m_ports.context.jobs().start(ds::lane::compute, { "Thumbnail", "thumbnail", false }, m_thumbnail_jobs,
			[work = std::move(work), cache = refresh_thumbnail_cache()](ds::task_context&) -> thumbnail_decoded {
				const bound_thumbnail_cache bound(cache);
				return work();
			},
			[done = std::move(done)](ds::task_result<thumbnail_decoded>& result) {
				if (result.ok())
					done(std::move(*result.value));
				else
					done(thumbnail_decoded{ std::nullopt, result.error });
			});
	};
	ports.stat = &stat_asset_file;
	ports.decode = [](const std::filesystem::path& root, const std::filesystem::path& relative) {
		const std::shared_ptr<thumbnail_disk_cache>& cache = bound_thumbnail_cache::current();
		if (!cache || !cache->is_open())
			return decode_thumbnail_file(root, relative);
		return cache->load_or_decode(root, relative,
			[](const std::filesystem::path& layer, const std::filesystem::path& file, std::optional<platform::beneath::file_stamp>& stamp) {
				return decode_thumbnail_file(layer, file, stamp);
			});
	};
	ports.upload = [this](const std::string& key, const thumbnail_pixels& pixels) -> std::uint64_t {
		auto* backend = m_ports.gui.get_backend_interface();
		if (!backend)
			return 0;
		auto& textures = m_ports.rnd.get_texture_manager();
		const res::tag tag{ key };
		const auto id = textures.generate(tag, { pixels.width, pixels.height }, rnd::driver::texture_header::TYPE::RGBA8, pixels.rgba);
		if (!id.is_valid())
			return 0;
		const auto handle = textures.binding(id).handle;
		if (!handle) {
			textures.remove(tag);
			return 0;
		}
		const ImTextureID imgui_id = backend->to_imgui(handle);
		if (imgui_id == 0)
			textures.remove(tag);
		return imgui_id;
	};
	ports.release = [this](const std::string& key) {
		m_ports.rnd.get_texture_manager().remove(res::tag{ key });
	};
	ports.now = [] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
	ports.frame = [this] { refresh_thumbnail_cache(); };
	return std::make_unique<thumbnail_service>(std::move(ports));
}

std::shared_ptr<edt::thumbnail_disk_cache> edt::panels_component::refresh_thumbnail_cache()
{
	const std::optional<std::filesystem::path> dir = thumbnail_cache_location(
		m_ports.project_cache_dir ? m_ports.project_cache_dir() : std::nullopt, m_ports.project_trusted && m_ports.project_trusted());
	if (!dir || (m_thumbnail_cache && m_thumbnail_cache_root != *dir)) {
		if (m_thumbnail_cache)
			m_thumbnail_cache->close();
		m_thumbnail_cache.reset();
		m_thumbnail_cache_root.clear();
	}
	if (!dir)
		return nullptr;
	if (!m_thumbnail_cache) {
		m_thumbnail_cache = std::make_shared<thumbnail_disk_cache>(*dir);
		m_thumbnail_cache_root = *dir;
	}
	const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
	constexpr double k_prune_lapse_seconds = 600;
	const bool pruning = m_thumbnail_prune_running && *m_thumbnail_prune_running && now - m_thumbnail_prune_started < k_prune_lapse_seconds;
	if (!pruning && m_thumbnail_cache->prune_due()) {
		m_thumbnail_prune_running = std::make_shared<std::atomic<bool>>(true);
		m_thumbnail_prune_started = now;
		m_ports.context.jobs().start(ds::lane::io, { "Thumbnail cache", "thumbnail_cache", false }, m_thumbnail_jobs,
			[cache = m_thumbnail_cache, running = m_thumbnail_prune_running](ds::task_context&) -> std::size_t {
				const std::size_t removed = cache->prune();
				*running = false;
				return removed;
			},
			[](ds::task_result<std::size_t>&) {});
	}
	return m_thumbnail_cache;
}

void edt::panels_component::wire_placement()
{
	m_ports.scene.placement = [this]() -> std::optional<glm::vec3> {
		entt::registry* world = view_registry(m_ports.services, m_ports.state);
		const std::optional<pick_point>& view = m_viewport->view_point();
		return world && view ? placement_position(*world, *view) : std::nullopt;
	};
	m_ports.level_ctrl.on_asset_added = [this](std::uint64_t node_id) {
		m_fit.reset();
		if (auto node = fit_of(m_ports.state, node_id)) m_fit = pending_fit{ std::move(*node) };
	};
	m_viewport->set_on_world_drawn([this](entt::registry& world, const pick_point& view) { fit_added_node(world, view); });
}

void edt::panels_component::fit_added_node(const entt::registry& world, const pick_point& view)
{
	// The world matrices are written by the frames after the node was made; a geometry may take some more to load.
	constexpr int first_frame = 2;
	constexpr int last_frame = 600;
	if (!m_fit) return;
	if (!fit_still_wanted(m_fit->node, m_ports.state)) {
		m_fit.reset();
		return;
	}
	if (++m_fit->frames < first_frame) return;
	const std::optional<ds::aabb3> bounds = node_bounds(world, m_fit->node.node_id);
	if (!bounds) {
		if (m_fit->frames >= last_frame) m_fit.reset();
		return;
	}
	const node_fit fit = std::move(m_fit->node);
	m_fit.reset();
	if (const auto moved = fitted_position(*bounds, fit.position, view)) m_ports.scene.move_node(fit.node_id, *moved);
}

void edt::panels_component::wire_scene_callbacks()
{
	m_hierarchy->set_on_world_changed([this](int idx) {
		// A refused switch leaves the old world active: resync the tab and the panels to it.
		if (!m_ports.worlds.switch_to_world(idx) && m_ports.worlds.on_world_switched)
			m_ports.worlds.on_world_switched(m_ports.state.active_world_idx);
	});
	m_hierarchy->set_on_create_world([this](const std::string& name) {
		m_ports.worlds.create_world(name);
	});
	m_hierarchy->set_on_create_node([this](const std::string& type_name) {
		m_ports.scene.create_entity(type_name);
	});
	m_hierarchy->set_on_add_shape([this](const mesh::shape_request& request) {
		const std::string* world = m_ports.state.active_world_name();
		if (!world) return;
		mesh::shape_request placed = request;
		if (placed.parent.empty() && m_ports.scene.placement) placed.position = m_ports.scene.placement();
		if (const std::string error = run_shape_request(m_ports.context.actions(), *world, placed); !error.empty()) {
			egLOG_WARN("editor/shape", "Add shape failed: {}", error);
			m_ports.context.dialogs().message(message_level::error, std::format("The shape was not added:\n{}", error));
		}
	});
	m_hierarchy->set_on_delete_node([this](uint64_t node_id) {
		m_ports.scene.delete_entity(node_id);
	});
	m_hierarchy->set_on_delete_nodes([this](const std::vector<uint64_t>& node_ids) {
		m_ports.scene.delete_entities(node_ids);
	});
	m_hierarchy->set_on_rename_node([this](const std::string& /*old_name*/, const std::string& /*new_name*/) {
		m_ports.state.commit("Rename node");
	});
	m_hierarchy->set_on_duplicate_node([this](uint64_t node_id) {
		m_ports.scene.duplicate_entity(node_id);
	});
	m_hierarchy->set_on_duplicate_nodes([this](const std::vector<uint64_t>& node_ids) {
		m_ports.scene.duplicate_entities(node_ids);
	});
	m_hierarchy->set_on_reparent_node([this](uint64_t node_id, uint64_t new_parent_id, int insert_index) {
		m_ports.scene.reparent_entity(node_id, new_parent_id, insert_index);
	});

	m_inspector->set_on_node_preview([this](const scn::prefab_desc::prefab_node& node, bool transform, std::vector<std::string> components) {
		m_ports.state.preview(node, transform, std::move(components));
	});

	m_viewport->set_on_pick([this](const viewport_pick& pick) {
		apply_viewport_pick(*m_hierarchy, m_ports.context.selection(), pick);
	});
	m_viewport->set_selected_nodes([this] { return m_hierarchy->selected_node_ids(); });
	m_viewport->set_on_ui_moved([this](std::span<const moved_element> moved) {
		return m_ports.scene.on_ui_moved(moved);
	});
	m_viewport->set_on_light_changed([this](const light_change& change) {
		return m_ports.scene.on_light_changed(change);
	});
	m_viewport->set_on_transform_committed(
		[this](std::span<const uint64_t> path, glm::vec3 pos, glm::vec3 rot, glm::vec3 scale) {
			m_ports.scene.on_transform_committed(path, pos, rot, scale);
		});
}

void edt::panels_component::add(std::vector<registration>& out, const std::shared_ptr<panel_base>& panel, dock_slot slot, bool open_by_default)
{
	out.push_back(m_ports.context.panels().add({
		.id = panel->get_id(), .title = panel->get_title(), .slot = slot, .open_by_default = open_by_default, .panel = panel }));
}

void edt::panels_component::install(std::vector<registration>& out, const std::function<void()>& after_assets)
{
	add(out, m_hierarchy, dock_slot::left, true);
	add(out, m_inspector, dock_slot::right, true);
	add(out, m_viewport, dock_slot::center, true);
	m_game_view = std::make_shared<game_view_panel>(m_ports.rnd, m_ports.gui);
	// The views show the set "play" while Play runs (view_set), the level otherwise.
	m_game_view->set_registry_getter([this]() -> entt::registry* { return view_registry(m_ports.services, m_ports.state); });
	m_game_view->set_world_name_getter([this] {
		const std::string* name = m_ports.state.active_world_name();
		return name ? *name : std::string{};
	});
	m_game_view->set_all_registries([this](const game_view_panel::registry_visitor& visit) {
		if (scn::context_set* set = view_set(m_ports.services)) {
			set->for_each([&visit](scn::world_context& world) { visit(world.state()); });
		}
	});
	m_game_view->set_input_router(m_ports.input_router, [this] { return active_play_input_target(m_ports.services, m_ports.state); });
	add(out, m_game_view, dock_slot::center, cfg_show_game_view);
	// viewport.capture names the two views by what the panels show; the engine knows only these ids.
	if (m_ports.capture != nullptr) {
		rnd::capture_service& capture = *m_ports.capture;
		out.push_back(capture.add_target("scene", [this] {
			return m_ports.rnd.get_render_targets().current(viewport_panel::render_target_tag());
		}));
		// The agent's camera renders on demand: a capture of a sleeping one wakes it and finds no image yet (the next one does).
		if (m_ports.agent != nullptr) {
			out.push_back(capture.add_target("agent", [this] {
				const double now = agent_camera::now_seconds();
				if (!m_ports.agent->renders(now)) {
					m_ports.agent->wake(now);
					return rnd::driver::texture_handle{};
				}
				if (!m_ports.agent->pose_rendered()) return rnd::driver::texture_handle{};
				return m_ports.rnd.get_render_targets().current(res::tag(res::tag::memory, agent_camera::k_target_names[0]));
			}, [this] { return m_ports.agent->has_world() && !m_ports.agent->pose_rendered(); }));
		}
		out.push_back(capture.add_target("game", [this] {
			const auto target = m_game_view->capture_target(agent_camera::now_seconds());
			return target ? m_ports.rnd.get_render_targets().current(*target) : rnd::driver::texture_handle{};
		}, [this] { return m_game_view->capture_coming(agent_camera::now_seconds()); }));
	}
	add(out, m_console, dock_slot::bottom_right, true);
	const std::optional<std::filesystem::path> root = m_ports.project_root();
	m_problems_panel = std::make_shared<problems_panel>(m_ports.context.problems(), root ? *root : std::filesystem::path{});
	m_ports.problems.wire(*m_problems_panel);
	add(out, m_problems_panel, dock_slot::bottom_right, true);
	m_blackboard = std::make_shared<blackboard_panel>();
	m_blackboard->set_manager_getter([this] { return m_ports.services.ctx_manager.lock(); });
	add(out, m_blackboard, dock_slot::bottom_right, false);
	m_input_actions = std::make_shared<input_actions_panel>();
	m_input_actions->set_actions_getter(m_ports.input_actions);
	add(out, m_input_actions, dock_slot::bottom_right, false);
	m_game_settings = std::make_shared<game_settings_panel>();
	m_game_settings->set_registry_getter(m_ports.game_settings);
	m_game_settings->set_user_file_probe(m_ports.game_settings_file);
	add(out, m_game_settings, dock_slot::bottom_right, false);
	add(out, m_asset_browser, dock_slot::bottom_left, true);
	after_assets();
	m_build_settings = std::make_shared<build_settings_panel>(m_ports.project_root, m_ports.default_configuration, m_ports.manual_build_running);
	m_build_settings->set_stop_background(m_ports.stop_live_build);
	add(out, m_build_settings, dock_slot::floating, false);
	m_project_settings = std::make_shared<project_settings_panel>(m_ports.project_settings, m_ports.asset_catalog);
	add(out, m_project_settings, dock_slot::floating, false);
	// #456: through the vcs.* commands as the person's calls; closed by default, so it reads nothing until opened.
	git_panel_model::ports git_ports;
	git_ports.invoke = [this](std::string_view id, boost::json::value args) { return m_ports.context.actions().invoke(id, args); };
	git_ports.cancel = [this](std::uint64_t job) { return m_ports.context.jobs().cancel(job); };
	m_git = std::make_shared<git_panel>(m_ports.context.events(), std::move(git_ports), m_ports.context.dialogs(), m_ports.resources);
	add(out, m_git, dock_slot::right, false);
	world_systems_model::ports systems_ports;
	systems_ports.invoke = [this](std::string_view id, boost::json::value args) { return m_ports.context.actions().invoke(id, args); };
	systems_ports.playing = m_ports.play_active;
	m_world_systems = std::make_shared<world_systems_panel>(m_ports.context.events(), std::move(systems_ports));
	add(out, m_world_systems, dock_slot::right, false);
	m_metrics = std::make_shared<metrics_panel>(
		[this](std::string_view id, boost::json::value args) { return m_ports.context.actions().invoke(id, args); });
	add(out, m_metrics, dock_slot::bottom_right, false);
	task_list_model::ports task_ports;
	task_ports.invoke = [this](std::string_view id, boost::json::value args) { return m_ports.context.actions().invoke(id, args); };
	task_ports.tasks = [this] { return m_ports.context.tasks().snapshot(); };
	add(out, std::make_shared<task_list_panel>(std::move(task_ports)), dock_slot::bottom_right, false);
}
