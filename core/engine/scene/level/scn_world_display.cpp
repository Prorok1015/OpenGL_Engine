#include <snk/scene/level/scn_world_display_desc.h>
#include <snk/common/logger/engine_log.h>
#include <snk/desc/desc_node_id.h>
#include <snk/resource/res_diagnostics.h>
#include <boost/json/array.hpp>
#include <entt/entt.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <utility>

namespace
{
	bool is_finite(const glm::vec2& value)
	{
		return std::isfinite(value.x) && std::isfinite(value.y);
	}

	bool is_finite(const scn::display_anchors& anchors)
	{
		return is_finite(anchors.min) && is_finite(anchors.max) && is_finite(anchors.offset_min) && is_finite(anchors.offset_max);
	}

	// A negative scale mirrors the picture.
	bool shows_something(const glm::vec4& uv_rect)
	{
		return is_finite(glm::vec2{ uv_rect.x, uv_rect.y }) && is_finite(glm::vec2{ uv_rect.z, uv_rect.w }) && uv_rect.z != 0.f && uv_rect.w != 0.f;
	}
}

json::value desc::json_codec<scn::display_camera_path>::to_json(const scn::display_camera_path& path)
{
	json::array out;
	out.reserve(path.ids.size());
	for (const std::uint64_t id : path.ids) {
		out.emplace_back(json::string(format_node_id(id)));
	}
	return json::value(std::move(out));
}

bool desc::json_codec<scn::display_camera_path>::from_json(scn::display_camera_path& path, const json::value& in, const read_context& ctx)
{
	const auto warn = [](const std::string& pointer) {
		constexpr const char* reason = "a node id is a string of 16 hex digits; the display shows no camera until it is fixed";
		egLOG_WARN("scene/display", "'{}': {}", pointer, reason);
		res::report_load_warning(res::diagnostic_kind::schema, pointer, reason);
	};

	path.ids.clear();
	if (in.is_null()) {
		return true;
	}
	if (!in.is_array()) {
		warn(std::string{ ctx.field_pointer });
		path.ids.push_back(invalid_node_id);
		return true;
	}
	path.ids.reserve(in.as_array().size());
	for (const json::value& element : in.as_array()) {
		const std::optional<std::uint64_t> id = element.is_string() ? parse_node_id(element.as_string()) : std::nullopt;
		if (!id) {
			warn(std::format("{}/{}", ctx.field_pointer, path.ids.size()));
		}
		path.ids.push_back(id.value_or(invalid_node_id));
	}
	return true;
}

glm::ivec4 scn::display_rect(const display_anchors& anchors, const glm::ivec2& main_view_size, float scale)
{
	// The pixels whose centres are inside, so displays that share an edge neither overlap nor leave a gap.
	const auto edge = [](float at) {
		constexpr float limit = 1 << 20;
		return std::isnan(at) ? 0 : static_cast<int>(std::ceil(std::clamp(at, -limit, limit) - 0.5f));
	};
	const glm::vec2 size{ main_view_size };
	const glm::vec2 low = anchors.min * size + anchors.offset_min * scale;
	const glm::vec2 high = anchors.max * size + anchors.offset_max * scale;
	const glm::ivec2 from{ edge(low.x), edge(low.y) };
	const glm::ivec2 to{ edge(high.x), edge(high.y) };
	return { from.x, from.y, std::max(to.x - from.x, 0), std::max(to.y - from.y, 0) };
}

void scn::assemble_world_display(entt::registry& reg, entt::entity e, const world_display_desc& desc, std::string_view name)
{
	world_display out;
	out.world = desc.world;
	out.camera = desc.camera.ids;
	out.output = desc.output;
	out.z = desc.z;
	if (desc.anchors && !is_finite(*desc.anchors)) {
		egLOG_WARN("scene/display", "'{}': the anchors of the display are not finite, they are dropped", name);
	} else {
		out.anchors = desc.anchors;
	}
	if (desc.uv_rect && !shows_something(*desc.uv_rect)) {
		egLOG_WARN("scene/display", "'{}': the uv_rect of the display is not finite or has no size, it is dropped", name);
	} else {
		out.uv_rect = desc.uv_rect;
	}
	reg.emplace_or_replace<world_display>(e, std::move(out));
}
