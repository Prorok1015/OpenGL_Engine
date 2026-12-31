#pragma once
#include "../settings/edt_project_settings.h"
#include "edt_timeline_settings.h"
#include "edt_world_problems.h"
#include "edt_desc_problems.h"
#include "edt_play_preflight.h"
#include "edt_desc_file_commands.h"
#include "edt_document_tabs.h"
#include "edt_version_notice.h"
#include "edt_project_trust_service.h"
#include "../modeller/edt_modeller_settings.h"
#include <snk/command/cmd_log_commands.h>
#include <snk/command/cmd_types.h>
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <snk/resource/resources/res_resource_handle.hpp>
#include "edt_agent_camera.h"
#include "edt_preview_language.h"
#include "../localization/edt_strings_component.h"
#include "edt_editor_camera.h"
#include "edt_scene_document.h"
#include <snk/editor/edt_editor_services.h>
#include "edt_scene_editor.h"
#include "edt_world_controller.h"
#include "edt_level_controller.h"
#include "edt_migration_startup.h"
#include "edt_module_swap_gate.h"
#include <snk/common/ds/ds_store.hpp>
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/common/logger/engine_log_sinks.h>
#include <snk/scene/level/scn_start_level.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/editor/edt_registration.h>
#include "../search/edt_search_offers.h"
#include <vector>

// Forward declarations — full types only needed in .cpp
namespace desc { class desc_system; class desc_base; }
namespace res  { class resource_system; class file_desc_binary_hash_cache; }
namespace rnd  { class render_system; class text_services; }
namespace gui  { class gui_system; }
namespace scn  { class ecs_assembler; class level_desc; }
namespace ecs  { class system_factory; }
namespace inp  { class input_router; }
namespace cmd  { class command_registry; }

namespace prj { struct project_context; }
namespace core { class project_module_host; }

namespace edt {
	class asset_component;
	class panels_component;
	class problems_component;
	class level_load_component;
	class game_layer_component;
	class asset_database;
	class agent_server;
	class agent_access;
	class agent_component;
	class agent_ui_component;
	class theme_settings_component;
	class reveal_highlight;
	class search_popup;
	class autosave_component;
	class autosave_recovery;
	class file_menu_component;
	class help_pages;
	class game_build_component;
	class game_package_component;
	class project_upgrade;
	class module_problem_publisher;
	class project_trust_service;
	class startup_component;
	class vcs_component;
	class migration_component;
	struct journal_offer;
	class live_mode_component;
	class play_component;
	class editor_context;
	class editor_layer;
	class asset_open_component;
	class audio_component;
	class import_component;
	class scene_hierarchy_panel;
	class inspector_panel;
	class viewport_panel;
	class game_view_panel;
	class console_panel;
	class problems_panel;
	class blackboard_panel;
	class input_actions_panel;
	class build_settings_panel;
	class git_panel;
	class world_systems_panel;
	class asset_browser_panel;
	class prefab_editor_component;
	class modeller_component;
	class shader_editor_component;
	class shape_parameters_component;
	class particle_preview_component;
	class timeline_preview_component;
	class play_session;
	class editor_mode_controller;
	class level_disk_banner;

	class editor_system
	{
	public:
		editor_system(desc::desc_system& desc_system, res::resource_system& res_sys, rnd::render_system& rnd_sys, gui::gui_system& gui_sys);
		// Closes the prefab preview and releases the scene document in the editor_context before its members die.
		~editor_system();

		void init(ds::app_data_storage& inp_sys);

		// Created in init() and owned by the app_data_storage; null before init().
		editor_context* context() const { return m_context; }
		// The prefab editor (tests drive its close/apply/open flows through it).
		prefab_editor_component& prefab_editor() const { return *m_prefab; }
		// The publishers of Problems (tests run their part of the frame hook).
		problems_component& problems() const { return *m_problems; }
		modeller_component& modeller() const { return *m_modeller; }
		asset_open_component& asset_open() const { return *m_asset_open; }
		// What the strip of document tabs shows now (tests read the real file menu's wiring through it).
		std::vector<document_tab> document_tabs_now() const;
		shader_editor_component& shader_editor() const { return *m_shader_editor; }
		play_session* play() const { return m_play; }

		// False (and nothing changes) when the file is there but is not a level: loading, say, a material as a level
		// would assert in the desc adapter.
		bool begin_level_load(const res::tag& level_tag);
		// True from begin_level_load until the level is loaded, failed or cancelled. The document still belongs to the
		// level it had before; only a successful load makes it the new one.
		bool level_load_in_progress() const;
		// The level file the document belongs to (empty for an untitled one); not the one being loaded.
		const res::tag& current_level_tag() const { return m_state.level_tag; }
		// The working copy the document's level is read from (`memory://editor/loading/<n>/<name>.desc`).
		const res::tag& current_editor_tag() const { return m_state.editor_tag; }
		// The level file hot reload follows (empty while a load runs).
		const res::tag& watched_level_tag() const { return m_level_ctrl.watched_tag(); }

		// The headless `ui` stage: the per-frame callbacks (level/asset loads, dialogs, progress windows, next-frame
		// work) without the dockspace and the panels. They still use ImGui: call inside gui_system::run_without_drawing.
		void run_implicit_callbacks();
		// Live mode's frame (#445): the `editor_live` frame stage, after the job pump.
		void tick_live_mode();
		// Once a frame: a loaded level waits for the loads it started before "level loaded" and the exit (#669); a check of the
		// level file that had to wait and the queued actions of its banner run here (#1188).
		void tick_level_settle();
		// What a row of Problems (double click, Enter, "Go to") leads to: its node selected in its world, or its file
		// opened when an asset kind opens it; nothing for a node that is gone or a level that is not open (#596).
		void go_to_problem(const std::string& source, const problem& item);
		// The repository watcher's frame (#485): the `editor_vcs` frame stage, see vcs_component::tick.
		void tick_repository_watcher();
		// The source "assets" of Problems follows the asset database: the `editor_assets` frame stage.
		void tick_asset_problems();
		// The cache of checked binary files (EPIC-79 section 7) written at most every 5 s: the `editor_assets` frame stage.
		void tick_desc_binary_cache();
		// Autosave of the dirty documents (#1186): the `editor_autosave` frame stage.
		void tick_autosave();
		// After the render pass of a frame: the agent camera counts a picture only from a pass that ran after its pose and viewport were set.
		void note_frame_rendered() { m_agent_camera.note_frame_rendered(); }
		// A person is in the middle of an edit: an active ImGui item other than a text field that only has the
		// keyboard, a value the inspector has not committed yet, a gizmo ring being dragged. An agent's edit waits.
		bool person_is_editing() const;
		// The application's loop has ended (editor::leave_application).
		void leave_application();
		// See editor::replay_exit_code.
		int replay_exit_code() const;

	private:
		static constexpr int k_exit_replay_matched = 0;
		static constexpr int k_exit_replay_diverged = 1;
		static constexpr int k_exit_replay_refused = 2;
		editor_context* m_context = nullptr;
		// The context is registered after this system, so a storage that is torn down without editor_term() destroys
		// it first: the destructor reaches it through this, never through m_context.
		std::weak_ptr<editor_context> m_context_alive;

		// The engine services the controllers, the documents and the editor_context work through; filled in init().
		// Declared before everything that refers to it, so it is destroyed after all of it. Document reloads never touch it.
		editor_services m_services;

		// The level being edited; the controllers share it. The documents of the editor_context refer to it.
		scene_document m_state;

		// Controllers
		scene_editor m_scene_editor;
		world_controller m_world_ctrl;
		level_controller m_level_ctrl;

		// Services (not owned): the base ones, for the importer, the exporter and the editor's assets. The game data
		// goes through m_services.
		desc::desc_system&    desc_system;
		res::resource_system& m_res;
		// fnt::register_font_support ran on m_res (SNK_HAS_FREETYPE, #1652): the destructor takes it away.
		bool m_font_support = false;
		// Its glyph rasterizer was set by init (SNK_HAS_FREETYPE, #1653): the destructor takes it away before the font support.
		rnd::text_services* m_glyph_services = nullptr;
		rnd::render_system&   m_rnd;
		gui::gui_system&      m_gui;

		// Input
		inp::input_router* m_input_router = nullptr;

		// Import/export (the decoder, the person's import, the exporter, the agent's import)
		std::unique_ptr<edt::import_component> m_import;

		// init() steps: the panels, their dependencies and the callbacks between panels and controllers.
		void wire_controller_callbacks();
		// Play (#39): the session, the locks of the panels, the Play menu and the status in the menu bar.
		void create_play_session(ds::app_data_storage& data);
		// Stops a running live build through game_builder::stop_background (never the person's build, and a request of
		// the person's waiting for it stays queued); the outcome reaches live mode, which builds the changes again.
		void stop_live_build();
		void create_help();
		// Crash recovery (#1187): the autosaves of other editor runs, asked about once the start level settled.
		void install_autosave_recovery(bool headless);
		// Opens `source`, from `bytes` instead of its file when given; `loaded` gets why it did not, empty when it did.
		void load_level_copy(const res::tag& source, std::optional<std::vector<std::byte>> bytes, std::function<void(std::string error)> loaded);
		// The level a replay of the input starts from (#567): `bytes`: the unsaved level the recording holds.
		void open_level_of_recording(const res::tag& level, std::optional<std::vector<std::byte>> bytes, std::function<void(std::string error)> done);
		// --replay: replays the file and ends the application.
		void replay_and_exit(const std::string& file, const std::function<void()>& stop);

	public:
		agent_server* agent_server_object();
		// The policy behind the agent server; null before init(). For tests that pin what an agent can never reach.
		agent_access* agent_access_object();
		// The asset database of the open project (#760); null without a project.
		asset_database* assets();

	private:
		// Editor layer & panels
		std::shared_ptr<edt::editor_layer> editor_layer;

		// The banner "The level file changed on disk." and Save's question about it (#1188): the viewport panel and the file
		// menu point at it, so it is declared before them and goes after them.
		std::unique_ptr<level_disk_banner> m_level_disk;

		// What the Problems panel shows and where a row leads (#1004): the publishers sit here. Before the panels, the prefab
		// editor, the loads and the drop, which report into them, so it goes after them.
		std::unique_ptr<problems_component> m_problems;

		// The sound of the editor (#1976): the Inspector, the Game View and the asset windows point at it, so it goes after them.
		std::unique_ptr<audio_component> m_audio;

		// The editor's panels (#1004): made, wired to the controllers and registered by panels_component, in the View menu order.
		// The agent's camera (#1513): editor state the panels (the viewport's camera list, the "agent" capture view) read; before m_panels, which points at it.
		agent_camera m_agent_camera;
		std::unique_ptr<panels_component> m_panels;

		// The prefab editor (EPIC-25, #1004): its window, its Inspector hand-over, its close question. After the panels it
		// reaches, so it goes before them; the preview document itself is owned by the editor_context's document_manager.
		std::unique_ptr<prefab_editor_component> m_prefab;

		// The mesh modeller (EPIC-77, #1011): its window, its asset kinds and close question; the mesh documents belong to the document_manager.
		std::unique_ptr<modeller_component> m_modeller;
		modeller_settings m_modeller_settings;
		timeline_settings m_timeline_settings;
		// The GLSL editor (#1202): its window, the asset kinds of the shader sources and the close question; the documents belong to the document_manager.
		std::unique_ptr<shader_editor_component> m_shader_editor;
		// The Check button of the shader window (#1386): the line it shows.
		std::string check_shader_source_now(const res::tag& source);

		// Opening an asset and adding one to the scene, with the data documents (EPIC-56, #793, #1004).
		std::unique_ptr<asset_open_component> m_asset_open;
		// Hangs on the Inspector: declared after m_asset_open (its layout) so it goes first.
		std::unique_ptr<shape_parameters_component> m_shape_parameters;
		// The Inspector's "Preview" toggle of a timeline player (#1539); hangs on the Inspector as the shape section does.
		std::unique_ptr<timeline_preview_component> m_timeline_preview;
		std::unique_ptr<particle_preview_component> m_particle_preview;

		std::optional<std::string> migration_blocker() const;
		// What refuses a write into the project: a migration that runs, else one that stopped half way and is not rolled back.
		std::optional<std::string> project_write_blocker();
		project_settings::ports project_settings_ports(ds::app_data_storage& data);
		// A level or a dropped asset is loading: Play does not start and a module reload waits (#600).
		std::optional<std::string> load_in_progress() const;

		std::function<void()> m_exit_action;
		// Set with editor/exit_after_level_loaded: stops the frame loop once a loaded level settled (CI headless run).
		std::function<void()> m_stop_after_level_loaded;
		ds::task_system* m_tasks = nullptr;
		// The load of a level and the settle after it (US-24-4, #613, #1004); its action is in m_registrations, removed before it.
		// Declared after m_tasks, which the settle uses.
		std::unique_ptr<edt::level_load_component> m_level_load;
		// A game module loaded, unloaded or reloaded (#435, #1004): the editor lets go of the old game layer and builds its level in
		// the new one; owns the swap gate the build and Play components hand to the host. After what it reaches (the level load, the
		// prefab and asset components), so it is destroyed before them.
		std::unique_ptr<edt::game_layer_component> m_game_layer;
		// Project migration (EPIC-58, #761, #1004): the commands, the window, the offer to roll back, the notice and the scan;
		// declared after what its scan callback touches, so the scan is cancelled first. A running migration refuses Play, level
		// changes and saves, builds, module reloads and quitting (migration_blocker).
		std::unique_ptr<migration_component> m_migration;
		std::unique_ptr<edt::file_menu_component> m_file_menu;
		// Help > Documentation and "Help" of a window's tab (#2300).
		std::unique_ptr<help_pages> m_help;
		// Build > Build Game and the reload of the game module (#434, #435, #1004); after the file menu, so it is destroyed first
		// (its job is stopped in the destructor), and after the swap gate it hands to the host.
		std::unique_ptr<edt::game_build_component> m_build;
		// Build > Package Game... (#224); after the builder and the reloader it calls, so it is destroyed first.
		std::unique_ptr<game_package_component> m_package;
		std::optional<std::string> package_or_migration_blocker() const;
		void create_game_package(ds::app_data_storage& data, edt::editor_layer& layer,
			std::function<std::optional<std::string>()> unsaved_reason);
		// Loads the builds in build/bin of the project's modules; why one was not loaded, or empty.
		std::string load_built_modules(const prj::project_context& project);
		std::function<core::project_module_host*()> m_module_host;
		// The upgrade of an older project the editor was restarted for (#1814); after the builder and the reloader it calls.
		std::unique_ptr<project_upgrade> m_upgrade;
		std::vector<std::string> unloaded_runtime_modules(ds::app_data_storage& data) const;
		// The refused modules in Problems, and the same build and reload as their fix.
		std::unique_ptr<module_problem_publisher> m_module_problems;
		std::unique_ptr<project_upgrade> m_rebuild;
		// Version control and the code host (#458, #1004): git, the repository watcher, pull requests, the tokens and the Git
		// Account window; its commands are in m_registrations, removed before it. Before the asset database, whose callbacks ask it
		// whether a git write runs, so the database goes first.
		std::unique_ptr<edt::vcs_component> m_vcs;
		// The asset database and what hangs on it (#760, #770, #1004): follows res:// from init, writes its cache when it goes;
		// null without a project. Its commands are in m_registrations, removed before it.
		std::unique_ptr<edt::asset_component> m_asset_component;
		// The person's trust in the project (#921); owned by the app_data_storage, where main's trust_library finds
		// it.
		std::weak_ptr<edt::project_trust_service> m_trust;
		// Live mode and the question "Trust this project?" (#445, #921, #1004); after the builder and the reloader it calls, so it
		// is destroyed first.
		std::unique_ptr<edt::live_mode_component> m_live;
		// The first frames (#1004): the held-project question, the start level, the question about the project's modules. Registers
		// implicit callbacks only; after what they reach (the level load, live mode), so it is destroyed first.
		std::unique_ptr<edt::startup_component> m_startup;
		// Play of the scene document and the editor/game mode (#1004); its commands are in m_registrations, removed before it.
		// Stopped in the destructor while the context it reports to is still there.
		std::unique_ptr<edt::play_component> m_play_component;
		int m_replay_exit_code = k_exit_replay_refused;
		// The component's session and mode controller, for the areas that ask whether Play runs; null before the component.
		// Valid only while m_play_component lives: no member destroyed after it may use them.
		edt::play_session* m_play = nullptr;
		edt::editor_mode_controller* m_modes = nullptr;

		// Selection routing between the panels; last member, so it is dropped before the panels are.
		std::vector<connection> m_selection_connections;
		// Play stopped: the level controller looks at a level file flagged meanwhile (#1188).
		connection m_play_stopped;
		// Panels and menus in the editor_context registries; removed first, before the panels they point at.
		std::string show_search_offer(const search_offers::offer& offer);
		std::unique_ptr<strings_component> m_strings;
		// Before m_registrations: its command holds it.
		std::unique_ptr<preview_language> m_preview_language;
		std::vector<registration> m_registrations;

		// What the agents' search.query found, offered to the person as Show rows (#1512); read by m_agent_ui, so it is declared before it.
		search_offers m_search_offers;
		connection m_search_offers_closed;
		// What an agent can reach (the MCP server, the policy, the log filter, editor.quit). Declared before the agents window
		// (m_agent_ui) below, which reads its access: that goes first, then this one (shutdown() already ran at the top of ~editor_system).
		std::unique_ptr<agent_component> m_agent;
		// The agents window, its status slot and notice (#449): reads the access of m_agent, so it is destroyed first.
		std::unique_ptr<agent_ui_component> m_agent_ui;
		// The search field (#1511) and the frame it puts round the field it went to; before m_theme_settings, whose window draws the frame.
		std::unique_ptr<reveal_highlight> m_reveal_highlight;
		std::unique_ptr<search_popup> m_search_popup;
		// The editor's theme and the Editor Settings window (#1109).
		std::unique_ptr<theme_settings_component> m_theme_settings;
		// Autosave (#1186): reads the documents, the level controller and the job service; destroyed before them (its files
		// are removed by shutdown() in the destructor, once the jobs stopped).
		std::unique_ptr<autosave_component> m_autosave;
		// Crash recovery (#1187): reaches the autosave, the level load, the prefab editor, the modeller and the asset opening;
		// destroyed before them. Its frame callbacks hold a weak copy of m_recovery_alive.
		std::shared_ptr<int> m_recovery_alive = std::make_shared<int>(0);
		std::unique_ptr<autosave_recovery> m_recovery;

		// Set on the base resource system with a project open (#1126); taken off it and written in the destructor.
		std::shared_ptr<res::file_desc_binary_hash_cache> m_desc_binary_cache;
		std::chrono::steady_clock::time_point m_desc_binary_cache_written{};
		// The one write of it in flight on the io lane.
		ds::task_handle<void> m_desc_binary_cache_write;
	};
}
