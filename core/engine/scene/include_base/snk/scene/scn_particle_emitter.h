#pragma once
#include <snk/common/snk_api.h>

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// The simulation of one particle emitter (#2040), without a component or a renderer. Base only.
namespace scn::particles
{
	inline constexpr std::uint32_t k_max_per_emitter = 10000;
	inline constexpr std::uint32_t k_default_max_alive = 20000;
	// A longer frame is simulated in several steps, so a stall does not change where the particles fly.
	inline constexpr float k_longest_step = 1.0f / 30.0f;
	inline constexpr float k_longest_prewarm = 30.0f;
	// The most particle steps a prewarm may take: a heavy emitter is prewarmed less rather than stalls its first frame.
	inline constexpr std::size_t k_prewarm_work = 2'000'000;

	// PCG32 (pcg-random.org): the same numbers on every compiler, which the distributions of <random> do not give.
	class pcg32
	{
	public:
		pcg32(std::uint64_t seed, std::uint64_t sequence) noexcept : m_increment((sequence << 1u) | 1u)
		{
			next();
			m_state += seed;
			next();
		}

		std::uint32_t next() noexcept
		{
			const std::uint64_t old = m_state;
			m_state = old * 6364136223846793005ull + m_increment;
			const auto shifted = static_cast<std::uint32_t>(((old >> 18u) ^ old) >> 27u);
			const auto rotation = static_cast<std::uint32_t>(old >> 59u);
			return (shifted >> rotation) | (shifted << ((32u - rotation) & 31u));
		}

		// In [0, 1).
		float unit() noexcept { return static_cast<float>(next() >> 8u) * 0x1p-24f; }

	private:
		std::uint64_t m_state = 0;
		std::uint64_t m_increment = 1;
	};

	struct value_range
	{
		float from = 0.f;
		float to = 0.f;
	};

	struct look
	{
		float size_start = 0.1f;
		float size_end = 0.1f;
		glm::vec4 color_start{ 1.f };
		glm::vec4 color_end{ 1.f, 1.f, 1.f, 0.f };
	};

	// What a particle leaves where it dies: a rocket's burst. Its particles leave nothing.
	struct burst_on_death
	{
		std::uint32_t count = 0;
		value_range speed{ 1.f, 1.f };
		value_range lifetime{ 1.f, 1.f };
		look appearance;
	};

	enum class emitter_shape : std::uint8_t { point, sphere, cone, box };
	// Laid over what is behind, or added to it (sparks).
	enum class blend_mode : std::uint8_t { alpha, additive };

	struct emitter_params
	{
		float rate = 10.f;
		// Born at once at the start of every run of `duration`.
		std::uint32_t burst = 0;
		float duration = 1.f;
		bool loop = true;
		std::uint32_t max_particles = 500;
		emitter_shape shape = emitter_shape::point;
		// The radius of a sphere in x, the half sizes of a box.
		glm::vec3 extent{ 0.5f };
		// Degrees from +y, up to 89.
		float cone_angle = 25.f;
		value_range speed{ 1.f, 1.f };
		value_range lifetime{ 1.f, 1.f };
		glm::vec3 gravity{ 0.f };
		float drag = 0.f;
		look appearance;
		burst_on_death on_death;
		std::uint64_t seed = 0;
		// Seconds simulated before the first frame, so smoke does not start from an empty pipe.
		float prewarm = 0.f;
	};

	struct particle
	{
		glm::vec3 position{ 0.f };
		float age = 0.f;
		glm::vec3 velocity{ 0.f };
		float lifetime = 0.f;
		std::uint32_t serial = 0;
		// Born of another particle's death: looks as on_death says and leaves nothing.
		std::uint32_t child = 0;
	};

	// The rotation of `place` without its scale.
	SNK_API glm::mat3 turn_of(const glm::mat4& place);
	// `place` without its scale: where the particles that follow a node live.
	SNK_API glm::mat4 unscaled(const glm::mat4& place);
	SNK_API float size_of(const emitter_params& params, const particle& each);
	SNK_API glm::vec4 color_of(const emitter_params& params, const particle& each);

	class SNK_API emitter
	{
	public:
		// Back to the start, with nothing alive.
		void restart();
		// Frees the living ones; the emission goes on from where it was.
		void drop_living() noexcept { m_particles.clear(); }
		// Takes up an emission where another emitter left it: a world restored from a snapshot does not replay it.
		void resume(float time, bool burst_fired) noexcept;
		bool started() const noexcept { return m_prewarmed; }
		float time() const noexcept { return m_time; }
		bool burst_fired() const noexcept { return !m_burst_due; }

		// Deaths give their place back to `budget`, births take from it: how many more may be born among all emitters.
		// `place` takes the emitter's space to the one the particles live in: the node's world matrix for particles of the
		// world, identity for those that follow the node. Without `emitting` only the living go on: a node that is gone.
		void advance(const emitter_params& params, float seconds, const glm::mat4& place, std::size_t& budget, bool emitting = true);

		std::span<const particle> living() const noexcept { return m_particles; }
		// Nothing alive and nothing more to come.
		bool finished(const emitter_params& params) const noexcept;
		// Births refused by a limit since restart().
		std::size_t refused() const noexcept { return m_refused; }
		// Times a birth was tried since restart(): what the limits keep small.
		std::size_t tries() const noexcept { return m_tries; }

	private:
		void step(const emitter_params& params, float seconds, const glm::mat4& place, std::size_t& budget, bool emitting);
		bool spawn(const emitter_params& params, const glm::mat4& place, std::size_t& budget);
		// Births that a limit is known to refuse, counted without being tried.
		void skip(std::uint32_t births) noexcept;
		void spawn_children(const emitter_params& params, const glm::vec3& where, std::size_t& budget);
		bool take(std::size_t& budget);

		std::vector<particle> m_particles;
		std::vector<glm::vec3> m_deaths;
		float m_time = 0.f;
		float m_owed = 0.f;
		std::uint32_t m_serial = 0;
		std::uint32_t m_limit = 0;
		std::size_t m_refused = 0;
		std::size_t m_tries = 0;
		// The tan of the cone, taken once per angle.
		float m_cone_angle = 0.f;
		float m_cone_spread = 0.f;
		bool m_burst_due = true;
		bool m_prewarmed = false;
	};
}
