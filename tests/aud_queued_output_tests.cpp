#include <boost/test/unit_test.hpp>
#include <snk/audio/aud_queued_output.h>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

// The sound without threads (#2281) with a queue that is not there: the browser's own is checked by tools/web/check_sound.js.

namespace {

using aud::device_state;

constexpr std::uint32_t k_rate = 48000;
constexpr float k_frame = 0.02f;
constexpr std::uint64_t k_frame_samples = 960;
constexpr std::uint64_t k_ahead = 3840;
constexpr std::uint64_t k_lead = 480;
constexpr float k_level = 0.5f;

struct tape
{
	bool exists = true;
	bool plays = true;
	bool rests = false;
	std::uint32_t wakes = 0;
	std::uint64_t now = 0;
	int opened = 0;
	std::vector<std::uint64_t> starts;
	std::vector<std::uint64_t> ends;
	std::vector<float> last;
};

class tape_queue final : public aud::sound_queue
{
public:
	explicit tape_queue(std::shared_ptr<tape> to) : m_to(std::move(to)) {}
	bool open(std::uint32_t sample_rate) override
	{
		BOOST_TEST(sample_rate == k_rate);
		++m_to->opened;
		return m_to->exists;
	}
	state look() override { return { .plays = m_to->plays && !m_to->rests, .wakes = m_to->wakes, .now = m_to->now }; }
	void put(std::span<const float> block, std::uint64_t at) override
	{
		m_to->starts.push_back(at);
		m_to->ends.push_back(at + block.size() / aud::mixer::k_channels);
		m_to->last.assign(block.begin(), block.end());
	}
	void rest() override { m_to->rests = true; }
	void wake() override { m_to->rests = false; }

private:
	std::shared_ptr<tape> m_to;
};

struct page
{
	void frames(int count, float seconds = k_frame)
	{
		for (int i = 0; i < count; ++i) {
			output.advance(voices, seconds);
			voices.collect();
			if (to->plays && !to->rests) to->now += static_cast<std::uint64_t>(std::lround(seconds * static_cast<float>(k_rate)));
		}
	}

	aud::mixer_voice play(float seconds = 100.f)
	{
		auto pcm = std::make_shared<aud::pcm_buffer>();
		pcm->channels = 1;
		pcm->sample_rate = k_rate;
		pcm->samples.assign(static_cast<std::size_t>(seconds * static_cast<float>(k_rate)), static_cast<std::int16_t>(std::lround(k_level * 32768.f)));
		return voices.start(std::move(pcm));
	}

	std::shared_ptr<tape> to = std::make_shared<tape>();
	aud::mixer voices{ k_rate };
	aud::queued_output output{ std::make_unique<tape_queue>(to) };
};

} // namespace

BOOST_AUTO_TEST_SUITE(AudioQueuedOutput)

BOOST_AUTO_TEST_CASE(NothingIsOpenedUntilASoundIsWanted)
{
	page p;
	p.frames(5);
	BOOST_TEST(p.to->opened == 0);
	BOOST_TEST((p.output.status().state == device_state::resting));
	p.output.expect_sound(true);
	p.frames(5);
	BOOST_TEST(p.to->opened == 1);
	BOOST_TEST(p.to->starts.empty());
	BOOST_TEST((p.output.status().state == device_state::playing));
}

BOOST_AUTO_TEST_CASE(BlocksFollowEachOther)
{
	page p;
	p.to->now = 1000;
	p.play();
	p.frames(20);
	BOOST_REQUIRE(p.to->starts.size() == 20u);
	BOOST_TEST(p.to->starts.front() == 1000 + k_lead);
	BOOST_TEST(p.to->ends.front() == 1000 + k_ahead);
	for (std::size_t i = 1; i < p.to->starts.size(); ++i) BOOST_TEST(p.to->starts[i] == p.to->ends[i - 1]);
	BOOST_TEST(p.to->last.size() == k_frame_samples * aud::mixer::k_channels);
	BOOST_TEST(std::abs(p.to->last.back()) > 0.1f);
	BOOST_TEST(p.output.holes() == 0u);
}

BOOST_AUTO_TEST_CASE(AfterALongFrameTheSoundGoesOnFromNow)
{
	page p;
	p.play();
	p.frames(10);
	const std::uint64_t mixed = p.voices.frames_mixed();
	p.to->now = p.to->ends.back() + 5000;
	const std::uint64_t now = p.to->now;
	p.frames(1);
	BOOST_TEST(p.to->starts.back() == now + k_lead);
	BOOST_TEST(p.to->ends.back() == now + k_ahead);
	BOOST_TEST(p.voices.frames_mixed() - mixed == k_ahead - k_lead);
	// Up from silence, so that it does not click.
	BOOST_TEST(p.to->last.front() == 0.f);
	BOOST_TEST(std::abs(p.to->last.back()) > 0.1f);
	BOOST_TEST(p.output.holes() == 1u);
}

BOOST_AUTO_TEST_CASE(APageThatWasHiddenMadeNoHole)
{
	page p;
	p.play();
	p.frames(10);
	p.to->now += 60 * k_rate;
	const std::uint64_t now = p.to->now;
	p.frames(1, 60.f);
	BOOST_TEST(p.to->starts.back() == now + k_lead);
	BOOST_TEST(p.output.holes() == 0u);
}

BOOST_AUTO_TEST_CASE(ASoundAfterSilenceStartsAtOnceAndWhole)
{
	page p;
	p.output.expect_sound(true);
	p.play(0.05f);
	p.frames(20);
	BOOST_REQUIRE(p.voices.voice_count() == 0u);
	const std::uint64_t now = p.to->now;
	p.play();
	p.frames(1);
	BOOST_TEST(p.to->starts.back() == now + k_lead);
	// Not ramped up: the first samples of a resampler are its own.
	BOOST_TEST(std::abs(p.to->last[20]) > k_level / 2.f);
	BOOST_TEST(p.output.holes() == 0u);
}

BOOST_AUTO_TEST_CASE(UntilThePlayerClicksTheSoundsGoOnUnheard)
{
	page p;
	p.to->plays = false;
	p.play(0.5f);
	p.frames(5);
	// It may play in a moment: the start of the sound waits.
	BOOST_TEST(p.voices.frames_mixed() == 0u);
	BOOST_TEST((p.output.status().state == device_state::opening));
	p.frames(60);
	BOOST_TEST(p.voices.voice_count() == 0u);
	BOOST_TEST(p.to->starts.empty());
}

BOOST_AUTO_TEST_CASE(TheSoundOfTheClickThatWakesItIsHeardWhole)
{
	page p;
	p.to->plays = false;
	p.output.expect_sound(true);
	const aud::mixer_voice before = p.play();
	p.frames(50);
	p.voices.stop(before);
	p.frames(1);
	const std::uint64_t mixed = p.voices.frames_mixed();
	++p.to->wakes;
	p.play();
	p.frames(3);
	BOOST_TEST(p.voices.frames_mixed() == mixed);
	p.to->plays = true;
	p.frames(1);
	BOOST_TEST(p.to->starts.size() == 1u);
	BOOST_TEST(p.voices.frames_mixed() == mixed + k_ahead - k_lead);
}

BOOST_AUTO_TEST_CASE(ItRestsAfterSilenceAndWakesForASound)
{
	page p;
	p.output.expect_sound(true);
	p.frames(1);
	p.output.expect_sound(false);
	p.frames(299, 0.1f);
	BOOST_TEST(!p.to->rests);
	p.frames(3, 0.1f);
	BOOST_TEST(p.to->rests);
	BOOST_TEST((p.output.status().state == device_state::resting));
	p.play();
	p.frames(1);
	BOOST_TEST(!p.to->rests);
	BOOST_TEST(p.to->opened == 1);
	BOOST_TEST(p.to->starts.size() == 1u);
}

BOOST_AUTO_TEST_CASE(WithoutAQueueTheSoundsEndInTime)
{
	page p;
	p.to->exists = false;
	p.play(0.5f);
	p.frames(30);
	BOOST_TEST(p.voices.voice_count() == 0u);
	BOOST_TEST(p.to->opened == 1);
	BOOST_TEST((p.output.status().state == device_state::missing));
}

BOOST_AUTO_TEST_SUITE_END()
