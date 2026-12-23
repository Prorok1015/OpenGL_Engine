#pragma once

#include <snk/common/snk_api.h>
#include <snk/render/text/rnd_font_metrics.h>
#include <snk/render/texture/rnd_texture_id.h>

#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <glm/vec2.hpp>
#include <glm/vec4.hpp>

namespace rnd
{
	// Distance field range of the SDF rasterizer, px at its em size (EPIC-68 section 4.2).
	inline constexpr int sdf_spread_px = 6;
	// The em the SDF rasterizer makes its bitmaps at (EPIC-68 section 4.2).
	inline constexpr int sdf_em_px = 48;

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

	// A glyph to rasterize, as glyph_atlas::take_requests hands it out. The rasterizer gives it back unchanged in its
	// raster (or to glyph_atlas::fail): the generations tell a batch that finished after a clear from a current one.
	struct glyph_request
	{
		glyph_key key;
		std::uint64_t font_generation = 0;
		std::uint64_t atlas_generation = 0;

		friend bool operator==(const glyph_request&, const glyph_request&) = default;
	};

	// What a rasterizer returns for one glyph: an R8 SDF bitmap. A glyph that draws nothing (a space) is 0x0; a glyph
	// the rasterizer cannot make (a FreeType error) goes to glyph_atlas::fail, not here as 0x0.
	struct glyph_raster
	{
		glyph_request request;
		glm::ivec2 size{ 0 };
		// Bearing of the bitmap's top-left corner from the pen on the baseline, in px at the rasterizer's em size: x
		// right, y up (FreeType's bitmap_left, bitmap_top).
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
		int spread = sdf_spread_px;
		// Of the rasters put into this atlas: a text of size S draws a cell at S / em_px of its pixels.
		int em_px = sdf_em_px;
		// Free texels between two glyphs, at least `spread`. Each glyph is uploaded with a zero border this wide, so
		// texels left on a page by a glyph of before a clear never touch a new one.
		int padding = sdf_spread_px;
		// cfg fonts/atlas_max_bytes; the atlas holds as many whole pages as fit.
		std::uint64_t max_bytes = 16ull * 1024 * 1024;
		std::uint64_t upload_bytes_per_frame = 1024ull * 1024;
	};

	// How the atlas reaches the GPU; an empty function is not called.
	struct glyph_atlas_ports
	{
		// Called once per page index, ever. The new page must be zero-filled. False: the page has no storage, so the atlas
		// opens no page from then on and refuses the glyphs that need one, with a problem row.
		std::function<bool(std::uint32_t page, int page_size)> make_page;
		std::function<void(std::uint32_t page, const atlas_region& region, std::span<const std::uint8_t> pixels)> upload;
		// The texture a draw reads the page from; no id for a page without one.
		std::function<texture_id(std::uint32_t page)> page_texture{};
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
		// Dropped: the request was handed out before a clear, or the font was forgotten.
		stale,
		// Not placed and not requested again until a clear: no room under max_bytes, a page without storage, larger than
		// a page, or a raster whose pixels do not match its size (reported as a failure).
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
		// A font that was unloaded: clears the atlas if it has glyphs in it or being rasterized.
		void forget_font(std::uint64_t font);

		// nullptr when the glyph has no cell; see glyph_cell::ready. The pointer is good until the next clear (until
		// generation() changes). A zero-size glyph has a cell that lies on no page.
		const glyph_cell* find(const glyph_key& key) const;
		// Whether a glyph without a cell gets none until a clear.
		bool is_refused(const glyph_key& key) const { return m_refused.contains(key); }
		// Queues a glyph of a noted font that has no cell, is not queued or being rasterized and was not refused since
		// the last clear. A key stays in flight until its raster is inserted, it fails or the atlas is cleared.
		bool request(const glyph_key& key);
		// Swaps the queue into `out` (cleared first), so both buffers keep their capacity when `out` is reused.
		void take_requests(std::vector<glyph_request>& out);

		// A request handed out by take_requests that will not come back (its batch was dropped): the key leaves the
		// in-flight set without being refused, so the next request() queues it again. Nothing when either generation
		// is no longer the current one.
		void release(const glyph_request& request);

		glyph_insert insert(glyph_raster raster);
		// The rasterizer could not make the glyph: it is refused until a clear and reported once per (font, reason).
		// A request of before a clear is ignored.
		void fail(const glyph_request& request, std::string_view reason);

		// Uploads the pending regions in order until upload_bytes_per_frame is spent, at least one a call so a region
		// larger than the budget still goes. Returns the number of regions uploaded. Called in extract.
		std::size_t flush_uploads();
		std::size_t pending_uploads() const noexcept { return m_uploads.size() - m_upload_cursor; }

		// One row per (font, reason) since the last clear; a clear drops the rows not taken yet.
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
		bool current(const glyph_request& request) const;
		bool place(glm::ivec2 size, std::uint32_t& page, glm::ivec2& position);
		void refuse(const glyph_key& key, std::string_view reason, std::string message);

		glyph_atlas_options m_options;
		glyph_atlas_ports m_ports;
		std::uint64_t m_generation = 0;
		std::unordered_map<std::uint64_t, std::uint64_t> m_font_generations;
		std::vector<page_state> m_pages;
		std::unordered_map<glyph_key, glyph_cell, glyph_key_hash> m_cells;
		std::unordered_set<glyph_key, glyph_key_hash> m_in_flight;
		std::vector<glyph_request> m_queue;
		std::unordered_set<glyph_key, glyph_key_hash> m_refused;
		std::set<std::pair<std::uint64_t, std::string>> m_reported;
		std::vector<atlas_problem> m_problems;
		std::vector<pending_upload> m_uploads;
		std::size_t m_upload_cursor = 0;
		// make_page returned false: that page index is never asked for again, so no page is opened any more.
		bool m_page_failed = false;
	};

	// The fallback chain of section 4.2: the first font of `chain` that has a glyph for `codepoint`, else .notdef
	// (glyph 0) of the first font that has metrics; {0, 0} when none has. Entries with no metrics (a font still
	// loading) are skipped. A `?` in place of .notdef is the caller's last resort.
	SNK_API glyph_key resolve_glyph(std::span<const std::pair<std::uint64_t, const font_metrics_table*>> chain,
		char32_t codepoint);
}
