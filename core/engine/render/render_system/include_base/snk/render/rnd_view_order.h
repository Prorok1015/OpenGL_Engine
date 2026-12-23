#pragma once
#include <snk/common/snk_api.h>
#include <snk/render/rnd_render_packet.hpp>

#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <span>
#include <vector>

namespace rnd
{
	class texture_manager;

	// The order the views of a frame are drawn in (EPIC-85 section 3.1, #1624). The packets keep their places, by layer. Before
	// the first view of an output (the window or a texture) come the views that draw into the textures any view of that output
	// shows (per_draw_params::texture, view_overlay::texture), whatever their layers: never between two layers of one picture, whose depth they
	// would take. Without such textures it is the order of the packets. One frame only: it lives on the frame allocator.
	class view_order
	{
	public:
		// Two outputs that show each other, each as a packet that draws into it: `consumer` shows what `shown` held before.
		struct cycle
		{
			std::uint32_t consumer = 0;
			std::uint32_t shown = 0;
		};

		// `packets` must outlive the order and stay in place.
		SNK_API view_order(std::span<const render_packet_t> packets, const texture_manager& textures);

		// Calls draw(index) for the packets that come before `packet`, then for it; not for one drawn already.
		template<class Draw>
		void draw(std::size_t packet, Draw&& draw)
		{
			open(m_output_of[packet], draw);
			draw_once(packet, draw);
		}

		// Inside the call for `packet`: it drew into its output. A view whose pipeline did not build, say, does not.
		void set_drawn(std::size_t packet) { m_outputs[m_output_of[packet]].drawn = true; }

		// Inside the call for `packet`, after set_drawn: the texture it draws into, when views of the frame did draw into it
		// (set_drawn) and none comes after this one.
		texture_id finished_texture(std::size_t packet) const
		{
			const output& drawn_into = m_outputs[m_output_of[packet]];
			return drawn_into.views_left == 0 && drawn_into.drawn ? drawn_into.texture : texture_id{};
		}

		// Those met so far.
		std::span<const cycle> cycles() const noexcept { return m_cycles; }

	private:
		enum class state : std::uint8_t { untouched, resolving, open };

		struct output
		{
			std::uint32_t first = 0;
			texture_id texture;
			std::uint32_t views_left = 0;
			bool drawn = false;
			state now = state::untouched;
		};

		bool shows(std::size_t consumer, std::size_t shown) const { return m_shows[consumer * m_outputs.size() + shown] != 0; }

		template<class Draw>
		void open(std::size_t consumer, Draw& draw)
		{
			if (m_outputs[consumer].now != state::untouched) {
				return;
			}
			m_outputs[consumer].now = state::resolving;
			for (std::size_t shown = 0; shown < m_outputs.size(); ++shown) {
				if (!shows(consumer, shown)) {
					continue;
				}
				if (m_outputs[shown].now == state::resolving) {
					m_cycles.push_back({ m_outputs[consumer].first, m_outputs[shown].first });
					continue;
				}
				open(shown, draw);
				for (std::size_t packet = 0; packet < m_output_of.size(); ++packet) {
					if (m_output_of[packet] == shown) draw_once(packet, draw);
				}
			}
			m_outputs[consumer].now = state::open;
		}

		template<class Draw>
		void draw_once(std::size_t packet, Draw& draw)
		{
			if (!m_drawn[packet]) {
				m_drawn[packet] = 1;
				--m_outputs[m_output_of[packet]].views_left;
				draw(packet);
			}
		}

		std::pmr::vector<output> m_outputs;
		std::pmr::vector<std::uint32_t> m_output_of;
		std::pmr::vector<std::uint8_t> m_drawn;
		// [consumer * outputs + shown]; an output is not marked as shown in itself.
		std::pmr::vector<std::uint8_t> m_shows;
		std::pmr::vector<cycle> m_cycles;
	};
}
