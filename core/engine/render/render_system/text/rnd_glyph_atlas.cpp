#include <snk/render/text/rnd_glyph_atlas.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <snk/common/engine_assert.h>
#include <snk/common/logger/engine_log.h>

namespace rnd
{
	namespace
	{
		constexpr std::string_view k_reason_mismatch = "the raster's pixels do not match its size";
		constexpr std::string_view k_reason_too_large = "glyph larger than an atlas page";
		constexpr std::string_view k_reason_below_page = "atlas_max_bytes below one page";
		constexpr std::string_view k_reason_full = "atlas full";
		constexpr std::string_view k_reason_no_texture = "glyph atlas page has no texture";
	}

	glyph_atlas::glyph_atlas(const glyph_atlas_options& options, glyph_atlas_ports ports)
		: m_options(options)
		, m_ports(std::move(ports))
	{
		ASSERT_MSG(m_options.page_size > 0, "glyph atlas page size {} is not positive", m_options.page_size);
		ASSERT_MSG(m_options.padding >= m_options.spread, "glyph atlas padding {} is less than the SDF spread {}",
			m_options.padding, m_options.spread);
		m_options.padding = std::max(m_options.padding, std::max(m_options.spread, 0));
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

	void glyph_atlas::forget_font(std::uint64_t font)
	{
		if (m_font_generations.erase(font) == 0) {
			return;
		}
		const auto of_font = [font](const glyph_key& key) { return key.font == font; };
		const bool in_atlas = std::ranges::any_of(m_cells, [&](const auto& cell) { return of_font(cell.first); })
			|| std::ranges::any_of(m_in_flight, of_font) || std::ranges::any_of(m_refused, of_font);
		if (in_atlas) {
			clear();
		}
	}

	void glyph_atlas::clear()
	{
		++m_generation;
		m_cells.clear();
		m_in_flight.clear();
		m_queue.clear();
		m_refused.clear();
		m_reported.clear();
		m_problems.clear();
		m_uploads.clear();
		m_upload_cursor = 0;
		for (page_state& page : m_pages) {
			page.shelves.clear();
			page.next_y = 0;
		}
	}

	bool glyph_atlas::current(const glyph_request& request) const
	{
		if (request.atlas_generation != m_generation) {
			return false;
		}
		const auto font = m_font_generations.find(request.key.font);
		return font != m_font_generations.end() && font->second == request.font_generation;
	}

	const glyph_cell* glyph_atlas::find(const glyph_key& key) const
	{
		const auto it = m_cells.find(key);
		return it != m_cells.end() ? &it->second : nullptr;
	}

	bool glyph_atlas::request(const glyph_key& key)
	{
		const auto font = m_font_generations.find(key.font);
		if (font == m_font_generations.end() || m_cells.contains(key) || m_refused.contains(key)) {
			return false;
		}
		if (!m_in_flight.insert(key).second) {
			return false;
		}
		m_queue.push_back(glyph_request{ .key = key, .font_generation = font->second, .atlas_generation = m_generation });
		return true;
	}

	void glyph_atlas::take_requests(std::vector<glyph_request>& out)
	{
		out.clear();
		std::swap(out, m_queue);
	}

	void glyph_atlas::release(const glyph_request& request)
	{
		if (current(request)) {
			m_in_flight.erase(request.key);
		}
	}

	glyph_insert glyph_atlas::insert(glyph_raster raster)
	{
		const glyph_key key = raster.request.key;
		if (!current(raster.request)) {
			return glyph_insert::stale;
		}
		if (m_cells.contains(key)) {
			return glyph_insert::present;
		}
		const glm::ivec2 size = raster.size;
		if (size.x < 0 || size.y < 0
			|| raster.pixels.size() != static_cast<std::size_t>(size.x) * static_cast<std::size_t>(size.y)) {
			fail(raster.request, k_reason_mismatch);
			return glyph_insert::refused;
		}
		m_in_flight.erase(key);

		if (size.x == 0 || size.y == 0) {
			m_cells.emplace(key, glyph_cell{ .page = 0, .position = {}, .size = {}, .offset = raster.offset, .ready = true });
			return glyph_insert::placed;
		}
		const int page_size = m_options.page_size;
		if (size.x > page_size || size.y > page_size) {
			refuse(key, k_reason_too_large, std::format("glyph {} is {}x{} px, larger than an atlas page of {} px",
				key.glyph, size.x, size.y, page_size));
			return glyph_insert::refused;
		}
		std::uint32_t page = 0;
		glm::ivec2 position{ 0 };
		if (!place(size, page, position)) {
			const std::uint64_t page_bytes = static_cast<std::uint64_t>(page_size) * static_cast<std::uint64_t>(page_size);
			if (page_bytes > m_options.max_bytes) {
				refuse(key, k_reason_below_page, std::format("fonts/atlas_max_bytes {} is smaller than one page of {} "
					"bytes: no glyph is added", m_options.max_bytes, page_bytes));
			} else if (m_page_failed) {
				refuse(key, k_reason_no_texture, std::format("{} (page {}): glyph {} and further glyphs that need a new "
					"page are not added", k_reason_no_texture, m_pages.size(), key.glyph));
			} else {
				refuse(key, k_reason_full, std::format("the glyph atlas is full ({} pages of {} bytes, "
					"fonts/atlas_max_bytes {}): glyph {} and further new glyphs are not added", m_pages.size(), page_bytes,
					m_options.max_bytes, key.glyph));
			}
			return glyph_insert::refused;
		}
		m_cells.emplace(key, glyph_cell{ .page = page, .position = position, .size = size, .offset = raster.offset,
			.ready = false });

		// The page may hold texels of glyphs placed before a clear: the zero border keeps them out of reach of the
		// bilinear filter at the edges of this glyph's quad.
		const int border = m_options.padding;
		const int x0 = std::max(0, position.x - border);
		const int y0 = std::max(0, position.y - border);
		const int x1 = std::min(page_size, position.x + size.x + border);
		const int y1 = std::min(page_size, position.y + size.y + border);
		const atlas_region region{ .x = x0, .y = y0, .width = x1 - x0, .height = y1 - y0 };
		std::vector<std::uint8_t> pixels;
		if (region.width == size.x && region.height == size.y) {
			pixels = std::move(raster.pixels);
		} else {
			pixels.assign(static_cast<std::size_t>(region.width) * static_cast<std::size_t>(region.height), 0);
			for (int row = 0; row < size.y; ++row) {
				const auto from = raster.pixels.begin() + static_cast<std::ptrdiff_t>(row) * size.x;
				const auto to = static_cast<std::ptrdiff_t>(position.y - y0 + row) * region.width + (position.x - x0);
				std::copy(from, from + size.x, pixels.begin() + to);
			}
		}
		m_uploads.push_back(pending_upload{ .key = key, .page = page, .region = region, .pixels = std::move(pixels) });
		return glyph_insert::placed;
	}

	void glyph_atlas::fail(const glyph_request& request, std::string_view reason)
	{
		if (!current(request) || m_cells.contains(request.key)) {
			return;
		}
		m_in_flight.erase(request.key);
		refuse(request.key, reason, std::format("glyph {} cannot be rasterized: {}", request.key.glyph, reason));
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
		if (m_page_failed || (m_pages.size() + 1) * page_bytes > m_options.max_bytes) {
			return false;
		}
		const auto index = static_cast<std::uint32_t>(m_pages.size());
		if (m_ports.make_page && !m_ports.make_page(index, page_size)) {
			m_page_failed = true;
			return false;
		}
		m_pages.emplace_back();
		open_shelf(index);
		return true;
	}

	void glyph_atlas::refuse(const glyph_key& key, std::string_view reason, std::string message)
	{
		m_refused.insert(key);
		if (!m_reported.emplace(key.font, std::string{ reason }).second) {
			return;
		}
		egLOG_WARN("fonts", "font {}: {}", key.font, message);
		m_problems.push_back(atlas_problem{ .font = key.font, .message = std::move(message) });
	}

	std::size_t glyph_atlas::flush_uploads()
	{
		std::uint64_t spent = 0;
		std::size_t uploaded = 0;
		while (m_upload_cursor < m_uploads.size()) {
			const pending_upload& next = m_uploads[m_upload_cursor];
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
			++m_upload_cursor;
		}
		if (m_upload_cursor == m_uploads.size()) {
			m_uploads.clear();
			m_upload_cursor = 0;
		} else if (m_upload_cursor > m_uploads.size() / 2) {
			m_uploads.erase(m_uploads.begin(), m_uploads.begin() + static_cast<std::ptrdiff_t>(m_upload_cursor));
			m_upload_cursor = 0;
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
		const std::pair<std::uint64_t, const font_metrics_table*>* first_loaded = nullptr;
		for (const auto& entry : chain) {
			if (entry.second == nullptr) {
				continue;
			}
			if (first_loaded == nullptr) {
				first_loaded = &entry;
			}
			if (const std::uint32_t glyph = entry.second->glyph_of(codepoint); glyph != 0) {
				return { .font = entry.first, .glyph = glyph };
			}
		}
		return first_loaded != nullptr ? glyph_key{ .font = first_loaded->first, .glyph = 0 } : glyph_key{};
	}
}
