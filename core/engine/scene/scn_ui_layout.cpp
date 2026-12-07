#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/common/engine_assert.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/mem_allocator.h>
#include <snk/input/inp_events.hpp>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_time.h>
#include <entt/entt.hpp>
#include <algorithm>
#include <cmath>
#include <format>
#include <memory_resource>
#include <span>
#include <utility>
#include <vector>

namespace
{
	// Children lists form a tree; a deeper or cyclic one stops here instead of a visited set per frame.
	constexpr std::size_t max_depth = 64;

	// What the previous run of the layout saw in this world, to tell a change from a repeat.
	struct ui_layout_memory
	{
		// NaN never compares equal: an invalid root size is remembered as a flag, not as its value.
		bool root_valid = false;
		glm::vec2 root_size{ 0.f };
		glm::ivec2 viewport_size{ -1 };
		std::size_t rects = 0;
		// Only what this system wrote is cleared when the layout goes or the world is in Edit.
		bool wrote_capture = false;
		// The problems the rows were last made for: rows are formatted only when this changes.
		bool problems_known = false;
		std::vector<entt::entity> extra_roots;
		bool no_camera = false;
		bool bad_size = false;
	};

	struct world_order
	{
		std::pmr::vector<entt::entity> roots{ ds::frame_allocator() };
		entt::entity camera = entt::null;
	};

	std::string node_name(const entt::registry& reg, entt::entity e)
	{
		if (const auto* named = reg.try_get<scn::name_component>(e); named && !named->name.empty()) return named->name;
		return std::format("entity {}", entt::to_integral(e));
	}

	bool finite(glm::vec2 v)
	{
		return std::isfinite(v.x) && std::isfinite(v.y);
	}

	// The ui_roots and the first camera in node order: depth first from the world's roots, children in their order. Only
	// the node tree counts: the editor's camera is a parentless entity in the same world.
	world_order walk_world(entt::registry& reg)
	{
		world_order out;
		out.roots.reserve(4);
		std::pmr::vector<std::pair<entt::entity, std::size_t>> stack(ds::frame_allocator());
		stack.reserve(64);
		for (const entt::entity world_root : reg.view<scn::world_root_component>()) stack.emplace_back(world_root, 0);
		std::reverse(stack.begin(), stack.end());
		while (!stack.empty()) {
			const auto [e, depth] = stack.back();
			stack.pop_back();
			if (!reg.valid(e)) continue;
			if (reg.all_of<scn::ui_root>(e)) out.roots.push_back(e);
			if (out.camera == entt::null && reg.all_of<scn::camera_component>(e)) out.camera = e;
			if (depth + 1 >= max_depth) continue;
			if (const auto* kids = reg.try_get<scn::children_component>(e)) {
				for (auto it = kids->children.rbegin(); it != kids->children.rend(); ++it) stack.emplace_back(*it, depth + 1);
			}
		}
		return out;
	}

	struct laid_element
	{
		entt::entity entity;
		scn::ui_rect rect;
	};

	struct pending_element
	{
		entt::entity entity;
		scn::ui_rect parent;
		std::size_t depth;
	};

	// An element whose rect is not finite gets none, and neither does its subtree.
	std::pmr::vector<laid_element> lay_out(entt::registry& reg, entt::entity root, glm::vec2 root_size)
	{
		std::pmr::vector<laid_element> out(ds::frame_allocator());
		out.reserve(reg.view<scn::ui_anchor>().size());
		std::pmr::vector<pending_element> stack(ds::frame_allocator());
		stack.reserve(64);
		const auto push_children = [&](entt::entity parent, const scn::ui_rect& rect, std::size_t depth) {
			if (depth >= max_depth) return;
			if (const auto* kids = reg.try_get<scn::children_component>(parent)) {
				for (auto it = kids->children.rbegin(); it != kids->children.rend(); ++it) stack.push_back({ *it, rect, depth });
			}
		};
		push_children(root, scn::ui_rect{ glm::vec2{ 0.f }, root_size }, 1);
		while (!stack.empty()) {
			const pending_element next = stack.back();
			stack.pop_back();
			// Another ui_root's tree belongs to that root, which is not laid out.
			if (!reg.valid(next.entity) || reg.all_of<scn::ui_root>(next.entity)) continue;
			scn::ui_rect rect = next.parent;
			if (const auto* anchor = reg.try_get<scn::ui_anchor>(next.entity)) {
				const glm::vec2 size = next.parent.max - next.parent.min;
				rect.min = next.parent.min + size * anchor->min + anchor->offset_min;
				rect.max = next.parent.min + size * anchor->max + anchor->offset_max;
				if (!finite(rect.min) || !finite(rect.max)) continue;
				out.push_back({ next.entity, rect });
			}
			push_children(next.entity, rect, next.depth + 1);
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

	void update_problems(entt::registry& reg, ui_layout_memory& memory, const world_order& order, bool no_camera, bool bad_size)
	{
		const std::size_t extra = order.roots.empty() ? 0 : order.roots.size() - 1;
		const bool same = memory.problems_known && memory.no_camera == no_camera && memory.bad_size == bad_size
			&& std::ranges::equal(memory.extra_roots, std::span{ order.roots }.subspan(order.roots.empty() ? 0 : 1));
		if (same) return;
		memory.problems_known = true;
		memory.no_camera = no_camera;
		memory.bad_size = bad_size;
		memory.extra_roots.assign(order.roots.begin() + (order.roots.empty() ? 0 : 1), order.roots.end());

		std::vector<std::string> rows;
		rows.reserve(extra + 2);
		for (const entt::entity root : memory.extra_roots) {
			rows.push_back(std::format("a second ui_root '{}': only one ui_root per world is laid out", node_name(reg, root)));
		}
		if (no_camera) rows.push_back("ui_root without a camera: the world's node tree has no camera_component");
		if (bad_size) {
			rows.push_back(std::format("ui_root '{}' size is not positive: nothing is laid out", node_name(reg, order.roots.front())));
		}
		publish_problems(reg, std::move(rows));
	}

	void write_capture(entt::registry& reg, ui_layout_memory& memory, std::span<const laid_element> laid, glm::vec2 root_size,
		glm::ivec2 viewport_size)
	{
		if (!memory.wrote_capture
			&& std::ranges::none_of(laid, [&](const laid_element& element) { return reg.all_of<scn::ui_capture>(element.entity); })) {
			return;
		}
		auto* capture = reg.ctx().find<inp::input_capture>();
		if (!capture) capture = &reg.ctx().emplace<inp::input_capture>();
		capture->regions.clear();
		capture->keyboard = false;
		memory.wrote_capture = true;
		const bool sized = viewport_size.x > 0 && viewport_size.y > 0;
		const glm::vec2 to_px = sized ? glm::vec2{ viewport_size } / root_size : glm::vec2{ 0.f };
		for (const laid_element& element : laid) {
			const auto* takes = reg.try_get<scn::ui_capture>(element.entity);
			if (!takes) continue;
			capture->keyboard = capture->keyboard || takes->keyboard;
			if (!sized) continue;
			const glm::vec2 min = element.rect.min * to_px;
			const glm::vec2 max = element.rect.max * to_px;
			const glm::ivec4 region{ static_cast<int>(std::floor(min.x)), static_cast<int>(std::floor(min.y)),
				static_cast<int>(std::ceil(max.x)) - 1, static_cast<int>(std::ceil(max.y)) - 1 };
			if (region.z < region.x || region.w < region.y) continue;
			capture->regions.push_back(region);
		}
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
		auto* memory = reg.ctx().find<ui_layout_memory>();
		if (!memory && reg.view<scn::ui_root>().empty()) return;
		const world_order order = walk_world(reg);
		if (!memory && order.roots.empty()) return;
		if (!memory) memory = &reg.ctx().emplace<ui_layout_memory>();

		const bool has_root = !order.roots.empty();
		const bool has_camera = order.camera != entt::null;
		const glm::vec2 root_size = has_root ? reg.get<scn::ui_root>(order.roots.front()).size : glm::vec2{ 0.f };
		const bool root_valid = has_root && finite(root_size) && root_size.x > 0.f && root_size.y > 0.f;
		update_problems(reg, *memory, order, has_root && !has_camera, has_root && !root_valid);

		const bool laid_out = root_valid && has_camera;
		const glm::ivec2 viewport_size = laid_out ? reg.get<scn::camera_component>(order.camera).m_viewport.size : glm::ivec2{ -1 };

		std::pmr::vector<laid_element> laid(ds::frame_allocator());
		if (laid_out) laid = lay_out(reg, order.roots.front(), root_size);

		bool changed = root_valid != memory->root_valid || (root_valid && root_size != memory->root_size)
			|| viewport_size != memory->viewport_size || laid.size() != memory->rects;
		for (const laid_element& element : laid) {
			const auto* current = reg.try_get<scn::ui_rect>(element.entity);
			if (current && *current == element.rect) continue;
			reg.emplace_or_replace<scn::ui_rect>(element.entity, element.rect);
			changed = true;
		}
		// Every laid element holds a rect now, so any other rect is stale exactly when the counts differ.
		const auto rects = reg.view<scn::ui_rect>();
		if (rects.size() != laid.size()) {
			std::pmr::vector<entt::entity> kept(ds::frame_allocator());
			kept.reserve(laid.size());
			for (const laid_element& element : laid) kept.push_back(element.entity);
			std::ranges::sort(kept);
			std::pmr::vector<entt::entity> stale(ds::frame_allocator());
			stale.reserve(rects.size());
			for (const entt::entity e : rects) {
				if (!std::ranges::binary_search(kept, e)) stale.push_back(e);
			}
			reg.remove<scn::ui_rect>(stale.begin(), stale.end());
			changed = true;
		}

		memory->root_valid = root_valid;
		memory->root_size = root_valid ? root_size : glm::vec2{ 0.f };
		memory->viewport_size = viewport_size;
		memory->rects = laid.size();
		if (changed) {
			auto* state = reg.ctx().find<scn::ui_layout_state>();
			if (!state) state = &reg.ctx().emplace<scn::ui_layout_state>();
			++state->generation;
		}

		// Edit only previews the layout: the Scene View draws and routes no input to the world (UI_SURFACES 5.3).
		const auto* run = reg.ctx().find<scn::world_run_mode>();
		const bool edit = run && run->mode == ecs::run_mode::edit;
		if (laid_out && !edit) {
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
