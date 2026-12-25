#include <boost/test/unit_test.hpp>
#include <snk/audio/aud_sound_file.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <vector>

// The sound file readers (EPIC-75 section 4, #1971). The damaged files matter most under ASan and UBSan.

namespace {

using bytes = std::vector<std::byte>;

constexpr std::size_t k_plenty = std::size_t{ 16 } << 20;

aud::file_bytes shared(bytes data) { return std::make_shared<const bytes>(std::move(data)); }

bytes fixture(std::string_view name)
{
	const auto path = std::filesystem::path(SNK_REPO_ROOT_DIR) / "tests/data/audio" / name;
	std::ifstream file(path, std::ios::binary);
	BOOST_REQUIRE_MESSAGE(file.good(), "no fixture " << path.string());
	const std::vector<char> text{ std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
	bytes data(text.size());
	std::memcpy(data.data(), text.data(), text.size());
	return data;
}

void put(bytes& out, std::string_view text)
{
	for (const char c : text) out.push_back(static_cast<std::byte>(c));
}

void put(bytes& out, std::uint32_t value, int size)
{
	for (int i = 0; i < size; ++i) out.push_back(static_cast<std::byte>((value >> (8 * i)) & 0xFFu));
}

struct wav_shape
{
	std::uint32_t encoding = 1;
	std::uint32_t channels = 1;
	std::uint32_t rate = 48000;
	std::uint32_t bits = 16;
};

bytes wav(const wav_shape& shape, const bytes& samples)
{
	bytes out;
	put(out, "RIFF");
	put(out, static_cast<std::uint32_t>(36 + samples.size()), 4);
	put(out, "WAVEfmt ");
	put(out, 16, 4);
	put(out, shape.encoding, 2);
	put(out, shape.channels, 2);
	put(out, shape.rate, 4);
	put(out, shape.rate * shape.channels * shape.bits / 8, 4);
	put(out, shape.channels * shape.bits / 8, 2);
	put(out, shape.bits, 2);
	put(out, "data");
	put(out, static_cast<std::uint32_t>(samples.size()), 4);
	out.insert(out.end(), samples.begin(), samples.end());
	return out;
}

bytes samples_of(std::initializer_list<std::uint32_t> values, int size)
{
	bytes out;
	for (const std::uint32_t value : values) put(out, value, size);
	return out;
}

std::vector<std::int16_t> decoded(const bytes& file)
{
	const auto result = aud::decode_sound(shared(file), k_plenty);
	BOOST_REQUIRE_MESSAGE(result.pcm, result.error);
	return result.pcm->samples;
}

std::string refusal(const bytes& file, const aud::sound_limits& limits = {})
{
	const auto result = aud::open_sound(shared(file), limits);
	BOOST_TEST(!result.reader);
	BOOST_TEST(!result.error.empty());
	return result.error;
}

bool mentions(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

double level(const aud::pcm_buffer& pcm, std::size_t channel)
{
	double energy = 0.0;
	for (std::size_t i = channel; i < pcm.samples.size(); i += pcm.channels) {
		const double sample = pcm.samples[i] / 32768.0;
		energy += sample * sample;
	}
	return std::sqrt(2.0 * energy / static_cast<double>(pcm.frames()));
}

// Ogg pages carry a checksum: a changed page is dropped before Vorbis sees it, unless the checksum is made right again.
void repair_checksums(bytes& file)
{
	constexpr std::size_t k_header = 27;
	const auto at = [&file](std::size_t i) { return std::to_integer<std::uint32_t>(file[i]); };
	std::size_t page = 0;
	while (page + k_header <= file.size() && std::memcmp(file.data() + page, "OggS", 4) == 0) {
		const std::size_t segments = at(page + 26);
		std::size_t size = k_header + segments;
		for (std::size_t i = 0; i < segments && page + k_header + i < file.size(); ++i) size += at(page + k_header + i);
		if (page + size > file.size()) return;
		for (std::size_t i = 22; i < 26; ++i) file[page + i] = std::byte{ 0 };
		std::uint32_t crc = 0;
		for (std::size_t i = 0; i < size; ++i) {
			crc ^= at(page + i) << 24;
			for (int bit = 0; bit < 8; ++bit) crc = (crc << 1) ^ ((crc & 0x80000000u) != 0 ? 0x04C11DB7u : 0u);
		}
		for (std::size_t i = 0; i < 4; ++i) file[page + 22 + i] = static_cast<std::byte>((crc >> (8 * i)) & 0xFFu);
		page += size;
	}
}

// Decodes twice, with a rewind between: whatever the file holds, this stays inside its bytes.
void read_all(const bytes& file)
{
	aud::sound_limits limits;
	limits.max_seconds = 60;
	const auto opened = aud::open_sound(shared(file), limits);
	if (!opened.reader) {
		BOOST_TEST(!opened.error.empty());
		return;
	}
	std::array<std::int16_t, 1000> block;
	std::uint64_t frames = 0;
	for (int round = 0; round < 2; ++round) {
		frames = 0;
		while (const std::size_t got = opened.reader->read(block)) frames += got;
		BOOST_TEST(frames <= opened.reader->info().frames);
		opened.reader->rewind();
	}
}

}

BOOST_AUTO_TEST_SUITE(AudSoundFile)

BOOST_AUTO_TEST_CASE(Wav_EverySampleKind_GivesTheSameSamples)
{
	const std::vector<std::int16_t> expected{ 0, 16384, -16384, -32768 };
	BOOST_TEST(decoded(wav({ .bits = 8 }, samples_of({ 0x80, 0xC0, 0x40, 0x00 }, 1))) == expected, boost::test_tools::per_element());
	BOOST_TEST(decoded(wav({ .bits = 16 }, samples_of({ 0x0000, 0x4000, 0xC000, 0x8000 }, 2))) == expected, boost::test_tools::per_element());
	BOOST_TEST(decoded(wav({ .bits = 24 }, samples_of({ 0x000000, 0x400000, 0xC00000, 0x800000 }, 3))) == expected, boost::test_tools::per_element());
	BOOST_TEST(decoded(wav({ .bits = 32 }, samples_of({ 0x00000000, 0x40000000, 0xC0000000, 0x80000000 }, 4))) == expected, boost::test_tools::per_element());
	const auto real = [](float value) { return std::bit_cast<std::uint32_t>(value); };
	BOOST_TEST(decoded(wav({ .encoding = 3, .bits = 32 }, samples_of({ real(0.f), real(0.5f), real(-0.5f), real(-1.f) }, 4))) == expected,
		boost::test_tools::per_element());
}

BOOST_AUTO_TEST_CASE(Wav_AFloatOutOfRange_IsClamped_AndANanIsSilence)
{
	const auto real = [](float value) { return std::bit_cast<std::uint32_t>(value); };
	const auto samples = samples_of({ real(4.f), real(-std::numeric_limits<float>::infinity()), real(std::numeric_limits<float>::quiet_NaN()) }, 4);
	const std::vector<std::int16_t> expected{ 32767, -32768, 0 };
	BOOST_TEST(decoded(wav({ .encoding = 3, .bits = 32 }, samples)) == expected, boost::test_tools::per_element());
}

BOOST_AUTO_TEST_CASE(Wav_ChunksItDoesNotKnow_AreSkipped_WithTheirPadding)
{
	const bytes plain = wav({ .channels = 2 }, samples_of({ 1, 2, 3, 4 }, 2));
	bytes file(plain.begin(), plain.begin() + 12);
	put(file, "LIST");
	put(file, 3, 4);
	put(file, "abc");
	file.push_back(std::byte{ 0 });
	file.insert(file.end(), plain.begin() + 12, plain.end());
	put(file, "cue ");
	put(file, 0xFFFFFFFF, 4);

	const auto result = aud::decode_sound(shared(file), k_plenty);
	BOOST_TEST_REQUIRE(result.pcm);
	BOOST_TEST(result.pcm->channels == 2u);
	BOOST_TEST(result.pcm->frames() == 2u);
	BOOST_TEST(!result.damaged);
}

BOOST_AUTO_TEST_CASE(Wav_TheExtensibleForm_IsReadByItsSubFormat)
{
	bytes file;
	put(file, "RIFF");
	put(file, 64, 4);
	put(file, "WAVEfmt ");
	put(file, 40, 4);
	put(file, 0xFFFE, 2);
	put(file, 1, 2);
	put(file, 48000, 4);
	put(file, 96000, 4);
	put(file, 2, 2);
	put(file, 16, 2);
	put(file, 22, 2);
	put(file, 16, 2);
	put(file, 4, 4);
	put(file, 1, 2);
	for (const std::uint32_t part : { 0x00000000u, 0xAA000010u, 0x719B3800u }) put(file, part, 4);
	put(file, 0, 2);
	put(file, "data");
	put(file, 4, 4);
	put(file, 7, 2);
	put(file, 8, 2);
	const std::vector<std::int16_t> expected{ 7, 8 };
	BOOST_TEST(decoded(file) == expected, boost::test_tools::per_element());
}

BOOST_AUTO_TEST_CASE(Wav_CutOff_PlaysWhatIsThere_AndSaysSo)
{
	bytes file = wav({}, samples_of({ 1, 2, 3, 4 }, 2));
	file.resize(file.size() - 3);
	const auto result = aud::decode_sound(shared(file), k_plenty);
	BOOST_TEST_REQUIRE(result.pcm);
	BOOST_TEST(result.pcm->frames() == 2u);
	BOOST_TEST(result.damaged);
}

BOOST_AUTO_TEST_CASE(Wav_WhatIsNotPlayed_IsRefusedWithTheReason)
{
	const bytes one = samples_of({ 1 }, 2);
	BOOST_TEST(mentions(refusal(wav({ .encoding = 2 }, one)), "encoding 2"));
	BOOST_TEST(mentions(refusal(wav({ .channels = 6 }, one)), "6 channels"));
	BOOST_TEST(mentions(refusal(wav({ .channels = 0 }, one)), "0 channels"));
	BOOST_TEST(mentions(refusal(wav({ .rate = 192000 }, one)), "192000 Hz"));
	BOOST_TEST(mentions(refusal(wav({ .rate = 0 }, one)), "0 Hz"));
	BOOST_TEST(mentions(refusal(wav({}, {})), "no sound"));

	aud::sound_limits limits;
	limits.max_seconds = 1;
	BOOST_TEST(mentions(refusal(wav({ .rate = 8000 }, bytes(16000)), limits), "longer than 1 s"));
	limits.max_file_bytes = 10;
	BOOST_TEST(mentions(refusal(wav({}, one), limits), "at most 10"));

	bytes no_data = wav({}, one);
	no_data.resize(36);
	BOOST_TEST(mentions(refusal(no_data), "no samples"));
	bytes contradiction = wav({}, one);
	contradiction[32] = std::byte{ 9 };
	BOOST_TEST(mentions(refusal(contradiction), "contradicts"));
}

BOOST_AUTO_TEST_CASE(AnotherKindOfFile_IsRefused)
{
	BOOST_TEST(!refusal({}).empty());
	BOOST_TEST(!aud::open_sound(nullptr).reader);
	bytes mp3;
	put(mp3, "ID3 not a sound we read");
	BOOST_TEST(mentions(refusal(mp3), "OGG"));
	bytes riff;
	put(riff, "RIFF    AVI ");
	BOOST_TEST(mentions(refusal(riff), "not a WAV"));
	bytes other = fixture("tone_mono.ogg");
	other[29] = std::byte{ 'x' };
	repair_checksums(other);
	BOOST_TEST(mentions(refusal(other), "not Vorbis"));
}

BOOST_AUTO_TEST_CASE(Vorbis_KeepsLengthRateAndLevel)
{
	const auto mono = aud::decode_sound(shared(fixture("tone_mono.ogg")), k_plenty);
	BOOST_REQUIRE_MESSAGE(mono.pcm, mono.error);
	BOOST_TEST(mono.pcm->channels == 1u);
	BOOST_TEST(mono.pcm->sample_rate == 48000u);
	BOOST_TEST(mono.pcm->frames() == 24000u);
	BOOST_TEST(!mono.damaged);
	BOOST_TEST(std::abs(level(*mono.pcm, 0) - 0.5) < 0.02);

	const auto stereo = aud::decode_sound(shared(fixture("tone_stereo.ogg")), k_plenty);
	BOOST_REQUIRE_MESSAGE(stereo.pcm, stereo.error);
	BOOST_TEST(stereo.pcm->channels == 2u);
	BOOST_TEST(stereo.pcm->sample_rate == 44100u);
	BOOST_TEST(stereo.pcm->frames() == 22050u);
	BOOST_TEST(std::abs(level(*stereo.pcm, 0) - 0.5) < 0.02);
	BOOST_TEST(std::abs(level(*stereo.pcm, 1) - 0.25) < 0.02);
}

BOOST_AUTO_TEST_CASE(ARewoundReader_GivesTheSameAgain_InAnyBlockSize)
{
	for (const auto& file : { fixture("tone_stereo.ogg"), wav({ .channels = 2 }, bytes(4000, std::byte{ 3 })) }) {
		const auto whole = decoded(file);
		const auto opened = aud::open_sound(shared(file));
		BOOST_TEST_REQUIRE(opened.reader);
		for (const std::size_t size : { 7u, 1024u }) {
			std::vector<std::int16_t> block(size);
			std::vector<std::int16_t> heard;
			while (const std::size_t frames = opened.reader->read(block)) {
				heard.insert(heard.end(), block.begin(), block.begin() + static_cast<std::ptrdiff_t>(frames * 2));
			}
			BOOST_TEST((heard == whole));
			opened.reader->rewind();
		}
		std::array<std::int16_t, 1> less_than_a_frame{};
		BOOST_TEST(opened.reader->read(less_than_a_frame) == 0u);
	}
}

BOOST_AUTO_TEST_CASE(ASoundOverTheMemoryLimit_IsNotDecoded)
{
	const auto result = aud::decode_sound(shared(fixture("tone_mono.ogg")), 24000);
	BOOST_TEST(!result.pcm);
	BOOST_TEST(mentions(result.error, "24000 bytes"));
}

// libvorbis 1.3.7 crashes on this file (tests/data/audio/README.md).
BOOST_AUTO_TEST_CASE(Vorbis_ACodebookOfMillions_IsRefusedBeforeTheDecoder_WhichWouldSurviveIt)
{
	const bytes file = fixture("huge_codebook.ogg");
	BOOST_TEST(mentions(refusal(file), "entries"));

	aud::sound_limits limits;
	limits.max_codebook_entries = std::numeric_limits<std::uint64_t>::max();
	const auto result = aud::decode_sound(shared(file), k_plenty, limits);
	BOOST_REQUIRE_MESSAGE(result.pcm, result.error);
	BOOST_TEST(result.pcm->frames() == 4800u);
}

BOOST_AUTO_TEST_CASE(AFileCutAnywhere_IsReadWithinItsBytes)
{
	for (const auto& file : { fixture("tone_mono.ogg"), fixture("tone_stereo.ogg"), wav({ .bits = 24 }, bytes(300, std::byte{ 5 })) }) {
		for (std::size_t size = 0; size < file.size(); size += 1 + file.size() / 200) {
			read_all(bytes(file.begin(), file.begin() + static_cast<std::ptrdiff_t>(size)));
		}
	}
}

BOOST_AUTO_TEST_CASE(AFileWithChangedBytes_IsReadWithinItsBytes)
{
	std::mt19937 random{ 1971 };
	for (const auto& file : { fixture("tone_mono.ogg"), fixture("tone_stereo.ogg"), wav({ .bits = 24 }, bytes(300, std::byte{ 5 })) }) {
		for (int round = 0; round < 400; ++round) {
			bytes changed = file;
			// Half of the rounds stay near the start, where the headers are.
			const std::size_t reach = round % 2 == 0 ? std::min<std::size_t>(changed.size(), 300) : changed.size();
			for (int change = 0; change <= round % 4; ++change) {
				changed[random() % reach] = static_cast<std::byte>(random() & 0xFFu);
			}
			repair_checksums(changed);
			read_all(changed);
		}
	}
}

BOOST_AUTO_TEST_SUITE_END()
