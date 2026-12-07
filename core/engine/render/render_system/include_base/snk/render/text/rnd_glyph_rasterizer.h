#pragma once

#include <snk/render/text/rnd_glyph_atlas.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

namespace rnd
{
	// Makes the SDF bitmaps of a batch of glyph_atlas::take_requests (EPIC-68 sections 4.1 and 4.2). Called on a worker,
	// any number of calls at once, over the same font bytes too; it never touches the atlas. The caller hands the
	// results to the atlas on the main thread: each raster to glyph_atlas::insert, each failure to glyph_atlas::fail.
	// Implemented by the FreeType library's adapter (#1653 PR 2).
	class glyph_rasterizer_interface
	{
	public:
		// Every request comes back once, in `rasters` (a glyph that draws nothing as 0x0), in `failures` with the
		// reason or in `cancelled`, its request unchanged in all three.
		struct batch_result
		{
			std::vector<glyph_raster> rasters;
			std::vector<std::pair<glyph_request, std::string>> failures;
			// Not rasterized because `stop` was requested before their turn.
			std::vector<glyph_request> cancelled;
		};

		virtual ~glyph_rasterizer_interface() = default;
		// All `requests` are glyphs of the face `face_index` of `font_bytes`; the bytes are untrusted and must stay alive
		// for the call. `stop` is checked between glyphs (or groups of glyphs), never inside one.
		virtual batch_result rasterize(std::span<const std::byte> font_bytes, std::uint32_t face_index,
			std::span<const glyph_request> requests, std::stop_token stop) const = 0;
	};
}
