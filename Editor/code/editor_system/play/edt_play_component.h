#pragma once
#include "edt_editor_mode.h"
#include "edt_play_replay.h"
#include "edt_play_session.h"
#include <snk/application/app_frame_commands.h>
#include <snk/application/app_frame_control.h>
#include <snk/command/cmd_policy.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/editor/edt_registration.h>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace core { class project_module_host; }
namespace inp { class input_router; }
namespace prj { struct project_context; }
namespace cmd { struct log_read_filter; }
namespace res { class resource_system; }

namespace loc { class localization; }

namespace edt
{
	class editor_context;
	class editor_layer;
	class game_view_panel;
	class inspector_panel;
	class module_swap_gate;
	class play_input;
	class play_preflight_publisher;
	class problems_panel;
	class scene_hierarchy_panel;
	class scene_document;
	class viewport_panel;
	class world_controller;
	struct editor_services;

	// Play and the editor/game mode, whole: the session of the scene document, the locks it puts on the panels, the Play menu
	// and the agent's play.* / runtime.* / world.events commands, the mode controller with F11 and its full-window layout, and the
	// "Play: playing" slot of the menu bar. editor_system creates it, registers it once and asks it for the session and the mode.
	class play_component
	{
	public:
		struct ports
		{
			editor_context& context;
			editor_services& services;
			scene_document& level;
			world_controller& worlds;
			res::resource_system& resources;
			inp::input_router* input_router;
			editor_layer& layer;
			module_swap_gate& swap_gate;
			scene_hierarchy_panel& hierarchy;
			inspector_panel& inspector;
			viewport_panel& viewport;
			game_view_panel& game_view;
			problems_panel& problems;
			// Play is about to start: what only the editor put into the live worlds goes.
			std::function<void()> before_start;
			play_preflight_publisher& preflight;
			// Null without a project.
			const prj::project_context* project;
			// The host appears in the storage after init (main loads the project's modules then): it is looked up when used.
			std::function<core::project_module_host*()> module_host;
			// Null where the application has no frame loop to step (headless tools).
			app::frame_command_registrations* frame_commands;
			app::frame_control* frame_control;
			bool report_full_snapshot;
			// Why Play cannot start besides its own reasons (a migration, a load that is about to change the document).
			std::function<std::optional<std::string>()> start_blocker;
			std::function<bool()> person_is_editing;
			std::function<cmd::policy_mode(std::string_view)> agent_mode_of;
			// Waits for the saves queued to user:// (res::save_service::flush); empty without the service.
			std::function<void()> finish_user_writes;
			// The recording and the replay of the input (#567). Null `set_tape`: the application has none.
			std::function<void(std::shared_ptr<gs::input_tape>)> set_tape;
			// The language of the texts (loc::localization): the one shown, and the override of a replay. Null without it.
			std::function<std::string()> shown_language;
			// Shows the language of a replayed recording (nullopt: the replay ended).
			std::function<void(const std::optional<std::string>&)> replay_language;
			// The language set last is shown (or the project has none).
			std::function<bool()> language_settled;
			std::function<bool(const std::string&)> has_language;
			std::function<loc::localization*()> strings;
			std::function<std::size_t(const scn::context_set&)> unfinished;
			// The unsaved level as Save would write it.
			std::function<std::optional<std::string>()> unsaved_level_text;
			std::function<std::string()> level_hash;
			std::function<void(const res::tag& level, std::optional<std::vector<std::byte>> bytes, std::function<void(std::string)> done)> open_level;
			// What log.read asks: play.status hands the game's pause reason through it. Null: as it is.
			const cmd::log_read_filter* log_filter = nullptr;
			// Why a caller that is not the person may not send input to the game (#2252); null: nobody may.
			std::function<std::optional<std::string>()> input_refusal = {};
		};

		explicit play_component(ports from);
		~play_component();

		// The Play menu, the commands and the game layout of the editor layer.
		void install(std::vector<registration>& out);
		// Stops what the destructor of editor_system must stop while the context is still there: `context_alive` false (the
		// storage was torn down without editor_term) abandons Play instead of stopping it.
		void shutdown(bool context_alive);
		// "Play: playing" / "Play: paused" in the menu bar; nothing while stopped.
		void draw_status() const;

		play_session* play() const { return m_play.get(); }
		editor_mode_controller* modes() const { return m_modes.get(); }
		// Null without a project or an input router.
		play_replay* replay() const { return m_replay.get(); }

	private:
		void create_replay();
		void create_input(std::vector<registration>& out);
		gs::recording_header describe_run();

		ports m_ports;
		// Before m_play: Stop, also of its destructor, ends the recording.
		std::unique_ptr<play_replay> m_replay;
		// Stopped in shutdown() while the context it reports to is still there. Its commands are in the registrations of
		// editor_system, dropped before this component goes.
		std::unique_ptr<play_session> m_play;
		// Null without an input router. After m_play: it lets go of the input before Play goes.
		std::unique_ptr<play_input> m_input;
		// Releases app.advance's time hold when Play stops (register_play_frame_commands).
		connection m_play_hold_release;
		// Editor or game layout (#294); reset in shutdown() before the Play session it pauses and starts.
		std::unique_ptr<editor_mode_controller> m_modes;
		// Gives the Scene view's camera its size back when the editor layout returns.
		connection m_mode_changed;
		connection m_replay_follows_play;
		connection m_input_session_closed;
		connection m_input_play_changed;
		play_state m_input_saw = play_state::stopped;
		// A module runs from a copy nobody writes, a new one for each load: hashed once.
		std::map<std::filesystem::path, std::string> m_module_hashes;
	};
}
