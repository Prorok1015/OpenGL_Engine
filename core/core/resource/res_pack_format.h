#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <snk/resource/res_pack.h>

// The bytes of a pack, shared by its reader and its writer.
namespace res::pack_format
{
	struct header
	{
		std::uint32_t version = k_pack_format_version;
		std::uint32_t size = static_cast<std::uint32_t>(k_pack_header_size);
		std::uint64_t manifest_offset = 0;
		std::uint64_t manifest_size = 0;
		// 64 lowercase hex digits.
		std::string manifest_sha256;
	};

	using header_bytes = std::array<std::byte, k_pack_header_size>;

	header_bytes encode(const header& value);
	// Empty on success. A pack of another version is refused before the rest of the header is looked at.
	std::string decode(std::span<const std::byte, k_pack_header_size> bytes, header& out);

	// `project` must be a JSON object; empty with `error` set otherwise.
	std::string manifest_text(const pack_manifest& manifest, std::string& error);
	// Empty on success. Checks the shape only; where the entries lie is check_layout's.
	std::string parse_manifest_text(std::string_view text, const pack_limits& limits, pack_manifest& out);
	// The data lies from `data_begin` to `data_end`.
	std::string check_layout(const pack_manifest& manifest, std::uint64_t data_begin, std::uint64_t data_end);
}
