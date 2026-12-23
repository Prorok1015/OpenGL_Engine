#include "edt_ui_elements.h"
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/ui/scn_ui_grid.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <entt/entity/registry.hpp>
#include <algorithm>
#include <cmath>
#include <format>
#include <limits>

namespace
{
	constexpr int k_max_depth = 256;

	entt::entity parent_of(const entt::registry& world, entt::entity entity)
	{
		const auto* parent = world.try_get<scn::parent_component>(entity);
		return parent && world.valid(parent->parent) ? parent->parent : entt::entity{ entt::null };
	}

	entt::entity node_of(const entt::registry& world, entt::entity entity)
	{
		for (int hops = 0; entity != entt::null && hops < k_max_depth; ++hops, entity = parent_of(world, entity)) {
			if (const auto* id = world.try_get<scn::node_id_component>(entity); id && !id->path.empty()) {
				return entity;
			}
		}
		return entt::null;
	}

	// The order the elements are drawn in: the place of each in a walk of the world's tree, later over earlier.
	std::vector<entt::entity> drawn_order(const entt::registry& world)
	{
		std::vector<entt::entity> order;
		std::vector<entt::entity> stack;
		std::vector<bool> seen;
		for (const entt::entity root : world.view<scn::world_root_component>()) stack.push_back(root);
		std::ranges::reverse(stack);
		while (!stack.empty()) {
			const entt::entity next = stack.back();
			stack.pop_back();
			const std::size_t index = entt::to_entity(next);
			if (!world.valid(next) || (index < seen.size() && seen[index])) continue;
			if (index >= seen.size()) seen.resize(index + 1, false);
			seen[index] = true;
			order.push_back(next);
			if (const auto* kids = world.try_get<scn::children_component>(next)) {
				stack.insert(stack.end(), kids->children.rbegin(), kids->children.rend());
			}
		}
		return order;
	}

	std::optional<scn::ui_rect> shown_rect(const entt::registry& world, entt::entity element)
	{
		const auto* rect = world.try_get<scn::ui_rect>(element);
		if (!rect || world.all_of<scn::hidden_component>(element)) return std::nullopt;
		scn::ui_rect out = *rect;
		if (const auto* clip = world.try_get<scn::ui_clip_rect>(element)) {
			out.min = glm::max(out.min, clip->min);
			out.max = glm::min(out.max, clip->max);
		}
		if (!(out.max.x > out.min.x) || !(out.max.y > out.min.y)) return std::nullopt;
		return out;
	}

	bool draws(const entt::registry& world, entt::entity element)
	{
		return world.any_of<scn::ui_image, scn::text_component>(element);
	}

	std::array<glm::vec3, 4> corners_of(const scn::ui_rect& rect)
	{
		const glm::mat4 space = scn::ui_element_matrix(rect);
		const glm::vec2 size = rect.max - rect.min;
		const auto corner = [&space](float x, float y) { return glm::vec3{ space * glm::vec4{ x, -y, 0.f, 1.f } }; };
		return { corner(0.f, 0.f), corner(size.x, 0.f), corner(size.x, size.y), corner(0.f, size.y) };
	}

	// Whether the convex quad and the box [low, high] have a common point: no axis of either separates them.
	bool touches(const std::array<glm::vec2, 4>& quad, glm::vec2 low, glm::vec2 high)
	{
		const std::array<glm::vec2, 4> box{ low, glm::vec2{ high.x, low.y }, high, glm::vec2{ low.x, high.y } };
		const auto separates = [&](glm::vec2 axis) {
			float quad_min = std::numeric_limits<float>::max(), quad_max = -quad_min;
			float box_min = quad_min, box_max = quad_max;
			for (int i = 0; i < 4; ++i) {
				const float on_quad = glm::dot(quad[i], axis), on_box = glm::dot(box[i], axis);
				quad_min = std::min(quad_min, on_quad);
				quad_max = std::max(quad_max, on_quad);
				box_min = std::min(box_min, on_box);
				box_max = std::max(box_max, on_box);
			}
			return quad_max < box_min || box_max < quad_min;
		};
		if (separates({ 1.f, 0.f }) || separates({ 0.f, 1.f })) return false;
		for (int i = 0; i < 4; ++i) {
			const glm::vec2 edge = quad[(i + 1) % 4] - quad[i];
			if (separates({ -edge.y, edge.x })) return false;
		}
		return true;
	}

	bool below(const entt::registry& world, entt::entity entity, std::span<const entt::entity> set)
	{
		entity = parent_of(world, entity);
		for (int hops = 0; entity != entt::null && hops < k_max_depth; ++hops, entity = parent_of(world, entity)) {
			if (std::ranges::find(set, entity) != set.end()) return true;
		}
		return false;
	}

	// Below a prefab instance only the nodes its own node lists are the world file's; the others have the prefab's ids.
	bool of_the_worlds_file(const entt::registry& world, entt::entity entity, std::span<const std::uint64_t> path)
	{
		entt::entity instance = entt::null;
		entt::entity at = parent_of(world, entity);
		for (int hops = 0; at != entt::null && hops < k_max_depth; ++hops, at = parent_of(world, at)) {
			if (world.all_of<scn::prefab_instance>(at)) instance = at;
		}
		if (instance == entt::null) return true;
		const auto* id = world.try_get<scn::node_id_component>(instance);
		if (!id || id->path.size() >= path.size()) return false;
		const scn::prefab_desc::prefab_node* node = &world.get<scn::prefab_instance>(instance).local_overrides;
		for (const std::uint64_t step : path.subspan(id->path.size())) {
			const auto child = std::ranges::find(node->children, step, &scn::prefab_desc::prefab_node::node_id);
			if (child == node->children.end()) return false;
			node = &*child;
		}
		return true;
	}

	std::string name_of(const entt::registry& world, entt::entity entity)
	{
		const auto* name = world.try_get<scn::name_component>(entity);
		return name ? name->name : std::string{ "its parent" };
	}
}

std::optional<glm::vec2> edt::ui_point_of(const glm::vec3& origin, const glm::vec3& direction, float* distance)
{
	const glm::mat4 plane = scn::ui_element_matrix(scn::ui_rect{});
	const glm::vec3 normal = glm::normalize(glm::vec3{ plane[2] });
	const float facing = glm::dot(direction, normal);
	if (!(std::abs(facing) > 1e-6f)) return std::nullopt;
	const float along = glm::dot(glm::vec3{ plane[3] } - origin, normal) / facing;
	if (!(along >= 0.f) || !std::isfinite(along)) return std::nullopt;
	const glm::vec3 local{ glm::inverse(plane) * glm::vec4{ origin + direction * along, 1.f } };
	if (distance) *distance = along;
	return glm::vec2{ local.x, -local.y };
}

std::optional<edt::picked_element> edt::pick_ui_element(entt::registry& world, const pick_point& point)
{
	if (world.view<scn::ui_rect>().empty()) return std::nullopt;
	if (point.pixel.x < 0.f || point.pixel.y < 0.f || !(point.pixel.x < point.image_size.x) || !(point.pixel.y < point.image_size.y)) {
		return std::nullopt;
	}
	const scn::ray line = scn::ray_from_screen(point.view, point.projection, point.pixel, point.image_size);
	float distance = 0.f;
	const std::optional<glm::vec2> at = ui_point_of(line.origin, line.direction, &distance);
	if (!at) return std::nullopt;

	entt::entity drawn = entt::null;
	entt::entity container = entt::null;
	for (const entt::entity element : drawn_order(world)) {
		const std::optional<scn::ui_rect> rect = shown_rect(world, element);
		if (!rect || at->x < rect->min.x || at->y < rect->min.y || at->x >= rect->max.x || at->y >= rect->max.y) continue;
		if (node_of(world, element) == entt::null) continue;
		(draws(world, element) ? drawn : container) = element;
	}
	const entt::entity owner = node_of(world, drawn != entt::null ? drawn : container);
	if (owner == entt::null) return std::nullopt;
	return picked_element{ { owner, world.get<scn::node_id_component>(owner).path }, distance, drawn != entt::null };
}

edt::box_elements edt::pick_ui_elements_in_box(entt::registry& world, const pick_box& box)
{
	box_elements out;
	if (world.view<scn::ui_rect>().empty()) return out;
	const glm::vec2 low = glm::min(box.corner_a, box.corner_b);
	const glm::vec2 high = glm::max(box.corner_a, box.corner_b);
	const glm::mat4 view_projection = box.projection * box.view;
	for (const entt::entity element : drawn_order(world)) {
		const std::optional<scn::ui_rect> rect = shown_rect(world, element);
		if (!rect) continue;
		std::array<glm::vec2, 4> quad{};
		bool in_front = true;
		const std::array<glm::vec3, 4> corners = corners_of(*rect);
		for (int i = 0; i < 4; ++i) {
			const glm::vec4 clip = view_projection * glm::vec4{ corners[i], 1.f };
			in_front = in_front && clip.w > 0.f;
			quad[i] = { (clip.x / clip.w + 1.f) * 0.5f * box.image_size.x, (1.f - clip.y / clip.w) * 0.5f * box.image_size.y };
		}
		if (!in_front || !touches(quad, low, high)) continue;
		const entt::entity owner = node_of(world, element);
		if (owner == entt::null) continue;
		std::vector<picked_node>& into = draws(world, element) ? out.drawn : out.containers;
		if (std::ranges::find(into, owner, &picked_node::entity) == into.end()) {
			into.push_back({ owner, world.get<scn::node_id_component>(owner).path });
		}
	}
	return out;
}

std::optional<std::array<glm::vec3, 4>> edt::ui_element_outline(const entt::registry& world, entt::entity element)
{
	if (!world.valid(element)) return std::nullopt;
	const std::optional<scn::ui_rect> rect = shown_rect(world, element);
	return rect ? std::optional{ corners_of(*rect) } : std::nullopt;
}

std::string edt::ui_move_blocker(const entt::registry& world, entt::entity element)
{
	if (!world.valid(element) || !world.all_of<scn::ui_anchor>(element)) return "not a UI element";
	// A grid places its rows itself and does not read their offsets; what is inside a row is not in this file.
	entt::entity at = element;
	for (int hops = 0; at != entt::null && hops < k_max_depth; ++hops, at = parent_of(world, at)) {
		if (world.all_of<scn::ui_item>(at)) {
			const entt::entity parent = parent_of(world, at);
			return std::format("'{}' places it", parent != entt::null ? name_of(world, parent) : std::string{ "its grid" });
		}
	}
	const auto* id = world.try_get<scn::node_id_component>(element);
	if (!id || id->path.empty()) return "made at run time: its place is not in the file";
	return {};
}

entt::entity edt::ui_gizmo_element(const entt::registry& world, std::span<const entt::entity> selected)
{
	const auto found = std::ranges::find_if(selected, [&world](entt::entity entity) {
		return ui_move_blocker(world, entity).empty() && world.all_of<scn::ui_rect>(entity);
	});
	return found != selected.end() ? *found : entt::entity{ entt::null };
}

void edt::ui_move::begin(const entt::registry& world, std::span<const entt::entity> selected)
{
	std::vector<entt::entity> movable;
	movable.reserve(selected.size());
	for (const entt::entity entity : selected) {
		if (ui_move_blocker(world, entity).empty()) movable.push_back(entity);
	}
	m_elements.clear();
	for (const entt::entity entity : movable) {
		if (below(world, entity, movable)) continue;
		const auto& anchor = world.get<scn::ui_anchor>(entity);
		m_elements.push_back({ entity, anchor.offset_min, anchor.offset_max });
	}
}

void edt::ui_move::update(entt::registry& world, glm::vec2 delta)
{
	for (const element& moved : m_elements) {
		if (!world.valid(moved.entity) || !world.all_of<scn::ui_anchor>(moved.entity)) continue;
		world.patch<scn::ui_anchor>(moved.entity, [&](scn::ui_anchor& anchor) {
			anchor.offset_min = moved.offset_min + delta;
			anchor.offset_max = moved.offset_max + delta;
		});
	}
}

void edt::ui_move::cancel(entt::registry& world)
{
	update(world, glm::vec2{ 0.f });
	m_elements.clear();
}

std::vector<edt::moved_element> edt::ui_move::changes(const entt::registry& world) const
{
	std::vector<moved_element> out;
	out.reserve(m_elements.size());
	for (const element& moved : m_elements) {
		if (!world.valid(moved.entity)) continue;
		const auto* anchor = world.try_get<scn::ui_anchor>(moved.entity);
		const auto* id = world.try_get<scn::node_id_component>(moved.entity);
		if (!anchor || !id || (anchor->offset_min == moved.offset_min && anchor->offset_max == moved.offset_max)) continue;
		out.push_back({ id->path, anchor->offset_min, anchor->offset_max });
	}
	return out;
}

std::vector<entt::entity> edt::ui_selection(const entt::registry& world, std::span<const std::uint64_t> ids, entt::entity primary)
{
	std::vector<entt::entity> out;
	if (primary != entt::null && world.valid(primary)) out.push_back(primary);
	for (const auto [entity, id] : world.view<const scn::node_id_component>().each()) {
		if (id.path.empty() || entity == primary || std::ranges::find(ids, id.path.back()) == ids.end()) continue;
		if (of_the_worlds_file(world, entity, id.path)) out.push_back(entity);
	}
	return out;
}
