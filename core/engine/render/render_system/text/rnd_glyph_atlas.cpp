#include <snk/render/text/rnd_glyph_atlas.h>

#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <snk/common/engine_assert.h>
#include <snk/common/logger/engine_log.h>

namespace rnd
{
	glyph_atlas::glyph_atlas(const glyph_atlas_options& options, glyph_atlas_ports ports)
		: m_options(options)
		, m_ports(std::move(ports))
	{
		ASSERT_MSG(m_options.page_size > 0, "glyph atlas page size {} is not positive", m_options.page_size);
		if (m_options.padding < 0) {
			m_options.padding = 0;
		}
	}

	void glyph_atlas::note_font(std::uint64_t font, std::uint64_t generation)
	{
		const auto [it, added] = m_font_generations.try_emplace(font, generation);
		if (added || it->second == generation) {
			return;
		}
		it->second = generation;
		clear();
	}

	void glyph_atlas::clear()
	{
		++m_generation;
		m_cells.clear();
		m_requested.clear();
		m_queue.clear();
		m_refused.clear();
		m_reported_fonts.clear();
		m_uploads.clear();
		for (page_state& page : m_pages) {
			page.shelves.clear();
			page.next_y = 0;
		}
	}

	const glyph_cell* glyph_atlas::find(const glyph_key& key) const
	{
		const auto it = m_cells.find(key);
		return it != m_cells.end() ? &it->second : nullptr;
	}

	bool glyph_atlas::request(const glyph_key& key)
	{
		if (!m_font_generations.contains(key.font) || m_cells.contains(key) || m_refused.contains(key)) {
			return false;
		}
		if (!m_requested.insert(key).second) {
			return false;
		}
		m_queue.push_back(key);
		return true;
	}

	std::vector<glyph_key> glyph_atlas::take_requests()
	{
		return std::exchange(m_queue, {});
	}

	glyph_insert glyph_atlas::insert(const glyph_raster& raster)
	{
		const glyph_key& key = raster.key;
		const auto font = m_font_generations.find(key.font);
		if (font == m_font_generations.end() || font->second != raster.font_generation) {
			return glyph_insert::stale;
		}
		if (m_cells.contains(key)) {
			return glyph_insert::present;
		}
		const glm::ivec2 size = raster.size;
		if (size.x < 0 || size.y < 0
			|| raster.pixels.size() != static_cast<std::size_t>(size.x) * static_cast<std::size_t>(size.y)) {
			egLOG_ERROR("fonts", "glyph {} of font {}: {} bytes for a {}x{} raster, dropped", key.glyph, key.font,
				raster.pixels.size(), size.x, size.y);
			return glyph_insert::stale;
		}
		m_requested.erase(key);

		if (size.x == 0 || size.y == 0) {
			m_cells.emplace(key, glyph_cell{ .page = 0, .position = {}, .size = {}, .offset = raster.offset, .ready = true });
			return glyph_insert::placed;
		}
		if (size.x > m_options.page_size || size.y > m_options.page_size) {
			refuse(key, std::format("glyph {} is {}x{} px, larger than an atlas page of {} px", key.glyph, size.x, size.y,
				m_options.page_size));
			return glyph_insert::refused;
		}
		std::uint32_t page = 0;
		glm::ivec2 position{ 0 };
		if (!place(size, page, position)) {
			refuse(key, std::format("the glyph atlas is full ({} bytes, fonts/atlas_max_bytes): glyph {} and further new "
				"glyphs are not added", m_options.max_bytes, key.glyph));
			return glyph_insert::refused;
		}
		m_cells.emplace(key, glyph_cell{ .page = page, .position = position, .size = size, .offset = raster.offset,
			.ready = false });
		m_uploads.push_back(pending_upload{ .key = key, .page = page,
			.region = atlas_region{ .x = position.x, .y = position.y, .width = size.x, .height = size.y },
			.pixels = raster.pixels });
		return glyph_insert::placed;
	}

	bool glyph_atlas::place(glm::ivec2 size, std::uint32_t& page, glm::ivec2& position)
	{
		const int page_size = m_options.page_size;
		const int padding = m_options.padding;

		shelf* best = nullptr;
		std::uint32_t best_page = 0;
		for (std::uint32_t index = 0; index < m_pages.size(); ++index) {
			for (shelf& each : m_pages[index].shelves) {
				if (each.height >= size.y && each.next_x + size.x <= page_size
					&& (best == nullptr || each.height < best->height)) {
					best = &each;
					best_page = index;
				}
			}
		}
		if (best != nullptr) {
			page = best_page;
			position = { best->next_x, best->y };
			best->next_x += size.x + padding;
			return true;
		}

		const auto open_shelf = [&](std::uint32_t index) {
			page_state& state = m_pages[index];
			state.shelves.push_back(shelf{ .y = state.next_y, .height = size.y, .next_x = size.x + padding });
			page = index;
			position = { 0, state.next_y };
			state.next_y += size.y + padding;
		};
		for (std::uint32_t index = 0; index < m_pages.size(); ++index) {
			if (m_pages[index].next_y + size.y <= page_size) {
				open_shelf(index);
				return true;
			}
		}

		const std::uint64_t page_bytes = static_cast<std::uint64_t>(page_size) * static_cast<std::uint64_t>(page_size);
		if ((m_pages.size() + 1) * page_bytes > m_options.max_bytes) {
			return false;
		}
		const auto index = static_cast<std::uint32_t>(m_pages.size());
		m_pages.emplace_back();
		if (m_ports.make_page) {
			m_ports.make_page(index, page_size);
		}
		open_shelf(index);
		return true;
	}

	void glyph_atlas::refuse(const glyph_key& key, std::string message)
	{
		m_refused.insert(key);
		if (!m_reported_fonts.insert(key.font).second) {
			return;
		}
		egLOG_WARN("fonts", "font {}: {}", key.font, message);
		m_problems.push_back(atlas_problem{ .font = key.font, .message = std::move(message) });
	}

	std::size_t glyph_atlas::flush_uploads()
	{
		std::uint64_t spent = 0;
		std::size_t uploaded = 0;
		while (!m_uploads.empty()) {
			pending_upload& next = m_uploads.front();
			const std::uint64_t bytes = next.pixels.size();
			if (uploaded > 0 && spent + bytes > m_options.upload_bytes_per_frame) {
				break;
			}
			if (m_ports.upload) {
				m_ports.upload(next.page, next.region, std::span<const std::uint8_t>{ next.pixels });
			}
			const auto cell = m_cells.find(next.key);
			ASSERT_MSG(cell != m_cells.end(), "pending upload of glyph {} of font {} has no cell", next.key.glyph,
				next.key.font);
			if (cell != m_cells.end()) {
				cell->second.ready = true;
			}
			spent += bytes;
			++uploaded;
			m_uploads.pop_front();
		}
		return uploaded;
	}

	std::vector<atlas_problem> glyph_atlas::take_problems()
	{
		return std::exchange(m_problems, {});
	}

	std::uint64_t glyph_atlas::bytes() const noexcept
	{
		const auto page_size = static_cast<std::uint64_t>(m_options.page_size);
		return m_pages.size() * page_size * page_size;
	}

	glyph_key resolve_glyph(std::span<const std::pair<std::uint64_t, const font_metrics_table*>> chain,
		char32_t codepoint)
	{
		for (const auto& [font, metrics] : chain) {
			if (metrics != nullptr) {
				if (const std::uint32_t glyph = metrics->glyph_of(codepoint); glyph != 0) {
					return { .font = font, .glyph = glyph };
				}
			}
		}
		return chain.empty() ? glyph_key{} : glyph_key{ .font = chain.front().first, .glyph = 0 };
	}
}
