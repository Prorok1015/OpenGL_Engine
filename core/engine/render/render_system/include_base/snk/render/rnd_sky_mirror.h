#pragma once
#include <snk/common/snk_api.h>
#include <snk/driver/rnd_texture_owner.h>
#include <snk/model_codec/res_tag.h>
#include <snk/render/rnd_sky_light.h>
#include <snk/render/texture/rnd_texture_desc.h>
#include <snk/resource/resources/res_resource_handle.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// What a metal/rough surface mirrors of a sky (#2185): a small cubemap turned as the sky's own, each level of it but the first blurred for
// a roughness (sky_mirror::roughness_of); snk_mirroredSky of pbr_lib.glsl picks the level.
namespace ds
{
	class memory_rows;
}

namespace res
{
	class resource_system;
}

namespace rnd
{
	struct sky_mirror
	{
		static constexpr int side = 256;
		static constexpr int levels = 6;
		// The smoothest a surface gets in pbr_lib.glsl.
		static constexpr float smoothest = 0.045f;
		static constexpr float roughness_of(int level)
		{
			const float share = static_cast<float>(level) / (levels - 1);
			return smoothest + (1.f - smoothest) * share * share;
		}

		// RGBA8, colours of the screen: the levels one after another, each of six faces.
		std::vector<std::uint8_t> texels;

		static constexpr std::size_t face_bytes(int level) { return std::size_t{ 4 } * (side >> level) * (side >> level); }
		static constexpr std::size_t bytes()
		{
			std::size_t sum = 0;
			for (int level = 0; level < levels; ++level) sum += 6 * face_bytes(level);
			return sum;
		}
		SNK_API std::span<const std::uint8_t> face(int level, std::size_t number) const;
	};

	// The texels on both sides of an edge of the cube are the same, so no seam shows without seamless filtering.
	SNK_API sky_mirror sky_mirror_of(std::span<const sky_face, 6> faces);

	// The mirrors of the skies that reflect now, on the GPU: a sky that does not has none. Main thread.
	class sky_mirrors
	{
	public:
		sky_mirrors(driver::driver_interface& drv, res::resource_system& resources) : m_driver(drv), m_resources(resources) {}

		using clock = std::chrono::steady_clock;
		// How long a mirror outlives the reflection: a slider dragged over 0 or an undo does not make it again.
		static constexpr std::chrono::seconds kept_for{ 10 };

		sky_mirrors(const sky_mirrors&) = delete;
		sky_mirrors& operator=(const sky_mirrors&) = delete;

		// The cubemaps of the skies that reflect, each frame before their textures load.
		SNK_API void keep(std::span<const res::tag> cubemaps, clock::time_point now = clock::now());
		// The texture of a cubemap was made: `desc` still has its pictures.
		void on_loaded(const texture_desc& desc, driver::texture_handle cubemap);

		// The mirror of the cubemap that `cubemap` is the texture of now. Null while its pictures load again, which they do for a
		// sky that starts to reflect after its texture was made.
		driver::texture_handle find(const res::tag& tag, driver::texture_handle cubemap);
		bool is_loading(const res::tag& tag) const;
		// The pictures did not load again: tried anew when a file of the cubemap changes.
		bool has_failed(const res::tag& tag) const;
		void report_memory(ds::memory_rows& rows) const;

	private:
		struct entry
		{
			res::tag tag{};
			driver::texture_handle cubemap{};
			driver::texture_owner texture{};
			res::res_handle<texture_desc> pictures{};
			clock::time_point wanted_at{};
			bool wanted = true;
			bool loading = false;
			bool failed = false;
		};

		entry* entry_of(const res::tag& tag);
		// Without a mirror, for this texture of the cubemap.
		static void restart(entry& of, driver::texture_handle cubemap);
		// Nothing when the pictures are not there or do not make a cubemap.
		void make(entry& of, const texture_desc& desc);

		driver::driver_interface& m_driver;
		res::resource_system& m_resources;
		std::vector<entry> m_entries;
	};
}
