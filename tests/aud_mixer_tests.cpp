#include <boost/test/unit_test.hpp>
#include <snk/audio/aud_mixer.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <numbers>
#include <span>
#include <string_view>
#include <thread>
#include <vector>
#if defined(__linux__)
#include <dlfcn.h>
#endif

// aud::mixer (EPIC-75, #1970), heard through the buffer it renders into: no test opens a sound device.

namespace {

constexpr std::uint32_t k_rate = 48000;
constexpr float k_tolerance = 0.005f;

std::shared_ptr<const aud::pcm_buffer> constant(float level, std::size_t frames, std::uint32_t channels = 1, std::uint32_t rate = k_rate)
{
	auto pcm = std::make_shared<aud::pcm_buffer>();
	pcm->channels = channels;
	pcm->sample_rate = rate;
	pcm->samples.assign(frames * channels, static_cast<std::int16_t>(std::lround(level * 32768.f)));
	return pcm;
}

struct listener
{
	aud::mixer mixer{ k_rate };
	std::vector<float> heard;

	// The last frame of the next `frames`; all of them are in `heard`.
	float left_after(std::size_t frames)
	{
		heard.assign(frames * aud::mixer::k_channels, 1.f);
		mixer.render(heard);
		return heard[heard.size() - 2];
	}
	float right() const { return heard.back(); }
	float loudest() const
	{
		float peak = 0.f;
		for (const float sample : heard) peak = std::max(peak, std::abs(sample));
		return peak;
	}
	std::size_t frames_until_ended(aud::mixer_voice voice, std::size_t limit)
	{
		constexpr std::size_t k_step = 48;
		std::size_t frames = 0;
		while (mixer.has_voice(voice) && frames < limit) {
			left_after(k_step);
			frames += k_step;
			mixer.collect();
		}
		return frames;
	}
};

aud::voice_options looped(aud::category group = aud::category::sfx)
{
	aud::voice_options options;
	options.group = group;
	options.loop = true;
	return options;
}

}

BOOST_AUTO_TEST_SUITE(AudMixer)

BOOST_AUTO_TEST_CASE(WithoutVoices_TheWholeBufferIsSilent)
{
	listener ears;
	ears.left_after(1000);
	BOOST_TEST(ears.loudest() == 0.f);

	std::vector<float> odd(5, 1.f);
	ears.mixer.render(odd);
	BOOST_TEST(std::ranges::all_of(odd, [](float sample) { return sample == 0.f; }));
	ears.mixer.render({});
}

BOOST_AUTO_TEST_CASE(ASine_KeepsItsLevelAndFrequency)
{
	constexpr double k_hertz = 440.0;
	auto pcm = std::make_shared<aud::pcm_buffer>();
	pcm->channels = 1;
	pcm->sample_rate = k_rate;
	for (std::uint32_t i = 0; i < k_rate; ++i) {
		const double phase = 2.0 * std::numbers::pi * k_hertz * i / k_rate;
		pcm->samples.push_back(static_cast<std::int16_t>(std::lround(0.5 * 32767.0 * std::sin(phase))));
	}

	listener ears;
	BOOST_TEST_REQUIRE(ears.mixer.start(pcm) != 0u);
	ears.left_after(k_rate / 2);

	double energy = 0.0;
	int rises = 0;
	for (std::size_t i = 0; i < ears.heard.size(); i += 2) {
		energy += static_cast<double>(ears.heard[i]) * ears.heard[i];
		if (i > 0 && ears.heard[i - 2] < 0.f && ears.heard[i] >= 0.f) ++rises;
	}
	const double rms = std::sqrt(energy / (static_cast<double>(ears.heard.size()) / 2.0));
	BOOST_TEST(std::abs(rms - 0.5 / std::numbers::sqrt2) < 0.005);
	BOOST_TEST(std::abs(rises - 220) <= 1);
}

BOOST_AUTO_TEST_CASE(MonoIsHeardOnBothSides_StereoKeepsItsOwn)
{
	listener mono;
	mono.mixer.start(constant(0.5f, 4800), looped());
	BOOST_TEST(std::abs(mono.left_after(960) - 0.5f) < k_tolerance);
	BOOST_TEST(std::abs(mono.right() - 0.5f) < k_tolerance);

	auto pcm = std::make_shared<aud::pcm_buffer>();
	pcm->channels = 2;
	pcm->sample_rate = k_rate;
	for (int i = 0; i < 4800; ++i) {
		pcm->samples.push_back(8192);
		pcm->samples.push_back(-16384);
	}
	listener stereo;
	stereo.mixer.start(pcm, looped());
	BOOST_TEST(std::abs(stereo.left_after(960) - 0.25f) < k_tolerance);
	BOOST_TEST(std::abs(stereo.right() + 0.5f) < k_tolerance);
}

BOOST_AUTO_TEST_CASE(VoicesAddUp)
{
	listener ears;
	ears.mixer.start(constant(0.25f, 4800), looped());
	ears.mixer.start(constant(0.125f, 4800), looped());
	BOOST_TEST(std::abs(ears.left_after(960) - 0.375f) < k_tolerance);
	BOOST_TEST(ears.mixer.voice_count() == 2u);
}

BOOST_AUTO_TEST_CASE(AGroupGain_ChangesItsOwnGroupOnly)
{
	listener ears;
	ears.mixer.start(constant(0.5f, 4800), looped(aud::category::music));
	ears.mixer.start(constant(0.125f, 4800), looped(aud::category::ui));
	ears.mixer.set_group_gain(aud::category::music, 0.5f);
	BOOST_TEST(std::abs(ears.left_after(4800) - 0.375f) < k_tolerance);
	ears.mixer.set_group_gain(aud::category::music, 0.f);
	BOOST_TEST(std::abs(ears.left_after(4800) - 0.125f) < k_tolerance);
}

BOOST_AUTO_TEST_CASE(AVoicePastTheGains_IsHeardAtItsOwnVolume)
{
	listener ears;
	ears.mixer.set_master_gain(0.f);
	ears.mixer.set_group_gain(aud::category::sfx, 0.f);
	aud::voice_options past = looped();
	past.volume = 0.5f;
	past.past_gains = true;
	ears.mixer.start(constant(0.5f, 4800), looped());
	const auto voice = ears.mixer.start(constant(0.5f, 4800), past);
	BOOST_TEST(std::abs(ears.left_after(4800) - 0.25f) < k_tolerance);
	ears.mixer.stop(voice);
	BOOST_TEST(std::abs(ears.left_after(4800)) < k_tolerance);
}

BOOST_AUTO_TEST_CASE(AGainChange_IsSpreadOverTime)
{
	const auto largest_step = [](const std::vector<float>& heard) {
		float step = 0.f;
		for (std::size_t i = 2; i < heard.size(); i += 2) step = std::max(step, std::abs(heard[i] - heard[i - 2]));
		return step;
	};
	listener ears;
	ears.mixer.start(constant(0.5f, 4800), looped());
	ears.left_after(4800);

	ears.mixer.set_master_gain(0.f);
	BOOST_TEST(std::abs(ears.left_after(4800)) < k_tolerance);
	BOOST_TEST(largest_step(ears.heard) < 0.01f);

	ears.mixer.set_group_gain(aud::category::sfx, 0.5f);
	ears.mixer.set_master_gain(1.f);
	BOOST_TEST(std::abs(ears.left_after(4800) - 0.25f) < k_tolerance);
	BOOST_TEST(largest_step(ears.heard) < 0.01f);
}

BOOST_AUTO_TEST_CASE(AGainThatIsNoNumberOrNegative_IsIgnored)
{
	listener ears;
	ears.mixer.start(constant(0.5f, 4800), looped());
	ears.mixer.set_master_gain(std::numeric_limits<float>::quiet_NaN());
	ears.mixer.set_group_gain(aud::category::sfx, -1.f);
	BOOST_TEST(std::abs(ears.left_after(4800) - 0.5f) < k_tolerance);
}

BOOST_AUTO_TEST_CASE(AVoiceEnds_AndIsCollected)
{
	listener ears;
	const auto voice = ears.mixer.start(constant(0.5f, 4800));
	ears.left_after(960);
	BOOST_TEST(ears.mixer.collect() == 0u);
	ears.left_after(9600);
	BOOST_TEST(ears.mixer.has_voice(voice));
	BOOST_TEST(ears.mixer.collect() == 1u);
	BOOST_TEST(!ears.mixer.has_voice(voice));
	ears.left_after(960);
	BOOST_TEST(ears.loudest() == 0.f);
}

BOOST_AUTO_TEST_CASE(ALoop_GoesOnPastItsLength)
{
	listener ears;
	const auto voice = ears.mixer.start(constant(0.5f, 480), looped());
	BOOST_TEST(std::abs(ears.left_after(48000) - 0.5f) < k_tolerance);
	ears.mixer.collect();
	BOOST_TEST(ears.mixer.has_voice(voice));
}

BOOST_AUTO_TEST_CASE(AnotherSampleRate_KeepsTheDuration_PitchChangesIt)
{
	// A tenth of a second each; the resampler may hold a few frames back.
	listener ears;
	const auto slow_rate = ears.mixer.start(constant(0.5f, 2400, 1, 24000));
	BOOST_TEST(std::abs(static_cast<double>(ears.frames_until_ended(slow_rate, 48000)) - 4800.0) <= 192.0);

	aud::voice_options octave_up;
	octave_up.pitch = 2.f;
	const auto high = ears.mixer.start(constant(0.5f, 4800), octave_up);
	BOOST_TEST(std::abs(static_cast<double>(ears.frames_until_ended(high, 48000)) - 2400.0) <= 192.0);
}

BOOST_AUTO_TEST_CASE(AVoicesPitch_ChangesWhileItPlays)
{
	listener ears;
	const auto voice = ears.mixer.start(constant(0.5f, 9600));
	ears.left_after(4800);
	ears.mixer.set_pitch(voice, 2.f);
	ears.mixer.set_pitch(voice, 0.f);
	ears.mixer.set_pitch(voice, std::numeric_limits<float>::quiet_NaN());
	BOOST_TEST(std::abs(static_cast<double>(ears.frames_until_ended(voice, 48000)) - 2400.0) <= 192.0);
}

BOOST_AUTO_TEST_CASE(StopWithAFade_GoesDownAndEnds)
{
	listener ears;
	const auto voice = ears.mixer.start(constant(0.5f, 480), looped());
	ears.left_after(4800);
	ears.mixer.stop(voice, 0.1f);
	BOOST_TEST(std::abs(ears.left_after(2400) - 0.25f) < 0.01f);
	ears.mixer.collect();
	BOOST_TEST(ears.mixer.has_voice(voice));
	ears.left_after(2880);
	BOOST_TEST(ears.mixer.collect() == 1u);
	ears.left_after(480);
	BOOST_TEST(ears.loudest() == 0.f);
}

BOOST_AUTO_TEST_CASE(AShorterStop_CutsALongFadeShort_ALongerOneDoesNotStretchIt)
{
	listener ears;
	const aud::mixer_voice voice = ears.mixer.start(constant(0.5f, 4800), looped());
	ears.left_after(960);
	ears.mixer.stop(voice, 10.f);
	BOOST_TEST(ears.left_after(480) > 0.45f);
	ears.mixer.stop(voice, 0.02f);
	ears.mixer.stop(voice, 10.f);
	const float cut = ears.left_after(480);
	BOOST_TEST(cut > 0.f);
	BOOST_TEST(cut < 0.4f);
	BOOST_TEST(ears.frames_until_ended(voice, 9600) <= 960u);
}

BOOST_AUTO_TEST_CASE(AStopThatWouldEndLater_ChangesNothing)
{
	listener ears;
	const aud::mixer_voice voice = ears.mixer.start(constant(0.5f, 4800), looped());
	ears.mixer.stop(voice, 1.f);
	ears.left_after(k_rate * 9 / 10);
	ears.mixer.stop(voice, 0.5f);
	BOOST_TEST(ears.frames_until_ended(voice, k_rate) <= k_rate / 10 + 960);
}

BOOST_AUTO_TEST_CASE(AVoicesVolume_ChangesWhileItPlays)
{
	listener ears;
	const aud::mixer_voice voice = ears.mixer.start(constant(0.5f, 4800), looped());
	ears.left_after(960);
	ears.mixer.set_volume(voice, 0.5f);
	BOOST_TEST(std::abs(ears.left_after(1920) - 0.25f) < k_tolerance);
	ears.mixer.set_volume(voice, -1.f);
	BOOST_TEST(std::abs(ears.left_after(960) - 0.25f) < k_tolerance);
}

BOOST_AUTO_TEST_CASE(StopWithoutAFade_EndsAtOnce_AndAVoiceThatIsGoneIsNoError)
{
	listener ears;
	const auto voice = ears.mixer.start(constant(0.5f, 480), looped());
	ears.left_after(480);
	ears.mixer.stop(voice);
	BOOST_TEST(ears.mixer.collect() == 1u);
	ears.left_after(480);
	BOOST_TEST(ears.loudest() == 0.f);
	ears.mixer.stop(voice);
	ears.mixer.set_paused(voice, true);
	ears.mixer.stop(0);
}

BOOST_AUTO_TEST_CASE(APausedVoice_KeepsItsPlace)
{
	listener ears;
	const auto voice = ears.mixer.start(constant(0.5f, 4800));
	ears.left_after(2400);
	ears.mixer.set_paused(voice, true);
	ears.left_after(48000);
	BOOST_TEST(ears.loudest() == 0.f);
	BOOST_TEST(ears.mixer.collect() == 0u);

	ears.mixer.set_paused(voice, false);
	const auto rest = static_cast<double>(ears.frames_until_ended(voice, 48000));
	BOOST_TEST(std::abs(rest - 2400.0) <= 192.0);
}

BOOST_AUTO_TEST_CASE(AFadeIn_StandsWithThePause)
{
	aud::voice_options options = looped();
	options.fade_in_seconds = 0.1f;
	listener ears;
	const auto voice = ears.mixer.start(constant(0.5f, 480), options);
	BOOST_TEST(std::abs(ears.left_after(2400) - 0.25f) < 0.01f);
	ears.mixer.set_paused(voice, true);
	ears.left_after(4800);
	ears.mixer.set_paused(voice, false);
	BOOST_TEST(std::abs(ears.left_after(480) - 0.3f) < 0.01f);
	BOOST_TEST(std::abs(ears.left_after(4800) - 0.5f) < k_tolerance);
}

BOOST_AUTO_TEST_CASE(StoppingAPausedVoice_EndsIt)
{
	listener ears;
	const auto voice = ears.mixer.start(constant(0.5f, 480), looped());
	ears.left_after(480);
	ears.mixer.set_paused(voice, true);
	ears.mixer.stop(voice, 10.f);
	BOOST_TEST(ears.mixer.collect() == 1u);
}

BOOST_AUTO_TEST_CASE(WhatCannotBePlayed_IsRefused)
{
	listener ears;
	BOOST_TEST(ears.mixer.start(nullptr) == 0u);
	BOOST_TEST(ears.mixer.start(constant(0.5f, 0)) == 0u);
	BOOST_TEST(ears.mixer.start(constant(0.5f, 480, 3)) == 0u);
	BOOST_TEST(ears.mixer.start(constant(0.5f, 480, 1, 0)) == 0u);

	auto half_a_frame = std::make_shared<aud::pcm_buffer>();
	half_a_frame->channels = 2;
	half_a_frame->sample_rate = k_rate;
	half_a_frame->samples = { 1, 2, 3 };
	BOOST_TEST(ears.mixer.start(half_a_frame) == 0u);

	aud::voice_options options;
	options.pitch = 0.f;
	BOOST_TEST(ears.mixer.start(constant(0.5f, 480), options) == 0u);
	options = {};
	options.volume = std::numeric_limits<float>::infinity();
	BOOST_TEST(ears.mixer.start(constant(0.5f, 480), options) == 0u);
	options = {};
	options.group = static_cast<aud::category>(200);
	BOOST_TEST(ears.mixer.start(constant(0.5f, 480), options) == 0u);
	BOOST_TEST(ears.mixer.voice_count() == 0u);
}

BOOST_AUTO_TEST_CASE(AVoice_KeepsItsSoundAlive)
{
	listener ears;
	auto pcm = constant(0.5f, 480);
	const std::weak_ptr<const aud::pcm_buffer> watched = pcm;
	const auto voice = ears.mixer.start(std::move(pcm), looped());
	BOOST_TEST(!watched.expired());
	ears.left_after(480);
	ears.mixer.stop(voice);
	ears.mixer.collect();
	BOOST_TEST(watched.expired());
}

#if defined(__linux__)
// A game module may bring a miniaudio of its own and GTK the system's libvorbis; an exported one would take their calls.
BOOST_AUTO_TEST_CASE(TheEngine_DoesNotExportItsSoundLibraries)
{
	for (const char* function : { "ma_engine_init", "vorbis_info_init", "ogg_sync_init" }) {
		// The system's own may be loaded; it is no concern of this test.
		const void* found = dlsym(RTLD_DEFAULT, function);
		Dl_info owner{};
		const bool ours = found && dladdr(found, &owner) != 0 && std::string_view{ owner.dli_fname }.find("snk_engine") != std::string_view::npos;
		BOOST_TEST(!ours, function);
	}
}
#endif

// For the sanitizers: the main thread changes everything while another one renders, as a device's callback does.
BOOST_AUTO_TEST_CASE(VoicesComeAndGo_WhileAnotherThreadRenders)
{
	aud::mixer mixer{ k_rate };
	std::atomic<bool> done{ false };
	std::atomic<int> blocks{ 0 };
	std::thread device([&] {
		std::vector<float> block(480 * aud::mixer::k_channels);
		while (!done.load()) {
			mixer.render(block);
			blocks.fetch_add(1);
		}
	});

	const auto sound = constant(0.25f, 960);
	std::vector<aud::mixer_voice> voices;
	for (int round = 0; round < 300; ++round) {
		aud::voice_options options = looped(static_cast<aud::category>(round % 4));
		options.loop = round % 2 == 0;
		options.fade_in_seconds = round % 3 == 0 ? 0.01f : 0.f;
		voices.push_back(mixer.start(sound, options));
		mixer.set_group_gain(static_cast<aud::category>(round % 4), round % 5 == 0 ? 0.5f : 1.f);
		mixer.set_master_gain(round % 7 == 0 ? 0.25f : 1.f);
		mixer.set_paused(voices[static_cast<std::size_t>(round) / 2], round % 2 == 0);
		mixer.stop(voices[static_cast<std::size_t>(round) / 3], round % 2 == 0 ? 0.005f : 0.f);
		mixer.collect();
		std::this_thread::yield();
	}
	for (const auto voice : voices) mixer.stop(voice);
	// The ones that fade out end only as the other thread renders.
	while (mixer.voice_count() > 0 || blocks.load() == 0) {
		mixer.collect();
		std::this_thread::yield();
	}
	done = true;
	device.join();
	BOOST_TEST(blocks.load() > 0);
}

BOOST_AUTO_TEST_SUITE_END()
