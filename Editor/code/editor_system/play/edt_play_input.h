#pragma once
#include <snk/input/inp_events.hpp>
#include <boost/json/array.hpp>
#include <glm/glm.hpp>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace inp { class input_router; }

namespace edt
{
	struct policy_layer;

	// Why an agent may not send input to the game; nullopt: it may. Only the person allows it: the launch flag or their own
	// policy layer, never the project's, and only for a project that is trusted.
	std::optional<std::string> play_input_permission(bool trusted, bool flag, const policy_layer* personal);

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

	// The frames of the steps of play.input; empty text when they are fine. `size` is the frame the coordinates are in.
	std::string parse_play_input(const boost::json::array& steps, glm::vec2 size, std::vector<play_input_frame>& out);

	// The input of an agent, played into the set "play" one frame at a time (#2252). Main thread.
	class play_input
	{
	public:
		using clock = std::chrono::steady_clock;

		struct ports
		{
			inp::input_router& router;
			// The context of the set "play" the input goes to; nullopt while Play is not running (stopped, paused, a replay).
			std::function<std::optional<std::string>()> target;
			// Keeps the game's picture drawn and gives its size; nullopt until it is there.
			std::function<std::optional<glm::ivec2>()> picture;
			// The person clicked or typed into the game since the last call: they have the say.
			std::function<bool()> person_acted;
			std::function<clock::time_point()> now = [] { return clock::now(); };
		};

		// Read on the job's thread once `finished`.
		struct outcome
		{
			std::atomic<bool> finished = false;
			// Set by the job when it is cancelled: the input is let go.
			std::atomic<bool> cancelled = false;
			std::string stopped_by;
			std::size_t frames_played = 0;
		};

		explicit play_input(ports from);
		~play_input();
		play_input(const play_input&) = delete;
		play_input& operator=(const play_input&) = delete;

		bool running() const { return m_outcome != nullptr; }
		const std::string& session() const { return m_session; }
		std::shared_ptr<outcome> start(std::vector<play_input_frame> frames, glm::vec2 frame_size, std::string session);
		// Once a frame; false once nothing runs.
		bool tick();
		// Lets go of the input; `why` is what the agent is told. Nothing while nothing runs.
		void stop(std::string why);

	private:
		ports m_ports;
		std::shared_ptr<outcome> m_outcome;
		std::vector<play_input_frame> m_frames;
		glm::vec2 m_frame_size{ 1.f };
		glm::vec2 m_at{ 0.f };
		std::string m_session;
		std::size_t m_next = 0;
		clock::time_point m_started{};
		clock::time_point m_shown{};
	};
}
