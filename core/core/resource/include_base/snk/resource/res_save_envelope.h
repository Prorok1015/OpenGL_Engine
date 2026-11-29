#pragma once
#include <snk/common/snk_api.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// The envelope of a save file (#1488, EPIC-66, ADR-12): what the engine puts around the bytes a game saves, so that a
// file torn or damaged on disk is told from a good one. The game's bytes inside are opaque to it. Base only
// (include_base/, not installed in the SDK).
//
// Layout, little-endian:
//   magic            4 bytes "SNKS"
//   envelope_version u32     1; a file of a higher one is `unsupported_version`, not damaged; 0 is damage
//   format_version   u32     the game's own version of the bytes inside (the game migrates by it)
//   size             u64     the length of the game's bytes
//   sha256           32 bytes of everything above and the game's bytes (this field left out)
//   game's bytes
namespace res {
	inline constexpr std::array<std::byte, 4> k_save_magic = { std::byte{ 'S' }, std::byte{ 'N' }, std::byte{ 'K' }, std::byte{ 'S' } };
	inline constexpr std::uint32_t k_save_envelope_version = 1;
	// magic + envelope_version + format_version + size, the part of the header the hash covers before the game's bytes.
	inline constexpr std::size_t k_save_header_prefix_bytes = 4 + 4 + 4 + 8;
	inline constexpr std::size_t k_save_hash_bytes = 32;
	inline constexpr std::size_t k_save_header_bytes = k_save_header_prefix_bytes + k_save_hash_bytes;

	// Values are only added at the end.
	enum class envelope_status : std::uint8_t {
		ok,
		too_short,
		bad_magic,
		// The envelope is of a version this engine does not know (a newer build wrote it): not damaged, not read.
		unsupported_version,
		// The size in the header is not what the file holds after the header.
		bad_size,
		bad_hash,
		// The envelope's version is 0: no build wrote that, the byte is damaged.
		bad_version,
	};

	struct opened_save {
		envelope_status status = envelope_status::too_short;
		// The game's version of its bytes, for ok.
		std::uint32_t format_version = 0;
		// The game's bytes, for ok: a view into the file given to open_save.
		std::span<const std::byte> bytes;
	};

	// The first bytes of a file (at least the magic and the envelope version, 8 bytes): `ok` when they are those of a save
	// this engine can read, else why not (too_short, bad_magic, unsupported_version, bad_version). The size and the hash
	// are not looked at: for a file too big to be read whole, to tell a save of a newer build from damage.
	[[nodiscard]] SNK_API envelope_status check_save_header(std::span<const std::byte> first_bytes);

	// The file for `game_bytes`: the header and then the bytes.
	[[nodiscard]] SNK_API std::vector<std::byte> seal_save(std::span<const std::byte> game_bytes, std::uint32_t format_version);
	// Checks a whole file read from disk and gives the game's bytes inside (a view into `file`).
	[[nodiscard]] SNK_API opened_save open_save(std::span<const std::byte> file);
}
