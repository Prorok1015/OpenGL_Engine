#pragma once
#include <snk/ecs/ecs_system_registry.hpp>
#include <entt/entity/fwd.hpp>
#include <glm/glm.hpp>
#include <atomic>
#include <cstddef>
#include <memory>
#include <thread>
#include <vector>

namespace rnd { struct debug_draw_data_t; }

namespace scn::detail
{
	struct debug_segment
	{
		glm::vec3 from{ 0.f };
		glm::vec3 to{ 0.f };
		glm::vec4 color{ 1.f };
		bool depth_test = false;
	};

	// What scn::debug_draw drew in one world and still shows.
	class debug_draw_list
	{
	public:
		// `seconds`: the world's time of the new frame.
		void begin_frame(ecs::run_mode mode, double seconds);
		void begin_fixed_step();
		void end_fixed_steps() { m_in_fixed_step = false; }
		void clear();

		// `until`: the world's time the segment goes at; without it, and in Pause, with the frame or the fixed step.
		void add(const debug_segment& segment);
		void add_until(const debug_segment& segment, double until);
		bool has_room();
		void drop(std::size_t segments);

		bool on_owner_thread();
		std::size_t size() const { return m_frame.size() + m_paused.size() + m_fixed.size() + m_timed.size(); }
		std::size_t dropped_this_frame() const { return m_dropped; }
		void append_to(rnd::debug_draw_data_t& out) const;

	private:
		struct timed_segment
		{
			debug_segment segment;
			double until = 0.0;
		};

		template<class Visit>
		void visit(Visit&& each) const;

		std::vector<debug_segment> m_frame;
		// Drawn in Pause by a run_in_edit system: over the last picture of the game, for a frame of the pause.
		std::vector<debug_segment> m_paused;
		std::vector<debug_segment> m_fixed;
		std::vector<timed_segment> m_timed;
		std::size_t m_dropped = 0;
		bool m_in_pause = false;
		bool m_in_fixed_step = false;
		bool m_limit_told = false;
		std::atomic<bool> m_thread_told = false;
		const std::thread::id m_owner = std::this_thread::get_id();
	};

	// In the ctx of a world's registry: a pointer, so a system draws through its const registry.
	struct debug_draw_port
	{
		std::unique_ptr<debug_draw_list> list = std::make_unique<debug_draw_list>();
	};

	// Null for a registry that is no world's.
	debug_draw_list* find_debug_draw(const entt::registry& world);
	// Whether the views of the world have debug lines of it now; false when they are switched off.
	bool shows_debug_draw(const entt::registry& world);
	void extract_debug_draw(const entt::registry& world, rnd::debug_draw_data_t& out);
}
