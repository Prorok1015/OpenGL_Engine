#include <snk/font_rasterizer/fnt_sdf.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string_view>
#include <vector>

#include <boost/test/unit_test.hpp>

#include <snk/common/logger/engine_log.h>

// Report-only (#1653, EPIC-68 sections 4.2 and 4.6): how far the coverage a shader gets from one SDF at em 48 is from
// the outline's true coverage, per spread and text size, to choose spread and mips. It fails only on a crash or an
// invalid result, never on the numbers.

namespace
{
	constexpr std::uint32_t k_reference_em_px = 256;
	// The reference only needs the sign of the field; a small spread keeps FreeType's work at em 256 low.
	constexpr std::int32_t k_reference_spread_px = 4;
	constexpr std::uint32_t k_candidate_em_px = 48;
	constexpr std::array<std::int32_t, 3> k_spreads{ 4, 6, 8 };
	constexpr std::array<int, 5> k_sizes_px{ 12, 16, 24, 48, 96 };
	// 18 glyphs (bowls, diagonals, digits) keep the test well under 2 s in Debug.
	constexpr std::u32string_view k_sample = U"aegosRSW0123456789";
	constexpr double k_bad_error = 0.25;

	std::vector<std::byte> read_font(const char* file)
	{
		const std::filesystem::path path = std::filesystem::path(SNK_CORE_RES_DIR) / "fonts" / file;
		std::ifstream stream(path, std::ios::binary);
		BOOST_REQUIRE_MESSAGE(stream.good(), path.string());
		const std::vector<char> chars((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
		std::vector<std::byte> bytes(chars.size());
		for (std::size_t i = 0; i < chars.size(); ++i) {
			bytes[i] = static_cast<std::byte>(chars[i]);
		}
		return bytes;
	}

	// FreeType stores 128 + d / spread * 128 with |d| truncated, 127 above the edge at most (ftsdfcommon.c,
	// map_fixed_to_sdf): 128 is the outline, 255 is 127/128 of the spread inside, 0 the whole spread outside.
	double decode_distance_px(double byte, std::int32_t spread)
	{
		return (byte - 128.0) / 128.0 * static_cast<double>(spread);
	}

	bool inside(std::uint8_t byte)
	{
		return byte >= 128;
	}

	// Output pixels, y up from the pen, half-open.
	struct pixel_box
	{
		int x0 = 0;
		int y0 = 0;
		int x1 = 0;
		int y1 = 0;
	};

	// `scale` is output px per raster px; `left`/`top` place the raster's top-left corner from the pen.
	pixel_box raster_box(const fnt::sdf_glyph& glyph, double scale)
	{
		return { static_cast<int>(std::floor(glyph.left * scale)), static_cast<int>(std::floor((glyph.top - glyph.height) * scale)),
			static_cast<int>(std::ceil((glyph.left + glyph.width) * scale)), static_cast<int>(std::ceil(glyph.top * scale)) };
	}

	void grow(pixel_box& box, const pixel_box& other)
	{
		box.x0 = std::min(box.x0, other.x0);
		box.y0 = std::min(box.y0, other.y0);
		box.x1 = std::max(box.x1, other.x1);
		box.y1 = std::max(box.y1, other.y1);
	}

	struct weight
	{
		int index = 0;
		double value = 0.0;
	};

	// The cells [origin + i, origin + i + 1), i in 0..count, that overlap [low, high), each with its overlap length.
	void overlaps(double low, double high, double origin, int count, std::vector<weight>& out)
	{
		out.clear();
		const int first = std::max(0, static_cast<int>(std::floor(low - origin)));
		const int last = std::min(count, static_cast<int>(std::ceil(high - origin)));
		for (int i = first; i < last; ++i) {
			const double value = std::min(high, origin + i + 1) - std::max(low, origin + i);
			if (value > 0.0) {
				out.push_back({ i, value });
			}
		}
	}

	// The em-256 inside mask box-averaged over each output pixel of `box` at `size_px` px/em; rows top-down.
	std::vector<double> reference_coverage(const fnt::sdf_glyph& glyph, const std::vector<std::uint8_t>& mask, int size_px,
		const pixel_box& box)
	{
		const double mask_px_per_output_px = static_cast<double>(k_reference_em_px) / size_px;
		const int columns = box.x1 - box.x0;
		const int rows = box.y1 - box.y0;
		std::vector<std::vector<weight>> column_weights(static_cast<std::size_t>(columns));
		for (int c = 0; c < columns; ++c) {
			const double low = (box.x0 + c) * mask_px_per_output_px;
			overlaps(low, low + mask_px_per_output_px, glyph.left, glyph.width, column_weights[static_cast<std::size_t>(c)]);
		}
		const double area = mask_px_per_output_px * mask_px_per_output_px;
		std::vector<double> coverage(static_cast<std::size_t>(columns) * static_cast<std::size_t>(rows), 0.0);
		std::vector<weight> row_weights;
		row_weights.reserve(static_cast<std::size_t>(mask_px_per_output_px) + 2);
		const std::uint8_t* const cells = mask.data();
		for (int r = 0; r < rows; ++r) {
			const int y = box.y1 - 1 - r;
			// Mask row i covers pen y [top - i - 1, top - i), so it is measured as top - y.
			overlaps(glyph.top - (y + 1) * mask_px_per_output_px, glyph.top - y * mask_px_per_output_px, 0.0, glyph.height, row_weights);
			for (int c = 0; c < columns; ++c) {
				double sum = 0.0;
				for (const weight& row : row_weights) {
					const std::uint8_t* const line = cells + static_cast<std::size_t>(row.index) * static_cast<std::size_t>(glyph.width);
					for (const weight& column : column_weights[static_cast<std::size_t>(c)]) {
						sum += line[column.index] * row.value * column.value;
					}
				}
				coverage[static_cast<std::size_t>(r) * static_cast<std::size_t>(columns) + static_cast<std::size_t>(c)] = sum / area;
			}
		}
		return coverage;
	}

	// Linear filtering with clamp-to-edge, as the atlas sampler does; `column`/`row` are in texels with texel centers at integer + 0.5.
	double sample_bilinear(const fnt::sdf_glyph& glyph, double column, double row)
	{
		const double fx = column - 0.5;
		const double fy = row - 0.5;
		const double cx = std::floor(fx);
		const double cy = std::floor(fy);
		const double tx = fx - cx;
		const double ty = fy - cy;
		const auto at = [&](double x, double y) {
			const int xi = std::clamp(static_cast<int>(x), 0, glyph.width - 1);
			const int yi = std::clamp(static_cast<int>(y), 0, glyph.height - 1);
			return static_cast<double>(glyph.pixels[static_cast<std::size_t>(yi) * static_cast<std::size_t>(glyph.width) + static_cast<std::size_t>(xi)]);
		};
		const double top = at(cx, cy) * (1.0 - tx) + at(cx + 1.0, cy) * tx;
		const double bottom = at(cx, cy + 1.0) * (1.0 - tx) + at(cx + 1.0, cy + 1.0) * tx;
		return top * (1.0 - ty) + bottom * ty;
	}

	struct error_sum
	{
		double absolute = 0.0;
		double max = 0.0;
		char max_glyph = '?';
		std::uint64_t over = 0;
		std::uint64_t pixels = 0;
	};

	void require_raster(const fnt::sdf_glyph& glyph, char letter, std::uint32_t em_px)
	{
		BOOST_REQUIRE_MESSAGE(glyph.ok, "'" << letter << "' at em " << em_px << ": " << glyph.error);
		BOOST_REQUIRE_MESSAGE(glyph.width > 0 && glyph.height > 0, "'" << letter << "' at em " << em_px << " has an empty raster");
		BOOST_REQUIRE(glyph.pixels.size() == static_cast<std::size_t>(glyph.width) * static_cast<std::size_t>(glyph.height));
	}
}

BOOST_AUTO_TEST_SUITE(FntSdfReadability)

BOOST_AUTO_TEST_CASE(ReportCoverageErrorBySpreadAndSize)
{
	const std::vector<std::byte> font = read_font("NotoSans-Regular.ttf");
	const std::vector<std::uint32_t> glyphs = fnt::glyph_indices(font, std::span<const char32_t>(k_sample.data(), k_sample.size()));
	BOOST_REQUIRE(glyphs.size() == k_sample.size());
	for (std::size_t i = 0; i < glyphs.size(); ++i) {
		BOOST_REQUIRE_MESSAGE(glyphs[i] != 0, "no glyph for '" << static_cast<char>(k_sample[i]) << "'");
	}

	fnt::sdf_settings reference_settings;
	reference_settings.em_px = k_reference_em_px;
	reference_settings.spread_px = k_reference_spread_px;
	// Wide letters at em 256 plus the padding come near the default 256 px.
	reference_settings.max_bitmap_px = 512;
	const std::vector<fnt::sdf_glyph> reference = fnt::rasterize_sdf(font, glyphs, reference_settings);
	BOOST_REQUIRE(reference.size() == glyphs.size());

	std::array<std::vector<fnt::sdf_glyph>, k_spreads.size()> candidates;
	for (std::size_t s = 0; s < k_spreads.size(); ++s) {
		fnt::sdf_settings settings;
		settings.em_px = k_candidate_em_px;
		settings.spread_px = k_spreads[s];
		candidates[s] = fnt::rasterize_sdf(font, glyphs, settings);
		BOOST_REQUIRE(candidates[s].size() == glyphs.size());
	}

	std::array<std::array<error_sum, k_sizes_px.size()>, k_spreads.size()> errors{};
	bool finite = true;
	for (std::size_t g = 0; g < glyphs.size(); ++g) {
		const char letter = static_cast<char>(k_sample[g]);
		const fnt::sdf_glyph& outline = reference[g];
		require_raster(outline, letter, k_reference_em_px);
		for (const auto& candidate : candidates) {
			require_raster(candidate[g], letter, k_candidate_em_px);
		}
		std::vector<std::uint8_t> mask(outline.pixels.size());
		std::transform(outline.pixels.begin(), outline.pixels.end(), mask.begin(), [](std::uint8_t byte) -> std::uint8_t { return inside(byte) ? 1 : 0; });
		BOOST_REQUIRE_MESSAGE(std::find(mask.begin(), mask.end(), std::uint8_t{ 1 }) != mask.end(), "'" << letter << "' has no inside pixel");

		for (std::size_t p = 0; p < k_sizes_px.size(); ++p) {
			const int size_px = k_sizes_px[p];
			const double candidate_scale = static_cast<double>(size_px) / k_candidate_em_px;
			pixel_box box = raster_box(outline, static_cast<double>(size_px) / k_reference_em_px);
			for (const auto& candidate : candidates) {
				grow(box, raster_box(candidate[g], candidate_scale));
			}
			const std::vector<double> truth = reference_coverage(outline, mask, size_px, box);
			const int columns = box.x1 - box.x0;
			const int rows = box.y1 - box.y0;

			for (std::size_t s = 0; s < k_spreads.size(); ++s) {
				const fnt::sdf_glyph& field = candidates[s][g];
				error_sum& sum = errors[s][p];
				for (int r = 0; r < rows; ++r) {
					const double center_y = (box.y1 - 1 - r) + 0.5;
					for (int c = 0; c < columns; ++c) {
						const double center_x = (box.x0 + c) + 0.5;
						const double byte = sample_bilinear(field, center_x / candidate_scale - field.left, field.top - center_y / candidate_scale);
						const double distance = decode_distance_px(byte, k_spreads[s]) * candidate_scale;
						const double coverage = std::clamp(0.5 + distance, 0.0, 1.0);
						const double expected = truth[static_cast<std::size_t>(r) * static_cast<std::size_t>(columns) + static_cast<std::size_t>(c)];
						if (!std::isfinite(coverage) || !std::isfinite(expected) || expected < 0.0 || expected > 1.0 + 1e-9) {
							finite = false;
						}
						if (coverage <= 0.0 && expected <= 0.0) {
							continue;
						}
						const double error = std::abs(coverage - expected);
						sum.absolute += error;
						if (error > sum.max) {
							sum.max = error;
							sum.max_glyph = letter;
						}
						sum.over += error > k_bad_error ? 1 : 0;
						++sum.pixels;
					}
				}
			}
		}
	}
	BOOST_REQUIRE_MESSAGE(finite, "a coverage is NaN, infinite or outside 0..1");

	egLOG_INFO("fonts",
		"SDF readability: {} glyphs of Noto Sans \"aegosRSW0123456789\"; reference = em {} inside mask (byte >= 128 of a spread {} SDF) "
		"box-averaged per output px; one output px spans {:.1f}/{:.1f}/{:.1f}/{:.1f}/{:.1f} mask px at {}/{}/{}/{}/{} px, so the "
		"reference is coarse above 48 px",
		glyphs.size(), k_reference_em_px, k_reference_spread_px, 256.0 / k_sizes_px[0], 256.0 / k_sizes_px[1], 256.0 / k_sizes_px[2],
		256.0 / k_sizes_px[3], 256.0 / k_sizes_px[4], k_sizes_px[0], k_sizes_px[1], k_sizes_px[2], k_sizes_px[3], k_sizes_px[4]);
	egLOG_INFO("fonts", "candidate = em {} SDF, bilinear at output pixel centers, coverage = clamp(0.5 + d_px * size / {}, 0, 1)",
		k_candidate_em_px, k_candidate_em_px);
	for (std::size_t s = 0; s < k_spreads.size(); ++s) {
		for (std::size_t p = 0; p < k_sizes_px.size(); ++p) {
			const error_sum& sum = errors[s][p];
			BOOST_REQUIRE_MESSAGE(sum.pixels > 0, "spread " << k_spreads[s] << " at " << k_sizes_px[p] << " px counted no pixel");
			const double mean = sum.absolute / static_cast<double>(sum.pixels);
			const double share = static_cast<double>(sum.over) / static_cast<double>(sum.pixels);
			BOOST_REQUIRE(std::isfinite(mean));
			BOOST_REQUIRE(std::isfinite(sum.max));
			BOOST_REQUIRE(std::isfinite(share));
			egLOG_INFO("fonts", "spread {} size {:>2} px: mean |err| {:.4f}  max {:.3f} ('{}')  share > {:.2f}: {:.4f}  pixels {}", k_spreads[s],
				k_sizes_px[p], mean, sum.max, sum.max_glyph, k_bad_error, share, sum.pixels);
		}
	}
}

BOOST_AUTO_TEST_SUITE_END()
