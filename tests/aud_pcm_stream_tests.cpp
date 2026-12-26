#include <boost/test/unit_test.hpp>
#include "aud_test_wav.hpp"
#include <snk/audio/aud_mixer.h>
#include <snk/audio/aud_pcm_stream.h>
#include <snk/audio/aud_sound_file.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <span>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// A sound decoded while it plays (EPIC-75 section 5, #1973).

namespace {

constexpr std::size_t k_plenty = std::size_t{ 1 } << 26;

aud::file_bytes shared(std::vector<std::byte> bytes) { return std::make_shared<const std::vector<std::byte>>(std::move(bytes)); }

aud::file_bytes fixture(std::string_view name)
{
	const auto path = std::filesystem::path(SNK_REPO_ROOT_DIR) / "tests/data/audio" / name;
	std::ifstream file(path, std::ios::binary);
	BOOST_REQUIRE_MESSAGE(file.good(), "no fixture " << path.string());
	std::vector<std::byte> out;
	for (std::istreambuf_iterator<char> it(file), end; it != end; ++it) out.push_back(static_cast<std::byte>(*it));
	return shared(std::move(out));
}

// Every frame differs from its neighbours, so a lost or repeated one shows.
aud::file_bytes saw(std::uint32_t frames)
{
	constexpr std::size_t k_header = 44;
	std::vector<std::byte> file = test_util::wav_of(0.f, static_cast<float>(frames) / static_cast<float>(test_util::wav_rate));
	for (std::uint32_t i = 0; k_header + 2 * i + 1 < file.size(); ++i) {
		const std::uint32_t sample = i * 7 % 20'011;
		file[k_header + 2 * i] = static_cast<std::byte>(sample & 0xFFu);
		file[k_header + 2 * i + 1] = static_cast<std::byte>(sample >> 8);
	}
	return shared(std::move(file));
}

std::shared_ptr<aud::pcm_stream> stream_of(const aud::file_bytes& file, bool loop = false)
{
	const auto opened = aud::open_sound(file);
	BOOST_REQUIRE_MESSAGE(opened.reader, opened.error);
	return std::make_shared<aud::pcm_stream>(file, opened.reader->info(), loop);
}

// Reads `frames` in blocks of odd sizes, with the ring filled before each.
std::vector<std::int16_t> heard(aud::pcm_stream& stream, std::size_t frames)
{
	std::vector<std::int16_t> out;
	for (std::size_t block = 1; out.size() < frames * stream.channels(); block = block * 5 % 1999 + 1) {
		while (!stream.written() && stream.fullness() < 1.f) stream.fill(1000);
		std::vector<std::int16_t> part(std::min(block, frames - out.size() / stream.channels()) * stream.channels());
		const std::size_t got = stream.read(part);
		out.insert(out.end(), part.begin(), part.begin() + static_cast<std::ptrdiff_t>(got * stream.channels()));
		if (got * stream.channels() < part.size()) break;
	}
	return out;
}

}

BOOST_AUTO_TEST_SUITE(AudPcmStream)

BOOST_AUTO_TEST_CASE(AStream_GivesTheSamplesOfTheWholeFile_AndEnds)
{
	for (const aud::file_bytes& file : { saw(60'000), saw(10), fixture("tone_mono.ogg"), fixture("tone_stereo.ogg") }) {
		const auto whole = aud::decode_sound(file, k_plenty);
		BOOST_TEST_REQUIRE(whole.pcm);
		const auto stream = stream_of(file);
		BOOST_TEST((heard(*stream, 1'000'000) == whole.pcm->samples));
		BOOST_TEST(stream->written());
		BOOST_TEST(!stream->failed());
		std::vector<std::int16_t> more(200);
		BOOST_TEST(stream->read(more) == 0u);
		BOOST_TEST(stream->interruptions() == 0u);
	}
}

BOOST_AUTO_TEST_CASE(ALoop_GoesFromItsEndToItsStart_WithoutAGap)
{
	for (const aud::file_bytes& file : { saw(7'001), fixture("tone_mono.ogg"), fixture("tone_stereo.ogg") }) {
		const auto whole = aud::decode_sound(file, k_plenty);
		BOOST_TEST_REQUIRE(whole.pcm);
		const auto stream = stream_of(file, true);
		const std::vector<std::int16_t> out = heard(*stream, 100'000);
		BOOST_TEST_REQUIRE(out.size() == 100'000u * stream->channels());
		bool same = true;
		for (std::size_t i = 0; i < out.size(); ++i) same = same && out[i] == whole.pcm->samples[i % whole.pcm->samples.size()];
		BOOST_TEST(same);
		BOOST_TEST(!stream->written());
	}
}

BOOST_AUTO_TEST_CASE(AStreamThatIsNotDecodedInTime_FadesToSilence_AndGoesOnFromItsPlace)
{
	const auto stream = stream_of(shared(test_util::wav_of(0.5f, 2.f)));
	stream->fill(4800);
	BOOST_TEST(stream->ready());
	std::vector<std::int16_t> out(9600);
	BOOST_TEST(stream->read(out) == 9600u);
	BOOST_TEST(stream->interruptions() == 1u);
	BOOST_TEST(out[4799] == 16384);
	BOOST_TEST(out[4800 + 240] == 0);
	// Too little to go on with.
	stream->fill(1000);
	std::vector<std::int16_t> silent(480, 1);
	stream->read(silent);
	BOOST_TEST(std::ranges::all_of(silent, [](std::int16_t sample) { return sample == 0; }));
	BOOST_TEST(stream->interruptions() == 1u);

	stream->fill(4000);
	std::vector<std::int16_t> again(4800);
	stream->read(again);
	BOOST_TEST(again[0] < 200);
	BOOST_TEST(again[300] == 16384);
	out.insert(out.end(), again.begin(), again.end());
	int steepest = 0;
	for (std::size_t i = 1; i < out.size(); ++i) steepest = std::max(steepest, std::abs(out[i] - out[i - 1]));
	// 16384 over the 240 frames of a ramp is 69 a frame.
	BOOST_TEST(steepest < 140);

	const aud::file_bytes file = saw(48'000);
	const auto place = stream_of(file);
	place->fill(5000);
	std::vector<std::int16_t> first(6000);
	place->read(first);
	place->fill(20'000);
	std::vector<std::int16_t> second(1000);
	place->read(second);
	BOOST_TEST(second[500] == static_cast<std::int16_t>(5500 * 7 % 20'011));
}

BOOST_AUTO_TEST_CASE(ASoundThatComesBackBeforeItFadedOut_DoesNotClick)
{
	// Blocks shorter than a ramp of 240 frames, as a device asks for.
	const auto stream = stream_of(shared(test_util::wav_of(0.5f, 2.f)));
	stream->fill(4800);
	std::vector<std::int16_t> out;
	const auto listen = [&](std::size_t frames) {
		std::vector<std::int16_t> block(frames);
		BOOST_TEST(stream->read(block) == frames);
		out.insert(out.end(), block.begin(), block.end());
	};
	listen(4750);
	listen(64);
	listen(64);
	BOOST_TEST(out.back() > 4000);
	stream->fill(4800);
	for (int i = 0; i < 8; ++i) listen(64);
	int steepest = 0;
	for (std::size_t i = 1; i < out.size(); ++i) steepest = std::max(steepest, std::abs(out[i] - out[i - 1]));
	BOOST_TEST(steepest < 140);
	BOOST_TEST(out.back() == 16384);
}

BOOST_AUTO_TEST_CASE(AnInterruptedStereoStream_KeepsItsSidesApart)
{
	const aud::file_bytes file = fixture("tone_stereo.ogg");
	const auto whole = aud::decode_sound(file, k_plenty);
	BOOST_TEST_REQUIRE(whole.pcm);
	const auto stream = stream_of(file);
	stream->fill(5000);
	std::vector<std::int16_t> first(2 * 6000);
	BOOST_TEST(stream->read(first) == 6000u);
	stream->fill(4000);
	std::vector<std::int16_t> second(2 * 1000);
	BOOST_TEST(stream->read(second) == 1000u);
	bool same = true;
	for (std::size_t i = 0; i < 2 * 5000; ++i) same = same && first[i] == whole.pcm->samples[i];
	for (std::size_t i = 2 * 300; i < second.size(); ++i) same = same && second[i] == whole.pcm->samples[2 * 5000 + i];
	BOOST_TEST(same);
}

BOOST_AUTO_TEST_CASE(AFileThatCannotBeRead_GivesNoSound)
{
	aud::pcm_stream stream(shared(std::vector<std::byte>(500, std::byte{ 0x5A })), { .channels = 2, .sample_rate = 48000, .frames = 100 }, true);
	stream.fill(4096);
	BOOST_TEST(stream.failed());
	BOOST_TEST(stream.ready());
	std::vector<std::int16_t> out(64);
	BOOST_TEST(stream.read(out) == 0u);
}

BOOST_AUTO_TEST_CASE(TheMixer_PlaysAStream_AsItPlaysASoundInMemory)
{
	const aud::file_bytes file = fixture("tone_stereo.ogg");
	const auto whole = aud::decode_sound(file, k_plenty);
	BOOST_TEST_REQUIRE(whole.pcm);
	aud::mixer from_memory;
	aud::mixer from_stream;
	aud::stream_feeder feeder(aud::stream_feeder::mode::manual);
	const auto stream = stream_of(file);
	feeder.add(stream);
	feeder.feed();
	// Another rate than the mixer's and another pitch.
	from_memory.start(whole.pcm, { .pitch = 0.75f });
	const aud::mixer_voice voice = from_stream.start_stream(stream, { .pitch = 0.75f });
	BOOST_TEST_REQUIRE(voice != 0u);
	std::vector<float> expected(960 * aud::mixer::k_channels);
	std::vector<float> got(expected.size());
	float worst = 0.f;
	int blocks = 0;
	for (; from_stream.has_voice(voice) && blocks < 100; ++blocks) {
		feeder.feed();
		from_memory.render(expected);
		from_stream.render(got);
		from_stream.collect();
		for (std::size_t i = 0; i < got.size(); ++i) worst = std::max(worst, std::abs(got[i] - expected[i]));
	}
	BOOST_TEST(worst < 1e-4f);
	// Half a second at three quarters of the speed.
	BOOST_TEST(blocks >= 33);
	BOOST_TEST(blocks <= 36);
}

// The threads of a real device: one mixes, one decodes, the main one starts and stops. For TSan and ASan.
BOOST_AUTO_TEST_CASE(StreamsComeAndGo_WhileOneThreadMixesAndAnotherDecodes)
{
	const aud::file_bytes tone = fixture("tone_mono.ogg");
	const aud::file_bytes noise = saw(3'000);
	aud::mixer mixer;
	auto feeder = std::make_unique<aud::stream_feeder>();
	std::atomic<bool> done = false;
	std::thread device([&] {
		std::vector<float> block(480 * aud::mixer::k_channels);
		while (!done.load()) mixer.render(block);
	});
	std::vector<aud::mixer_voice> voices;
	for (int i = 0; i < 400; ++i) {
		const auto stream = stream_of(i % 2 == 0 ? tone : noise, i % 3 != 0);
		feeder->add(stream);
		// Not ready yet in most rounds: it is interrupted at once, stopped while the feeder writes, or let go unplayed.
		if (i % 5 != 0) voices.push_back(mixer.start_stream(stream));
		if (voices.size() > 6) {
			mixer.stop(voices.front(), i % 4 == 0 ? 0.01f : 0.f);
			voices.erase(voices.begin());
		}
		mixer.collect();
		if (i == 300) feeder = std::make_unique<aud::stream_feeder>();
	}
	feeder.reset();
	done = true;
	device.join();
	BOOST_TEST(mixer.voice_count() >= 1u);
}

BOOST_AUTO_TEST_CASE(TwoStreamsOfOneFeeder_EachGetTheirOwnSound)
{
	const aud::file_bytes files[] = { saw(60'000), fixture("tone_stereo.ogg") };
	aud::stream_feeder feeder;
	std::vector<std::shared_ptr<aud::pcm_stream>> streams;
	for (const aud::file_bytes& file : files) {
		streams.push_back(stream_of(file));
		feeder.add(streams.back());
	}
	std::vector<std::int16_t> out[2];
	bool ended[2] = {};
	const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(30);
	while (!(ended[0] && ended[1]) && std::chrono::steady_clock::now() < limit) {
		for (std::size_t i = 0; i < 2; ++i) {
			// A block only when it lies ready, so that nothing is interrupted.
			if (ended[i] || (!streams[i]->written() && streams[i]->fullness() < 0.1f)) continue;
			std::vector<std::int16_t> block(480 * streams[i]->channels());
			const std::size_t got = streams[i]->read(block);
			out[i].insert(out[i].end(), block.begin(), block.begin() + static_cast<std::ptrdiff_t>(got * streams[i]->channels()));
			ended[i] = got < 480;
		}
		std::this_thread::yield();
	}
	for (std::size_t i = 0; i < 2; ++i) {
		const auto whole = aud::decode_sound(files[i], k_plenty);
		BOOST_TEST_REQUIRE(whole.pcm);
		BOOST_TEST((out[i] == whole.pcm->samples));
		BOOST_TEST(streams[i]->interruptions() == 0u);
	}
}

BOOST_AUTO_TEST_CASE(TheFeedersThread_FillsWhatIsAdded_AndLetsGoOfIt)
{
	aud::stream_feeder feeder;
	auto stream = stream_of(saw(3'000));
	feeder.add(stream);
	const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(30);
	while (!stream->written() && std::chrono::steady_clock::now() < limit) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	BOOST_TEST_REQUIRE(stream->written());
	const std::weak_ptr<aud::pcm_stream> gone = stream;
	stream.reset();
	while (!gone.expired() && std::chrono::steady_clock::now() < limit) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	BOOST_TEST(gone.expired());

	// It sleeps now; another stream wakes it.
	const auto next = stream_of(saw(100'000), true);
	feeder.add(next);
	while (next->fullness() < 1.f && std::chrono::steady_clock::now() < limit) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	BOOST_TEST(next->fullness() == 1.f);
}

BOOST_AUTO_TEST_SUITE_END()
