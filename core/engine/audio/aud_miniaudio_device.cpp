#include <snk/audio/aud_sound_device.h>
#include <snk/audio/aud_mixer.h>
#include <miniaudio.h>
#include <array>
#include <atomic>
#include <cstddef>
#include <span>
#include <stdexcept>
#include <string>
#if defined(__linux__)
#include <dlfcn.h>
#endif

namespace
{
	constexpr ma_uint32 k_period_ms = 10;

	void require(ma_result result)
	{
		if (result != MA_SUCCESS) throw std::runtime_error(ma_result_description(result));
	}

#if defined(__linux__)
	void say_nothing(const char*, int, const char*, int, const char*, ...) {}

	// Without a sound card libasound writes some 30 lines to stderr at every try to open one.
	void silence_alsa(const ma_context& context)
	{
		if (context.backend != ma_backend_alsa) return;
		using set_handler = int (*)(decltype(&say_nothing));
		const auto set = reinterpret_cast<set_handler>(::dlsym(context.alsa.asoundSO, "snd_lib_error_set_handler"));
		if (set) set(&say_nothing);
	}
#else
	void silence_alsa(const ma_context&) {}
#endif

	class miniaudio_device final : public aud::sound_device
	{
	public:
		explicit miniaudio_device(aud::device_backend backend) : m_backend(backend) {}
		~miniaudio_device() override { release(); }

		description open(aud::device_feed& feed, std::uint32_t sample_rate) override
		{
			release();
			m_feed = &feed;
			m_moved = false;
			ma_device_config config = ma_device_config_init(ma_device_type_playback);
			config.playback.format = ma_format_f32;
			config.playback.channels = aud::mixer::k_channels;
			config.sampleRate = sample_rate;
			config.periodSizeInMilliseconds = k_period_ms;
			config.performanceProfile = ma_performance_profile_low_latency;
			config.noPreSilencedOutputBuffer = MA_TRUE;
			config.noFixedSizedCallback = MA_TRUE;
			config.dataCallback = &miniaudio_device::on_block;
			config.notificationCallback = &miniaudio_device::on_notification;
			config.pUserData = this;
			config.wasapi.usage = ma_wasapi_usage_games;
			config.pulse.pStreamNamePlayback = "Game";
			// Named, not left to miniaudio: its own list ends with the null backend, and a computer without a device would seem to
			// have one.
			constexpr std::array k_system{ ma_backend_wasapi, ma_backend_coreaudio, ma_backend_pulseaudio, ma_backend_alsa };
			constexpr std::array k_null{ ma_backend_null };
			const std::span<const ma_backend> backends = m_backend == aud::device_backend::null ? std::span<const ma_backend>{ k_null } : k_system;
			ma_result result = MA_NO_BACKEND;
			for (const ma_backend backend : backends) {
				result = open_with(backend, config);
				if (result == MA_SUCCESS) break;
			}
			require(result);
			m_open = true;

			const auto& out = m_device.playback;
			const auto buffered = static_cast<float>(out.internalPeriodSizeInFrames) * static_cast<float>(out.internalPeriods);
			return { .name = name(), .sample_rate = out.internalSampleRate,
				.latency_ms = out.internalSampleRate == 0 ? 0.f : 1000.f * buffered / static_cast<float>(out.internalSampleRate) };
		}

		void start() override { require(ma_device_start(&m_device)); }
		void stop() override { ma_device_stop(&m_device); }
		void close() override { release(); }
		// Not the notification of a stop: miniaudio leaves it out when the backend fails to stop a device that is gone, and sends it
		// when PulseAudio only suspends one. A server that is gone changes neither: device_times::stalled_seconds is for that.
		bool is_running() const override { return m_open && ma_device_get_state(&m_device) == ma_device_state_started; }
		bool take_moved() override { return m_moved.exchange(false); }

		std::string name() override
		{
			std::array<char, MA_MAX_DEVICE_NAME_LENGTH + 1> text{};
			if (ma_device_get_name(&m_device, ma_device_type_playback, text.data(), text.size(), nullptr) != MA_SUCCESS) return {};
			return text.data();
		}

	private:
		void release()
		{
			if (!m_open) return;
			// With the PulseAudio server gone its thread waits for ever, and only the stop wakes it.
			ma_device_stop(&m_device);
			ma_device_uninit(&m_device);
			ma_context_uninit(&m_context);
			m_open = false;
		}

		ma_result open_with(ma_backend backend, const ma_device_config& config)
		{
			if (const ma_result result = ma_context_init(&backend, 1, nullptr, &m_context); result != MA_SUCCESS) return result;
			silence_alsa(m_context);
			const ma_result result = ma_device_init(&m_context, &config, &m_device);
			if (result != MA_SUCCESS) ma_context_uninit(&m_context);
			return result;
		}

		static void on_block(ma_device* device, void* out, const void*, ma_uint32 frames)
		{
			const auto& self = *static_cast<miniaudio_device*>(device->pUserData);
			self.m_feed->fill({ static_cast<float*>(out), static_cast<std::size_t>(frames) * aud::mixer::k_channels });
		}

		static void on_notification(const ma_device_notification* what)
		{
			if (what->type == ma_device_notification_type_rerouted) static_cast<miniaudio_device*>(what->pDevice->pUserData)->m_moved = true;
		}

		aud::device_backend m_backend;
		aud::device_feed* m_feed = nullptr;
		ma_context m_context{};
		ma_device m_device{};
		std::atomic<bool> m_moved = false;
		bool m_open = false;
	};
}

std::unique_ptr<aud::sound_device> aud::make_sound_device(device_backend backend)
{
	return std::make_unique<miniaudio_device>(backend);
}
