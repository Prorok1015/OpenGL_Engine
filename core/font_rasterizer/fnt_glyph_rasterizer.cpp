#include <snk/font_rasterizer/fnt_glyph_rasterizer.h>
#include <snk/font_rasterizer/fnt_font_metrics.h>
#include <snk/common/engine_assert.h>
#include <algorithm>
#include <cstddef>
#include <format>
#include <string>
#include <utility>
#include <vector>

namespace fnt
{
	freetype_glyph_rasterizer::freetype_glyph_rasterizer(const sdf_settings& settings)
		: m_settings(settings)
	{
		ASSERT_MSG(m_settings.spread_px == rnd::sdf_spread_px, "glyph rasterizer spread {} px is not the atlas spread {} px",
			m_settings.spread_px, rnd::sdf_spread_px);
	}

	rnd::glyph_rasterizer_interface::batch_result freetype_glyph_rasterizer::rasterize(std::span<const std::byte> font_bytes,
		std::uint32_t face_index, std::span<const rnd::glyph_request> requests, std::stop_token stop) const
	{
		batch_result result;
		if (font_bytes.size() > k_max_font_file_bytes) {
			const std::string reason = std::format("font file of {} bytes is over the {} MiB limit", font_bytes.size(),
				k_max_font_file_bytes / (1024 * 1024));
			result.failures.reserve(requests.size());
			for (const rnd::glyph_request& request : requests) {
				result.failures.emplace_back(request, reason);
			}
			return result;
		}

		sdf_settings settings = m_settings;
		settings.face_index = face_index;
		result.rasters.reserve(requests.size());
		std::vector<std::uint32_t> glyphs;
		glyphs.reserve(k_glyphs_per_call);
		for (std::size_t first = 0; first < requests.size(); first += k_glyphs_per_call) {
			if (stop.stop_requested()) {
				result.cancelled.assign(requests.begin() + static_cast<std::ptrdiff_t>(first), requests.end());
				break;
			}
			const auto group = requests.subspan(first, std::min(k_glyphs_per_call, requests.size() - first));
			glyphs.clear();
			for (const rnd::glyph_request& request : group) {
				glyphs.push_back(request.key.glyph);
			}
			std::vector<sdf_glyph> made = rasterize_sdf(font_bytes, glyphs, settings);
			ASSERT_MSG(made.size() == group.size(), "rasterize_sdf returned {} glyphs for {}", made.size(), group.size());
			for (std::size_t i = 0; i < group.size(); ++i) {
				if (i >= made.size()) {
					result.failures.emplace_back(group[i], "the rasterizer returned no glyph");
					continue;
				}
				sdf_glyph& glyph = made[i];
				if (!glyph.ok) {
					result.failures.emplace_back(group[i], std::move(glyph.error));
					continue;
				}
				rnd::glyph_raster raster;
				raster.request = group[i];
				raster.size = { glyph.width, glyph.height };
				raster.offset = { glyph.left, glyph.top };
				raster.pixels = std::move(glyph.pixels);
				result.rasters.push_back(std::move(raster));
			}
		}
		return result;
	}
}
