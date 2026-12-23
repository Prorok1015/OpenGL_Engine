#pragma once
#include "fnt_api.h"
#include "fnt_sdf.h"
#include <snk/render/text/rnd_glyph_atlas.h>
#include <snk/render/text/rnd_glyph_rasterizer.h>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stop_token>

namespace fnt
{
	// rnd::glyph_rasterizer_interface over rasterize_sdf (EPIC-68 sections 4.1 and 4.2). Holds only its settings, so any
	// number of rasterize calls may run at once on any threads.
	class SNK_FONT_RASTERIZER_API freetype_glyph_rasterizer final : public rnd::glyph_rasterizer_interface
	{
	public:
		// rasterize_sdf opens a FreeType library and face of its own per call: a batch is cut into groups of this many
		// glyphs, one call each, and the stop token is checked between groups. Opening a face over bytes in memory
		// only reads the table directory, so a group of 16 costs that once per 16 glyphs and a stop waits for at most
		// 16 glyphs.
		static constexpr std::size_t k_glyphs_per_call = 16;

		// em_px and spread_px of `settings` are those of the whole atlas; spread_px must be rnd::sdf_spread_px, the
		// shader's constant. Its face_index is ignored: each rasterize call names its face.
		explicit freetype_glyph_rasterizer(const sdf_settings& settings = sdf_settings{});

		// A font file over k_max_font_file_bytes fails every request without calling FreeType.
		batch_result rasterize(std::span<const std::byte> font_bytes, std::uint32_t face_index,
			std::span<const rnd::glyph_request> requests, std::stop_token stop) const override;

		const sdf_settings& settings() const noexcept { return m_settings; }

	private:
		sdf_settings m_settings;
	};

	static_assert(sdf_settings{}.spread_px == rnd::sdf_spread_px, "the default SDF spread is the atlas's");
	static_assert(sdf_settings{}.em_px == rnd::sdf_em_px, "the default SDF em is the atlas's");
}
