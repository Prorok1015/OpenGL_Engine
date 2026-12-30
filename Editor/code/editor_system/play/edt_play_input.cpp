#include "edt_play_input.h"
#include "edt_input_target.h"
#include "edt_agent_policy.h"
#include <snk/input/inp_input_router.h>
#include <snk/input/inp_input_stack.h>
#include <boost/json/object.hpp>
#include <algorithm>
#include <format>
#include <string_view>
#include <utility>

namespace json = boost::json;

namespace
{
	constexpr int k_drag_frames = 8;

	std::optional<glm::vec2> point_of(const json::object& step, std::string_view x, std::string_view y)
	{
		const json::value* a = step.if_contains(x);
		const json::value* b = step.if_contains(y);
		if (!a || !b || !a->is_number() || !b->is_number()) return std::nullopt;
		return glm::vec2{ a->to_number<float>(), b->to_number<float>() };
	}

	std::string_view text_of(const json::object& step, std::string_view name, std::string_view otherwise)
	{
		const json::value* value = step.if_contains(name);
		return value && value->is_string() ? std::string_view{ value->get_string() } : otherwise;
	}

	struct script
	{
		glm::vec2 size;
		std::vector<edt::play_input_frame>& out;
		edt::play_input_frame now{};

		void show() { out.push_back(now); now.hold = {}; }

		std::string move_to(const json::object& step, std::string_view x, std::string_view y)
		{
			const std::optional<glm::vec2> at = point_of(step, x, y);
			if (!at) return std::format("needs the numbers '{}' and '{}'", x, y);
			if (at->x < 0.f || at->y < 0.f || at->x >= size.x || at->y >= size.y) return std::format("the point ({}, {}) is outside the frame", at->x, at->y);
			now.at = *at;
			return {};
		}

		std::string add(const json::object& step)
		{
			const std::string_view type = text_of(step, "type", "");
			const bool has_point = step.contains("x") || step.contains("y");
			const std::optional<core::inp::MOUSE_BUTTONS> button = inp::mouse_button_from_name(text_of(step, "button", "LEFT"));
			if (!button) return "unknown button";
			bool& pressed = now.mouse[static_cast<std::size_t>(*button)];
			if (type == "wait") {
				const json::value* ms = step.if_contains("ms");
				if (!ms || !ms->is_int64() || ms->as_int64() < 0) return "needs 'ms', a whole number of milliseconds";
				now.hold = std::chrono::milliseconds(std::min<std::int64_t>(ms->as_int64(), 1'000'000));
				show();
				return {};
			}
			if (type == "key") {
				const std::optional<core::inp::KEYBOARD_BUTTONS> key = inp::key_from_name(text_of(step, "key", ""));
				if (!key) return "needs 'key', the name of a key";
				now.keyboard[static_cast<std::size_t>(*key)] = true;
				show();
				now.keyboard[static_cast<std::size_t>(*key)] = false;
				show();
				return {};
			}
			if (type != "move" && type != "down" && type != "up" && type != "click" && type != "drag") return "unknown 'type'";
			if (type == "move" || type == "click" || type == "drag" || has_point) {
				if (std::string why = move_to(step, "x", "y"); !why.empty()) return why;
				show();
			}
			if (type == "down" || type == "click" || type == "drag") {
				pressed = true;
				show();
			}
			if (type == "drag") {
				const glm::vec2 from = now.at;
				if (std::string why = move_to(step, "to_x", "to_y"); !why.empty()) return why;
				const glm::vec2 to = now.at;
				for (int i = 1; i <= k_drag_frames; ++i) {
					now.at = from + (to - from) * (static_cast<float>(i) / k_drag_frames);
					show();
				}
			}
			if (type == "up" || type == "click" || type == "drag") {
				pressed = false;
				show();
			}
			return {};
		}
	};
}

std::optional<std::string> edt::play_input_permission(bool trusted, bool flag, const policy_layer* personal)
{
	if (!trusted) return std::string{ "the project is not trusted: the game's code would act on the input" };
	if (flag) return std::nullopt;
	if (personal) {
		if (const auto it = personal->commands.find("play.input"); it != personal->commands.end() && it->second == cmd::policy_mode::allow) {
			return std::nullopt;
		}
	}
	return std::string{ "the person has not allowed it: \"commands\": {\"play.input\": \"allow\"} in their own agent policy, "
		"or the editor started with --agent-play-input" };
}

std::string edt::parse_play_input(const json::array& steps, glm::vec2 size, std::vector<play_input_frame>& out)
{
	out.clear();
	if (steps.empty()) return "no steps";
	if (steps.size() > k_max_play_input_steps) return std::format("more than {} steps", k_max_play_input_steps);
	script made{ size, out };
	made.now.at = size * 0.5f;
	for (std::size_t i = 0; i < steps.size(); ++i) {
		const json::object* step = steps[i].if_object();
		if (const std::string why = step ? made.add(*step) : std::string{ "is no object" }; !why.empty()) {
			return std::format("step {}: {}", i, why);
		}
	}
	std::chrono::milliseconds waits{ 0 };
	for (const play_input_frame& frame : out) waits += frame.hold;
	if (waits >= k_max_play_input_time) return std::format("the waits reach {} seconds", k_max_play_input_time.count());
	return {};
}

edt::play_input::play_input(ports from)
	: m_ports(std::move(from))
{
}

edt::play_input::~play_input()
{
	stop("the editor is closing");
}

std::shared_ptr<edt::play_input::outcome> edt::play_input::start(std::vector<play_input_frame> frames, glm::vec2 frame_size, std::string session)
{
	m_frames = std::move(frames);
	m_frame_size = frame_size;
	m_session = std::move(session);
	m_next = 0;
	m_started = m_ports.now();
	m_outcome = std::make_shared<outcome>();
	// What the person did before the call is not an interruption of it.
	m_ports.person_acted();
	return m_outcome;
}

bool edt::play_input::tick()
{
	if (!m_outcome) return false;
	const std::optional<std::string> context = m_ports.target();
	if (!context) {
		stop("Play stopped or paused");
	} else if (m_outcome->cancelled.load(std::memory_order_acquire)) {
		stop("cancelled");
	} else if (m_ports.person_acted()) {
		stop("the person at the editor took over");
	} else if (m_ports.now() - m_started > k_max_play_input_time) {
		stop("the time of one call ran out");
	} else if (const std::optional<glm::ivec2> picture = m_ports.picture()) {
		if (m_next > 0 && m_ports.now() - m_shown < m_frames[m_next - 1].hold) return true;
		if (m_next == m_frames.size()) {
			stop({});
			return false;
		}
		const play_input_frame& frame = m_frames[m_next];
		const glm::vec2 at = frame.at * glm::vec2(*picture) / m_frame_size;
		inp::substituted_input input{ .set = std::string{ k_play_set }, .owner = this };
		input.state.mouse = frame.mouse;
		input.state.keyboard = frame.keyboard;
		input.state.mouse_pos = at;
		input.state.mouse_prev = m_next == 0 ? at : m_at;
		input.state.mouse_dir = input.state.mouse_prev - at;
		input.feed = { .from = inp::input_feed::source::binding, .context = *context, .rect = { 0, 0, picture->x, picture->y }, .game_view = true };
		m_ports.router.drive(std::move(input));
		m_at = at;
		m_shown = m_ports.now();
		++m_next;
	}
	return running();
}

void edt::play_input::stop(std::string why)
{
	if (!m_outcome) return;
	m_ports.router.clear_drive(this);
	m_outcome->stopped_by = std::move(why);
	m_outcome->frames_played = m_next;
	m_outcome->finished.store(true, std::memory_order_release);
	m_outcome.reset();
	m_frames.clear();
}
