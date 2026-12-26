#include "edt_sound_check.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

edt::sound_check edt::check_sound(aud::file_bytes file, const std::function<bool()>& stopped)
{
	const aud::sound_open_result opened = aud::open_sound(std::move(file), {}, stopped);
	if (!opened.reader) return { .error = opened.error };
	std::array<std::int16_t, 16'384> block{};
	std::size_t frames = 0;
	while (const std::size_t got = opened.reader->read(block)) {
		frames += got;
		if (stopped && stopped()) return {};
	}
	if (frames == 0) return { .error = "there is no sound in it" };
	return { .error = {}, .damaged = opened.reader->damaged() };
}
