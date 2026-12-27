#pragma once
#include <snk/audio/aud_sound_file.h>
#include <functional>
#include <string>

namespace edt
{
	struct sound_check
	{
		// Why the file does not play; empty: it does.
		std::string error;
		// It plays without its broken parts.
		bool damaged = false;
	};

	// Decodes the whole file once, a block at a time, as a voice does. Any thread; ends early once `stopped` says so (null: never).
	sound_check check_sound(aud::file_bytes file, const std::function<bool()>& stopped = {});
}
