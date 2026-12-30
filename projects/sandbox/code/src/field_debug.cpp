#include "field_debug.h"

#include <snk/input/inp_actions.h>
#include <snk/input/inp_events.hpp>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/level/scn_display_input.h>
#include <snk/scene/scn_debug_draw.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_time.h>
#include <entt/entity/registry.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <string>

namespace
{
	constexpr glm::ivec2 k_cells{ 10, 8 };
	constexpr glm::vec3 k_corner{ -5.f, 0.f, -4.f };
	constexpr glm::vec2 k_round{ 3.5f, 2.5f };
	constexpr double k_round_seconds = 8.0;
	constexpr double k_turn = 6.283185307179586;
	constexpr float k_height = 1.6f;
	constexpr float k_radius = 0.3f;
	// Radians for half of the view the mouse crossed.
	constexpr float k_mouse_turn = 1.5f;
	constexpr float k_stick_turn = 2.5f;
	constexpr float k_walk_speed = 3.f;
	constexpr float k_max_pitch = 1.5f;
	constexpr float k_modal_seconds = 3.f;

	struct input_check_view
	{
		float yaw = 0.f;
		float pitch = 0.f;
		glm::vec3 eye{ 0.f, 1.6f, 4.f };
		bool menu = false;
		float modal_left = 0.f;
		int shots = 0;
		bool escape_was_down = false;
		bool m_was_down = false;
		bool left_was_down = false;
	};
}

void sandbox::field_debug_system(const entt::registry& world)
{
	namespace draw = scn::debug_draw;
	if (!draw::enabled(world)) return;

	const double seconds = world.ctx().get<scn::world_time>().seconds;
	const auto angle = static_cast<float>(std::fmod(seconds, k_round_seconds) / k_round_seconds * k_turn);
	const glm::vec3 feet{ std::cos(angle) * k_round.x, 0.f, std::sin(angle) * k_round.y };
	const glm::vec3 way = glm::normalize(glm::vec3{ -std::sin(angle) * k_round.x, 0.f, std::cos(angle) * k_round.y });
	const glm::vec3 low = feet + glm::vec3{ 0.f, k_radius, 0.f };
	const glm::vec3 high = feet + glm::vec3{ 0.f, k_height - k_radius, 0.f };

	draw::grid(world, k_corner, { 1.f, 0.f, 0.f }, { 0.f, 0.f, 1.f }, k_cells, { .color = { 0.35f, 0.45f, 0.55f, 1.f }, .depth_test = true });
	draw::shape(world, scn::shape::make_capsule(low, high, k_radius), { .color = { 0.3f, 0.9f, 0.5f, 1.f } });
	draw::arrow(world, feet, feet + way * 1.5f, { .color = { 1.f, 0.6f, 0.2f, 1.f } });
	const glm::ivec2 cell{ glm::floor(glm::vec2{ feet.x - k_corner.x, feet.z - k_corner.z }) };
	draw::text(world, feet + glm::vec3{ 0.f, k_height + 0.2f, 0.f }, std::format("клетка {}, {}", cell.x, cell.y), { .color = { 1.f, 1.f, 1.f, 1.f } });
}

void sandbox::input_check_system(entt::registry& world)
{
	namespace draw = scn::debug_draw;
	auto& ctx = world.ctx();
	const auto* asked = ctx.find<inp::cursor_request>();
	const bool held = asked && asked->held;
	const auto* input = ctx.find<inp::input_state>();
	if (!input) return;
	const inp::gamepad_state& pad = input->gamepad;
	const auto axis = [&pad](core::inp::GAMEPAD_AXIS_IDS id) { return pad.axes[static_cast<std::size_t>(id)]; };
	using enum core::inp::GAMEPAD_AXIS_IDS;

	auto* view = ctx.find<input_check_view>();
	if (!view) view = &ctx.emplace<input_check_view>();
	const float dt = ctx.get<scn::delta_time>().dt;
	const auto pressed = [input](core::inp::KEYBOARD_BUTTONS key) { return input->keyboard[static_cast<std::size_t>(key)]; };
	// Escape also lets a held cursor go: the menu it opens has the mouse, and closing it takes the cursor back.
	const bool escape = pressed(core::inp::KEYBOARD_BUTTONS::ESCAPE);
	if (escape && !view->escape_was_down) view->menu = !view->menu;
	view->escape_was_down = escape;
	const bool m = pressed(core::inp::KEYBOARD_BUTTONS::M);
	if (m && !view->m_was_down) view->modal_left = k_modal_seconds;
	view->m_was_down = m;
	view->modal_left = std::max(view->modal_left - dt, 0.f);
	for (const auto [display, shown] : world.view<scn::display_input>().each()) {
		if (shown.modal_to_world != (view->modal_left > 0.f)) {
			world.patch<scn::display_input>(display, [view](scn::display_input& own) { own.modal_to_world = view->modal_left > 0.f; });
		}
	}
	const bool left = input->mouse[static_cast<std::size_t>(core::inp::MOUSE_BUTTONS::LEFT)];
	if (left && !view->left_was_down) ++view->shots;
	view->left_was_down = left;
	ctx.insert_or_assign(inp::cursor_request{ !view->menu, held });
	view->yaw += input->mouse_dir.x * k_mouse_turn - axis(RIGHT_X) * k_stick_turn * dt;
	view->pitch = std::clamp(view->pitch + input->mouse_dir.y * k_mouse_turn - axis(RIGHT_Y) * k_stick_turn * dt, -k_max_pitch, k_max_pitch);
	const glm::mat4 heading = glm::rotate(glm::mat4{ 1.f }, view->yaw, { 0.f, 1.f, 0.f });
	view->eye += glm::vec3{ heading * glm::vec4{ axis(LEFT_X), 0.f, axis(LEFT_Y), 0.f } } * (k_walk_speed * dt);
	const glm::mat4 seen = glm::rotate(glm::translate(glm::mat4{ 1.f }, view->eye) * heading, view->pitch, { 1.f, 0.f, 0.f });
	for (const auto [camera, component, local] : world.view<const scn::camera_component, scn::local_transform>().each()) {
		local.local = seen;
		if (auto* moved = ctx.find<ecs::event<scn::transform_updated>>()) moved->emit(camera);
	}

	draw::grid(world, k_corner, { 1.f, 0.f, 0.f }, { 0.f, 0.f, 1.f }, k_cells, { .color = { 0.35f, 0.45f, 0.55f, 1.f }, .depth_test = true });
	for (const float x : { -3.f, 0.f, 3.f }) {
		draw::shape(world, scn::shape::make_capsule({ x, k_radius, -3.f }, { x, k_height, -3.f }, k_radius), { .color = { 0.3f, 0.9f, 0.5f, 1.f } });
	}

	std::string buttons;
	for (std::size_t i = 0; i < pad.buttons.size(); ++i) {
		if (pad.buttons[i]) buttons += std::format(" {}", inp::gamepad_button_name(static_cast<inp::GAMEPAD_BUTTONS>(i)));
	}
	const std::array<std::string, 9> rows{
		pad.connected ? std::string{ "геймпад подключён" }
			: std::string{ "геймпада нет, или клавиши сюда не доходят (мышь не над игрой, окно не в фокусе, модальное)" },
		std::format("левый стик {:+.2f} {:+.2f}", axis(LEFT_X), axis(LEFT_Y)),
		std::format("правый стик {:+.2f} {:+.2f}", axis(RIGHT_X), axis(RIGHT_Y)),
		std::format("курки {:.2f} {:.2f}", axis(LEFT_TRIGGER), axis(RIGHT_TRIGGER)),
		std::string{ "в мёртвой зоне 0, за ней сразу её размер (0.25): это не скачок устройства" },
		std::format("кнопки:{}", buttons),
		std::string{ held ? "курсор удержан (Escape отпустит)" : "курсор свободен (щелчок по игре берёт, кнопка и поле внизу нет)" },
		std::format("выстрелов: {} (щелчок, вернувший курсор, не считается)", view->shots),
		std::string{ view->menu ? "МЕНЮ: Escape закрывает" : view->modal_left > 0.f ? "модальное окно" : "Escape: меню, M: модальное на 3 с" },
	};
	// Before the eye, so the rows stay on the screen wherever it looks.
	for (std::size_t row = 0; row < rows.size(); ++row) {
		const glm::vec3 at{ seen * glm::vec4{ -0.9f, 0.6f - 0.11f * static_cast<float>(row), -2.f, 1.f } };
		draw::text(world, at, rows[row], { .color = { 1.f, 1.f, 1.f, 1.f } });
	}
}

void sandbox::register_field_debug_system(ecs::system_factory& systems)
{
	systems.register_system<&field_debug_system>(k_field_debug_system);
	systems.register_system<&input_check_system>(k_input_check_system);
}
