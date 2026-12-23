#pragma once
// Reference pictures of the text (US-68-H, #1657), in tests/data/text_golden. A picture that is missing or differs is
// written to generated_text_golden/ next to the test binary, with a .diff.png of the differing pixels in red: CI uploads
// that folder, and its pictures are the bytes to commit after a look at them.

#include <boost/test/unit_test.hpp>
#include <snk/image/img_image.h>
#include <snk/render/rnd_capture_service.h>
#include <snk/render/rnd_image_compare.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

namespace test_util::text_golden
{
	// A shift of a text by one pixel differs in far more pixels than these, at far more than this share of the range.
	inline constexpr double k_fuzz_pct = 4.0;
	inline constexpr std::int64_t k_max_diff_pixels = 8;

	using picture = rnd::captured_image;

	inline bool same(const picture& a, const picture& b)
	{
		const auto diff = rnd::compare_rgb_of_rgba8({ a.size.x, a.size.y, a.rgba }, { b.size.x, b.size.y, b.rgba }, k_fuzz_pct);
		return diff && diff->diff_pixels <= k_max_diff_pixels;
	}

	inline std::optional<picture> read_png(const std::filesystem::path& path)
	{
		std::ifstream in(path, std::ios::binary);
		if (!in) return std::nullopt;
		const std::vector<char> bytes{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
		const img::image decoded = img::image::read_from_memory(reinterpret_cast<const unsigned char*>(bytes.data()),
			static_cast<int>(bytes.size()));
		if (!decoded.data() || decoded.channels() < 3) return std::nullopt;
		picture out;
		out.size = { decoded.width(), decoded.height() };
		out.rgba.assign(static_cast<std::size_t>(out.size.x) * out.size.y * 4, std::byte{ 255 });
		for (int y = 0; y < out.size.y; ++y) {
			const int from = decoded.flipped() == img::image_flip::vertical ? out.size.y - 1 - y : y;
			for (int x = 0; x < out.size.x; ++x) {
				std::memcpy(&out.rgba[(static_cast<std::size_t>(y) * out.size.x + x) * 4],
					decoded.data() + (static_cast<std::size_t>(from) * out.size.x + x) * decoded.channels(), 3);
			}
		}
		return out;
	}

	inline void write_png(const std::filesystem::path& path, const picture& image)
	{
		std::filesystem::create_directories(path.parent_path());
		const std::vector<std::byte> png = rnd::capture_service::encode_png(image);
		std::ofstream out(path, std::ios::binary);
		out.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
	}

	inline picture diff_of(const picture& expected, const picture& found)
	{
		picture out = expected;
		for (std::size_t i = 0; i < out.rgba.size(); i += 4) {
			bool differs = false;
			for (std::size_t c = 0; c < 3; ++c) {
				const int delta = std::abs(std::to_integer<int>(expected.rgba[i + c]) - std::to_integer<int>(found.rgba[i + c]));
				differs = differs || delta > k_fuzz_pct / 100.0 * 255.0;
			}
			for (std::size_t c = 0; c < 3; ++c) {
				out.rgba[i + c] = differs ? std::byte{ static_cast<unsigned char>(c == 0 ? 255 : 0) }
					: std::byte{ static_cast<unsigned char>(std::to_integer<int>(expected.rgba[i + c]) / 3) };
			}
		}
		return out;
	}

	// Does not stop the case on a difference, so one run writes every picture.
	inline void check(const std::string& name, const picture& found)
	{
		const std::filesystem::path golden = std::filesystem::path(SNK_REPO_ROOT_DIR) / "tests/data/text_golden" / (name + ".png");
		const std::optional<picture> expected = read_png(golden);
		if (expected && same(*expected, found)) return;
		const std::filesystem::path generated = std::filesystem::path("generated_text_golden");
		write_png(generated / (name + ".png"), found);
		if (expected && expected->size == found.size) {
			write_png(generated / (name + ".diff.png"), diff_of(*expected, found));
		}
		BOOST_ERROR((expected ? "the picture differs from " : "no reference picture ") << golden.generic_string()
			<< " (see the generated_text_golden artifact)");
	}
}
