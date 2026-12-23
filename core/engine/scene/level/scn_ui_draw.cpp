#include "scn_ui_draw.h"
#include <snk/scene/ui/scn_ui_state.h>
#include <entt/entity/registry.hpp>
#include <algorithm>
#include <cmath>
#include <initializer_list>

namespace
{
	bool finite(const glm::vec4& v)
	{
		return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::isfinite(v.w);
	}

	void shrink_to_fit(float& low, float& high)
	{
		low = std::max(low, 0.f);
		high = std::max(high, 0.f);
		if (const float sum = low + high; sum > 1.f) {
			low /= sum;
			high /= sum;
		}
	}

	glm::vec4 slice_of(glm::vec4 borders)
	{
		shrink_to_fit(borders.x, borders.z);
		shrink_to_fit(borders.y, borders.w);
		return borders;
	}

	// The first pixel whose centre is past `edge`: the rasterizer's rule.
	int pixel_edge(float edge)
	{
		// Far more than any target, and a sum of two still fits an int.
		constexpr float limit = 16777216.f;
		return static_cast<int>(std::ceil(std::clamp(edge, -limit, limit) - 0.5f));
	}
}

std::optional<rnd::per_draw_params> scn::ui_draw::image_params(const ui_image& image, glm::vec2 size, const ui_state_look* look)
{
	if (!std::isfinite(size.x) || !std::isfinite(size.y) || size.x <= 0.f || size.y <= 0.f) return std::nullopt;
	const glm::vec4& uv_rect = look && look->uv_rect ? *look->uv_rect : image.uv_rect;
	const glm::vec4& color = look && look->color ? *look->color : image.color;
	if (!finite(uv_rect) || !finite(color) || !finite(image.border) || !finite(image.uv_border)) return std::nullopt;
	rnd::per_draw_params params;
	params.uv_rect = uv_rect;
	params.tint = color;
	params.slice = slice_of(image.border / glm::vec4{ size, size });
	params.slice_uv = slice_of(image.uv_border);
	return params;
}

const scn::ui_state_look* scn::ui_draw::look_of(const entt::registry& reg, entt::entity node)
{
	const auto* style = reg.try_get<ui_style>(node);
	if (!style) return nullptr;
	const ui_state states = ui_states_of(reg, node);
	if (states.has(ui_state_flag::disabled) && style->disabled) return &*style->disabled;
	if (states.has(ui_state_flag::pressed) && style->pressed) return &*style->pressed;
	if (states.has(ui_state_flag::hovered) && style->hovered) return &*style->hovered;
	if (states.has(ui_state_flag::focused) && style->focused) return &*style->focused;
	return nullptr;
}

std::optional<glm::ivec4> scn::ui_draw::clip_pixels(const ui_clip_rect& clip, const glm::mat4& view_projection, const glm::ivec4& viewport)
{
	if (clip.empty()) return glm::ivec4{ viewport.x, viewport.y, 0, 0 };
	glm::vec2 low{ 0.f };
	glm::vec2 high{ 0.f };
	bool first = true;
	for (const glm::vec2 corner : { clip.min, glm::vec2{ clip.max.x, clip.min.y }, clip.max, glm::vec2{ clip.min.x, clip.max.y } }) {
		const glm::vec4 projected = view_projection * glm::vec4{ corner.x, -corner.y, 0.f, 1.f };
		if (!finite(projected) || projected.w <= 0.f) return std::nullopt;
		const glm::vec2 pixel = (glm::vec2{ projected } / projected.w + 1.f) * 0.5f * glm::vec2{ viewport.z, viewport.w };
		low = first ? pixel : glm::min(low, pixel);
		high = first ? pixel : glm::max(high, pixel);
		first = false;
	}
	const glm::ivec2 from{ pixel_edge(low.x), pixel_edge(low.y) };
	const glm::ivec2 to{ pixel_edge(high.x), pixel_edge(high.y) };
	return glm::ivec4{ viewport.x + from.x, viewport.y + from.y, to.x - from.x, to.y - from.y };
}
