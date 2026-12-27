#include <boost/test/unit_test.hpp>
#include <snk/scene/scn_particle_emitter.h>

#include <glm/gtc/matrix_transform.hpp>

#include <cstring>
#include <limits>

namespace
{
	using namespace scn::particles;

	const glm::mat4 k_here{ 1.f };

	void run(emitter& of, const emitter_params& params, int frames, float seconds, std::size_t budget = 100000, bool emitting = true)
	{
		for (int i = 0; i < frames; ++i) of.advance(params, seconds, k_here, budget, emitting);
	}

	emitter_params fountain()
	{
		emitter_params params;
		params.rate = 100.f;
		params.shape = emitter_shape::cone;
		params.speed = { 1.f, 3.f };
		params.lifetime = { 0.5f, 2.f };
		params.gravity = { 0.f, -9.8f, 0.f };
		params.seed = 7;
		return params;
	}

	bool same(const emitter& a, const emitter& b)
	{
		return a.living().size() == b.living().size()
			&& std::memcmp(a.living().data(), b.living().data(), a.living().size_bytes()) == 0;
	}
}

BOOST_AUTO_TEST_SUITE(ScnParticleEmitter)

// The reference output of pcg32 for seed 42, sequence 54.
BOOST_AUTO_TEST_CASE(Pcg32_GivesTheNumbersOfItsReference)
{
	pcg32 random{ 42u, 54u };
	for (const std::uint32_t expected : { 0xa15c02b7u, 0x7b47f409u, 0xba1d3330u, 0x83d2f293u, 0xbfa4784bu, 0xcbed606eu }) {
		BOOST_TEST(random.next() == expected);
	}
}

BOOST_AUTO_TEST_CASE(TheSameFrames_GiveTheSameParticlesBitForBit)
{
	const emitter_params params = fountain();
	emitter a, b;
	run(a, params, 90, 1.f / 60.f);
	run(b, params, 90, 1.f / 60.f);
	BOOST_TEST(!a.living().empty());
	BOOST_TEST(same(a, b));
	a.restart();
	BOOST_TEST(a.living().empty());
	run(a, params, 90, 1.f / 60.f);
	BOOST_TEST(same(a, b));
}

BOOST_AUTO_TEST_CASE(ALongFrame_IsSimulatedInShortSteps)
{
	const emitter_params params = fountain();
	emitter whole, parts;
	std::size_t budget = 1000;
	whole.advance(params, 0.125f, k_here, budget);
	run(parts, params, 4, 0.125f / 4.f);
	BOOST_TEST(same(whole, parts));
}

BOOST_AUTO_TEST_CASE(TheLimitsOfTheEmitterAndOfAllEmitters_Hold)
{
	emitter_params params = fountain();
	params.rate = 1.0e9f;
	params.lifetime = { 100.f, 100.f };
	params.max_particles = 50;
	emitter limited;
	run(limited, params, 5, 0.1f);
	BOOST_TEST(limited.living().size() == 50u);
	BOOST_TEST(limited.refused() > 0u);

	params.max_particles = 1000000;
	emitter shared;
	std::size_t budget = 30;
	shared.advance(params, 0.1f, k_here, budget);
	BOOST_TEST(shared.living().size() == 30u);
	BOOST_TEST(budget == 0u);

	emitter most;
	run(most, params, 3, 1.f);
	BOOST_TEST(most.living().size() == k_max_per_emitter);
}

BOOST_AUTO_TEST_CASE(ADeathGivesItsPlaceBack_AlsoWithinPrewarmAndOneLongFrame)
{
	emitter_params params = fountain();
	params.lifetime = { 2.f, 2.f };
	params.prewarm = 20.f;
	emitter warm;
	std::size_t budget = 1000;
	warm.advance(params, 1.f, k_here, budget);
	BOOST_TEST(warm.living().size() > 190u);
	BOOST_TEST(warm.refused() == 0u);
	BOOST_TEST(budget == 1000u - warm.living().size());
}

BOOST_AUTO_TEST_CASE(ALifetimeThatIsNoNumber_EndsAtTheNextStep)
{
	emitter_params params = fountain();
	params.rate = 0.f;
	params.burst = 20;
	params.lifetime = { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::quiet_NaN() };
	emitter of;
	run(of, params, 2, 1.f / 60.f);
	BOOST_TEST(of.living().empty());
}

BOOST_AUTO_TEST_CASE(AnEmitterThatDoesNotLoop_Finishes_AndOneThatIsNotEmitting_LetsItsParticlesLiveOut)
{
	emitter_params params = fountain();
	params.loop = false;
	params.rate = 0.f;
	params.burst = 10;
	params.duration = 0.2f;
	params.lifetime = { 1.f, 1.f };
	emitter once;
	run(once, params, 1, 0.1f);
	BOOST_TEST(once.living().size() == 10u);
	BOOST_TEST(!once.finished(params));
	run(once, params, 11, 0.1f);
	BOOST_TEST(once.finished(params));

	emitter_params smoke = fountain();
	smoke.lifetime = { 1.f, 1.f };
	emitter gone;
	run(gone, smoke, 30, 1.f / 60.f);
	const std::size_t alive = gone.living().size();
	run(gone, smoke, 6, 1.f / 60.f, 100000, false);
	BOOST_TEST(gone.living().size() == alive);
	run(gone, smoke, 60, 1.f / 60.f, 100000, false);
	BOOST_TEST(gone.living().empty());
}

BOOST_AUTO_TEST_CASE(ARocket_BurstsWhereItDies_Once)
{
	emitter_params rocket;
	rocket.rate = 0.f;
	rocket.burst = 1;
	rocket.loop = false;
	rocket.shape = emitter_shape::cone;
	rocket.cone_angle = 0.f;
	rocket.speed = { 5.f, 5.f };
	rocket.lifetime = { 1.f, 1.f };
	rocket.on_death.count = 40;
	rocket.on_death.lifetime = { 0.5f, 0.5f };
	emitter of;
	run(of, rocket, 33, 1.f / 30.f);
	BOOST_REQUIRE(of.living().size() == 40u);
	for (const particle& spark : of.living()) {
		BOOST_TEST(spark.child == 1u);
		BOOST_CHECK_CLOSE(spark.position.y, 5.f, 10.f);
	}
	run(of, rocket, 30, 1.f / 30.f);
	BOOST_TEST(of.living().empty());
}

BOOST_AUTO_TEST_CASE(Prewarm_FillsTheFirstFrame)
{
	emitter_params params = fountain();
	params.lifetime = { 5.f, 5.f };
	params.prewarm = 2.f;
	emitter warm;
	std::size_t budget = 100000;
	warm.advance(params, 0.f, k_here, budget);
	BOOST_TEST(warm.living().size() >= 195u);
}

BOOST_AUTO_TEST_CASE(TheNodeMovesAndTurnsWhatIsBorn_ItsScaleDoesNotChangeTheSpeed)
{
	emitter_params params = fountain();
	params.shape = emitter_shape::cone;
	params.cone_angle = 0.f;
	params.speed = { 2.f, 2.f };
	params.gravity = glm::vec3{ 0.f };
	const glm::mat4 place = glm::translate(glm::mat4{ 1.f }, glm::vec3{ 3.f, 0.f, 0.f })
		* glm::rotate(glm::mat4{ 1.f }, glm::radians(-90.f), glm::vec3{ 0.f, 0.f, 1.f }) * glm::scale(glm::mat4{ 1.f }, glm::vec3{ 7.f });
	emitter of;
	std::size_t budget = 100;
	of.advance(params, 1.f / 30.f, place, budget);
	BOOST_REQUIRE(!of.living().empty());
	const particle& first = of.living().front();
	BOOST_CHECK_CLOSE(first.position.x, 3.f, 1.f);
	BOOST_CHECK_CLOSE(first.velocity.x, 2.f, 0.1f);
}

BOOST_AUTO_TEST_CASE(SizeAndColour_GoFromTheStartToTheEndOfALife)
{
	emitter_params params;
	params.appearance = { 1.f, 3.f, glm::vec4{ 1.f }, glm::vec4{ 0.f } };
	particle each;
	each.lifetime = 2.f;
	each.age = 1.f;
	BOOST_TEST(size_of(params, each) == 2.f);
	BOOST_TEST(color_of(params, each).a == 0.5f);
}

// Numbers worked out apart from the code (pcg32, a direction by rejection, then a speed), so a compiler that takes them in
// another order fails here: two runs of one binary would not.
BOOST_AUTO_TEST_CASE(ABurstOnDeath_FliesAsItsSeedSays)
{
	emitter_params params;
	params.rate = 0.f;
	params.burst = 1;
	params.loop = false;
	params.lifetime = { 0.02f, 0.02f };
	params.on_death.count = 2;
	params.on_death.speed = { 1.f, 3.f };
	params.seed = 7;
	emitter rocket;

	run(rocket, params, 2, 0.03f);

	BOOST_REQUIRE_EQUAL(rocket.living().size(), 2u);
	const glm::vec3 first{ 0.108934f, -2.935489f, -0.308901f };
	const glm::vec3 second{ 0.585079f, -1.976457f, 0.641303f };
	BOOST_TEST(glm::length(rocket.living()[0].velocity - first) < 1.0e-5f);
	BOOST_TEST(glm::length(rocket.living()[1].velocity - second) < 1.0e-5f);
}

BOOST_AUTO_TEST_CASE(PastALimit_BirthsAreCounted_NotTriedOneByOne)
{
	emitter_params params;
	params.rate = 1.0e6f;
	params.burst = 10000;
	params.max_particles = 100;
	params.lifetime = { 0.1f, 0.1f };
	params.on_death.count = 10000;
	params.on_death.lifetime = { 0.1f, 0.1f };
	params.prewarm = 30.f;
	emitter heavy;

	run(heavy, params, 60, 1.f / 60.f);

	// Each step tries what fits and one more for the burst, the rate and each death.
	BOOST_TEST(heavy.tries() < 1000u * (100u + 100u + 2u));
	BOOST_TEST(heavy.refused() > heavy.tries());
}

BOOST_AUTO_TEST_CASE(ARunOfNoLength_StillHasItsBurst)
{
	emitter_params params;
	params.rate = 0.f;
	params.burst = 4;
	params.duration = 0.f;
	params.loop = false;
	emitter once;

	run(once, params, 1, 0.01f);

	BOOST_TEST(once.living().size() == 4u);
}

BOOST_AUTO_TEST_CASE(APrewarm_WaitsForTheEmitterToEmit)
{
	emitter_params params = fountain();
	params.prewarm = 1.f;
	emitter off;
	run(off, params, 3, 0.01f, 100000, false);

	run(off, params, 1, 0.01f);

	BOOST_TEST(off.living().size() > 20u);
}

BOOST_AUTO_TEST_SUITE_END()
