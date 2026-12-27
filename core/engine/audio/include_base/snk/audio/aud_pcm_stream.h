#pragma once
#include <snk/audio/aud_sound_file.h>
#include <snk/common/snk_api.h>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

// Base only (include_base/, not installed in the SDK).
namespace aud
{
	// A sound file decoded while it plays (EPIC-75 section 5, #1973): half a second of it lies ready in a ring.
	//
	// Threads. fill() is called by one thread at a time, the stream_feeder's; read() by one thread at a time, whoever mixes: the
	// callback of a device, or a test. Both may run at once, with no lock between them. Everything else: any thread.
	// Ownership. Shared by the voice (or the request that waits for it) and, for the time of one fill(), by the feeder, which
	// otherwise knows it by a weak pointer. The mixer lets go of a voice only when no read() runs, so read() never meets the
	// destructor. When the voice goes during a fill(), the feeder's thread destroys the stream: it holds no code of a game module.
	class SNK_API pcm_stream
	{
	public:
		static constexpr float k_buffered_seconds = 0.5f;
		// What must lie ready before the sound starts.
		static constexpr float k_start_seconds = 0.1f;
		// And before it goes on after an interruption.
		static constexpr float k_resume_seconds = 0.05f;
		// Of the fades around an interruption, so that it does not click.
		static constexpr float k_ramp_seconds = 0.005f;

		// `info`: what open_sound found in `file`. With `loop` the end is followed by the start, without a gap.
		pcm_stream(file_bytes file, const sound_info& info, bool loop);
		~pcm_stream();
		pcm_stream(const pcm_stream&) = delete;
		pcm_stream& operator=(const pcm_stream&) = delete;

		std::uint32_t channels() const { return m_info.channels; }
		std::uint32_t sample_rate() const { return m_info.sample_rate; }

		// Decodes at most `frames` frames into the ring. The first call opens the file. Without memory for it the stream fails.
		void fill(std::size_t frames) noexcept;
		// 0: nothing lies ready; 1: the ring is full.
		float fullness() const;
		// The ring has all there will ever be: there is nothing left to fill().
		bool written() const { return m_written_all.load(std::memory_order_acquire); }

		// Enough lies ready to start.
		bool ready() const;
		// The file could not be read. There is no sound in it then, or no more.
		bool failed() const { return m_failed.load(std::memory_order_acquire); }
		bool damaged() const { return m_damaged.load(std::memory_order_relaxed); }
		// Frames given to read() so far, each round of a loop counted.
		std::uint64_t played() const { return m_taken.load(std::memory_order_acquire); }
		// How often the sound had to wait for the decoding.
		std::uint32_t interruptions() const { return m_interruptions.load(std::memory_order_relaxed); }

		// Whole frames, interleaved. Fewer than fit in `out` only at the end of the sound. Without enough decoded sound it gives
		// silence and keeps its place in the file. Allocates nothing, waits for nothing.
		std::size_t read(std::span<std::int16_t> out);

	private:
		void decode(std::size_t frames);
		void finish(bool failed);
		std::size_t frames_of(float seconds) const;
		std::size_t buffered() const;
		std::span<std::int16_t> free_part(std::size_t frames);
		void take(std::span<std::int16_t> out);
		void ramp_in(std::span<std::int16_t> out);
		void add_tail(std::span<std::int16_t> out);

		const file_bytes m_file;
		const sound_info m_info;
		const bool m_loop;
		std::vector<std::int16_t> m_ring;
		std::size_t m_capacity = 0;
		std::size_t m_ramp_frames = 0;

		// The writer's.
		std::unique_ptr<sound_reader> m_reader;
		bool m_read_since_rewind = false;

		// The reader's.
		std::array<std::int16_t, 2> m_last{};
		// The level the sound was cut at, going to 0. It may still go down when the sound comes back.
		std::array<std::int16_t, 2> m_tail{};
		std::size_t m_tail_left = 0;
		std::size_t m_ramp_left = 0;
		bool m_interrupted = false;

		// In frames since the start; they only grow.
		std::atomic<std::uint64_t> m_put{ 0 };
		std::atomic<std::uint64_t> m_taken{ 0 };
		std::atomic<bool> m_written_all{ false };
		std::atomic<bool> m_failed{ false };
		std::atomic<bool> m_damaged{ false };
		std::atomic<std::uint32_t> m_interruptions{ 0 };
	};

	// Keeps the rings of the streams that play full, on a thread of its own, which sleeps while there are none. Main thread.
	class SNK_API stream_feeder
	{
	public:
		enum class mode : std::uint8_t
		{
			threaded,
			// No thread: whoever owns it calls feed().
			manual,
		};

		explicit stream_feeder(mode how = mode::threaded);
		// Waits for the block being decoded, no longer.
		~stream_feeder();
		stream_feeder(const stream_feeder&) = delete;
		stream_feeder& operator=(const stream_feeder&) = delete;

		// Until nobody else holds the stream or the ring has all of it. When no thread can be started, the log says so once and
		// feed() does the work from then on.
		void add(const std::shared_ptr<pcm_stream>& stream);
		// Fills every ring when there is no thread for it, else nothing. Once a frame.
		void feed();

	private:
		struct impl;
		std::unique_ptr<impl> m_impl;
	};
}
