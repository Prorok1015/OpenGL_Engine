#pragma once
#include <snk/audio/aud_audio_system.h>
#include <cmath>
#include <cstddef>
#include <vector>

namespace test_util
{
	// Mixes as null_output does and keeps the last frame.
	struct ear final : aud::sound_output
	{
		explicit ear(float& level) : heard(level) {}

		void advance(aud::mixer& voices, float seconds) override
		{
			buffer.assign(static_cast<std::size_t>(std::lround(seconds * static_cast<float>(voices.sample_rate()))) * aud::mixer::k_channels, 0.f);
			voices.render(buffer);
			heard = buffer.empty() ? 0.f : buffer.back();
		}

		float& heard;
		std::vector<float> buffer;
	};
}
