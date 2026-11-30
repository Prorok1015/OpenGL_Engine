#include <snk/resource/res_save_envelope.h>
#include <snk/common/engine_assert.h>
#include <snk/common/hash/sha256.h>
#include <algorithm>
#include <cstring>
#include <optional>
#include <string>

namespace {
	void put_u32(std::byte* at, std::uint32_t value)
	{
		for (int i = 0; i < 4; ++i) at[i] = static_cast<std::byte>((value >> (8 * i)) & 0xFF);
	}

	void put_u64(std::byte* at, std::uint64_t value)
	{
		for (int i = 0; i < 8; ++i) at[i] = static_cast<std::byte>((value >> (8 * i)) & 0xFF);
	}

	std::uint32_t get_u32(const std::byte* at)
	{
		std::uint32_t value = 0;
		for (int i = 0; i < 4; ++i) value |= static_cast<std::uint32_t>(std::to_integer<unsigned>(at[i])) << (8 * i);
		return value;
	}

	std::uint64_t get_u64(const std::byte* at)
	{
		std::uint64_t value = 0;
		for (int i = 0; i < 8; ++i) value |= static_cast<std::uint64_t>(std::to_integer<unsigned>(at[i])) << (8 * i);
		return value;
	}

	// The hash of the header's prefix and the game's bytes, the hash field left out; the 32 bytes of it.
	std::optional<std::array<std::byte, res::k_save_hash_bytes>> hash_of(std::span<const std::byte> prefix, std::span<const std::byte> payload)
	{
		const auto hex = cmn::sha256_stream_hex([&](const std::function<void(std::span<const std::byte>)>& sink) {
			sink(prefix);
			sink(payload);
			return true;
		});
		if (!hex || hex->size() != 2 * res::k_save_hash_bytes) return std::nullopt;
		std::array<std::byte, res::k_save_hash_bytes> digest{};
		const auto nibble = [](char c) { return static_cast<unsigned>(c <= '9' ? c - '0' : c - 'a' + 10); };
		for (std::size_t i = 0; i < digest.size(); ++i) {
			digest[i] = static_cast<std::byte>((nibble((*hex)[2 * i]) << 4) | nibble((*hex)[2 * i + 1]));
		}
		return digest;
	}
}

std::vector<std::byte> res::seal_save(std::span<const std::byte> game_bytes, std::uint32_t format_version)
{
	std::vector<std::byte> file(k_save_header_bytes + game_bytes.size());
	std::copy(k_save_magic.begin(), k_save_magic.end(), file.begin());
	put_u32(file.data() + 4, k_save_envelope_version);
	put_u32(file.data() + 8, format_version);
	put_u64(file.data() + 12, game_bytes.size());
	if (!game_bytes.empty()) std::memcpy(file.data() + k_save_header_bytes, game_bytes.data(), game_bytes.size());
	const auto digest = hash_of(std::span<const std::byte>(file.data(), k_save_header_prefix_bytes), game_bytes);
	ASSERT_MSG(digest.has_value(), "seal_save: the SHA-256 of the save could not be made");
	if (digest) std::copy(digest->begin(), digest->end(), file.begin() + k_save_header_prefix_bytes);
	return file;
}

res::envelope_status res::check_save_header(std::span<const std::byte> first_bytes)
{
	if (first_bytes.size() < k_save_magic.size() + 4) return envelope_status::too_short;
	if (!std::equal(k_save_magic.begin(), k_save_magic.end(), first_bytes.begin())) return envelope_status::bad_magic;
	// Only a higher version is "a newer build": 0 is a damaged byte, not a save to leave alone.
	const std::uint32_t envelope_version = get_u32(first_bytes.data() + 4);
	if (envelope_version > k_save_envelope_version) return envelope_status::unsupported_version;
	if (envelope_version < k_save_envelope_version) return envelope_status::bad_version;
	return envelope_status::ok;
}

res::opened_save res::open_save(std::span<const std::byte> file)
{
	opened_save out;
	if (file.size() < k_save_header_bytes) return out;
	if (const envelope_status header = check_save_header(file); header != envelope_status::ok) {
		out.status = header;
		return out;
	}
	const std::uint64_t size = get_u64(file.data() + 12);
	const std::span<const std::byte> payload = file.subspan(k_save_header_bytes);
	if (size != payload.size()) {
		out.status = envelope_status::bad_size;
		return out;
	}
	const auto digest = hash_of(file.first(k_save_header_prefix_bytes), payload);
	if (!digest || !std::equal(digest->begin(), digest->end(), file.begin() + k_save_header_prefix_bytes)) {
		out.status = envelope_status::bad_hash;
		return out;
	}
	out.status = envelope_status::ok;
	out.format_version = get_u32(file.data() + 8);
	out.bytes = payload;
	return out;
}
