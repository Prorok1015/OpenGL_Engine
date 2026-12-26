#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace test_util
{
	inline constexpr std::uint32_t wav_rate = 48000;

	// A .wav of one constant level: 48 kHz, mono, 16 bits.
	inline std::vector<std::byte> wav_of(float level, float seconds)
	{
		std::vector<std::byte> out;
		const auto put = [&out](std::uint32_t value, int size) {
			for (int i = 0; i < size; ++i) out.push_back(static_cast<std::byte>((value >> (8 * i)) & 0xFFu));
		};
		const auto text = [&out](std::string_view name) {
			for (const char c : name) out.push_back(static_cast<std::byte>(c));
		};
		const auto frames = static_cast<std::uint32_t>(std::lround(seconds * static_cast<float>(wav_rate)));
		const std::uint32_t bytes = frames * 2;
		text("RIFF");
		put(36 + bytes, 4);
		text("WAVEfmt ");
		put(16, 4);
		put(1, 2);
		put(1, 2);
		put(wav_rate, 4);
		put(wav_rate * 2, 4);
		put(2, 2);
		put(16, 2);
		text("data");
		put(bytes, 4);
		const auto sample = static_cast<std::uint32_t>(std::lround(level * 32768.f));
		for (std::uint32_t i = 0; i < frames; ++i) put(sample, 2);
		return out;
	}

	inline constexpr float k_stair = 0.02f;

	// 40 stairs of 0.1 s, the first of level 0.02 and each 0.02 louder: what is heard tells the place in the file.
	inline std::vector<std::byte> stairs()
	{
		constexpr std::size_t k_header = 44;
		std::vector<std::byte> file = wav_of(0.f, 4.f);
		for (std::size_t i = 0; k_header + 2 * i + 1 < file.size(); ++i) {
			const auto sample = static_cast<std::uint32_t>(std::lround(static_cast<float>(i / 4800 + 1) * k_stair * 32768.f));
			file[k_header + 2 * i] = static_cast<std::byte>(sample & 0xFFu);
			file[k_header + 2 * i + 1] = static_cast<std::byte>(sample >> 8);
		}
		return file;
	}
}
