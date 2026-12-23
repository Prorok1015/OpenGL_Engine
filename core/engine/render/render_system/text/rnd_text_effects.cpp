#include <snk/render/text/rnd_text_effects.h>

#include <glm/common.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <string_view>

namespace
{
	// The field goes from 0 to 1 over the spread on both sides of the edge.
	constexpr float k_field_per_texel = 0.5f / static_cast<float>(rnd::sdf_spread_px);
	constexpr float k_field_per_em = k_field_per_texel * static_cast<float>(rnd::sdf_em_px);
	constexpr float k_tolerance = 1e-4f;

	float size_or_zero(float value)
	{
		return std::isfinite(value) ? std::max(value, 0.0f) : 0.0f;
	}

	float offset_or_zero(float value)
	{
		return std::isfinite(value) ? std::clamp(value, -rnd::text_shadow_reach, rnd::text_shadow_reach) : 0.0f;
	}

	glm::vec4 drawn_color(const glm::vec4& asked, rnd::text_render_mode mode, float text_alpha)
	{
		const glm::vec4 color = glm::clamp(asked, 0.0f, 1.0f);
		if (mode == rnd::text_render_mode::cutout) {
			return glm::vec4(glm::vec3(color), color.a > 0.0f ? 1.0f : 0.0f);
		}
		const float alpha = color.a * std::clamp(text_alpha, 0.0f, 1.0f);
		return glm::vec4(glm::vec3(color) * alpha, alpha);
	}

	bool is_size(float value)
	{
		return std::isfinite(value) && value >= 0.0f;
	}

	bool casts_shadow(const rnd::text_effects& effects)
	{
		return effects.shadow_offset != glm::vec2(0.0f) || effects.shadow_softness > 0.0f;
	}
}

rnd::text_effects rnd::drawable_effects(const text_effects& asked, text_render_mode mode, float text_alpha)
{
	text_effects out;
	out.outline_color = drawn_color(asked.outline_color, mode, text_alpha);
	out.glow_color = drawn_color(asked.glow_color, mode, text_alpha);
	out.shadow_color = drawn_color(asked.shadow_color, mode, text_alpha);
	const bool soft = mode == text_render_mode::blend;
	if (out.outline_color.a > 0.0f) {
		out.outline_width = std::min(size_or_zero(asked.outline_width), text_effect_reach);
	}
	const float left = text_effect_reach - out.outline_width;
	if (soft && out.glow_color.a > 0.0f) {
		out.glow_radius = std::min(size_or_zero(asked.glow_radius), left);
	}
	if (out.shadow_color.a > 0.0f) {
		out.shadow_offset = { offset_or_zero(asked.shadow_offset.x), offset_or_zero(asked.shadow_offset.y) };
		out.shadow_softness = soft ? std::min(size_or_zero(asked.shadow_softness), left) : 0.0f;
	}
	return out;
}

std::string rnd::cut_effects_text(const text_effects& asked, text_render_mode mode)
{
	std::string out;
	const auto add = [&out](std::string_view part) {
		if (!out.empty()) out += "; ";
		out += part;
	};
	if (!is_size(asked.outline_width) || !is_size(asked.glow_radius) || !is_size(asked.shadow_softness)
		|| !std::isfinite(asked.shadow_offset.x) || !std::isfinite(asked.shadow_offset.y)) {
		add("a size that is negative or not a number counts as 0");
	}
	const float outline = size_or_zero(asked.outline_width);
	const float glow = mode == text_render_mode::blend ? size_or_zero(asked.glow_radius) : 0.0f;
	const float softness = mode == text_render_mode::blend ? size_or_zero(asked.shadow_softness) : 0.0f;
	if (outline + glow > text_effect_reach + k_tolerance) {
		add(std::format("outline_width and glow_radius take {:.3f} em together and are cut to {:.3f}", outline + glow, text_effect_reach));
	}
	if (softness > 0.0f && outline + softness > text_effect_reach + k_tolerance) {
		add(std::format("outline_width and shadow_softness take {:.3f} em together and are cut to {:.3f}", outline + softness, text_effect_reach));
	}
	const auto too_far = [](float value) { return std::isfinite(value) && std::abs(value) > text_shadow_reach + k_tolerance; };
	if (too_far(asked.shadow_offset.x) || too_far(asked.shadow_offset.y)) {
		add(std::format("shadow_offset is cut to {:.2f} em on each axis", text_shadow_reach));
	}
	return out;
}

rnd::text_layers rnd::layers_of(const text_effects& drawable, text_render_mode mode, bool ordered)
{
	const bool shadow = casts_shadow(drawable);
	const bool glow = drawable.glow_radius > 0.0f;
	const bool outline = drawable.outline_width > 0.0f;
	text_layers out;
	if (mode == text_render_mode::blend && !ordered && (shadow || glow || outline)) {
		out.push_back(text_layer::all);
		return out;
	}
	if (shadow) out.push_back(text_layer::shadow);
	if (glow) out.push_back(text_layer::glow);
	if (outline) out.push_back(text_layer::outline);
	out.push_back(text_layer::letters);
	return out;
}

rnd::object_params rnd::effect_params(const text_effects& drawable, text_layer layer)
{
	// The mask stays 0: it names the parameters of the material the object overrides.
	object_params out;
	out.values[0] = drawable.outline_color;
	out.values[1] = drawable.glow_color;
	out.values[2] = casts_shadow(drawable) ? drawable.shadow_color : glm::vec4(0.0f);
	out.values[3] = glm::vec4(drawable.outline_width, drawable.glow_radius, drawable.shadow_softness, 0.0f) * k_field_per_em;
	out.values[3].w = static_cast<float>(layer);
	return out;
}

glm::vec4 rnd::effect_slice(const text_effects& drawable, int page_size)
{
	const float uv_per_em = page_size > 0 ? static_cast<float>(sdf_em_px) / static_cast<float>(page_size) : 0.0f;
	return glm::vec4(drawable.shadow_offset * uv_per_em, k_field_per_texel, 0.0f);
}
