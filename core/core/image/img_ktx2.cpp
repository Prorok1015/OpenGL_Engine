#include <snk/image/img_ktx2.h>
#include <algorithm>
#include <array>
#include <bit>
#include <format>
#include <string_view>
#include <utility>

namespace
{
	constexpr std::array<unsigned char, 12> k_magic{ 0xAB, 'K', 'T', 'X', ' ', '2', '0', 0xBB, '\r', '\n', 0x1A, '\n' };
	constexpr std::size_t k_header_bytes = 80;
	constexpr std::size_t k_level_entry_bytes = 24;
	constexpr std::size_t k_block_bytes = 16;
	constexpr std::string_view k_orientation_key = "KTXorientation";
	// Right and up.
	constexpr std::string_view k_orientation = "ru";
	constexpr std::string_view k_writer_key = "KTXwriter";
	constexpr std::string_view k_writer = "Snake cook";

	// VkFormat.
	constexpr std::uint32_t k_vk_bc5_unorm = 141;
	constexpr std::uint32_t k_vk_bc7_unorm = 145;

	// Khronos Data Format: the colour models of the two, and what a sample of each holds.
	constexpr std::uint8_t k_model_bc5 = 132;
	constexpr std::uint8_t k_model_bc7 = 134;

	class writer
	{
	public:
		template<class T>
		void put(T value)
		{
			for (std::size_t i = 0; i < sizeof(T); ++i) bytes.push_back(static_cast<std::byte>((value >> (8 * i)) & 0xFF));
		}
		void put_text(std::string_view text)
		{
			for (const char c : text) bytes.push_back(static_cast<std::byte>(c));
			bytes.push_back(std::byte{ 0 });
		}
		void align(std::size_t to) { bytes.resize((bytes.size() + to - 1) / to * to); }

		std::vector<std::byte> bytes;
	};

	template<class T>
	T get(std::span<const std::byte> file, std::size_t at)
	{
		T value = 0;
		for (std::size_t i = 0; i < sizeof(T); ++i) value |= static_cast<T>(std::to_integer<T>(file[at + i]) << (8 * i));
		return value;
	}

	std::vector<std::byte> data_format_descriptor(img::block_format format)
	{
		const std::uint8_t samples = format == img::block_format::bc5 ? 2 : 1;
		const std::uint16_t block_size = static_cast<std::uint16_t>(24 + 16 * samples);
		writer out;
		out.put<std::uint32_t>(std::uint32_t{ 4 } + block_size);
		out.put<std::uint32_t>(0); // the basic descriptor of Khronos
		out.put<std::uint16_t>(2);
		out.put<std::uint16_t>(block_size);
		out.put<std::uint8_t>(format == img::block_format::bc5 ? k_model_bc5 : k_model_bc7);
		out.put<std::uint8_t>(1); // the primaries of BT.709
		out.put<std::uint8_t>(1); // linear: the slot of a material says whether it holds sRGB colours
		out.put<std::uint8_t>(0);
		for (const std::uint8_t side : std::array<std::uint8_t, 4>{ 3, 3, 0, 0 }) out.put<std::uint8_t>(side);
		out.put<std::uint64_t>(k_block_bytes);
		const std::uint8_t bits = static_cast<std::uint8_t>(128 / samples);
		for (std::uint8_t sample = 0; sample < samples; ++sample) {
			out.put<std::uint16_t>(static_cast<std::uint16_t>(sample * bits));
			out.put<std::uint8_t>(static_cast<std::uint8_t>(bits - 1));
			out.put<std::uint8_t>(sample);
			out.put<std::uint32_t>(0);
			out.put<std::uint32_t>(0);
			out.put<std::uint32_t>(0xFFFFFFFF);
		}
		return out.bytes;
	}

	std::vector<std::byte> key_values()
	{
		writer out;
		for (const auto& [key, value] : { std::pair{ k_orientation_key, k_orientation }, std::pair{ k_writer_key, k_writer } }) {
			out.put<std::uint32_t>(static_cast<std::uint32_t>(key.size() + value.size() + 2));
			out.put_text(key);
			out.put_text(value);
			out.align(4);
		}
		return out.bytes;
	}

	// The value of `key` with its closing 0, empty when there is none. `data` holds the entries.
	std::string_view value_of(std::span<const std::byte> data, std::string_view key)
	{
		while (data.size() >= 4) {
			const std::uint32_t size = get<std::uint32_t>(data, 0);
			if (size > data.size() - 4) return {};
			const std::string_view entry{ reinterpret_cast<const char*>(data.data() + 4), size };
			if (entry.size() > key.size() && entry.starts_with(key) && entry[key.size()] == '\0') return entry.substr(key.size() + 1);
			const std::size_t whole = 4 + (std::size_t{ size } + 3) / 4 * 4;
			data = data.subspan(std::min(whole, data.size()));
		}
		return {};
	}
}

std::uint32_t img::full_mip_chain(std::uint32_t width, std::uint32_t height) noexcept
{
	return static_cast<std::uint32_t>(std::bit_width(std::max({ width, height, 1u })));
}

bool img::is_ktx2(std::span<const std::byte> file) noexcept
{
	return file.size() >= k_magic.size()
		&& std::ranges::equal(file.first(k_magic.size()), k_magic, {}, [](std::byte b) { return std::to_integer<unsigned char>(b); });
}

std::vector<std::byte> img::write_ktx2(const block_image& image)
{
	const std::vector<std::byte> format = data_format_descriptor(image.format);
	const std::vector<std::byte> values = key_values();
	const std::size_t index_end = k_header_bytes + image.levels.size() * k_level_entry_bytes;
	const std::size_t values_at = index_end + format.size();

	// The smallest level lies first, so a reader that streams has something to show early.
	std::vector<std::uint64_t> offsets(image.levels.size());
	std::uint64_t end = values_at + values.size();
	for (std::size_t level = image.levels.size(); level-- > 0;) {
		end = (end + k_block_bytes - 1) / k_block_bytes * k_block_bytes;
		offsets[level] = end;
		end += image.levels[level].size();
	}

	writer out;
	out.bytes.reserve(static_cast<std::size_t>(end));
	for (const unsigned char byte : k_magic) out.bytes.push_back(static_cast<std::byte>(byte));
	out.put<std::uint32_t>(image.format == block_format::bc5 ? k_vk_bc5_unorm : k_vk_bc7_unorm);
	out.put<std::uint32_t>(1);
	out.put<std::uint32_t>(image.width);
	out.put<std::uint32_t>(image.height);
	out.put<std::uint32_t>(0); // depth
	out.put<std::uint32_t>(0); // layers
	out.put<std::uint32_t>(1); // faces
	out.put<std::uint32_t>(static_cast<std::uint32_t>(image.levels.size()));
	out.put<std::uint32_t>(0); // supercompression
	out.put<std::uint32_t>(static_cast<std::uint32_t>(index_end));
	out.put<std::uint32_t>(static_cast<std::uint32_t>(format.size()));
	out.put<std::uint32_t>(static_cast<std::uint32_t>(values_at));
	out.put<std::uint32_t>(static_cast<std::uint32_t>(values.size()));
	out.put<std::uint64_t>(0);
	out.put<std::uint64_t>(0);
	for (std::size_t level = 0; level < image.levels.size(); ++level) {
		out.put<std::uint64_t>(offsets[level]);
		out.put<std::uint64_t>(image.levels[level].size());
		out.put<std::uint64_t>(image.levels[level].size());
	}
	out.bytes.insert(out.bytes.end(), format.begin(), format.end());
	out.bytes.insert(out.bytes.end(), values.begin(), values.end());
	for (std::size_t level = image.levels.size(); level-- > 0;) {
		out.align(k_block_bytes);
		out.bytes.insert(out.bytes.end(), image.levels[level].begin(), image.levels[level].end());
	}
	return out.bytes;
}

std::string img::read_ktx2(std::span<const std::byte> file, block_image& out)
{
	if (!is_ktx2(file)) return "not a KTX2 file";
	if (file.size() < k_header_bytes) return "the file is cut short";
	block_image read;
	switch (const std::uint32_t format = get<std::uint32_t>(file, 12)) {
	case k_vk_bc7_unorm: read.format = block_format::bc7; break;
	case k_vk_bc5_unorm: read.format = block_format::bc5; break;
	default: return std::format("its format (VkFormat {}) is neither BC7 nor BC5 UNORM", format);
	}
	read.width = get<std::uint32_t>(file, 20);
	read.height = get<std::uint32_t>(file, 24);
	if (read.width < 1 || read.height < 1 || read.width > max_ktx2_side || read.height > max_ktx2_side) {
		return std::format("its size {}x{} is not within 1 to {}", read.width, read.height, max_ktx2_side);
	}
	const bool flat = get<std::uint32_t>(file, 28) == 0 && get<std::uint32_t>(file, 32) == 0 && get<std::uint32_t>(file, 36) == 1;
	if (!flat) return "it is not one 2D picture";
	const std::uint32_t levels = get<std::uint32_t>(file, 40);
	if (levels < 1 || levels > full_mip_chain(read.width, read.height)) return std::format("a picture of its size has no {} levels", levels);
	if (get<std::uint32_t>(file, 44) != 0) return "it is supercompressed";
	const std::size_t index_end = k_header_bytes + levels * k_level_entry_bytes;
	if (file.size() < index_end) return "the file is cut short";

	const std::uint32_t values_at = get<std::uint32_t>(file, 56);
	const std::uint32_t values_size = get<std::uint32_t>(file, 60);
	if (values_at > file.size() || values_size > file.size() - values_at) return "the file is cut short";
	const std::string_view orientation = value_of(file.subspan(values_at, values_size), k_orientation_key);
	if (orientation.substr(0, orientation.find('\0')) != k_orientation) return "its rows do not go from the bottom up";

	std::vector<std::span<const std::byte>> found;
	for (std::uint32_t level = 0; level < levels; ++level) {
		const std::size_t entry = k_header_bytes + level * k_level_entry_bytes;
		const std::uint64_t offset = get<std::uint64_t>(file, entry);
		const std::uint64_t size = get<std::uint64_t>(file, entry + 8);
		if (size != block_level_bytes(mip_side(read.width, level), mip_side(read.height, level))) {
			return std::format("its level {} has {} bytes, not what its size needs", level, size);
		}
		if (offset < index_end || offset > file.size() || size > file.size() - offset) return "the file is cut short";
		found.push_back(file.subspan(static_cast<std::size_t>(offset), static_cast<std::size_t>(size)));
	}
	for (const std::span<const std::byte> level : found) read.levels.emplace_back(level.begin(), level.end());
	out = std::move(read);
	return {};
}
