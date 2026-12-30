#ifdef __EMSCRIPTEN__
#include <snk/audio/aud_queued_output.h>
#include <emscripten.h>

// Module.pageSound is there for tools/web/check_sound.js too.
// clang-format off
EM_JS(bool, snk_page_sound_open, (double rate), {
	try {
		const context = new (window.AudioContext || window.webkitAudioContext)({ sampleRate: rate });
		if (context.sampleRate !== rate) {
			context.close();
			return false;
		}
		const out = context.createGain();
		out.connect(context.destination);
		const sound = { context, out, resting: false, wakes: 0 };
		// They stay: a phone call or a headset may stop the sound again, and only a click or a key brings it back.
		sound.events = ['pointerdown', 'pointerup', 'touchend', 'keydown'];
		sound.wake = () => {
			if (sound.resting || context.state === 'running') return;
			++sound.wakes;
			context.resume().catch(() => {});
		};
		for (const event of sound.events) window.addEventListener(event, sound.wake, true);
		Module['pageSound'] = sound;
		return true;
	} catch (error) {
		console.warn('[audio] ' + error);
		return false;
	}
});

EM_JS(bool, snk_page_sound_plays, (), { return Module['pageSound'].context.state === 'running'; });
EM_JS(int, snk_page_sound_wakes, (), { return Module['pageSound'].wakes; });
EM_JS(double, snk_page_sound_now, (), {
	const context = Module['pageSound'].context;
	return Math.ceil(context.currentTime * context.sampleRate);
});

EM_JS(void, snk_page_sound_put, (const float* block, int frames, int channels, double at), {
	const { context, out } = Module['pageSound'];
	const buffer = context.createBuffer(channels, frames, context.sampleRate);
	const samples = HEAPF32.subarray(block >> 2, (block >> 2) + frames * channels);
	for (let channel = 0; channel < channels; ++channel) {
		const data = buffer.getChannelData(channel);
		for (let i = 0; i < frames; ++i) data[i] = samples[i * channels + channel];
	}
	const source = context.createBufferSource();
	source.buffer = buffer;
	source.connect(out);
	source.start(at / context.sampleRate);
});

EM_JS(void, snk_page_sound_rest, (bool rests), {
	const sound = Module['pageSound'];
	sound.resting = rests;
	(rests ? sound.context.suspend() : sound.context.resume()).catch(() => {});
});

EM_JS(void, snk_page_sound_close, (), {
	const sound = Module['pageSound'];
	for (const event of sound.events) window.removeEventListener(event, sound.wake, true);
	sound.context.close();
	delete Module['pageSound'];
});
// clang-format on

namespace
{
	class page_sound final : public aud::sound_queue
	{
	public:
		~page_sound() override
		{
			if (m_open) snk_page_sound_close();
		}

		bool open(std::uint32_t sample_rate) override { return m_open = snk_page_sound_open(sample_rate); }

		state look() override
		{
			return { .plays = snk_page_sound_plays(), .wakes = static_cast<std::uint32_t>(snk_page_sound_wakes()),
				.now = static_cast<std::uint64_t>(snk_page_sound_now()) };
		}

		void put(std::span<const float> block, std::uint64_t at) override
		{
			constexpr int k_channels = aud::mixer::k_channels;
			snk_page_sound_put(block.data(), static_cast<int>(block.size()) / k_channels, k_channels, static_cast<double>(at));
		}

		void rest() override { snk_page_sound_rest(true); }
		void wake() override { snk_page_sound_rest(false); }

	private:
		bool m_open = false;
	};
}

std::unique_ptr<aud::sound_queue> aud::make_page_sound()
{
	return std::make_unique<page_sound>();
}
#endif
