#include <snk/audio/aud_queued_output.h>
#include <snk/audio/aud_device_output.h>
#include <snk/common/logger/engine_log.h>
#include <algorithm>
#include <utility>

namespace
{
	constexpr std::uint32_t k_ms = 1000;
	// Between "now" and a first block: the clock goes on while it is made.
	constexpr std::uint32_t k_lead_ms = 10;
	constexpr std::uint32_t k_ramp_ms = 5;
	constexpr float k_shortest_frame = 0.001f;
	// A longer frame is a page that was hidden, not one that was late.
	constexpr float k_longest_late_frame = 1.f;

	std::size_t frames_in(std::uint32_t ms, std::uint32_t sample_rate) { return static_cast<std::size_t>(sample_rate) * ms / k_ms; }

	void ramp_up(std::span<float> block, std::size_t ramp_frames)
	{
		constexpr std::size_t k_channels = aud::mixer::k_channels;
		const std::size_t frames = std::min(ramp_frames, block.size() / k_channels);
		for (std::size_t i = 0; i < frames; ++i) {
			for (float& sample : block.subspan(i * k_channels, k_channels)) sample *= static_cast<float>(i) / static_cast<float>(ramp_frames);
		}
	}
}

aud::sound_queue::~sound_queue() = default;

aud::queued_output::queued_output(std::unique_ptr<sound_queue> queue, std::uint32_t ahead_ms)
	: m_queue(std::move(queue))
	, m_ahead_ms(std::max(ahead_ms, 2 * k_lead_ms))
	, m_silence(device_times{}.idle_seconds)
{
}

void aud::queued_output::ask_for(bool sound, std::uint32_t sample_rate)
{
	if (!sound) {
		if (m_phase != phase::open) return;
		m_queue->rest();
		m_phase = phase::resting;
		return;
	}
	if (m_phase == phase::open || m_phase == phase::missing) return;
	if (m_phase == phase::resting) {
		m_queue->wake();
	} else if (!m_queue->open(sample_rate)) {
		m_phase = phase::missing;
		egLOG_WARN("audio", "the browser has no sound at {} Hz, the game goes on without", sample_rate);
		return;
	} else {
		m_block.resize(frames_in(m_ahead_ms, sample_rate) * mixer::k_channels);
	}
	m_phase = phase::open;
	m_patience = device_times{}.patience_seconds;
}

bool aud::queued_output::waits(const sound_queue::state& state, bool sounds, float passed)
{
	if (std::exchange(m_wakes, state.wakes) != state.wakes) m_patience = device_times{}.patience_seconds;
	if (m_patience > 0.f) {
		if (sounds) m_patience -= std::max(passed, k_shortest_frame);
		return true;
	}
	if (!std::exchange(m_told, true)) egLOG_INFO("audio", "the browser lets the page sound after the first click or key");
	return false;
}

void aud::queued_output::play(mixer& voices, std::uint64_t now, float seconds)
{
	if (voices.voice_count() == 0) {
		m_end = 0;
		return;
	}
	const std::uint32_t rate = voices.sample_rate();
	const bool late = m_end != 0 && m_end < now;
	if (late && seconds < k_longest_late_frame && m_holes++ == 0) {
		egLOG_WARN("audio", "a frame took longer than the {} ms of sound made ahead: there was a hole in the sound", m_ahead_ms);
	}
	const std::uint64_t at = m_end == 0 || late ? now + frames_in(k_lead_ms, rate) : m_end;
	const std::uint64_t until = now + m_block.size() / mixer::k_channels;
	if (at >= until) return;
	const std::span<float> block = std::span{ m_block }.first(static_cast<std::size_t>(until - at) * mixer::k_channels);
	voices.render(block);
	if (late) ramp_up(block, frames_in(k_ramp_ms, rate));
	m_queue->put(block, at);
	m_end = until;
}

void aud::queued_output::advance(mixer& voices, float seconds)
{
	const float passed = std::clamp(seconds, 0.f, null_output::k_longest_seconds);
	const bool sounds = voices.is_sounding();
	const float idle_seconds = device_times{}.idle_seconds;
	m_silence = sounds || m_expected ? 0.f : std::min(m_silence + passed, idle_seconds);
	ask_for(m_silence < idle_seconds, voices.sample_rate());

	const sound_queue::state state = m_phase == phase::open ? m_queue->look() : sound_queue::state{};
	m_plays = state.plays;
	if (state.plays) {
		m_patience = 0.f;
		m_wakes = state.wakes;
		play(voices, state.now, seconds);
		return;
	}
	m_end = 0;
	if (m_phase == phase::open && waits(state, sounds, passed)) return;
	m_without.advance(voices, seconds);
}

aud::device_status aud::queued_output::status() const
{
	switch (m_phase) {
	case phase::closed: return { .state = device_state::resting, .name = {} };
	case phase::resting: return { .state = device_state::resting, .name = "browser" };
	case phase::missing: return { .state = device_state::missing, .name = {} };
	case phase::open: break;
	}
	return { .state = m_plays ? device_state::playing : device_state::opening, .name = "browser" };
}
