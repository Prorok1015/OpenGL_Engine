#pragma once
#include <snk/resource/adapters/res_pct_adapter.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/scn_material_desc.h>
#include <snk/scene/scn_model.h>

#include <entt/entt.hpp>

#include <array>
#include <cstddef>
#include <cstring>
#include <format>
#include <string>
#include <string_view>
#include <vector>

// A sky of six plain colours, for the light it gives (#2043).
namespace test_util
{
	inline constexpr std::array<const char*, 6> k_sky_face_names{ "right", "left", "bottom", "top", "front", "back" };

	using sky_color = std::array<unsigned char, 3>;
	// In the order of k_sky_face_names: that of the faces of the cubemap, +X to -Z.
	using sky_colors = std::array<sky_color, 6>;

	inline sky_colors sky_of(const sky_color& color)
	{
		sky_colors out;
		out.fill(color);
		return out;
	}

	inline res::tag sky_face_tag(std::string_view sky, std::size_t face)
	{
		return res::tag{ std::format("memory://sky/{}/{}.raw", sky, k_sky_face_names[face]) };
	}

	inline bool store_text(res::resource_system& rs, const res::tag& tag, const std::string& text)
	{
		std::vector<std::byte> bytes(text.size());
		std::memcpy(bytes.data(), text.data(), text.size());
		return rs.store(tag, bytes);
	}

	inline bool store_sky_face(res::resource_system& rs, std::string_view sky, std::size_t face, const sky_color& color, int channels = 4)
	{
		const res::raw_image_adapter::raw_image_header header{ { 1, 1 }, channels };
		const std::array<unsigned char, 4> texel{ color[0], color[1], color[2], 255 };
		std::vector<std::byte> bytes(sizeof(header) + texel.size());
		std::memcpy(bytes.data(), &header, sizeof(header));
		std::memcpy(bytes.data() + sizeof(header), texel.data(), texel.size());
		bytes.resize(sizeof(header) + static_cast<std::size_t>(channels));
		return rs.store(sky_face_tag(sky, face), bytes);
	}

	// The material of the sky. Of one channel the pictures hold the red of the colours alone.
	inline res::tag store_sky(res::resource_system& rs, std::string_view sky, const sky_colors& colors, int channels = 4)
	{
		std::string faces;
		for (std::size_t face = 0; face < colors.size(); ++face) {
			if (!store_sky_face(rs, sky, face, colors[face], channels)) return {};
			faces += std::format(R"({}"{}":"{}")", face == 0 ? "" : ",", k_sky_face_names[face], sky_face_tag(sky, face).view());
		}
		const res::tag cubemap{ std::format("memory://sky/{}.desc", sky) };
		const res::tag material{ std::format("memory://sky/{}.mat.desc", sky) };
		const bool stored = store_text(rs, cubemap, std::format(R"({{"__type":"texture_cubemap_desc","__version":1,"data":{{{}}}}})", faces))
			&& store_text(rs, material, std::format(R"({{"__type":"material_desc","__version":3,"samplers":["{}"],"shader":"res://shaders/sky.shader.desc","queue":"opaque"}})",
				cubemap.view()));
		return stored ? material : res::tag{};
	}

	inline entt::entity add_sky(scn::world_context& world, res::resource_system& rs, const res::tag& material, float ambient)
	{
		auto& reg = world.state();
		const entt::entity sky = reg.create();
		reg.emplace<scn::local_transform>(sky);
		reg.emplace<scn::world_transform>(sky);
		reg.emplace<scn::renderable>(sky);
		reg.emplace<scn::sky_component>(sky).ambient = ambient;
		reg.emplace<scn::material_desc_component>(sky, scn::material_desc_component{ rs.require<scn::material_desc>(material), true });
		return sky;
	}
}
