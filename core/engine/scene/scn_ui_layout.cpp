#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/common/engine_assert.h>
#include <snk/common/logger/engine_log.h>
#include <snk/input/inp_events.hpp>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_model.h>
#include <entt/entt.hpp>
#include <algorithm>
#include <cmath>
#include <format>
#include <unordered_set>
#include <utility>

namespace
{
	// What the previous run of the layout saw in this world, to tell a change from a repeat.
	struct ui_layout_memory
	{
		glm::vec2 root_size{ -1.f };
		glm::ivec2 viewport_size{ -1 };
		std::size_t rects = 0;
		// Only regions this system wrote are cleared when the layout goes: input_capture may be another system's.
		bool wrote_capture = false;
	};

	struct world_order
	{
		std::vector<entt::entity> roots;
		entt::entity camera = entt::null;
	};

	std::string node_name(const entt::registry& reg, entt::entity e)
	{
		if (const auto* named = reg.try_get<scn::name_component>(e); named && !named->name.empty()) return named->name;
		return std::format("entity {}", entt::to_integral(e));
	}

	// The ui_roots and the first camera in node order: depth first from the world's roots, children in their order.
	// Entities outside that tree (made by code without a parent) come after it, in storage order.
	world_order walk_world(const entt::registry& reg)
	{
		world_order out;
		std::unordered_set<entt::entity> visited;
		std::vector<entt::entity> stack;
		for (const entt::entity world_root : reg.view<scn::world_root_component>()) stack.push_back(world_root);
		std::reverse(stack.begin(), stack.end());
		while (!stack.empty()) {
			const entt::entity e = stack.back();
			stack.pop_back();
			if (!reg.valid(e) || !visited.insert(e).second) continue;
			if (reg.all_of<scn::ui_root>(e)) out.roots.push_back(e);
			if (out.camera == entt::null && reg.all_of<scn::camera_component>(e)) out.camera = e;
			if (const auto* kids = reg.try_get<scn::children_component>(e)) {
				for (auto it = kids->children.rbegin(); it != kids->children.rend(); ++it) stack.push_back(*it);
			}
		}
		for (const entt::entity e : reg.view<scn::ui_root>()) {
			if (!visited.contains(e)) out.roots.push_back(e);
		}
		if (out.camera == entt::null) {
			const auto cameras = reg.view<scn::camera_component>();
			if (cameras.begin() != cameras.end()) out.camera = *cameras.begin();
		}
		return out;
	}

	struct laid_element
	{
		entt::entity entity;
		scn::ui_rect rect;
	};

	std::vector<laid_element> lay_out(const entt::registry& reg, entt::entity root, glm::vec2 root_size)
	{
		std::vector<laid_element> out;
		std::unordered_set<entt::entity> visited{ root };
		std::vector<std::pair<entt::entity, scn::ui_rect>> stack;
		const scn::ui_rect root_rect{ glm::vec2{ 0.f }, root_size };
		const auto push_children = [&](entt::entity parent, const scn::ui_rect& rect) {
			if (const auto* kids = reg.try_get<scn::children_component>(parent)) {
				for (auto it = kids->children.rbegin(); it != kids->children.rend(); ++it) stack.emplace_back(*it, rect);
			}
		};
		push_children(root, root_rect);
		while (!stack.empty()) {
			const auto [e, parent] = stack.back();
			stack.pop_back();
			// Another ui_root's tree belongs to that root, which is not laid out.
			if (!reg.valid(e) || !visited.insert(e).second || reg.all_of<scn::ui_root>(e)) continue;
			scn::ui_rect rect = parent;
			if (const auto* anchor = reg.try_get<scn::ui_anchor>(e)) {
				const glm::vec2 size = parent.max - parent.min;
				rect.min = parent.min + size * anchor->min + anchor->offset_min;
				rect.max = parent.min + size * anchor->max + anchor->offset_max;
				out.push_back({ e, rect });
			}
			push_children(e, rect);
		}
		return out;
	}

	void publish_problems(entt::registry& reg, std::vector<std::string> rows)
	{
		auto* problems = reg.ctx().find<scn::ui_layout_problems>();
		if (!problems && rows.empty()) return;
		if (problems && problems->rows == rows) return;
		for (const std::string& row : rows) {
			if (!problems || std::ranges::find(problems->rows, row) == problems->rows.end()) egLOG_WARN("ui", "layout: {}", row);
		}
		if (!problems) problems = &reg.ctx().emplace<scn::ui_layout_problems>();
		problems->rows = std::move(rows);
		++problems->generation;
	}

	void write_capture(entt::registry& reg, ui_layout_memory& memory, const std::vector<laid_element>& laid, glm::vec2 root_size,
		glm::ivec2 viewport_size)
	{
		inp::input_capture capture;
		const bool sized = viewport_size.x > 0 && viewport_size.y > 0 && root_size.x > 0.f && root_size.y > 0.f;
		const glm::vec2 to_px = sized ? glm::vec2{ viewport_size } / root_size : glm::vec2{ 0.f };
		for (const laid_element& element : laid) {
			const auto* takes = reg.try_get<scn::ui_capture>(element.entity);
			if (!takes) continue;
			capture.keyboard = capture.keyboard || takes->keyboard;
			if (!sized) continue;
			const glm::vec2 min = element.rect.min * to_px;
			const glm::vec2 max = element.rect.max * to_px;
			const glm::ivec4 region{ static_cast<int>(std::floor(min.x)), static_cast<int>(std::floor(min.y)),
				static_cast<int>(std::ceil(max.x)) - 1, static_cast<int>(std::ceil(max.y)) - 1 };
			if (region.z < region.x || region.w < region.y) continue;
			capture.regions.push_back(region);
		}
		if (capture.regions.empty() && !capture.keyboard && !memory.wrote_capture) return;
		reg.ctx().insert_or_assign(std::move(capture));
		memory.wrote_capture = true;
	}

	void clear_capture(entt::registry& reg, ui_layout_memory& memory)
	{
		if (!memory.wrote_capture) return;
		if (auto* capture = reg.ctx().find<inp::input_capture>()) {
			capture->regions.clear();
			capture->keyboard = false;
		}
		memory.wrote_capture = false;
	}

	void ui_layout_system(entt::registry& reg)
	{
		const world_order order = walk_world(reg);
		auto* memory = reg.ctx().find<ui_layout_memory>();
		if (order.roots.empty() && !memory) {
			publish_problems(reg, {});
			return;
		}
		if (!memory) memory = &reg.ctx().emplace<ui_layout_memory>();

		std::vector<std::string> rows;
		for (std::size_t i = 1; i < order.roots.size(); ++i) {
			rows.push_back(std::format("a second ui_root '{}': only one ui_root per world is laid out", node_name(reg, order.roots[i])));
		}
		const bool has_root = !order.roots.empty();
		if (has_root && order.camera == entt::null) rows.push_back("ui_root without a camera: the world has no camera_component");
		publish_problems(reg, std::move(rows));

		const bool laid_out = has_root && order.camera != entt::null;
		const glm::vec2 root_size = has_root ? reg.get<scn::ui_root>(order.roots.front()).size : glm::vec2{ -1.f };
		const glm::ivec2 viewport_size = laid_out ? reg.get<scn::camera_component>(order.camera).m_viewport.size : glm::ivec2{ -1 };

		std::vector<laid_element> laid;
		if (laid_out) laid = lay_out(reg, order.roots.front(), root_size);

		bool changed = root_size != memory->root_size || viewport_size != memory->viewport_size || laid.size() != memory->rects;
		std::vector<entt::entity> kept;
		kept.reserve(laid.size());
		for (const laid_element& element : laid) {
			kept.push_back(element.entity);
			const auto* current = reg.try_get<scn::ui_rect>(element.entity);
			if (current && *current == element.rect) continue;
			reg.emplace_or_replace<scn::ui_rect>(element.entity, element.rect);
			changed = true;
		}
		std::ranges::sort(kept);
		std::vector<entt::entity> stale;
		for (const entt::entity e : reg.view<scn::ui_rect>()) {
			if (!std::ranges::binary_search(kept, e)) stale.push_back(e);
		}
		if (!stale.empty()) {
			reg.remove<scn::ui_rect>(stale.begin(), stale.end());
			changed = true;
		}

		memory->root_size = root_size;
		memory->viewport_size = viewport_size;
		memory->rects = laid.size();
		if (changed) {
			auto* state = reg.ctx().find<scn::ui_layout_state>();
			if (!state) state = &reg.ctx().emplace<scn::ui_layout_state>();
			++state->generation;
		}

		if (laid_out) {
			write_capture(reg, *memory, laid, root_size, viewport_size);
		} else {
			clear_capture(reg, *memory);
		}
	}
}

void scn::assemble_ui_root(entt::registry& reg, entt::entity e, const ui_root_desc& desc, std::string_view)
{
	reg.emplace_or_replace<ui_root>(e, ui_root{ .size = desc.size });
}

void scn::assemble_ui_anchor(entt::registry& reg, entt::entity e, const ui_anchor_desc& desc, std::string_view)
{
	reg.emplace_or_replace<ui_anchor>(e, ui_anchor{ .min = desc.min, .max = desc.max, .offset_min = desc.offset_min,
		.offset_max = desc.offset_max, .pivot = desc.pivot });
}

void scn::assemble_ui_capture(entt::registry& reg, entt::entity e, const ui_capture_desc& desc, std::string_view)
{
	reg.emplace_or_replace<ui_capture>(e, ui_capture{ .keyboard = desc.keyboard });
}

float scn::ui_scale(float frame_height, float reference_height, float player_scale)
{
	if (reference_height <= 0.f) {
		ASSERT_FAIL("ui_scale: reference_height {} is not positive", reference_height);
		return player_scale;
	}
	return frame_height / reference_height * player_scale;
}

glm::vec2 scn::ui_root_size_for(glm::ivec2 viewport_px, float scale)
{
	if (scale <= 0.f) {
		ASSERT_FAIL("ui_root_size_for: scale {} is not positive", scale);
		return glm::vec2{ viewport_px };
	}
	return glm::vec2{ viewport_px } / scale;
}

void scn::init_ui_layout_system(ecs::system_factory& factory)
{
	factory.register_system<&ui_layout_system>("scn::ui_layout", { .phase = ecs::phase::post_update, .run_in_edit = true });
}
