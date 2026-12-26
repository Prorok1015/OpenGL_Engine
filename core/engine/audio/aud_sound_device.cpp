#include <snk/audio/aud_sound_device.h>
#include <snk/audio/aud_mixer.h>
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <thread>

namespace
{
	constexpr std::uint32_t k_ramp_frames = 240;
	// A device keeps up to three blocks ready.
	constexpr std::uint32_t k_blocks_ahead = 3;

	// The level after the block.
	std::uint32_t ramp(std::span<float> block, std::uint32_t level, bool up)
	{
		constexpr std::size_t k_channels = aud::mixer::k_channels;
		for (std::size_t at = 0; at + k_channels <= block.size(); at += k_channels) {
			for (float& sample : block.subspan(at, k_channels)) sample *= static_cast<float>(level) / static_cast<float>(k_ramp_frames);
			if (up && level < k_ramp_frames) ++level;
			if (!up && level > 0) --level;
		}
		return level;
	}
}

aud::sound_device::~sound_device() = default;

void aud::device_feed::fill(std::span<float> out) noexcept
{
	// Both sequentially consistent, as in shut(): either it sees this block, or the block sees that the feed is closed.
	m_inside.fetch_add(1);
	const state now = m_state.load();
	if (now == state::closed) {
		std::ranges::fill(out, 0.f);
	} else {
		m_mixer->render(out);
		if (now != state::open) {
			const bool up = now == state::rising;
			m_level = ramp(out, m_level, up);
			state expected = now;
			if (m_level == (up ? k_ramp_frames : 0)) m_state.compare_exchange_strong(expected, up ? state::open : state::closed);
		}
	}
	m_blocks.fetch_add(1, std::memory_order_release);
	m_inside.fetch_sub(1);
}

void aud::device_feed::open(mixer& voices)
{
	shut();
	m_mixer = &voices;
	m_level = 0;
	m_state.store(state::rising);
}

void aud::device_feed::shut()
{
	m_state.store(state::closed);
	while (m_inside.load() != 0) std::this_thread::yield();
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
