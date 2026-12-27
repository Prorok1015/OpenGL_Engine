#pragma once
#include <snk/game/gs_input_recording.h>
#include <snk/common/snk_api.h>
#include <glm/glm.hpp>
#include <bitset>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ds { class task_system; }
namespace inp { class action_map; class input_router; }
namespace res { class resource_system; }
namespace scn { class context_manager; class context_set; }

// Base only (include_base/, not installed in the SDK).
//
// Recording and replaying the input of a set of worlds (#567). Both sit at one point of the frame, between the devices and
// gs::route_input. A recorded run is routed by the very state that goes into the file, never by the devices, so what a
// replay hands over is what the run got.
namespace loc
{
	class localization;
}

namespace gs
{
	// What the update stage is about to route and step with.
	struct tape_frame
	{
		std::chrono::duration<float> dt{ 0.f };
		std::shared_ptr<const inp::action_map> actions;
		glm::ivec2 window{ 0 };
		// context_manager::set_system_ui_scale: the layout of the screen displays depends on it.
		float ui_scale = 1.f;
	};

	// Main thread; the update stage calls the two around the frame of the worlds.
	class SNK_API input_tape
	{
	public:
		virtual ~input_tape();
		virtual void begin_frame(tape_frame& frame) = 0;
		virtual void end_frame() = 0;
		// The strings changed (loc::strings_changed goes to the worlds in this frame).
		virtual void strings_changed(std::string_view) {}
		// The change of this frame is not for the worlds of `set`: the recorded run did not hear it either.
		virtual bool keeps_strings_from(std::string_view) const { return false; }
		// Ends it without touching the worlds or the router: they are gone already. A replay still lets go of the strings
		// it holds.
		virtual void abandon() noexcept = 0;
	};

	// Held in the application's storage: the tape the update stage runs with, if any.
	struct input_tape_slot
	{
		std::shared_ptr<input_tape> tape;
	};

	// The state of every world of the set and of its blackboard, each component through its schema. Main thread, between frames.
	SNK_API state_digest digest_of(const scn::context_manager& contexts, const scn::context_set& set);

	// Loads, main-thread work and tasks of the set not done yet: 0 while the set is at rest.
	SNK_API std::size_t unfinished_work(const scn::context_manager& contexts, const scn::context_set& set,
		const res::resource_system& base_resources, const ds::task_system& tasks);

	// The longest stretch of frames a divergence hides in, against the cost of a digest (InputReplayTests/DigestOfAThousandEntities).
	inline constexpr std::uint32_t k_default_check_every = 60;

	// The longest the worlds stand still for what is loading.
	inline constexpr std::chrono::seconds k_replay_patience{ 30 };

	// The cameras of a set between two frames.
	struct camera_views
	{
		std::vector<recorded_view> game;
		// [world, entity] of the editor's own.
		std::vector<std::pair<std::string, std::uint32_t>> tools;
	};

	// Records until finish(), an error of the sink or the size limit. The first frame waits, with the worlds standing still,
	// until nothing is loading, so the start does not depend on how fast the disk was.
	class SNK_API input_recorder final : public input_tape
	{
	public:
		struct options
		{
			std::string set{};
			// The seed and check_every are filled in here.
			recording_header header{};
			std::uint32_t check_every = k_default_check_every;
			std::uint64_t max_bytes = k_recording_max_bytes;
			// See unfinished_work. Null: always at rest.
			std::function<std::size_t()> unfinished{};
			// A text field of the host has the keyboard: what is typed there is not the game's, wherever the cursor is. While it
			// is recorded the game does not get those keys either. Null: never.
			std::function<bool()> host_has_keyboard{};
			std::chrono::seconds patience = k_replay_patience;
			// Null: the steady clock.
			std::function<std::chrono::steady_clock::time_point()> clock{};
			// The first frame waits for what is on its way here too, and the header names the language it shows. Outlives the
			// recording. Null: the header keeps its own.
			loc::localization* strings = nullptr;
		};

		input_recorder(scn::context_manager& contexts, inp::input_router& router, options options, recording_writer::sink out);
		~input_recorder() override;
		input_recorder(const input_recorder&) = delete;
		input_recorder& operator=(const input_recorder&) = delete;

		void begin_frame(tape_frame& frame) override;
		void end_frame() override;
		void strings_changed(std::string_view language) override;
		bool keeps_strings_from(std::string_view set) const override;
		void abandon() noexcept override { m_stage = stage::ended; }

		// Something the file does not hold was done to the worlds: see recorded_mark.
		void mark(std::string_view text);
		// The run state just set from inside the update was not set by the worlds (a break of the editor paused them): a
		// replay will not get there by itself.
		void run_state_set_outside() { m_run_set_outside = true; }

		// Writes the last check and the end. Does nothing the second time.
		void finish(std::string_view reason);
		bool recording() const { return m_stage != stage::ended; }
		std::uint64_t frames() const { return m_writer.frames(); }
		// Why nothing more is written, when that was an error.
		const std::string& error() const { return m_error; }

	private:
		enum class stage { waiting, running, ended };

		bool waits_for_rest(scn::context_set& set);
		// The set recorded; null when it is gone or another one was made under its name.
		scn::context_set* recorded_set() const;
		void fill_keyboard(const scn::context_set& set, recorded_frame& frame);
		void close(std::string error);

		scn::context_manager& m_contexts;
		inp::input_router& m_router;
		options m_options;
		recording_writer m_writer;
		stage m_stage = stage::waiting;
		std::string m_error;
		recorded_frame m_frame;
		bool m_in_frame = false;
		// The strings changed and no frame says so yet (one that stood still takes none).
		std::optional<std::string> m_strings;
		bool m_held = false;
		std::optional<std::chrono::steady_clock::time_point> m_held_since;
		// The run state the last frame ended with; what differs before the next was set from outside.
		std::optional<run_state> m_left;
		bool m_run_set_outside = false;
		// The same for the cameras.
		std::optional<camera_views> m_left_views;
		// The edges of the last frame that still wait, or that the worlds queued themselves.
		std::size_t m_edges_left = 0;
		using keys = std::bitset<std::tuple_size_v<decltype(inp::input_state::keyboard)>>;
		keys m_down;
		// Keys that went down while the set did not have the keyboard: up for it until they are let go.
		keys m_not_ours;
		// context_set::serial of the set recorded.
		std::optional<std::uint64_t> m_serial;
		// The state after the last frame is in the file.
		bool m_checked = false;
	};

	enum class replay_status : std::uint8_t
	{
		running,
		// Every frame ran and every check agreed.
		matched,
		diverged,
		// What the recording did not have to wait for did not come in time.
		stuck,
		// Stopped before its end.
		stopped,
	};

	struct replay_report
	{
		replay_status status = replay_status::running;
		// Frames played.
		std::uint64_t frames = 0;
		std::uint64_t checks = 0;
		// Of a divergence: what differs, after the frame `frames - 1`; it lies after the check before.
		std::optional<digest_difference> difference;
		// For a person: why it is not `matched`.
		std::string message;
		// Frames at the end that nothing was compared after: the recording broke off, as in a crash.
		std::uint64_t unchecked_frames = 0;
	};

	// Plays a recording into a set that stands where the recorded one stood before its first frame. The set stands still while
	// something the recorded frame had is not here yet. At the end, or where the two part, the set is paused.
	class SNK_API input_replayer final : public input_tape
	{
	public:
		struct options
		{
			std::string set{};
			std::function<std::size_t()> unfinished{};
			// The longest the set stands still for one frame.
			std::chrono::seconds patience = k_replay_patience;
			// Sets how the set runs. Null: directly; the editor's Play keeps a state of its own beside the set's.
			std::function<void(scn::context_set&, const run_state&)> set_run{};
			// Null: the steady clock.
			std::function<std::chrono::steady_clock::time_point()> clock{};
			// Holds what it loads until the frame the recording says; outlives the replay. Null: no strings.
			loc::localization* strings = nullptr;
		};

		input_replayer(scn::context_manager& contexts, inp::input_router& router, std::shared_ptr<const gs::recording> recording, options options);
		~input_replayer() override;
		input_replayer(const input_replayer&) = delete;
		input_replayer& operator=(const input_replayer&) = delete;

		void begin_frame(tape_frame& frame) override;
		void end_frame() override;
		bool keeps_strings_from(std::string_view set) const override;
		void abandon() noexcept override
		{
			m_report.status = replay_status::stopped;
			release_strings();
		}

		// Before its end; the set runs on as it does.
		void stop();
		// The game asked to quit (scn::request_quit) and its worlds go. Before the end of the recording that is a divergence.
		void game_quit();
		const replay_report& report() const { return m_report; }

	private:
		enum class readiness { ready, wait, never };

		readiness ready(const scn::context_set& set) const;
		void release_strings() noexcept;
		bool waits_for_strings() const;
		void hold(scn::context_set& set);
		void finish(replay_status status, std::string message, bool pause = true);

		scn::context_manager& m_contexts;
		inp::input_router& m_router;
		std::shared_ptr<const gs::recording> m_recording;
		recording::cursor m_cursor;
		options m_options;
		replay_report m_report;
		// The frame to play; null when the last one is behind.
		const recorded_frame* m_next = nullptr;
		bool m_initial_strings = false;
		bool m_playing = false;
		bool m_held = false;
		std::optional<std::chrono::steady_clock::time_point> m_held_since;
		std::size_t m_edges_left = 0;
		std::optional<std::uint64_t> m_serial;
		glm::vec2 m_last_cursor{ 0.f };
		// What the last frame ended with: what the panels, the menus and the agents of this host make of it is undone.
		std::vector<recorded_view> m_left_views;
		std::optional<run_state> m_left;
	};

	// The folder of the recordings of a project, below its cache folder.
	inline constexpr std::string_view k_recordings_folder = "replays";
	inline constexpr std::string_view k_recording_extension = ".replay";
	inline constexpr std::size_t k_recordings_kept = 20;

	// A sink that writes a new file at `path`; its folder is made. Null, with `error` set, when it cannot.
	SNK_API recording_writer::sink recording_file(const std::filesystem::path& path, std::string& error);
	SNK_API std::shared_ptr<const recording> read_recording(const std::filesystem::path& path, std::string& error);
	// Deletes the oldest recordings of the folder past the newest `keep`, by name: a name starts with its time.
	SNK_API void prune_recordings(const std::filesystem::path& folder, std::size_t keep = k_recordings_kept);
}
