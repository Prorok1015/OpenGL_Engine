#pragma once
#include <snk/ecs/ecs_system_registry.hpp>
#include <entt/entity/fwd.hpp>
#include <glm/glm.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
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

	inline constexpr std::size_t k_debug_text_bytes = 256;
	inline constexpr std::size_t k_debug_texts = 256;

	struct debug_text
	{
		glm::vec3 at{ 0.f };
		glm::vec4 color{ 1.f };
		bool depth_test = false;
		std::uint16_t length = 0;
		// Its own bytes: a text of every frame takes nothing from the heap.
		std::array<char, k_debug_text_bytes> bytes{};

		std::string_view view() const { return { bytes.data(), length }; }
	};

	// Items of one kind by when they go.
	template<class T>
	struct debug_items
	{
		struct timed_item
		{
			T item;
			double until = 0.0;
		};

		std::vector<T> frame;
		// Drawn in Pause by a run_in_edit system: over the last picture of the game, for a frame of the pause.
		std::vector<T> paused;
		std::vector<T> fixed;
		std::vector<timed_item> timed;

		std::size_t size() const { return frame.size() + paused.size() + fixed.size() + timed.size(); }

		void begin_frame(bool in_pause, double seconds)
		{
			paused.clear();
			if (!in_pause) frame.clear();
			std::erase_if(timed, [seconds](const timed_item& each) { return each.until <= seconds; });
		}

		void clear()
		{
			frame.clear();
			paused.clear();
			fixed.clear();
			timed.clear();
		}

		template<class Visit>
		void visit(Visit&& each) const
		{
			for (const auto* list : { &frame, &paused, &fixed }) {
				for (const T& item : *list) each(item);
			}
			for (const timed_item& item : timed) each(item.item);
		}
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
		void add(const debug_text& text);
		void add_until(const debug_text& text, double until);
		bool has_room();
		void drop(std::size_t segments);

		bool on_owner_thread();
		// The segments.
		std::size_t size() const { return m_segments.size(); }
		const debug_items<debug_text>& texts() const { return m_texts; }
		std::size_t dropped_this_frame() const { return m_dropped; }
		void append_to(rnd::debug_draw_data_t& out) const;

	private:
		template<class T>
		void put(debug_items<T>& items, const T& item)
		{
			(m_in_fixed_step ? items.fixed : m_in_pause ? items.paused : items.frame).push_back(item);
		}
		// The world's time stands in Pause: drawn every frame of it, timed items would pile up to the limit.
		template<class T>
		void put_until(debug_items<T>& items, const T& item, double until)
		{
			if (m_in_pause) {
				put(items, item);
			} else {
				items.timed.push_back({ item, until });
			}
		}
		bool has_room_for_text();

		debug_items<debug_segment> m_segments;
		debug_items<debug_text> m_texts;
		std::size_t m_dropped = 0;
		bool m_in_pause = false;
		bool m_in_fixed_step = false;
		bool m_limit_told = false;
		bool m_text_limit_told = false;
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
	// Whether the views of the world have debug lines or labels of it now; false when they are switched off.
	bool shows_debug_draw(const entt::registry& world);
	void extract_debug_draw(const entt::registry& world, rnd::debug_draw_data_t& out);
}
