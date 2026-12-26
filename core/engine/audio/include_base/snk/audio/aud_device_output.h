#pragma once
#include <snk/audio/aud_audio_system.h>
#include <snk/audio/aud_sound_device.h>
#include <snk/common/snk_api.h>
#include <chrono>
#include <cstdint>
#include <memory>
#include <thread>

// Base only (include_base/, not installed in the SDK).
namespace aud
{
	struct device_times
	{
		// Between two tries to open a device: the first pause, doubled up to the longest.
		std::chrono::milliseconds first_retry{ 2'000 };
		std::chrono::milliseconds longest_retry{ 30'000 };
		// A device lost sooner after its start than this, or before its first block, counts as one that did not open.
		std::chrono::milliseconds steady{ 5'000 };
		// How often a playing device is asked whether it still runs.
		std::chrono::milliseconds poll{ 100 };
		// How long the end waits for the last sound to fade out, and then for the device to close.
		std::chrono::milliseconds fade_out{ 100 };
		std::chrono::milliseconds close{ 2'000 };
		// In the time of the frames, each of 100 ms at most.
		// The device stops when nothing sounded and no sound was expected for so long: an open one keeps the computer awake.
		float idle_seconds = 30.f;
		// It plays but asks for no sound: it is lost. The sound server is gone, the computer slept, or the driver hangs. The null
		// sink of PulseAudio takes 2 s for its first block.
		float stalled_seconds = 3.f;
		// The same before its first block: Bluetooth and a computer that wakes up take their time.
		float first_block_seconds = 10.f;
		// How long the first sound after silence waits for the device, so that its start is heard.
		float patience_seconds = 0.25f;
	};

	// Plays through the default device of the system (EPIC-75 section 5, #1974). It opens the device with the first sound, or once
	// one is expected, on a thread of its own, and mixes as null_output does while there is none: voices go on and end in time, and the device that
	// comes takes them where they are.
	class SNK_API device_output final : public sound_output
	{
	public:
		explicit device_output(std::unique_ptr<sound_device> device, const device_times& times = {});
		// Fades what plays out and waits for the device to close, neither for longer than device_times says.
		~device_output() override;
		device_output(const device_output&) = delete;
		device_output& operator=(const device_output&) = delete;

		void advance(mixer& voices, float seconds) override;
		void expect_sound(bool expected) override { m_expected = expected; }
		device_status status() const override;

	private:
		struct shared;

		void ask_for(bool sound, std::uint32_t sample_rate);
		void say_news();

		device_times m_times;
		// Of this object and of the thread, which may stay behind with it.
		std::shared_ptr<shared> m_shared;
		std::thread m_thread;
		null_output m_without;
		float m_silence;
		float m_patience = 0.f;
		float m_stalled = 0.f;
		std::uint32_t m_blocks = 0;
		bool m_waits_for_first_block = false;
		bool m_expected = false;
		bool m_asked = false;
		bool m_no_thread = false;
		bool m_failure_said = false;
	};
}
