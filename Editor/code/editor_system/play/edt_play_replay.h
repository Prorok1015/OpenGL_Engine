#pragma once
#include "edt_play_preflight.h"
#include <snk/editor/edt_editor_events.h>
#include <snk/game/gs_input_replay.h>
#include <snk/model_codec/res_tag.h>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace inp { class input_router; }
namespace scn { class context_manager; class context_set; }

namespace loc { class localization; }

namespace edt
{
	class play_session;

	// Recording the input of Play and playing it back (#567). Recording is a switch: while it is on, every Play of a person or an
	// agent writes <project>/.cache/replays/<time>.replay from its first frame until it stops. A replay opens the level of the
	// recording, starts Play with its seed and drives it with gs::input_replayer; Play is paused where it ends. No ImGui, main
	// thread only.
	class play_replay
	{
	public:
		struct ports
		{
			std::function<play_session*()> play;
			std::function<std::shared_ptr<scn::context_manager>()> contexts;
			inp::input_router& router;
			// The tape the update stage of the application runs with (gs::input_tape_slot).
			std::function<void(std::shared_ptr<gs::input_tape>)> set_tape;
			// gs::unfinished_work of a set of Play.
			std::function<std::size_t(const scn::context_set&)> unfinished;
			// A text field of the editor has the keyboard.
			std::function<bool()> person_types;
			// The engine, the project and the level as they are now, the unsaved level included.
			std::function<gs::recording_header()> describe;
			// Opens the level, `bytes` instead of its file when given; `done` gets why it did not, empty when it did.
			std::function<void(const res::tag& level, std::optional<std::vector<std::byte>> bytes, std::function<void(std::string)> done)> open_level;
			// Makes the world of that name the active one; false when there is none.
			std::function<bool(const std::string& world)> activate_world;
			// Runs `poll` every frame under `id` while it returns true.
			std::function<void(const std::string& id, std::function<bool()> poll)> each_frame;
			// What a person should see: why a recording stopped or how a replay parted. Empty: nothing any more.
			std::function<void(const std::string& message)> notify;
			// Shows the texts as the recording did until it is called with nullopt. Null: the application has no localization.
			std::function<void(const std::optional<std::string>& code)> set_language;
			// The replay starts once the language is shown.
			std::function<bool()> language_settled;
			std::function<bool(const std::string& code)> has_language;
			// What a replay holds to the recorded frames; null, or returning null: none.
			std::function<loc::localization*()> strings = {};
			std::filesystem::path project_root;
			// How long a replay waits for the tables of its language before it starts without them.
			std::chrono::milliseconds language_patience{ 10000 };
		};

		enum class phase : std::uint8_t { none, loading, running, matched, diverged, stuck, stopped, refused };

		struct replay_state
		{
			phase at = phase::none;
			std::filesystem::path file{};
			std::uint64_t frames = 0;
			std::uint64_t frames_total = 0;
			std::uint64_t checks = 0;
			// Why it is not `matched`; of one that is, what was not compared.
			std::string message{};
			// Differences between this editor and the recording's, and what the recording says it does not hold.
			std::vector<std::string> warnings{};
			// The errors of the check before Play that refused it (nobody allowed them).
			std::vector<preflight_problem> problems{};
		};

		explicit play_replay(ports from);
		~play_replay();
		play_replay(const play_replay&) = delete;
		play_replay& operator=(const play_replay&) = delete;

		void set_recording(bool on) { m_record = on; }
		bool recording_on() const { return m_record; }
		// A file is being written now.
		bool recording() const { return m_recorder != nullptr; }
		// The last recording with a frame in it, the one being written included; empty: none yet.
		const std::filesystem::path& recorded_file() const { return m_recorded_file; }
		std::uint64_t recorded_frames() const { return m_recorder ? m_recorder->frames() : m_recorded_frames; }

		// Why the replay cannot start, empty when it does; its end is in `state()` and goes to `ended`, once.
		// `problems_allowed`: the errors the check before Play finds do not stop it, as a person may decide and an agent may not.
		std::string start(const std::filesystem::path& file, bool problems_allowed, std::function<void(const replay_state&)> ended = {});
		bool replaying() const { return m_state.at == phase::loading || m_state.at == phase::running; }
		replay_state state() const;

		// The run being recorded got what the file does not hold (gs::recorded_mark).
		void mark(std::string_view what) { if (m_recorder) m_recorder->mark(what); }

		// A break of the editor paused Play, not the game: see gs::input_recorder::run_state_set_outside.
		void paused_by_break() { if (m_recorder) m_recorder->run_state_set_outside(); }

		// Play is about to build its worlds. A recorded run shows the strings they start with: a replay gives them the
		// loaded ones, and the change that arrives during a recording is not told to them.
		void before_play_start();
		// play_state_changed: Play started, the tape goes in.
		void on_play_state(play_state state, play_reason reason);
		// Play is about to destroy its worlds. play_reason::game: the game asked to quit (scn::request_quit), which a replay
		// repeats by itself, in the last recorded frame if the two are alike.
		void before_stop(play_reason reason);
		// A module reload is about to replace them.
		void before_module_swap();
		// The application is torn down: the worlds and the router are gone.
		void abandon() noexcept;

	private:
		void begin_recording();
		void end_recording();
		void finish_recording(std::string_view why);
		void begin_replay();
		void start_play();
		void run_replay();
		void end_replay(phase at, std::string message);
		bool tick();
		void watch();
		void restore_seed();
		std::function<std::size_t()> unfinished_of_play() const;

		ports m_ports;
		bool m_record = false;
		std::shared_ptr<gs::input_recorder> m_recorder;
		std::filesystem::path m_recorded_file;
		std::uint64_t m_recorded_frames = 0;
		std::string m_preview_recorded;
		bool m_problems_allowed = false;

		replay_state m_state;
		std::shared_ptr<const gs::recording> m_recording;
		std::shared_ptr<gs::input_replayer> m_replayer;
		std::function<void(const replay_state&)> m_ended;
		std::optional<std::uint64_t> m_seed_before;
		// Of the start in progress: Play's own event puts the tape in.
		bool m_starting = false;
		std::uint64_t m_serial = 0;
		std::uint64_t m_watch = 0;
		std::shared_ptr<int> m_alive = std::make_shared<int>(0);
	};

	std::string_view to_string(play_replay::phase at);

	// The compiler, the platform and the configuration of this binary, as a recording names them.
	std::string replay_build_name();
}
