#pragma once

#include <snk/common/snk_api.h>
#include <snk/render/text/rnd_font_metrics.h>

#include <compare>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <glm/vec2.hpp>
#include <glm/vec4.hpp>

namespace rnd
{
	// A cell of the atlas is keyed by the glyph index, not the codepoint (EPIC-68 section 4.2). `font` is the caller's
	// opaque id of a font.
	struct glyph_key
	{
		std::uint64_t font = 0;
		std::uint32_t glyph = 0;

		friend auto operator<=>(const glyph_key&, const glyph_key&) = default;
	};

	struct glyph_key_hash
	{
		std::size_t operator()(const glyph_key& key) const noexcept
		{
			const std::uint64_t mixed = key.font * 0x9E3779B97F4A7C15ull ^ key.glyph;
			return std::hash<std::uint64_t>{}(mixed);
		}
	};

	// What a rasterizer returns for one glyph: an R8 SDF bitmap.
	struct glyph_raster
	{
		glyph_key key;
		// The generation of the font the raster was made from: a raster of an older one is dropped by insert.
		std::uint64_t font_generation = 0;
		glm::ivec2 size{ 0 };
		// Bearing of the bitmap's top-left corner from the pen, in px at the rasterizer's em size.
		glm::ivec2 offset{ 0 };
		// size.x * size.y bytes, row after row.
		std::vector<std::uint8_t> pixels;
	};

	// Texels {x, y} .. +{width, height} of a page.
	struct atlas_region
	{
		int x = 0;
		int y = 0;
		int width = 0;
		int height = 0;
	};

	struct glyph_cell
	{
		std::uint32_t page = 0;
		glm::ivec2 position{ 0 };
		glm::ivec2 size{ 0 };
		glm::ivec2 offset{ 0 };
		// Placed but not uploaded yet: the text draws an empty advance until it is.
		bool ready = false;

		// {u0, v0, u1, v1} in the page, rows counted as they were uploaded.
		glm::vec4 uv_rect(int page_size) const noexcept
		{
			const float scale = page_size > 0 ? 1.0f / static_cast<float>(page_size) : 0.0f;
			return { static_cast<float>(position.x) * scale, static_cast<float>(position.y) * scale,
				static_cast<float>(position.x + size.x) * scale, static_cast<float>(position.y + size.y) * scale };
		}
	};

	struct glyph_atlas_options
	{
		// R8 pages of page_size x page_size texels.
		int page_size = 2048;
		// Free texels between two glyphs; not less than the SDF spread.
		int padding = 6;
		// cfg fonts/atlas_max_bytes.
		std::uint64_t max_bytes = 16ull * 1024 * 1024;
		std::uint64_t upload_bytes_per_frame = 1024ull * 1024;
	};

	// How the atlas reaches the GPU; an empty function is not called.
	struct glyph_atlas_ports
	{
		// Called once per page index, ever.
		std::function<void(std::uint32_t page, int page_size)> make_page;
		std::function<void(std::uint32_t page, const atlas_region& region, std::span<const std::uint8_t> pixels)> upload;
	};

	struct atlas_problem
	{
		std::uint64_t font = 0;
		std::string message;
	};

	enum class glyph_insert : std::uint8_t
	{
		placed,
		// Already in the atlas.
		present,
		// Dropped: an unknown font, a raster of an older generation of the font, or pixels that do not match its size.
		stale,
		// No room under max_bytes, or larger than a page.
		refused,
	};

	// The SDF glyph atlas shared by all fonts (EPIC-68 section 4.2): shelf packing on pages that are only ever added,
	// up to max_bytes. A shelf packer frees no cell, so a new generation of any font clears the whole atlas and packing
	// restarts on the pages already made. Main thread only; take_requests() is the batch a worker rasterizes.
	class SNK_API glyph_atlas
	{
	public:
		glyph_atlas(const glyph_atlas_options& options, glyph_atlas_ports ports);

		// The first call for a font records its generation; another generation of a known font clears the atlas.
		void note_font(std::uint64_t font, std::uint64_t generation);

		// nullptr when the glyph has no cell; see glyph_cell::ready.
		const glyph_cell* find(const glyph_key& key) const;
		// Queues a glyph of a noted font that has no cell, is not queued or being rasterized and was not refused since
		// the last clear. A key stays requested until its raster is inserted or the atlas is cleared.
		bool request(const glyph_key& key);
		std::vector<glyph_key> take_requests();

		glyph_insert insert(const glyph_raster& raster);

		// Uploads the pending regions in order until upload_bytes_per_frame is spent, at least one a call so a region
		// larger than the budget still goes. Returns the number of regions uploaded. Called in extract.
		std::size_t flush_uploads();
		std::size_t pending_uploads() const noexcept { return m_uploads.size(); }

		std::vector<atlas_problem> take_problems();

		std::uint32_t pages() const noexcept { return static_cast<std::uint32_t>(m_pages.size()); }
		std::uint64_t bytes() const noexcept;
		std::uint64_t generation() const noexcept { return m_generation; }
		const glyph_atlas_options& options() const noexcept { return m_options; }

	private:
		struct shelf
		{
			int y = 0;
			int height = 0;
			int next_x = 0;
		};

		struct page_state
		{
			std::vector<shelf> shelves;
			int next_y = 0;
		};

		struct pending_upload
		{
			glyph_key key;
			std::uint32_t page = 0;
			atlas_region region;
			std::vector<std::uint8_t> pixels;
		};

		void clear();
		bool place(glm::ivec2 size, std::uint32_t& page, glm::ivec2& position);
		void refuse(const glyph_key& key, std::string message);

		glyph_atlas_options m_options;
		glyph_atlas_ports m_ports;
		std::uint64_t m_generation = 0;
		std::unordered_map<std::uint64_t, std::uint64_t> m_font_generations;
		std::vector<page_state> m_pages;
		std::unordered_map<glyph_key, glyph_cell, glyph_key_hash> m_cells;
		std::unordered_set<glyph_key, glyph_key_hash> m_requested;
		std::vector<glyph_key> m_queue;
		std::unordered_set<glyph_key, glyph_key_hash> m_refused;
		std::unordered_set<std::uint64_t> m_reported_fonts;
		std::vector<atlas_problem> m_problems;
		std::deque<pending_upload> m_uploads;
	};

	// The fallback chain of section 4.2: the first font of `chain` that has a glyph for `codepoint`, else .notdef
	// (glyph 0) of the first font; {0, 0} for an empty chain. Entries with no metrics are skipped. A `?` in place of
	// .notdef is the caller's last resort.
	SNK_API glyph_key resolve_glyph(std::span<const std::pair<std::uint64_t, const font_metrics_table*>> chain,
		char32_t codepoint);
}
