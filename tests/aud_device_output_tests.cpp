#include <boost/test/unit_test.hpp>
#include "aud_test_card.hpp"
#include "heap_allocation_counter.hpp"
#include <snk/audio/aud_device_output.h>
#include <snk/common/logger/engine_log_sinks.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

// The sound device (EPIC-75 section 5, #1974) with a card that is not there: no test opens a real one.

namespace {

using namespace std::chrono_literals;
using aud::device_state;
using test_util::sound_card;

constexpr float k_frame = 0.02f;
constexpr std::uint64_t k_frame_samples = 960;
constexpr std::size_t k_stair_frames = 4800;
constexpr float k_stair = 0.02f;

std::shared_ptr<const aud::pcm_buffer> constant(float level, std::size_t frames)
{
	auto pcm = std::make_shared<aud::pcm_buffer>();
	pcm->channels = 1;
	pcm->sample_rate = 48000;
	pcm->samples.assign(frames, static_cast<std::int16_t>(std::lround(level * 32768.f)));
	return pcm;
}

// 40 stairs of 0.1 s: what is heard tells the place in the sound.
std::shared_ptr<const aud::pcm_buffer> stairs()
{
	auto pcm = std::make_shared<aud::pcm_buffer>();
	pcm->channels = 1;
	pcm->sample_rate = 48000;
	for (std::size_t i = 0; i < 40 * k_stair_frames; ++i) {
		pcm->samples.push_back(static_cast<std::int16_t>(std::lround(static_cast<float>(i / k_stair_frames + 1) * k_stair * 32768.f)));
	}
	return pcm;
}

struct log_lines
{
	log_lines()
	{
		sink = engine::add_log_sink([this](std::string_view category, engine::log_level, std::string_view message) {
			if (category != "audio") return;
			const std::lock_guard lock(mutex);
			lines.emplace_back(message);
		});
	}

	std::size_t count(std::string_view part) const
	{
		const std::lock_guard lock(mutex);
		return static_cast<std::size_t>(std::ranges::count_if(lines, [part](const std::string& line) { return line.find(part) != std::string::npos; }));
	}

	mutable std::mutex mutex;
	std::vector<std::string> lines;
	engine::log_sink_handle sink; // last: removed first
};

struct player
{
	player()
	{
		times.first_retry = 2ms;
		times.longest_retry = 8ms;
		times.steady = 0ms;
		times.poll = 1ms;
		times.fade_out = 5ms;
		times.close = 30s;
		insert();
	}
	~player()
	{
		output.reset();
		card->set(&sound_card::hangs_in_open, false);
		card->set(&sound_card::hangs_in_close, false);
		until([this] { return card->get(&sound_card::let_go); });
	}

	void insert()
	{
		output.reset();
		card = std::make_shared<sound_card>();
		output = std::make_unique<aud::device_output>(std::make_unique<test_util::card_device>(card), times);
	}

	void frames(int count, float seconds = k_frame)
	{
		for (int i = 0; i < count; ++i) {
			output->advance(voices, seconds);
			voices.collect();
		}
	}

	template<class Done>
	static bool until(Done&& done)
	{
		const auto limit = std::chrono::steady_clock::now() + 30s;
		while (!done()) {
			if (std::chrono::steady_clock::now() > limit) return false;
			std::this_thread::sleep_for(1ms);
		}
		return true;
	}

	// No time passes for the sounds meanwhile.
	bool reaches(device_state state)
	{
		return until([&] {
			frames(1, 0.f);
			return output->status().state == state;
		});
	}
	bool plays_soon()
	{
		if (!reaches(device_state::playing)) return false;
		frames(1, 0.f);
		return true;
	}

	aud::mixer voices{ 48000 };
	aud::device_times times;
	std::shared_ptr<sound_card> card;
	std::unique_ptr<aud::device_output> output;
};

}

BOOST_FIXTURE_TEST_SUITE(AudDeviceOutput, player)

BOOST_AUTO_TEST_CASE(TheDevice_IsOpenedWithTheFirstSound_AndPlaysItFromItsStart)
{
	log_lines logs;
	frames(20);
	BOOST_TEST(card->get(&sound_card::opened) == 0);
	BOOST_TEST((output->status().state == device_state::resting));

	voices.start(constant(0.5f, 48000));
	BOOST_TEST_REQUIRE(plays_soon());
	BOOST_TEST(voices.frames_mixed() == 0u);
	const std::vector<float> first = card->play();
	BOOST_TEST_REQUIRE(first.size() == 960u);
	BOOST_TEST(first.front() == 0.f);
	float steepest = 0.f;
	for (std::size_t i = 2; i < first.size(); ++i) steepest = std::max(steepest, std::abs(first[i] - first[i - 2]));
	BOOST_TEST(steepest < 0.01f);
	BOOST_TEST(std::abs(first.back() - 0.5f) < 0.01f);
	BOOST_TEST(std::abs(card->play().front() - 0.5f) < 0.01f);

	frames(5);
	BOOST_TEST(voices.frames_mixed() == 960u);
	BOOST_TEST(output->status().name == "Speakers");
	BOOST_TEST(logs.count("the sound goes to 'Speakers': 48000 Hz, 30 ms") == 1u);
}

BOOST_AUTO_TEST_CASE(WithoutADevice_SoundsEndInTime_WithOneWarning_AndOneThatComesIsTaken)
{
	log_lines logs;
	card->set(&sound_card::there, false);
	const aud::mixer_voice brief = voices.start(constant(0.5f, 4800));
	voices.start(constant(0.25f, 48000), { .loop = true });
	BOOST_TEST_REQUIRE(reaches(device_state::missing));
	frames(20);
	BOOST_TEST(!voices.has_voice(brief));
	BOOST_TEST_REQUIRE(until([&] { return card->get(&sound_card::opened) >= 4; }));
	frames(1);
	BOOST_TEST(logs.count("no sound device, the game goes on without: no card in the slot") == 1u);
	BOOST_TEST(logs.count("no card in the slot") == 1u);

	card->set(&sound_card::there, true);
	BOOST_TEST_REQUIRE(plays_soon());
	card->play();
	BOOST_TEST(std::abs(card->play().back() - 0.25f) < 0.01f);
	BOOST_TEST(output->status().losses == 0u);
}

BOOST_AUTO_TEST_CASE(ADeviceIsLookedFor_OnlyWhileSomethingSounds)
{
	card->set(&sound_card::there, false);
	const aud::mixer_voice loop = voices.start(constant(0.25f, 4800), { .loop = true });
	BOOST_TEST_REQUIRE(reaches(device_state::missing));
	voices.stop(loop);
	frames(400, 0.1f);
	std::this_thread::sleep_for(20ms);
	const int tries = card->get(&sound_card::opened);
	std::this_thread::sleep_for(50ms);
	BOOST_TEST(card->get(&sound_card::opened) == tries);
}

BOOST_AUTO_TEST_CASE(ALostDevice_LeavesTheSoundsInTheirPlace_AndNoFrameIsMixedTwice)
{
	log_lines logs;
	card->set(&sound_card::name, std::string("USB\nheadset"));
	voices.start(stairs());
	const auto stair_is_right = [this](const std::vector<float>& block) {
		return !block.empty() && std::lround(block.back() / k_stair) == static_cast<long>((voices.frames_mixed() - 1) / k_stair_frames + 1);
	};
	BOOST_TEST_REQUIRE(plays_soon());
	for (int i = 0; i < 25; ++i) {
		frames(1);
		BOOST_TEST(stair_is_right(card->play()));
	}
	BOOST_TEST(voices.frames_mixed() == 25u * 480u);

	card->set(&sound_card::there, false);
	card->set(&sound_card::running, false);
	BOOST_TEST_REQUIRE(reaches(device_state::missing));
	const std::uint64_t before = voices.frames_mixed();
	BOOST_TEST(before == 25u * 480u);
	// It is looked for meanwhile, and the sounds go on through every try.
	for (int i = 0; i < 30; ++i) {
		frames(1);
		std::this_thread::sleep_for(1ms);
	}
	BOOST_TEST(voices.frames_mixed() == before + 30u * k_frame_samples);
	BOOST_TEST(output->status().losses == 1u);
	BOOST_TEST(output->status().name.empty());

	card->set(&sound_card::there, true);
	BOOST_TEST_REQUIRE(plays_soon());
	BOOST_TEST(card->play().front() == 0.f);
	BOOST_TEST(stair_is_right(card->play()));
	BOOST_TEST(voices.frames_mixed() == before + 30u * k_frame_samples + 960u);
	BOOST_TEST(logs.count("the sound device 'USB\\nheadset' is gone") == 1u);
	BOOST_TEST(logs.count("the sound goes to 'USB\\nheadset'") == 2u);
	BOOST_TEST(logs.count("no card in the slot") == 1u);
}

// After the computer slept, and when the sound server is gone, the device says that it runs and asks for nothing.
BOOST_AUTO_TEST_CASE(ADeviceThatAsksForNoSound_IsLost_AndOpenedAnew)
{
	voices.start(constant(0.25f, 4800), { .loop = true });
	BOOST_TEST_REQUIRE(plays_soon());
	// Bluetooth takes its time for the first block.
	frames(95, 10.f);
	BOOST_TEST(output->status().losses == 0u);
	BOOST_TEST(voices.frames_mixed() == 0u);
	card->play();
	frames(29, 10.f);
	BOOST_TEST(output->status().losses == 0u);
	card->play();
	frames(29, 10.f);
	BOOST_TEST(output->status().losses == 0u);
	BOOST_TEST(voices.frames_mixed() == 960u);
	frames(4, 10.f);
	BOOST_TEST(voices.frames_mixed() > 960u);
	BOOST_TEST_REQUIRE(until([&] { return output->status().losses == 1u; }));
	BOOST_TEST_REQUIRE(plays_soon());
	BOOST_TEST(card->get(&sound_card::opened) == 2);
	card->play();
	BOOST_TEST(std::abs(card->play().back() - 0.25f) < 0.01f);
}

BOOST_AUTO_TEST_CASE(AfterHalfAMinuteOfSilence_TheDeviceStops_AndTheNextSoundStartsIt)
{
	const aud::mixer_voice held = voices.start(constant(0.25f, 4800), { .loop = true });
	BOOST_TEST_REQUIRE(plays_soon());
	const auto silence = [this](int tenths) {
		for (int i = 0; i < tenths; ++i) {
			card->play();
			frames(1, 0.1f);
		}
	};
	silence(400);
	BOOST_TEST(card->get(&sound_card::stopped) == 0);
	voices.set_paused(held, true);
	silence(290);
	BOOST_TEST(card->plays());
	silence(20);
	BOOST_TEST_REQUIRE(reaches(device_state::resting));
	BOOST_TEST_REQUIRE(until([&] { return card->get(&sound_card::stopped) == 1; }));
	BOOST_TEST(!card->plays());

	voices.set_paused(held, false);
	BOOST_TEST_REQUIRE(plays_soon());
	card->play();
	BOOST_TEST(std::abs(card->play().back() - 0.25f) < 0.01f);
	BOOST_TEST(card->get(&sound_card::opened) == 1);
	BOOST_TEST(card->get(&sound_card::started) == 2);

	// It is gone by the time it is needed again.
	voices.set_paused(held, true);
	silence(310);
	BOOST_TEST_REQUIRE(reaches(device_state::resting));
	card->set(&sound_card::there, false);
	voices.set_paused(held, false);
	BOOST_TEST_REQUIRE(reaches(device_state::missing));
	card->set(&sound_card::there, true);
	BOOST_TEST_REQUIRE(plays_soon());
}

BOOST_AUTO_TEST_CASE(ADeviceThatNeverAsksForItsFirstBlock_IsLostToo)
{
	voices.start(constant(0.25f, 4800), { .loop = true });
	BOOST_TEST_REQUIRE(plays_soon());
	frames(105, 10.f);
	BOOST_TEST_REQUIRE(until([&] { return output->status().losses == 1u; }));
	BOOST_TEST(voices.frames_mixed() > 0u);
	BOOST_TEST_REQUIRE(plays_soon());
}

BOOST_AUTO_TEST_CASE(ADeviceThatDiesAtOnce_IsTriedLessAndLessOften_WithOneWarning)
{
	log_lines logs;
	times.steady = 30s;
	times.first_retry = 1ms;
	times.longest_retry = 1h;
	insert();
	voices.start(constant(0.25f, 4800), { .loop = true });
	const auto begun = std::chrono::steady_clock::now();
	for (std::uint32_t loss = 1; loss <= 8; ++loss) {
		BOOST_TEST_REQUIRE(plays_soon());
		card->play();
		card->set(&sound_card::running, false);
		BOOST_TEST_REQUIRE(until([&] { return output->status().losses == loss; }));
	}
	BOOST_TEST_REQUIRE(plays_soon());
	// 1 + 2 + 4 + ... + 128 ms.
	BOOST_TEST((std::chrono::steady_clock::now() - begun >= 255ms));
	BOOST_TEST(logs.count("is gone") == 1u);
}

BOOST_AUTO_TEST_CASE(WhileASoundIsExpected_TheDeviceStaysReady)
{
	output->expect_sound(true);
	BOOST_TEST_REQUIRE(plays_soon());
	for (int i = 0; i < 400; ++i) {
		card->play();
		frames(1, 0.1f);
	}
	BOOST_TEST(card->plays());
	BOOST_TEST(card->get(&sound_card::stopped) == 0);
	const std::uint64_t before = voices.frames_mixed();
	const aud::mixer_voice click = voices.start(constant(0.25f, 48000));
	// From the second frame: the resampler of miniaudio starts every sound with one frame of silence.
	BOOST_TEST(std::abs(card->play()[aud::mixer::k_channels] - 0.25f) < 0.01f);
	BOOST_TEST(voices.frames_mixed() == before + 480u);

	voices.stop(click);
	output->expect_sound(false);
	for (int i = 0; i < 310; ++i) {
		card->play();
		frames(1, 0.1f);
	}
	BOOST_TEST_REQUIRE(reaches(device_state::resting));
}

BOOST_AUTO_TEST_CASE(BlocksShorterThanTheRamp_RiseAndFallWithoutAStep)
{
	aud::device_feed feed;
	std::vector<float> heard;
	const auto play = [&](int blocks) {
		for (int i = 0; i < blocks; ++i) {
			std::vector<float> block(64 * aud::mixer::k_channels);
			feed.fill(block);
			heard.insert(heard.end(), block.begin(), block.end());
		}
	};
	voices.start(constant(0.5f, 48000), { .loop = true });
	feed.open(voices);
	play(2);
	BOOST_TEST(heard.back() < 0.5f * 128.f / 240.f);
	play(3);
	BOOST_TEST(std::abs(heard.back() - 0.5f) < 0.01f);

	std::atomic<bool> ended = false;
	std::jthread end([&feed, &ended] {
		feed.fade_out(30s);
		ended = true;
	});
	while (!ended) {
		play(1);
		std::this_thread::sleep_for(100us);
	}
	end.join();
	BOOST_TEST(heard.back() == 0.f);
	float steepest = 0.f;
	for (std::size_t i = 2; i < heard.size(); ++i) steepest = std::max(steepest, std::abs(heard[i] - heard[i - 2]));
	BOOST_TEST(steepest < 0.005f);
}

BOOST_AUTO_TEST_CASE(TheFirstSound_WaitsForTheDevice_ButNotForLong)
{
	card->set(&sound_card::hangs_in_open, true);
	voices.start(constant(0.25f, 4800), { .loop = true });
	frames(12);
	BOOST_TEST(voices.frames_mixed() == 0u);
	frames(10);
	BOOST_TEST(voices.frames_mixed() > 0u);
	BOOST_TEST(voices.frames_mixed() <= 10u * k_frame_samples);
	card->set(&sound_card::hangs_in_open, false);
	BOOST_TEST_REQUIRE(plays_soon());
}

BOOST_AUTO_TEST_CASE(ADeviceThatNeverAnswers_DoesNotHoldTheExit)
{
	for (bool sound_card::* where : { &sound_card::hangs_in_open, &sound_card::hangs_in_close }) {
		log_lines logs;
		times.close = 20ms;
		insert();
		card->set(where, true);
		{
			aud::mixer gone{ 48000 };
			gone.start(constant(0.5f, 48000));
			output->advance(gone, k_frame);
			if (where == &sound_card::hangs_in_open) {
				BOOST_TEST_REQUIRE(until([&] { return card->get(&sound_card::opened) == 1; }));
			} else {
				BOOST_TEST_REQUIRE(until([&] {
					output->advance(gone, 0.f);
					return output->status().state == device_state::playing;
				}));
				output->advance(gone, 0.f);
				card->play();
			}
			output.reset();
		}
		BOOST_TEST(logs.count("the sound device does not answer") == 1u);
		BOOST_TEST(!card->get(&sound_card::let_go));
		card->set(where, false);
		BOOST_TEST_REQUIRE(until([&] { return card->get(&sound_card::let_go); }));
	}
}

BOOST_AUTO_TEST_CASE(TheSystemSendsTheSoundElsewhere_TheNameFollows)
{
	log_lines logs;
	voices.start(constant(0.25f, 4800), { .loop = true });
	BOOST_TEST_REQUIRE(plays_soon());
	card->set(&sound_card::name, std::string("Headphones"));
	card->set(&sound_card::moved, true);
	BOOST_TEST_REQUIRE(until([&] { return output->status().name == "Headphones"; }));
	frames(1);
	BOOST_TEST(logs.count("its default is 'Headphones' now") == 1u);
	BOOST_TEST(output->status().losses == 0u);
	BOOST_TEST(card->get(&sound_card::opened) == 1);
}

BOOST_AUTO_TEST_CASE(AtTheExit_WhatPlaysFadesOut_WithoutAClick)
{
	times.fade_out = 30s;
	insert();
	std::vector<float> heard;
	voices.start(constant(0.5f, 48000), { .loop = true });
	BOOST_TEST_REQUIRE(plays_soon());
	std::jthread driver([&heard, this](const std::stop_token& stop) {
		while (!stop.stop_requested()) {
			const std::vector<float> block = card->play(240);
			heard.insert(heard.end(), block.begin(), block.end());
			std::this_thread::sleep_for(1ms);
		}
	});
	BOOST_TEST(until([this] { return voices.frames_mixed() > 2'400u; }));
	output.reset();
	driver.request_stop();
	driver.join();
	BOOST_TEST_REQUIRE(heard.size() > 2u);
	BOOST_TEST(*std::ranges::max_element(heard) > 0.49f);
	BOOST_TEST(heard.back() == 0.f);
	float steepest = 0.f;
	for (std::size_t i = 2; i < heard.size(); ++i) steepest = std::max(steepest, std::abs(heard[i] - heard[i - 2]));
	BOOST_TEST(steepest < 0.01f);
}

// For the sanitizers: the callback, the thread of the device and the frames at once, and the end at any moment.
BOOST_AUTO_TEST_CASE(SoundsStartAndEnd_WhileTheDeviceComesAndGoes)
{
	for (int round = 0; round < 40; ++round) {
		insert();
		std::jthread driver([where = card](const std::stop_token& stop) {
			while (!stop.stop_requested()) {
				where->play(96);
				std::this_thread::sleep_for(50us);
			}
		});
		for (int i = 0; i < 3 * round; ++i) {
			const aud::mixer_voice voice = voices.start(constant(0.1f, 960), { .loop = i % 2 == 0 });
			frames(2, 0.005f);
			if (i % 2 == 0) voices.stop(voice, 0.002f);
			if (i % 7 == 3) card->set(&sound_card::running, false);
			if (i % 11 == 5) card->set(&sound_card::there, false);
			if (i % 11 == 9) card->set(&sound_card::there, true);
			std::this_thread::yield();
		}
		output.reset();
		BOOST_TEST(card->get(&sound_card::let_go));
	}
}

// The null backend of miniaudio: its thread calls back in time, and nothing is opened.
BOOST_AUTO_TEST_CASE(ADeviceOfMiniaudio_CallsForTheSound)
{
	aud::device_output through(aud::make_sound_device(aud::device_backend::null));
	voices.start(constant(0.25f, 4800), { .loop = true });
	BOOST_TEST_REQUIRE(until([&] {
		through.advance(voices, 0.f);
		return voices.frames_mixed() > 4'800u;
	}));
	const aud::device_status status = through.status();
	BOOST_TEST((status.state == device_state::playing));
	BOOST_TEST(!status.name.empty());
	BOOST_TEST(status.losses == 0u);
}

#if SNK_TEST_COUNTS_HEAP
BOOST_AUTO_TEST_CASE(AFrameWithADevice_TakesNothingFromTheHeap)
{
	voices.start(constant(0.25f, 4800), { .loop = true });
	BOOST_TEST_REQUIRE(plays_soon());
	std::vector<float> block(960);
	aud::device_feed* const feed = card->get(&sound_card::feed);
	feed->fill(block);
	test_util::heap_allocation_counter heap;
	for (int i = 0; i < 20; ++i) {
		output->advance(voices, k_frame);
		feed->fill(block);
	}
	heap.stop();
	BOOST_TEST(heap.count() == 0u, test_util::heap_allocation_report());
}
#endif

BOOST_AUTO_TEST_SUITE_END()
