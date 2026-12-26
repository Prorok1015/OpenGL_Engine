#pragma once
#include <snk/audio/aud_mixer.h>
#include <snk/common/snk_api.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

// Base only (include_base/, not installed in the SDK).
//
// Sound files (EPIC-75 section 4, #1971): .wav (PCM of 8, 16, 24 and 32 bits, 32 bit float) and .ogg (Vorbis), told apart by their
// first bytes. A file may come from anyone: whatever it holds, reading it stays inside its bytes and inside the limits.
namespace aud
{
	struct sound_limits
	{
		std::size_t max_file_bytes = std::size_t{ 64 } << 20;
		std::uint32_t min_sample_rate = 8000;
		std::uint32_t max_sample_rate = 96000;
		std::uint32_t max_seconds = 3600;
		// Of all codebooks of a Vorbis file together, checked before libvorbis sees them: a few bytes can ask for millions of
		// entries. The books of a real encoder stay far below.
		std::uint64_t max_codebook_entries = std::uint64_t{ 1 } << 20;
		std::uint64_t max_codebook_values = std::uint64_t{ 1 } << 22;
		// Of the tags of a Vorbis file (title, artist...): each costs libvorbis an allocation, the file four bytes.
		std::uint32_t max_comments = 4096;
		// Of a Vorbis file: how often the search for the next whole page may go on after bytes that are none. Each time may cost the
		// checksum of 64 KiB, and a file can ask for one at every 27 bytes.
		std::uint32_t max_resyncs = 4096;
	};

	struct sound_info
	{
		std::uint32_t channels = 0;
		std::uint32_t sample_rate = 0;
		// What a sound file read to its end gives; a damaged one may give less, never more.
		std::uint64_t frames = 0;
	};

	// Reads one file from the start to the end. Each reader is used by one thread at a time; several may read one file at once.
	class SNK_API sound_reader
	{
	public:
		virtual ~sound_reader();
		virtual const sound_info& info() const = 0;
		// Fills whole frames of `out`, interleaved, and returns how many; 0: the end, or `out` holds no frame.
		virtual std::size_t read(std::span<std::int16_t> out) = 0;
		virtual void rewind() = 0;
		// Something of the file was skipped so far.
		virtual bool damaged() const = 0;
	};

	using file_bytes = std::shared_ptr<const std::vector<std::byte>>;

	struct sound_open_result
	{
		std::unique_ptr<sound_reader> reader;
		// Set exactly when `reader` is null.
		std::string error;
	};
	// `stopped` (null: never) is asked while a Vorbis file is walked through; once it says so, the file is refused.
	SNK_API sound_open_result open_sound(file_bytes file, const sound_limits& limits = {}, const std::function<bool()>& stopped = {});

	struct sound_decode_result
	{
		std::shared_ptr<const pcm_buffer> pcm;
		// Set exactly when `pcm` is null.
		std::string error;
		bool damaged = false;
	};
	// The whole file in memory; refused when it takes more than `max_pcm_bytes`.
	SNK_API sound_decode_result decode_sound(file_bytes file, std::size_t max_pcm_bytes, const sound_limits& limits = {});
}
