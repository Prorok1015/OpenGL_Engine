#include <snk/audio/aud_pcm_stream.h>
#include <algorithm>
#include <exception>
#include <utility>

aud::pcm_stream::pcm_stream(file_bytes file, const sound_info& info, bool loop)
	: m_file(std::move(file))
	, m_info(info)
	, m_loop(loop)
	, m_capacity(std::max<std::size_t>(frames_of(k_buffered_seconds), 1))
	, m_ramp_frames(std::max<std::size_t>(frames_of(k_ramp_seconds), 1))
{
	m_ring.resize(m_capacity * m_info.channels);
}

aud::pcm_stream::~pcm_stream() = default;

std::size_t aud::pcm_stream::frames_of(float seconds) const
{
	return static_cast<std::size_t>(seconds * static_cast<float>(m_info.sample_rate));
}

std::size_t aud::pcm_stream::buffered() const
{
	// The taken ones first: they never pass those put before.
	const std::uint64_t taken = m_taken.load(std::memory_order_acquire);
	return static_cast<std::size_t>(m_put.load(std::memory_order_acquire) - taken);
}

float aud::pcm_stream::fullness() const
{
	return static_cast<float>(std::min(buffered(), m_capacity)) / static_cast<float>(m_capacity);
}

bool aud::pcm_stream::ready() const
{
	return written() || buffered() >= frames_of(k_start_seconds);
}

std::span<std::int16_t> aud::pcm_stream::free_part(std::size_t frames)
{
	const std::uint64_t put = m_put.load(std::memory_order_relaxed);
	const std::size_t room = m_capacity - static_cast<std::size_t>(put - m_taken.load(std::memory_order_acquire));
	const auto at = static_cast<std::size_t>(put % m_capacity);
	return std::span{ m_ring }.subspan(at * m_info.channels, std::min({ frames, room, m_capacity - at }) * m_info.channels);
}

void aud::pcm_stream::finish(bool failed)
{
	if (failed) m_failed.store(true, std::memory_order_release);
	m_written_all.store(true, std::memory_order_release);
}

void aud::pcm_stream::fill(std::size_t frames) noexcept
{
	try {
		if (!written()) decode(frames);
	} catch (const std::exception&) {
		finish(true);
	}
}

void aud::pcm_stream::decode(std::size_t frames)
{
	if (!m_reader) {
		m_reader = open_sound(m_file).reader;
		if (!m_reader || m_reader->info().channels != m_info.channels || m_reader->info().sample_rate != m_info.sample_rate) return finish(true);
	}
	while (frames > 0) {
		const std::span<std::int16_t> part = free_part(frames);
		if (part.empty()) return;
		const std::size_t got = m_reader->read(part);
		if (m_reader->damaged()) m_damaged.store(true, std::memory_order_relaxed);
		if (got == 0) {
			// Nothing between two rewinds: it would go round for ever.
			if (!m_loop || !m_read_since_rewind) return finish(!m_read_since_rewind);
			m_reader->rewind();
			m_read_since_rewind = false;
			continue;
		}
		m_read_since_rewind = true;
		m_put.store(m_put.load(std::memory_order_relaxed) + got, std::memory_order_release);
		frames -= got;
	}
}

void aud::pcm_stream::take(std::span<std::int16_t> out)
{
	const std::uint64_t taken = m_taken.load(std::memory_order_relaxed);
	const std::size_t frames = out.size() / m_info.channels;
	const auto at = static_cast<std::size_t>(taken % m_capacity);
	const std::size_t first = std::min(frames, m_capacity - at) * m_info.channels;
	std::copy_n(m_ring.begin() + static_cast<std::ptrdiff_t>(at * m_info.channels), first, out.begin());
	std::copy_n(m_ring.begin(), out.size() - first, out.begin() + static_cast<std::ptrdiff_t>(first));
	m_taken.store(taken + frames, std::memory_order_release);
}

void aud::pcm_stream::ramp_in(std::span<std::int16_t> out)
{
	const std::size_t channels = m_info.channels;
	for (std::size_t at = 0; at < out.size() && m_ramp_left > 0; at += channels, --m_ramp_left) {
		const float gain = 1.f - static_cast<float>(m_ramp_left) / static_cast<float>(m_ramp_frames);
		for (std::size_t c = 0; c < channels; ++c) out[at + c] = static_cast<std::int16_t>(static_cast<float>(out[at + c]) * gain);
	}
}

void aud::pcm_stream::add_tail(std::span<std::int16_t> out)
{
	const std::size_t channels = m_info.channels;
	for (std::size_t at = 0; at < out.size() && m_tail_left > 0; at += channels) {
		const float gain = static_cast<float>(--m_tail_left) / static_cast<float>(m_ramp_frames);
		for (std::size_t c = 0; c < channels; ++c) {
			const int sum = out[at + c] + static_cast<int>(static_cast<float>(m_tail[c]) * gain);
			out[at + c] = static_cast<std::int16_t>(std::clamp(sum, -32768, 32767));
		}
	}
}

std::size_t aud::pcm_stream::read(std::span<std::int16_t> out)
{
	const std::size_t channels = m_info.channels;
	const std::size_t asked = out.size() / channels;
	// Before the count: once it is set, the count is the last one.
	const bool all = written();
	const std::size_t there = buffered();

	if (m_interrupted) {
		if (!all && there < frames_of(k_resume_seconds)) {
			const auto silence = out.first(asked * channels);
			std::ranges::fill(silence, std::int16_t{ 0 });
			add_tail(silence);
			return asked;
		}
		m_interrupted = false;
		m_ramp_left = m_ramp_frames;
	}

	const std::size_t frames = std::min(asked, there);
	const auto heard = out.first(frames * channels);
	if (frames > 0) {
		take(heard);
		ramp_in(heard);
		add_tail(heard);
		std::ranges::copy(heard.last(channels), m_last.begin());
	}
	if (frames == asked || all) return frames;

	m_interrupted = true;
	m_tail = m_last;
	m_tail_left = m_ramp_frames;
	m_interruptions.fetch_add(1, std::memory_order_relaxed);
	const auto silence = out.subspan(frames * channels, (asked - frames) * channels);
	std::ranges::fill(silence, std::int16_t{ 0 });
	add_tail(silence);
	return asked;
}
