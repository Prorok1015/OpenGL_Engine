#include <snk/scene/scn_debug_draw.h>
#include "scn_debug_draw_list.h"
#include <snk/common/logger/engine_log.h>
#include <snk/config/cfg_variables.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/scene/scn_time.h>
#include <entt/entity/registry.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string_view>

namespace
{
	CFG_VAR_DEF_BOOL(cfg_debug_draw, "debug/draw", true);
	CFG_VAR_DEF_INT(cfg_debug_draw_max_lines, "debug/draw_max_lines", 65536);

	constexpr int k_circle_segments = 32;

	std::size_t max_segments()
	{
		return static_cast<std::size_t>(std::max(cfg_debug_draw_max_lines.value(), 0));
	}

	bool is_finite(const glm::vec3& point)
	{
		return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
	}

	// Two unit vectors square to `axis` and to each other.
	std::array<glm::vec3, 2> sides_of(const glm::vec3& axis)
	{
		const glm::vec3 other = std::abs(axis.y) < 0.9f ? glm::vec3{ 0.f, 1.f, 0.f } : glm::vec3{ 1.f, 0.f, 0.f };
		const glm::vec3 side = glm::normalize(glm::cross(axis, other));
		return { side, glm::cross(axis, side) };
	}

	// One call of scn::debug_draw: where its segments go and how they look.
	class pen
	{
	public:
		pen(const entt::registry& world, const scn::debug_draw::style& look) : m_look(look)
		{
			scn::detail::debug_draw_list* list = scn::detail::find_debug_draw(world);
			if (!list || !list->on_owner_thread() || !cfg_debug_draw.value()) return;
			m_list = list;
			if (look.seconds > 0.f) {
				m_timed = true;
				m_until = world.ctx().get<scn::world_time>().seconds + static_cast<double>(look.seconds);
			}
		}

		explicit operator bool() const { return m_list != nullptr; }

		void line(const glm::vec3& from, const glm::vec3& to)
		{
			if (is_finite(from) && is_finite(to)) put(scn::detail::debug_segment{ from, to, m_look.color, m_look.depth_test });
		}

		void text(const glm::vec3& at, std::string_view utf8)
		{
			if (!is_finite(at) || utf8.empty()) return;
			scn::detail::debug_text item;
			item.at = at;
			item.color = m_look.color;
			item.depth_test = m_look.depth_test;
			std::size_t length = utf8.size();
			if (length > item.bytes.size()) {
				length = item.bytes.size();
				// Not in the middle of a letter.
				while (length > 0 && (static_cast<unsigned char>(utf8[length]) & 0xc0u) == 0x80u) --length;
			}
			std::copy_n(utf8.data(), length, item.bytes.data());
			item.length = static_cast<std::uint16_t>(length);
			put(item);
		}

		// The part of a circle from the end of `x` towards the end of `y`.
		void arc(const glm::vec3& center, const glm::vec3& x, const glm::vec3& y, float angle, int segments)
		{
			glm::vec3 from = center + x;
			for (int i = 1; i <= segments; ++i) {
				const float at = angle * static_cast<float>(i) / static_cast<float>(segments);
				const glm::vec3 to = center + x * std::cos(at) + y * std::sin(at);
				line(from, to);
				from = to;
			}
		}

		void circle(const glm::vec3& center, const glm::vec3& x, const glm::vec3& y)
		{
			arc(center, x, y, glm::two_pi<float>(), k_circle_segments);
		}

		bool has_room() { return m_list->has_room(); }
		void drop(std::size_t segments) { m_list->drop(segments); }

	private:
		template<class T>
		void put(const T& item)
		{
			if (m_timed) {
				m_list->add_until(item, m_until);
			} else {
				m_list->add(item);
			}
		}

		scn::detail::debug_draw_list* m_list = nullptr;
		scn::debug_draw::style m_look;
		bool m_timed = false;
		double m_until = 0.0;
	};

	void draw_sphere(pen& out, const glm::vec3& center, float radius)
	{
		const glm::vec3 x{ radius, 0.f, 0.f };
		const glm::vec3 y{ 0.f, radius, 0.f };
		const glm::vec3 z{ 0.f, 0.f, radius };
		out.circle(center, x, y);
		out.circle(center, y, z);
		out.circle(center, z, x);
	}

	void draw_capsule(pen& out, const glm::vec3& from, const glm::vec3& to, float radius)
	{
		const float length = glm::length(to - from);
		if (!(length > 0.f)) {
			draw_sphere(out, from, radius);
			return;
		}
		const glm::vec3 axis = (to - from) / length;
		const auto [side, other] = sides_of(axis);
		out.circle(from, side * radius, other * radius);
		out.circle(to, side * radius, other * radius);
		for (const glm::vec3& way : { side, other }) {
			out.line(from + way * radius, to + way * radius);
			out.line(from - way * radius, to - way * radius);
			out.arc(from, way * radius, -axis * radius, glm::pi<float>(), k_circle_segments / 2);
			out.arc(to, way * radius, axis * radius, glm::pi<float>(), k_circle_segments / 2);
		}
	}

	void draw_box(pen& out, const glm::vec3& center, const glm::vec3& half, const glm::quat& turn)
	{
		const auto corner = [&](int index) {
			const glm::vec3 sign{ (index & 1) != 0 ? 1.f : -1.f, (index & 2) != 0 ? 1.f : -1.f, (index & 4) != 0 ? 1.f : -1.f };
			return center + turn * (half * sign);
		};
		for (int index = 0; index < 8; ++index) {
			for (const int side : { 1, 2, 4 }) {
				if ((index & side) == 0) out.line(corner(index), corner(index | side));
			}
		}
	}
}

void scn::detail::debug_draw_list::begin_frame(ecs::run_mode mode, double seconds)
{
	m_in_pause = mode == ecs::run_mode::pause;
	m_in_fixed_step = false;
	m_dropped = 0;
	if (!cfg_debug_draw.value()) {
		clear();
		return;
	}
	m_segments.begin_frame(m_in_pause, seconds);
	m_texts.begin_frame(m_in_pause, seconds);
}

void scn::detail::debug_draw_list::begin_fixed_step()
{
	m_in_fixed_step = true;
	m_segments.fixed.clear();
	m_texts.fixed.clear();
}

void scn::detail::debug_draw_list::clear()
{
	m_segments.clear();
	m_texts.clear();
}

bool scn::detail::debug_draw_list::has_room()
{
	return size() < max_segments();
}

void scn::detail::debug_draw_list::drop(std::size_t segments)
{
	m_dropped += segments;
	if (segments != 0 && !m_limit_told) {
		m_limit_told = true;
		egLOG_WARN("scene", "debug_draw: a world draws more than {} lines (debug/draw_max_lines), the rest is not shown", max_segments());
	}
}

void scn::detail::debug_draw_list::add(const debug_segment& segment)
{
	if (has_room()) {
		put(m_segments, segment);
	} else {
		drop(1);
	}
}

void scn::detail::debug_draw_list::add_until(const debug_segment& segment, double until)
{
	if (has_room()) {
		put_until(m_segments, segment, until);
	} else {
		drop(1);
	}
}

bool scn::detail::debug_draw_list::has_room_for_text()
{
	if (m_texts.size() < k_debug_texts) return true;
	if (!m_text_limit_told) {
		m_text_limit_told = true;
		egLOG_WARN("scene", "debug_draw: a world draws more than {} texts, the rest is not shown", k_debug_texts);
	}
	return false;
}

void scn::detail::debug_draw_list::add(const debug_text& text)
{
	if (has_room_for_text()) put(m_texts, text);
}

void scn::detail::debug_draw_list::add_until(const debug_text& text, double until)
{
	if (has_room_for_text()) put_until(m_texts, text, until);
}

bool scn::detail::debug_draw_list::on_owner_thread()
{
	if (std::this_thread::get_id() == m_owner) return true;
	if (!m_thread_told.exchange(true)) {
		egLOG_ERROR("scene", "debug_draw: main thread only, a call from another thread draws nothing");
	}
	return false;
}

void scn::detail::debug_draw_list::append_to(rnd::debug_draw_data_t& out) const
{
	if (size() == 0) return;
	std::size_t tested = 0;
	m_segments.visit([&](const debug_segment& segment) { tested += segment.depth_test ? 1 : 0; });
	out.lines.reserve(out.lines.size() + size() - tested);
	out.depth_tested.reserve(out.depth_tested.size() + tested);
	m_segments.visit([&](const debug_segment& segment) {
		(segment.depth_test ? out.depth_tested : out.lines).push_back({ segment.from, segment.to, segment.color });
	});
}

scn::detail::debug_draw_list* scn::detail::find_debug_draw(const entt::registry& world)
{
	const auto* port = world.ctx().find<debug_draw_port>();
	return port ? port->list.get() : nullptr;
}

bool scn::detail::shows_debug_draw(const entt::registry& world)
{
	const debug_draw_list* list = find_debug_draw(world);
	return list && cfg_debug_draw.value() && (list->size() != 0 || list->texts().size() != 0);
}

void scn::detail::extract_debug_draw(const entt::registry& world, rnd::debug_draw_data_t& out)
{
	if (shows_debug_draw(world)) find_debug_draw(world)->append_to(out);
}

bool scn::debug_draw::enabled(const entt::registry& world)
{
	return cfg_debug_draw.value() && detail::find_debug_draw(world);
}

void scn::debug_draw::line(const entt::registry& world, const glm::vec3& from, const glm::vec3& to, const style& look)
{
	if (pen out{ world, look }) out.line(from, to);
}

void scn::debug_draw::arrow(const entt::registry& world, const glm::vec3& from, const glm::vec3& to, const style& look)
{
	pen out{ world, look };
	if (!out) return;
	out.line(from, to);
	const float length = glm::length(to - from);
	if (!(length > 0.f)) return;
	const glm::vec3 axis = (to - from) / length;
	const float head = length * 0.2f;
	for (const glm::vec3& side : sides_of(axis)) {
		out.line(to, to - axis * head + side * head * 0.5f);
		out.line(to, to - axis * head - side * head * 0.5f);
	}
}

void scn::debug_draw::path(const entt::registry& world, std::span<const glm::vec3> points, const style& look)
{
	pen out{ world, look };
	if (!out) return;
	for (std::size_t i = 1; i < points.size(); ++i) out.line(points[i - 1], points[i]);
}

void scn::debug_draw::shape(const entt::registry& world, const scn::shape& volume, const style& look)
{
	pen out{ world, look };
	if (!out) return;
	switch (volume.kind) {
	case shape_kind::sphere: draw_sphere(out, volume.center, volume.radius); break;
	case shape_kind::capsule: draw_capsule(out, volume.center, volume.end, volume.radius); break;
	case shape_kind::box: draw_box(out, volume.center, volume.half_extents, glm::normalize(volume.rotation)); break;
	}
}

void scn::debug_draw::grid(const entt::registry& world, const glm::vec3& corner, const glm::vec3& cell_x, const glm::vec3& cell_y,
	const glm::ivec2& cells, const style& look)
{
	pen out{ world, look };
	if (!out || cells.x < 1 || cells.y < 1) return;
	const glm::vec3 all_x = cell_x * static_cast<float>(cells.x);
	const glm::vec3 all_y = cell_y * static_cast<float>(cells.y);
	// A line that is dropped takes no room, so a grid that is not finite would run to the end of its count.
	if (!is_finite(corner) || !is_finite(corner + all_x + all_y) || !is_finite(corner + all_y + all_x)) return;
	const auto rule = [&](const glm::vec3& step, int count, const glm::vec3& along) {
		for (std::int64_t i = 0; i <= count; ++i) {
			// The count comes from the caller: past the limit it must not cost the time of its loop.
			if (!out.has_room()) {
				out.drop(static_cast<std::size_t>(count - i + 1));
				return;
			}
			const glm::vec3 from = corner + step * static_cast<float>(i);
			out.line(from, from + along);
		}
	};
	rule(cell_x, cells.x, all_y);
	rule(cell_y, cells.y, all_x);
}

void scn::debug_draw::text(const entt::registry& world, const glm::vec3& at, std::string_view utf8, const style& look)
{
	if (pen out{ world, look }) out.text(at, utf8);
}
