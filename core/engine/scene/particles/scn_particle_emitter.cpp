#include <snk/scene/scn_particle_emitter.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace
{
	using namespace scn::particles;

	float between(pcg32& random, const value_range& range)
	{
		return range.from + (range.to - range.from) * random.unit();
	}

	float signed_unit(pcg32& random) { return random.unit() * 2.f - 1.f; }

	// By rejection rather than by angles. A replay needs the same bits from one build, which it gets; the tan of a cone
	// and the normalizing are the library's own, so another compiler may differ in the last bit.
	glm::vec3 in_ball(pcg32& random)
	{
		for (;;) {
			const glm::vec3 at{ signed_unit(random), signed_unit(random), signed_unit(random) };
			if (glm::dot(at, at) <= 1.f) return at;
		}
	}

	glm::vec3 direction(pcg32& random)
	{
		for (;;) {
			const glm::vec3 at = in_ball(random);
			const float length = glm::length(at);
			if (length > 1.0e-3f) return at / length;
		}
	}

	// Not std::tan, whose last bit differs between libraries: a seed gives the same particles on every platform. By the
	// series of sine and cosine, for angles under a quarter turn.
	float tangent(float radians)
	{
		const double x = radians;
		double sine = x, cosine = 1.0, sine_term = x, cosine_term = 1.0;
		for (int k = 1; k <= 10; ++k) {
			cosine_term *= -x * x / ((2 * k - 1) * (2 * k));
			sine_term *= -x * x / ((2 * k) * (2 * k + 1));
			cosine += cosine_term;
			sine += sine_term;
		}
		return static_cast<float>(sine / cosine);
	}

	const look& look_of(const emitter_params& params, const particle& each)
	{
		return each.child != 0 ? params.on_death.appearance : params.appearance;
	}

	float life_of(const particle& each)
	{
		return each.lifetime > 0.f ? std::clamp(each.age / each.lifetime, 0.f, 1.f) : 1.f;
	}

	// The serials of children go on from the parents', so every particle has numbers of its own.
	pcg32 random_of(const emitter_params& params, std::uint32_t serial) { return pcg32{ params.seed, serial }; }
}

glm::mat3 scn::particles::turn_of(const glm::mat4& place)
{
	glm::mat3 turn{ place };
	for (int axis = 0; axis < 3; ++axis) {
		const float length = glm::length(turn[axis]);
		turn[axis] = length > 0.f ? turn[axis] / length : glm::mat3{ 1.f }[axis];
	}
	return turn;
}

glm::mat4 scn::particles::unscaled(const glm::mat4& place)
{
	glm::mat4 out{ turn_of(place) };
	out[3] = place[3];
	return out;
}

float scn::particles::size_of(const emitter_params& params, const particle& each)
{
	const look& of = look_of(params, each);
	return glm::mix(of.size_start, of.size_end, life_of(each));
}

glm::vec4 scn::particles::color_of(const emitter_params& params, const particle& each)
{
	const look& of = look_of(params, each);
	return glm::mix(of.color_start, of.color_end, life_of(each));
}

void scn::particles::emitter::restart()
{
	m_particles.clear();
	m_deaths.clear();
	m_time = 0.f;
	m_owed = 0.f;
	m_serial = 0;
	m_refused = 0;
	m_tries = 0;
	m_burst_due = true;
	m_prewarmed = false;
}

bool scn::particles::emitter::finished(const emitter_params& params) const noexcept
{
	return m_particles.empty() && !params.loop && m_time >= params.duration && !(m_burst_due && params.burst > 0);
}

void scn::particles::emitter::resume(float time, bool burst_fired) noexcept
{
	m_time = time;
	m_burst_due = !burst_fired;
	m_prewarmed = true;
}

void scn::particles::emitter::advance(const emitter_params& params, float seconds, const glm::mat4& place, std::size_t& budget,
	bool emitting)
{
	m_limit = (std::min)(params.max_particles, k_max_per_emitter);
	if (emitting && !std::exchange(m_prewarmed, true)) {
		std::size_t work = 0;
		for (float left = std::clamp(params.prewarm, 0.f, k_longest_prewarm); left > 0.f && work < k_prewarm_work;
			left -= k_longest_step) {
			step(params, (std::min)(left, k_longest_step), place, budget, true);
			work += m_particles.size() + 1;
		}
	}
	if (!(seconds > 0.f) || !std::isfinite(seconds)) return;
	const int steps = static_cast<int>(std::ceil((std::min)(seconds, 1.f) / k_longest_step));
	for (int i = 0; i < steps; ++i) {
		step(params, (std::min)(seconds, 1.f) / static_cast<float>(steps), place, budget, emitting);
	}
}

void scn::particles::emitter::step(const emitter_params& params, float seconds, const glm::mat4& place, std::size_t& budget,
	bool emitting)
{
	m_deaths.clear();
	for (std::size_t i = 0; i < m_particles.size();) {
		particle& each = m_particles[i];
		each.age += seconds;
		// Not "age >= lifetime": a lifetime that is no number would then never end.
		if (!(each.age < each.lifetime)) {
			++budget;
			if (each.child == 0 && params.on_death.count > 0) m_deaths.push_back(each.position);
			each = m_particles.back();
			m_particles.pop_back();
			continue;
		}
		each.velocity = (each.velocity + params.gravity * seconds) / (1.f + (std::max)(0.f, params.drag) * seconds);
		each.position += each.velocity * seconds;
		++i;
	}
	for (const glm::vec3& where : m_deaths) spawn_children(params, where, budget);

	if (!emitting) return;
	// One run of no length still has its burst.
	const bool over = !params.loop && m_time >= params.duration;
	if (over && !m_burst_due) return;
	if (std::exchange(m_burst_due, false)) {
		const std::uint32_t burst = (std::min)(params.burst, k_max_per_emitter);
		for (std::uint32_t i = 0; i < burst; ++i) {
			if (!spawn(params, place, budget)) {
				skip(burst - i - 1);
				break;
			}
		}
	}
	if (over) return;
	m_owed += (std::max)(0.f, params.rate) * seconds;
	// A rate far past the limit is not counted birth by birth.
	m_owed = (std::min)(m_owed, static_cast<float>(k_max_per_emitter));
	for (; m_owed >= 1.f; m_owed -= 1.f) {
		if (!spawn(params, place, budget)) {
			const auto rest = static_cast<std::uint32_t>(m_owed) - 1;
			skip(rest);
			m_owed -= static_cast<float>(rest + 1);
			break;
		}
	}
	m_time += seconds;
	if (params.loop && params.duration > 0.f && m_time >= params.duration) {
		m_time = std::fmod(m_time, params.duration);
		m_burst_due = true;
	}
}

void scn::particles::emitter::skip(std::uint32_t births) noexcept
{
	m_serial += births;
	m_refused += births;
}

bool scn::particles::emitter::take(std::size_t& budget)
{
	++m_tries;
	if (budget == 0 || m_particles.size() >= m_limit) {
		++m_refused;
		return false;
	}
	--budget;
	return true;
}

bool scn::particles::emitter::spawn(const emitter_params& params, const glm::mat4& place, std::size_t& budget)
{
	const std::uint32_t serial = m_serial++;
	if (!take(budget)) return false;
	pcg32 random = random_of(params, serial);

	glm::vec3 from{ 0.f };
	glm::vec3 along{ 0.f, 1.f, 0.f };
	switch (params.shape) {
	case emitter_shape::point:
		along = direction(random);
		break;
	case emitter_shape::sphere: {
		const glm::vec3 at = in_ball(random);
		from = at * params.extent.x;
		along = glm::length(at) > 1.0e-3f ? glm::normalize(at) : along;
		break;
	}
	case emitter_shape::cone: {
		glm::vec2 disk{ 2.f };
		while (glm::dot(disk, disk) > 1.f) disk = { signed_unit(random), signed_unit(random) };
		if (params.cone_angle != m_cone_angle) {
			m_cone_angle = params.cone_angle;
			m_cone_spread = tangent(glm::radians(std::clamp(params.cone_angle, 0.f, 89.f)));
		}
		along = glm::normalize(glm::vec3{ disk.x * m_cone_spread, 1.f, disk.y * m_cone_spread });
		break;
	}
	case emitter_shape::box:
		from = glm::vec3{ signed_unit(random), signed_unit(random), signed_unit(random) } * params.extent;
		break;
	}

	particle born;
	born.position = glm::vec3{ place * glm::vec4{ from, 1.f } };
	born.velocity = turn_of(place) * along * between(random, params.speed);
	born.lifetime = between(random, params.lifetime);
	born.serial = serial;
	m_particles.push_back(born);
	return true;
}

void scn::particles::emitter::spawn_children(const emitter_params& params, const glm::vec3& where, std::size_t& budget)
{
	const std::uint32_t count = (std::min)(params.on_death.count, k_max_per_emitter);
	for (std::uint32_t i = 0; i < count; ++i) {
		const std::uint32_t serial = m_serial++;
		if (!take(budget)) {
			skip(count - i - 1);
			return;
		}
		pcg32 random = random_of(params, serial);
		particle born;
		born.position = where;
		// Two statements: the order the operands of one are computed in is the compiler's, and each takes random numbers.
		const glm::vec3 along = direction(random);
		born.velocity = along * between(random, params.on_death.speed);
		born.lifetime = between(random, params.on_death.lifetime);
		born.serial = serial;
		born.child = 1;
		m_particles.push_back(born);
	}
}
