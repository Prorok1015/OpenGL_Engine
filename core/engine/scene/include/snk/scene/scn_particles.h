#pragma once
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/common/snk_api.h>
#include <snk/model_codec/res_tag.h>
#include <snk/scene/scn_particle_emitter.h>
#include <boost/describe.hpp>
#include <entt/fwd.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <string_view>
#include <vector>

// A particle emitter on a node (#2040). Its particles are simulated by the engine for every world, without a system in the
// world's list; what is alive is not saved.

namespace scn
{
	class particle_emitter_desc;
}

namespace scn::particles
{
	BOOST_DESCRIBE_ENUM(emitter_shape, point, sphere, cone, box)
	BOOST_DESCRIBE_ENUM(blend_mode, alpha, additive)
}

namespace desc
{
	template<>
	struct enum_names<scn::particles::emitter_shape>
	{
		static constexpr std::string_view name = "particle_emitter_shape";
	};

	template<>
	struct enum_names<scn::particles::blend_mode>
	{
		static constexpr std::string_view name = "particle_blend_mode";
	};

	template<>
	inline constexpr auto field_attrs<scn::particle_emitter_desc> = attrs(
		f("playing").tooltip("Off: no new particles, the living ones fly on"),
		f("rate").range(0, 10000, 1).tooltip("Particles born per second"),
		f("burst").tooltip("Born at once at the start of every run of duration"),
		f("duration").range(0, 600, 0.1).tooltip("Seconds of one run"),
		f("loop").tooltip("Off: one run"),
		f("max_particles").tooltip("Alive at once, at most 10000; a world holds 20000 in all"),
		f("shape").tooltip("Where particles are born and where they fly"),
		f("extent").tooltip("The radius of a sphere in x, the half sizes of a box"),
		f("cone_angle").range(0, 89, 1).tooltip("Degrees from the node's up"),
		f("speed").tooltip("From, to: each particle takes its own"),
		f("lifetime").tooltip("Seconds, from and to"),
		f("gravity").tooltip("An acceleration in the world"),
		f("drag").range(0, 100, 0.1).tooltip("How fast particles slow down"),
		f("size").tooltip("At birth and at death"),
		f("color_start").color(),
		f("color_end").color(),
		f("texture").filter("txm.desc").write_if_valid().tooltip("Tinted by the colour; empty: a round dot with a soft edge"),
		f("blend").tooltip("additive: adds its light to what is behind, for sparks and fire"),
		f("glow").range(1, 20, 0.1).write_if_not_default().tooltip("Brighter than white in Linear light; no effect in As before"),
		f("death_burst").tooltip("Particles born where one dies, a firework's burst; theirs leave nothing"),
		f("death_speed").tooltip("From, to"),
		f("death_lifetime").tooltip("Seconds, from and to"),
		f("death_size").tooltip("At birth and at death"),
		f("death_color_start").color(),
		f("death_color_end").color(),
		f("seed").tooltip("Emitters with the same numbers and the same seed look the same"),
		f("prewarm").range(0, 30, 0.5).tooltip("Seconds simulated before the first frame"),
		f("follow_node").tooltip("The particles move with the node; off: they stay where they flew"));
}

namespace scn
{
	struct particle_emitter
	{
		bool playing = true;
		float rate = 10.f;
		std::uint32_t burst = 0;
		float duration = 1.f;
		bool loop = true;
		std::uint32_t max_particles = 500;
		particles::emitter_shape shape = particles::emitter_shape::point;
		glm::vec3 extent{ 0.5f };
		float cone_angle = 25.f;
		glm::vec2 speed{ 1.f };
		glm::vec2 lifetime{ 1.f };
		glm::vec3 gravity{ 0.f };
		float drag = 0.f;
		glm::vec2 size{ 0.1f };
		glm::vec4 color_start{ 1.f };
		glm::vec4 color_end{ 1.f, 1.f, 1.f, 0.f };
		std::uint32_t death_burst = 0;
		glm::vec2 death_speed{ 1.f };
		glm::vec2 death_lifetime{ 1.f };
		glm::vec2 death_size{ 0.1f };
		glm::vec4 death_color_start{ 1.f };
		glm::vec4 death_color_end{ 1.f, 1.f, 1.f, 0.f };
		std::uint32_t seed = 0;
		float prewarm = 0.f;
		bool follow_node = false;
		res::tag texture;
		particles::blend_mode blend = particles::blend_mode::alpha;
		float glow = 1.f;
		// Where the emission is, kept by the engine while the world plays: a world restored from a snapshot goes on from
		// here. Not in the desc.
		float elapsed = 0.f;
		bool burst_fired = false;

		bool operator==(const particle_emitter&) const = default;
	};

	// What is alive of an emitter, made by the engine.
	struct particle_runtime
	{
		particles::emitter emitter;
		// Plays in a world in Edit too. The editor's switch: not saved.
		bool preview = false;
		// The first frame was passed over for a node whose transform was not computed yet.
		bool waited = false;
		// Stands still in a world in Edit. The editor's switch, as preview.
		bool paused = false;
		// The component as the emission started and as of the last frame, and where the node was then.
		particle_emitter started_with;
		particle_emitter last;
		glm::mat4 node{ 1.f };
		std::uint32_t layers = ~std::uint32_t{ 0 };
	};

	// The particles of an emitter whose node is gone, living out in the world's space. In the world's ctx, never saved.
	struct particle_orphan
	{
		particles::emitter emitter;
		particle_emitter look;
		glm::mat4 node{ 1.f };
		std::uint32_t layers = ~std::uint32_t{ 0 };
	};
	struct particle_orphans
	{
		std::vector<particle_orphan> list;
	};

	// Whether `b` starts an emission as `a` does: what differs else shows on the living particles at once.
	SNK_API bool same_start(const particle_emitter& a, const particle_emitter& b);
	// From the beginning, with nothing alive.
	SNK_API void restart_particles(entt::registry& world, entt::entity node);

	class SNK_API particle_emitter_desc : public desc::schema_desc<particle_emitter_desc, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "particle_emitter_desc";
		using base_type = desc::desc_base;
		particle_emitter_desc() = default;
		~particle_emitter_desc() = default;
		particle_emitter_desc(const particle_emitter_desc&) = default;
		particle_emitter_desc(particle_emitter_desc&&) = default;
		particle_emitter_desc& operator=(const particle_emitter_desc&) = default;
		particle_emitter_desc& operator=(particle_emitter_desc&&) = default;

		bool playing = true;
		float rate = 10.f;
		std::uint32_t burst = 0;
		float duration = 1.f;
		bool loop = true;
		std::uint32_t max_particles = 500;
		particles::emitter_shape shape = particles::emitter_shape::point;
		glm::vec3 extent{ 0.5f };
		float cone_angle = 25.f;
		glm::vec2 speed{ 1.f };
		glm::vec2 lifetime{ 1.f };
		glm::vec3 gravity{ 0.f };
		float drag = 0.f;
		glm::vec2 size{ 0.1f };
		glm::vec4 color_start{ 1.f };
		glm::vec4 color_end{ 1.f, 1.f, 1.f, 0.f };
		std::uint32_t death_burst = 0;
		glm::vec2 death_speed{ 1.f };
		glm::vec2 death_lifetime{ 1.f };
		glm::vec2 death_size{ 0.1f };
		glm::vec4 death_color_start{ 1.f };
		glm::vec4 death_color_end{ 1.f, 1.f, 1.f, 0.f };
		std::uint32_t seed = 0;
		float prewarm = 0.f;
		bool follow_node = false;
		res::tag texture;
		particles::blend_mode blend = particles::blend_mode::alpha;
		float glow = 1.f;

		BOOST_DESCRIBE_CLASS(particle_emitter_desc, (), (playing, rate, burst, duration, loop, max_particles, shape, extent,
			cone_angle, speed, lifetime, gravity, drag, size, color_start, color_end, death_burst, death_speed, death_lifetime,
			death_size, death_color_start, death_color_end, seed, prewarm, follow_node, texture, blend, glow), (), ())
	};

	SNK_API void assemble_particle_emitter(entt::registry& reg, entt::entity e, const particle_emitter_desc& desc, std::string_view name);
	SNK_API particles::emitter_params params_of(const particle_emitter& from);
}
