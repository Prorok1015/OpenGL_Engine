#pragma once
#include <snk/editor/edt_editor_events.h>
#include <snk/input/inp_events.hpp>
#include <boost/json/array.hpp>
#include <glm/glm.hpp>
#include <chrono>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace inp { class input_router; }

namespace edt
{
	// What the game gets for one frame at least, `hold` long. The position is a pixel of the game's frame.
	struct play_input_frame
	{
		glm::vec2 at{ 0.f };
		decltype(inp::input_state::mouse) mouse{};
		decltype(inp::input_state::keyboard) keyboard{};
		std::chrono::milliseconds hold{ 0 };
	};

	inline constexpr std::size_t k_max_play_input_steps = 64;
	inline constexpr std::chrono::seconds k_max_play_input_time{ 10 };
	// A frame on the screen takes about 16 ms, so more do not fit into the time of one call.
	inline constexpr std::size_t k_max_play_input_frames = 500;

	// The frames of the steps of play.input; empty text when they are fine. `size` is the frame the coordinates are in.
	std::string parse_play_input(const boost::json::array& steps, glm::vec2 size, std::vector<play_input_frame>& out);

	// The input of an agent, played into the set "play" one frame at a time (#2252). Main thread.
	class play_input
	{
	public:
		using clock = std::chrono::steady_clock;
		// How long the editor keeps saying an agent played, so a short call is seen.
		static constexpr std::chrono::seconds k_shown_after{ 2 };

		struct ports
		{
			inp::input_router& router;
			// The context of the set "play" the input goes to; nullopt while Play is not running (stopped, paused, a replay).
			std::function<std::optional<std::string>()> target;
			// Keeps the game's picture drawn and gives its size; nullopt until it is there.
			std::function<std::optional<glm::ivec2>()> picture;
			// The person used the game or the Scene view since the last call: they have the say.
			std::function<bool()> person_acted;
			std::function<clock::time_point()> now = [] { return clock::now(); };
		};

		struct call
		{
			std::vector<play_input_frame> frames;
			// The frame the positions of `frames` are pixels of.
			glm::vec2 frame_size{ 1.f };
			std::string session;
			// False once whoever waits for the input gave it up. Empty: it never does.
			std::function<bool()> wanted;
			// Once, when the input is let go. `stopped_by` empty: every frame was played.
			std::function<void(const std::string& stopped_by, std::size_t frames_played)> ended;
		};

		explicit play_input(ports from);
		~play_input();
		play_input(const play_input&) = delete;
		play_input& operator=(const play_input&) = delete;

		bool running() const { return m_running; }
		const std::string& session() const { return m_call.session; }
		// Running, or ended less than k_shown_after ago.
		bool shown() const;
		// Whether the person took the game from the agents: once one has played in this Play, anything they do, also between
		// calls, refuses the next ones until they start Play again. Asked before start().
		bool refused();
		void start(call what);
		void on_play_changed(play_state state, play_reason reason);
		void on_session_closed(const std::string& session);
		// Once a frame; false once nothing runs.
		bool tick();
		// Lets go of the input; `why` is what the agent is told. Nothing while nothing runs.
		void stop(const std::string& why);
		// Drops the input without telling who waits for it: the editor is torn down, their job service may be gone.
		void abandon();

	private:
		void take_over(const std::string& why);

		ports m_ports;
		call m_call;
		bool m_running = false;
		bool m_taken_over = false;
		bool m_agent_played = false;
		play_state m_play_state = play_state::stopped;
		glm::vec2 m_at{ 0.f };
		std::size_t m_next = 0;
		clock::time_point m_started{};
		clock::time_point m_shown{};
		std::optional<clock::time_point> m_ended;
	};
}
