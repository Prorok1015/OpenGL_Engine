#include "edt_thumbnail.h"
#include <snk/image/img_downscale.h>
#include <snk/image/img_image.h>
#include <snk/platform/plt_beneath.h>
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <format>
#include <limits>
#include <span>
#include <string_view>
#include <vector>

namespace {

	// One pixel of the picture as RGBA, from 1 (grey), 2 (grey, alpha), 3 or 4 channels.
	void rgba_at(const unsigned char* pixel, int channels, unsigned char out[4])
	{
		switch (channels) {
		case 1: out[0] = out[1] = out[2] = pixel[0]; out[3] = 255; break;
		case 2: out[0] = out[1] = out[2] = pixel[0]; out[3] = pixel[1]; break;
		case 3: out[0] = pixel[0]; out[1] = pixel[1]; out[2] = pixel[2]; out[3] = 255; break;
		default: out[0] = pixel[0]; out[1] = pixel[1]; out[2] = pixel[2]; out[3] = pixel[3]; break;
		}
	}

}

std::optional<edt::thumbnail_pixels> edt::downscale_to_thumbnail(const unsigned char* data, int width, int height, int channels,
	bool bottom_up, int max_side)
{
	if (!data || width <= 0 || height <= 0 || channels < 1 || channels > 4 || max_side <= 0) {
		return std::nullopt;
	}
	const std::size_t source_bytes = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * static_cast<std::size_t>(channels);
	std::vector<unsigned char> scaled;
	thumbnail_pixels out;
	if (!img::downscale_box(std::span<const unsigned char>(data, source_bytes), width, height, channels,
		bottom_up ? img::row_order::bottom_first : img::row_order::top_first, max_side, img::row_order::top_first, scaled, out.width, out.height)) {
		return std::nullopt;
	}
	const std::size_t pixels = static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height);
	out.rgba.resize(pixels * 4);
	for (std::size_t i = 0; i < pixels; ++i) {
		rgba_at(scaled.data() + i * static_cast<std::size_t>(channels), channels, out.rgba.data() + i * 4);
	}
	return out;
}

bool edt::thumbnail_decodable(std::string_view path)
{
	std::string lower{ path };
	std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	for (const std::string_view suffix : { ".png", ".jpg", ".jpeg", ".bmp", ".tga", ".hdr" }) {
		if (lower.ends_with(suffix)) {
			return true;
		}
	}
	return false;
}

edt::thumbnail_decoded edt::decode_thumbnail_file(const std::filesystem::path& root, const std::filesystem::path& relative)
{
	std::optional<platform::beneath::file_stamp> ignored;
	return decode_thumbnail_file(root, relative, ignored);
}

edt::thumbnail_decoded edt::decode_thumbnail_file(const std::filesystem::path& root, const std::filesystem::path& relative,
	std::optional<platform::beneath::file_stamp>& read_stamp)
{
	thumbnail_decoded out;
	read_stamp.reset();
	platform::beneath::read_request request;
	request.root = root;
	request.folder = relative.parent_path();
	request.leaf = relative.filename();
	request.max_bytes = k_thumbnail_max_file_bytes;
	std::vector<std::byte> bytes;
	const platform::beneath::read_result read = platform::beneath::read_beneath(request, bytes);
	switch (read.status) {
	case platform::beneath::read_status::ok: break;
	case platform::beneath::read_status::too_large:
		out.error = std::format("the file is larger than {} MiB", k_thumbnail_max_file_bytes / (1024 * 1024));
		return out;
	case platform::beneath::read_status::not_regular:
		out.error = "it is not a regular file";
		return out;
	case platform::beneath::read_status::missing:
		out.error = "the file is gone";
		return out;
	default:
		out.error = read.error.empty() ? std::string{ "it cannot be read" } : read.error;
		return out;
	}

	read_stamp = read.stamp;
	const auto* encoded = reinterpret_cast<const unsigned char*>(bytes.data());
	const int length = static_cast<int>((std::min)(bytes.size(), static_cast<std::size_t>(std::numeric_limits<int>::max())));
	int width = 0;
	int height = 0;
	int channels = 0;
	if (!img::image::info_from_memory(encoded, length, width, height, channels)) {
		out.error = "the picture header cannot be read";
		return out;
	}
	if (width <= 0 || height <= 0 || width > k_thumbnail_max_picture_side || height > k_thumbnail_max_picture_side
		|| static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) > k_thumbnail_max_picture_pixels) {
		out.error = std::format("the picture is too large ({}x{})", width, height);
		return out;
	}
	const img::image picture = img::image::read_from_memory(encoded, length);
	if (!picture.data() || picture.width() <= 0 || picture.height() <= 0) {
		out.error = "the picture cannot be decoded";
		return out;
	}
	out.pixels = downscale_to_thumbnail(picture.data(), picture.width(), picture.height(), picture.channels(),
		picture.flipped() == img::image_flip::vertical);
	if (!out.pixels) {
		out.error = "the picture has an unsupported format";
	}
	return out;
}
