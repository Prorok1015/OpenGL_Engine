#include <snk/render/rnd_view_order.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/common/mem_allocator.h>

#include <algorithm>

namespace
{
	const res::tag& output_tag(const rnd::render_packet_t& packet)
	{
		return rnd::targets_backbuffer(packet.camera.color_targets) ? res::tag::null : packet.camera.color_targets[0];
	}
}

rnd::view_order::view_order(std::span<const render_packet_t> packets, const texture_manager& textures)
	: m_outputs(ds::frame_allocator())
	, m_output_of(ds::frame_allocator())
	, m_drawn(packets.size(), std::uint8_t{ 0 }, ds::frame_allocator())
	, m_shows(ds::frame_allocator())
	, m_cycles(ds::frame_allocator())
{
	m_outputs.reserve(packets.size());
	m_output_of.reserve(packets.size());
	for (std::size_t i = 0; i < packets.size(); ++i) {
		const res::tag& tag = output_tag(packets[i]);
		auto found = std::ranges::find_if(m_outputs, [&](const output& known) { return output_tag(packets[known.first]) == tag; });
		if (found == m_outputs.end()) {
			m_outputs.push_back({ static_cast<std::uint32_t>(i), tag.is_valid() ? textures.id_of(tag) : texture_id{} });
			found = m_outputs.end() - 1;
		}
		++found->views_left;
		m_output_of.push_back(static_cast<std::uint32_t>(found - m_outputs.begin()));
	}

	m_shows.resize(m_outputs.size() * m_outputs.size());
	if (std::ranges::none_of(m_outputs, [](const output& known) { return known.texture.is_valid(); })) {
		return;
	}
	std::size_t shown_outputs = 0;
	for (std::size_t i = 0; i < packets.size(); ++i) {
		const std::size_t consumer = m_output_of[i];
		const auto show = [&](texture_id texture) {
			if (!texture.is_valid()) {
				return;
			}
			const auto shown = std::ranges::find(m_outputs, texture, &output::texture);
			if (shown != m_outputs.end() && shown != m_outputs.begin() + static_cast<std::ptrdiff_t>(consumer)) {
				std::uint8_t& mark = m_shows[consumer * m_outputs.size() + static_cast<std::size_t>(shown - m_outputs.begin())];
				shown_outputs += mark == 0 ? 1u : 0u;
				mark = 1;
			}
		};
		for (const per_draw_params& own : packets[i].per_draw) show(own.texture);
		for (const view_overlay& overlay : packets[i].overlays) show(overlay.texture);
	}
	m_cycles.reserve(shown_outputs);
}
