#include <snk/render/rnd_sky_mirror.h>
#include "rnd_cube_faces.h"
#include "texture/rnd_texture_cubemap_desc.h"

#include <snk/common/eng_memory_report.h>
#include <snk/driver/rnd_driver_interface.h>
#include <snk/resource/res_system.h>

#include <glm/glm.hpp>
#include <glm/gtc/color_space.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <utility>

namespace
{
	namespace cube = rnd::cube_faces;

	constexpr std::size_t k_faces = 6;

	// The light of six faces of `side` by `side` texels, one after another.
	struct faces_of_light
	{
		explicit faces_of_light(int texels_a_side)
			: side(texels_a_side), texels(k_faces * static_cast<std::size_t>(texels_a_side) * static_cast<std::size_t>(texels_a_side)) {}

		glm::vec3& at(std::size_t face, int x, int y) { return texels[index_of(face, x, y)]; }
		const glm::vec3& at(std::size_t face, int x, int y) const { return texels[index_of(face, x, y)]; }
		std::size_t index_of(std::size_t face, int x, int y) const
		{
			return (face * static_cast<std::size_t>(side) + static_cast<std::size_t>(y)) * static_cast<std::size_t>(side) + static_cast<std::size_t>(x);
		}

		int side;
		std::vector<glm::vec3> texels;
	};

	float centre_of(int texel, int side) { return (static_cast<float>(texel) + 0.5f) / static_cast<float>(side) * 2.f - 1.f; }
	int texel_of(float at, int side) { return std::clamp(static_cast<int>((at + 1.f) * 0.5f * static_cast<float>(side)), 0, side - 1); }

	// The mean of up to 2 by 2 pixels a texel: more changes nothing that shows.
	faces_of_light shrunk(std::span<const rnd::sky_face, k_faces> faces)
	{
		faces_of_light out(rnd::sky_mirror::side);
		for (std::size_t face = 0; face < k_faces; ++face) {
			const auto [pixels, side, channels] = faces[face];
			if (!pixels || side < 1 || channels < 1) continue;
			const int points = std::clamp(side / out.side, 1, 2);
			const long long steps = 2ll * out.side * points;
			const auto pixel_of = [&, side = side](int texel, int point) {
				return static_cast<std::size_t>((2ll * (texel * points + point) + 1) * side / steps);
			};
			for (int y = 0; y < out.side; ++y) {
				for (int x = 0; x < out.side; ++x) {
					glm::vec3 sum{ 0.f };
					for (int v = 0; v < points; ++v) {
						const std::size_t row = pixel_of(y, v) * static_cast<std::size_t>(side);
						for (int u = 0; u < points; ++u) sum += cube::light_of(pixels + (row + pixel_of(x, u)) * static_cast<std::size_t>(channels), channels);
					}
					out.at(face, x, y) = sum / static_cast<float>(points * points);
				}
			}
		}
		return out;
	}

	faces_of_light halved(const faces_of_light& from)
	{
		faces_of_light out(from.side / 2);
		for (std::size_t face = 0; face < k_faces; ++face) {
			for (int y = 0; y < out.side; ++y) {
				for (int x = 0; x < out.side; ++x) {
					out.at(face, x, y) = 0.25f * (from.at(face, 2 * x, 2 * y) + from.at(face, 2 * x + 1, 2 * y)
						+ from.at(face, 2 * x, 2 * y + 1) + from.at(face, 2 * x + 1, 2 * y + 1));
				}
			}
		}
		return out;
	}

	struct lobe_sample
	{
		// Around the axis z.
		glm::vec3 way;
		float weight;
		// The halving whose texel is as large as what the sample stands for.
		std::size_t halving;
	};

	// The GGX lobe of a surface looked at along its normal, as every split-sum approximation takes it.
	std::vector<lobe_sample> lobe_of(float roughness, int count, std::size_t halvings)
	{
		constexpr float pi = 3.14159265f;
		constexpr float golden_angle = 2.39996323f;
		constexpr float texel_angle = 4.f * pi / (k_faces * rnd::sky_mirror::side * rnd::sky_mirror::side);
		const float alpha2 = roughness * roughness * roughness * roughness;
		std::vector<lobe_sample> out;
		out.reserve(static_cast<std::size_t>(count));
		for (int i = 0; i < count; ++i) {
			const float share = (static_cast<float>(i) + 0.5f) / static_cast<float>(count);
			const float cosine2 = (1.f - share) / (1.f + (alpha2 - 1.f) * share);
			const float weight = 2.f * cosine2 - 1.f;
			if (weight <= 0.f) continue;
			const float spread = cosine2 * (alpha2 - 1.f) + 1.f;
			const float angle = 4.f * pi * spread * spread / (static_cast<float>(count) * alpha2);
			const float halving = std::round(0.5f * std::log2(angle / texel_angle));
			const float side = 2.f * std::sqrt(cosine2 * (1.f - cosine2));
			const float turn = static_cast<float>(i) * golden_angle;
			out.push_back({ { side * std::cos(turn), side * std::sin(turn), weight }, weight,
				static_cast<std::size_t>(std::clamp(halving, 0.f, static_cast<float>(halvings - 1))) });
		}
		return out;
	}

	faces_of_light blurred(const std::vector<faces_of_light>& halvings, int side, float roughness, int count)
	{
		const std::vector<lobe_sample> lobe = lobe_of(roughness, count, halvings.size());
		faces_of_light out(side);
		for (std::size_t face = 0; face < k_faces; ++face) {
			for (int y = 0; y < side; ++y) {
				for (int x = 0; x < side; ++x) {
					const glm::vec3 axis = glm::normalize(cube::direction_of(face, centre_of(x, side), centre_of(y, side)));
					const glm::vec3 beside = glm::normalize(glm::cross(std::abs(axis.z) < 0.9f ? glm::vec3{ 0.f, 0.f, 1.f } : glm::vec3{ 1.f, 0.f, 0.f }, axis));
					const glm::mat3 turn{ beside, glm::cross(axis, beside), axis };
					glm::vec3 sum{ 0.f };
					float weights = 0.f;
					for (const lobe_sample& sample : lobe) {
						const cube::point from = cube::point_of(turn * sample.way);
						const faces_of_light& halving = halvings[sample.halving];
						sum += halving.at(from.face, texel_of(from.s, halving.side), texel_of(from.t, halving.side)) * sample.weight;
						weights += sample.weight;
					}
					out.at(face, x, y) = sum / weights;
				}
			}
		}
		return out;
	}

	// Every texel at an edge of the cube gets the mean of those that meet there: filtering within a face then gives the same on both sides.
	void join_edges(faces_of_light& light)
	{
		constexpr float past = 1.001f;
		const faces_of_light before = light;
		const auto across = [&](std::size_t face, float s, float t) -> const glm::vec3& {
			const cube::point other = cube::point_of(cube::direction_of(face, s, t));
			return before.at(other.face, texel_of(other.s, before.side), texel_of(other.t, before.side));
		};
		const int last = light.side - 1;
		for (std::size_t face = 0; face < k_faces; ++face) {
			for (int y = 0; y < light.side; ++y) {
				const bool whole_row = y == 0 || y == last;
				for (int x = 0; x < light.side; x += whole_row ? 1 : last) {
					glm::vec3 sum = before.at(face, x, y);
					float count = 1.f;
					if (x == 0 || x == last) {
						sum += across(face, x == 0 ? -past : past, centre_of(y, light.side));
						++count;
					}
					if (whole_row) {
						sum += across(face, centre_of(x, light.side), y == 0 ? -past : past);
						++count;
					}
					light.at(face, x, y) = sum / count;
				}
			}
		}
	}

	std::uint8_t encoded(float light)
	{
		constexpr int steps = 16384;
		static const std::vector<std::uint8_t> bytes = [] {
			std::vector<std::uint8_t> out(steps);
			for (int i = 0; i < steps; ++i) {
				const float shown = glm::convertLinearToSRGB(glm::vec3{ static_cast<float>(i) / (steps - 1) }).x;
				out[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(shown * 255.f + 0.5f);
			}
			return out;
		}();
		return bytes[static_cast<std::size_t>(std::clamp(light, 0.f, 1.f) * (steps - 1) + 0.5f)];
	}

	std::optional<std::array<rnd::sky_face, k_faces>> pictures_of(const rnd::texture_desc& desc)
	{
		const auto* cubemap = dynamic_cast<const rnd::texture_cubemap_desc*>(&desc);
		if (!cubemap || cubemap->get_source_type() != rnd::texture_cubemap_desc::SOURCE_TYPE::SIX_FACES) return std::nullopt;
		const auto& named = cubemap->get_faces();
		std::array<rnd::sky_face, k_faces> out;
		std::size_t face = 0;
		for (const auto* picture : { &named.right, &named.left, &named.bottom, &named.top, &named.front, &named.back }) {
			if (!picture->is_ready()) return std::nullopt;
			const res::picture_resource& pixels = **picture;
			if (!pixels.data() || pixels.size().x < 1 || pixels.size().x != pixels.size().y || pixels.channels() < 1) return std::nullopt;
			out[face++] = { pixels.data(), pixels.size().x, pixels.channels() };
		}
		return out;
	}

	// The faces of a cubemap that are still on their way.
	bool waits_for_a_face(const rnd::texture_desc& desc)
	{
		const auto* cubemap = dynamic_cast<const rnd::texture_cubemap_desc*>(&desc);
		if (!cubemap) return false;
		const auto& named = cubemap->get_faces();
		return std::ranges::any_of(std::array{ &named.right, &named.left, &named.bottom, &named.top, &named.front, &named.back },
			[](const auto* picture) { return picture->get_tag().is_valid() && !picture->is_ready() && !picture->has_error(); });
	}
}

std::span<const std::uint8_t> rnd::sky_mirror::face(int level, std::size_t number) const
{
	std::size_t offset = number * face_bytes(level);
	for (int above = 0; above < level; ++above) offset += k_faces * face_bytes(above);
	return std::span{ texels }.subspan(offset, face_bytes(level));
}

rnd::sky_mirror rnd::sky_mirror_of(std::span<const sky_face, 6> faces)
{
	// The first is as sharp as a texel; the rougher, the fewer texels and the more samples each.
	constexpr std::array<int, sky_mirror::levels> samples{ 0, 8, 16, 32, 64, 128 };

	std::vector<faces_of_light> halvings;
	halvings.push_back(shrunk(faces));
	while (halvings.back().side > 2) halvings.push_back(halved(halvings.back()));

	sky_mirror out;
	out.texels.reserve(sky_mirror::bytes());
	for (int level = 0; level < sky_mirror::levels; ++level) {
		const int count = samples[static_cast<std::size_t>(level)];
		faces_of_light light = count == 0 ? halvings[static_cast<std::size_t>(level)] : blurred(halvings, sky_mirror::side >> level, sky_mirror::roughness_of(level), count);
		join_edges(light);
		for (const glm::vec3& texel : light.texels) {
			out.texels.insert(out.texels.end(), { encoded(texel.x), encoded(texel.y), encoded(texel.z), std::uint8_t{ 255 } });
		}
	}
	return out;
}

void rnd::sky_mirrors::keep(std::span<const res::tag> cubemaps, clock::time_point now)
{
	for (entry& each : m_entries) each.wanted = false;
	for (const res::tag& tag : cubemaps) {
		entry* reflected = entry_of(tag);
		if (!reflected) reflected = &m_entries.emplace_back(entry{ .tag = tag });
		reflected->wanted = true;
		reflected->wanted_at = now;
	}
	std::erase_if(m_entries, [now](const entry& each) { return !each.wanted && now - each.wanted_at > kept_for; });
}

void rnd::sky_mirrors::on_loaded(const texture_desc& desc, driver::texture_handle cubemap)
{
	entry* const reflected = entry_of(desc.get_tag());
	if (!reflected) return;
	restart(*reflected, cubemap);
	if (reflected->wanted) make(*reflected, desc);
}

rnd::driver::texture_handle rnd::sky_mirrors::find(const res::tag& tag, driver::texture_handle cubemap)
{
	entry* const reflected = entry_of(tag);
	if (!reflected) return {};
	if (!cubemap) {
		restart(*reflected, {});
		return {};
	}
	if (reflected->cubemap != cubemap || !(reflected->texture || reflected->loading || reflected->failed)) {
		restart(*reflected, cubemap);
		reflected->pictures = m_resources.require<texture_desc>(tag);
		reflected->loading = true;
	}
	if (!reflected->loading) return reflected->texture.handle();
	const bool ready = reflected->pictures.is_ready() && !waits_for_a_face(*reflected->pictures);
	if (ready) make(*reflected, *reflected->pictures);
	if (ready || reflected->pictures.has_error()) {
		reflected->loading = false;
		reflected->failed = !reflected->texture;
		reflected->pictures = {};
	}
	return reflected->texture.handle();
}

bool rnd::sky_mirrors::is_loading(const res::tag& tag) const
{
	return std::ranges::any_of(m_entries, [&tag](const entry& each) { return each.tag == tag && each.loading; });
}

bool rnd::sky_mirrors::has_failed(const res::tag& tag) const
{
	return std::ranges::any_of(m_entries, [&tag](const entry& each) { return each.tag == tag && each.failed; });
}

void rnd::sky_mirrors::report_memory(ds::memory_rows& rows) const
{
	const auto made = static_cast<std::uint64_t>(std::ranges::count_if(m_entries, [](const entry& each) { return static_cast<bool>(each.texture); }));
	rows.video("sky reflections", made * sky_mirror::bytes(), made);
}

void rnd::sky_mirrors::restart(entry& of, driver::texture_handle cubemap)
{
	of.cubemap = cubemap;
	of.texture.reset();
	of.pictures = {};
	of.loading = false;
	of.failed = false;
}

rnd::sky_mirrors::entry* rnd::sky_mirrors::entry_of(const res::tag& tag)
{
	const auto found = std::ranges::find(m_entries, tag, &entry::tag);
	return found == m_entries.end() ? nullptr : &*found;
}

void rnd::sky_mirrors::make(entry& of, const texture_desc& desc)
{
	const auto pictures = pictures_of(desc);
	if (!pictures) return;
	const sky_mirror mirror = sky_mirror_of(*pictures);

	driver::texture_header header;
	header.type = driver::TEXTURE_TYPE::TEXTURE_CUBE_MAP;
	header.usage = driver::texture_usage::sampled;
	header.min = driver::texture_header::FILTERING::LINEAR_MIPMAP;
	header.mag = driver::texture_header::FILTERING::LINEAR;
	header.wrap = driver::texture_header::WRAPPING::CLAMP_TO_EDGE;
	header.data.format = driver::texture_header::TYPE::RGBA8;
	header.data.mip_levels = sky_mirror::levels;
	header.data.extent = { .width = sky_mirror::side, .height = sky_mirror::side, .faces = 6 };
	of.texture = driver::make_texture(m_driver, header);
	for (int level = 0; level < sky_mirror::levels; ++level) {
		const auto side = static_cast<std::uint32_t>(sky_mirror::side >> level);
		for (std::uint32_t face = 0; face < k_faces; ++face) {
			m_driver.update_texture(of.texture.handle(), mirror.face(level, face).data(),
				driver::texture_region{ .width = side, .height = side, .level = static_cast<std::uint32_t>(level), .face = face });
		}
	}
}
