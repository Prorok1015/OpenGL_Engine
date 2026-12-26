#include <snk/audio/aud_sound_device.h>
#include <snk/audio/aud_mixer.h>
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <thread>

namespace
{
	constexpr std::size_t k_ramp_frames = 240;
	// A device keeps up to three blocks ready.
	constexpr std::uint32_t k_blocks_ahead = 3;

	void ramp(std::span<float> block, bool up)
	{
		constexpr std::size_t k_channels = aud::mixer::k_channels;
		const std::size_t frames = block.size() / k_channels;
		const std::size_t length = std::min(frames, k_ramp_frames);
		for (std::size_t frame = 0; frame < frames; ++frame) {
			const float along = frame < length ? static_cast<float>(frame) / static_cast<float>(length) : 1.f;
			for (float& sample : block.subspan(frame * k_channels, k_channels)) sample *= up ? along : 1.f - along;
		}
	}
}

aud::sound_device::~sound_device() = default;

void aud::device_feed::fill(std::span<float> out) noexcept
{
	// Both sequentially consistent, as in shut(): either it sees this block, or the block sees that the feed is closed.
	m_inside.store(true);
	const state now = m_state.load();
	if (now == state::closed) {
		std::ranges::fill(out, 0.f);
	} else {
		m_mixer->render(out);
		if (now != state::open) {
			ramp(out, now == state::rising);
			state expected = now;
			m_state.compare_exchange_strong(expected, now == state::rising ? state::open : state::closed);
		}
	}
	m_blocks.fetch_add(1, std::memory_order_release);
	m_inside.store(false);
}

void aud::device_feed::open(mixer& voices)
{
	shut();
	m_mixer = &voices;
	m_state.store(state::rising);
}

void aud::device_feed::shut()
{
	m_state.store(state::closed);
	while (m_inside.load()) std::this_thread::yield();
	m_mixer = nullptr;
}

void aud::device_feed::fade_out(std::chrono::milliseconds longest)
{
	const auto limit = std::chrono::steady_clock::now() + longest;
	const auto wait_until = [limit](auto&& done) {
		while (!done() && std::chrono::steady_clock::now() < limit) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	};
	if (is_open()) {
		m_state.store(state::falling);
		wait_until([this] { return m_state.load() == state::closed; });
		const std::uint32_t faded = blocks();
		wait_until([this, faded] { return blocks() - faded >= k_blocks_ahead; });
	}
	shut();
}
