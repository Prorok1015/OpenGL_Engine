#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/ui/scn_ui_state.h>
#include <snk/scene/ui/scn_ui_grid.h>
#include <snk/scene/ui/scn_ui_text_input.h>
#include "level/scn_prefab_spawning.h"
#include "scn_ui_rects.h"
#include <snk/common/engine_assert.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/mem_allocator.h>
#include <snk/input/inp_events.hpp>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/scn_time.h>
#include <entt/entt.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>
#include <format>
#include <memory_resource>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace
{
	using scn::detail::max_ui_depth;

	// What the previous run of the layout saw in this world, to tell a change from a repeat.
	struct ui_layout_memory
	{
		// NaN never compares equal: an invalid root size is remembered as a flag, not as its value.
		bool root_valid = false;
		glm::vec2 root_size{ 0.f };
		glm::ivec2 viewport_size{ -1 };
		std::size_t rects = 0;
		std::size_t clips = 0;
		// Only what this system wrote is cleared when the layout goes or the world is in Edit.
		bool wrote_capture = false;
		// The problems the rows were last made for: rows are formatted only when this changes.
		bool problems_known = false;
		std::vector<entt::entity> extra_roots;
		bool no_camera = false;
		bool bad_size = false;
		std::vector<entt::entity> transformed;
		entt::entity unplaced_area = entt::null;
		std::uint64_t grid_rows = 0;
		bool grid_without_system = false;
		bool text_without_system = false;
	};

	using world_order = scn::detail::ui_world_order;

	using scn::detail::ui_node_name;

	bool finite(glm::vec2 v)
	{
		return std::isfinite(v.x) && std::isfinite(v.y);
	}

	struct laid_element
	{
		entt::entity entity;
		scn::ui_rect rect;
		std::optional<scn::ui_clip_rect> clip;
	};

	struct laid_tree
	{
		std::pmr::vector<laid_element> elements{ ds::frame_allocator() };
		// Every node under a ui_clip, with a rect or without.
		std::pmr::vector<std::pair<entt::entity, scn::ui_clip_rect>> clips{ ds::frame_allocator() };
		// The scroll areas whose offset or max changes: written after the walk, which their observers must not disturb.
		std::pmr::vector<std::pair<entt::entity, scn::ui_scroll_area>> scrolled{ ds::frame_allocator() };
	};

	struct pending_element
	{
		entt::entity entity;
		scn::ui_rect parent;
		std::optional<scn::ui_clip_rect> clip;
		std::size_t depth;
	};

	// `outer` cut to `rect`. What is left keeps max >= min, so an empty clip is one value and not a new one every frame.
	scn::ui_clip_rect cut_clip(const std::optional<scn::ui_clip_rect>& outer, const scn::ui_rect& rect)
	{
		const glm::vec2 min = outer ? glm::max(outer->min, rect.min) : rect.min;
		const glm::vec2 max = outer ? glm::min(outer->max, rect.max) : rect.max;
		return { min, glm::max(min, max) };
	}

	scn::ui_scroll_area kept_in(scn::ui_scroll_area area, const scn::ui_rect& rect)
	{
		const glm::vec2 past = area.content - (rect.max - rect.min);
		for (int axis = 0; axis < 2; ++axis) {
			area.max[axis] = std::isfinite(past[axis]) ? std::max(past[axis], 0.f) : 0.f;
			area.offset[axis] = std::isfinite(area.offset[axis]) ? std::clamp(area.offset[axis], 0.f, area.max[axis]) : 0.f;
		}
		return area;
	}

	// An element whose rect is not finite gets none, and neither does its subtree.
	laid_tree lay_out(entt::registry& reg, entt::entity root, glm::vec2 root_size)
	{
		laid_tree out;
		out.elements.reserve(reg.view<scn::ui_anchor>().size());
		out.scrolled.reserve(reg.view<scn::ui_scroll_area>().size());
		if (!reg.view<scn::ui_clip>().empty()) out.clips.reserve(reg.view<scn::parent_component>().size());
		std::pmr::vector<pending_element> stack(ds::frame_allocator());
		stack.reserve(64);
		// Queued by despawn in this phase: gone before the frame is drawn, so they take no rect and catch no pointer.
		std::pmr::vector<entt::entity> leaving(ds::frame_allocator());
		if (const auto* queue = reg.ctx().find<scn::despawn_queue>(); queue && !queue->roots.empty()) {
			leaving.assign(queue->roots.begin(), queue->roots.end());
			std::ranges::sort(leaving);
		}
		const auto push_children = [&](entt::entity parent, const scn::ui_rect& rect, std::optional<scn::ui_clip_rect> clip, std::size_t depth) {
			if (depth >= max_ui_depth) return;
			if (reg.all_of<scn::ui_clip>(parent)) clip = cut_clip(clip, rect);
			scn::ui_rect content = rect;
			if (const auto* area = reg.try_get<scn::ui_scroll_area>(parent)) {
				const scn::ui_scroll_area kept = kept_in(*area, rect);
				if (kept.offset != area->offset || kept.max != area->max) out.scrolled.emplace_back(parent, kept);
				content = { rect.min - kept.offset, rect.max - kept.offset };
			}
			if (const auto* kids = reg.try_get<scn::children_component>(parent)) {
				for (auto it = kids->children.rbegin(); it != kids->children.rend(); ++it) stack.push_back({ *it, content, clip, depth });
			}
		};
		push_children(root, scn::ui_rect{ glm::vec2{ 0.f }, root_size }, std::nullopt, 1);
		while (!stack.empty()) {
			const pending_element next = stack.back();
			stack.pop_back();
			// Another ui_root's tree belongs to that root, which is not laid out.
			if (!reg.valid(next.entity) || reg.all_of<scn::ui_root>(next.entity)) continue;
			if (!leaving.empty() && std::ranges::binary_search(leaving, next.entity)) continue;
			scn::ui_rect rect = next.parent;
			if (const auto* anchor = reg.try_get<scn::ui_anchor>(next.entity)) {
				rect = scn::detail::anchored_rect(next.parent, *anchor);
				if (!finite(rect.min) || !finite(rect.max)) continue;
				out.elements.push_back({ next.entity, rect, next.clip });
			}
			if (next.clip) out.clips.emplace_back(next.entity, *next.clip);
			push_children(next.entity, rect, next.clip, next.depth + 1);
		}
		return out;
	}

	// Writes the elements' `Component` through `put` and takes it from every other entity; whether anything changed.
	template<class Component, class Put>
	bool write_derived(entt::registry& reg, std::span<const std::pair<entt::entity, Component>> wanted, const Put& put)
	{
		bool changed = false;
		for (const auto& [e, value] : wanted) {
			const auto* current = reg.try_get<Component>(e);
			if (current && *current == value) continue;
			put(e, value);
			changed = true;
		}
		// Every wanted entity holds one now, so any other is stale exactly when the counts differ.
		const auto held = reg.view<Component>();
		if (held.size() == wanted.size()) return changed;
		std::pmr::vector<entt::entity> kept(ds::frame_allocator());
		kept.reserve(wanted.size());
		for (const auto& [e, value] : wanted) kept.push_back(e);
		std::ranges::sort(kept);
		std::pmr::vector<entt::entity> stale(ds::frame_allocator());
		stale.reserve(held.size());
		for (const entt::entity e : held) {
			if (!std::ranges::binary_search(kept, e)) stale.push_back(e);
		}
		reg.remove<Component>(stale.begin(), stale.end());
		return true;
	}

	bool has_own_transform(const glm::mat4& local)
	{
		constexpr float tolerance = 1e-4f;
		for (int column = 0; column < 4; ++column) {
			for (int row = 0; row < 3; ++row) {
				if (std::abs(local[column][row] - (column == row ? 1.f : 0.f)) > tolerance) return true;
			}
		}
		return false;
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

	void update_problems(entt::registry& reg, ui_layout_memory& memory, const world_order& order, bool no_camera, bool bad_size,
		std::span<const entt::entity> transformed, entt::entity unplaced_area)
	{
		const auto* grids = reg.ctx().find<scn::detail::ui_grid_rows>();
		const std::uint64_t grid_rows = grids ? grids->generation : 0;
		const auto* run = reg.ctx().find<scn::world_run_mode>();
		const bool playing = run && (run->mode == ecs::run_mode::play || run->mode == ecs::run_mode::step);
		// Pause runs no grid system: what was so when the world last played still holds.
		const bool grid_without_system = playing ? !grids && !reg.view<scn::ui_grid>().empty() : memory.grid_without_system;
		const bool text_without_system = playing ? !reg.ctx().contains<scn::detail::ui_text_ran>() && !reg.view<scn::ui_text_input>().empty()
			: memory.text_without_system;
		const std::size_t extra = order.roots.empty() ? 0 : order.roots.size() - 1;
		const bool same = memory.problems_known && memory.no_camera == no_camera && memory.bad_size == bad_size
			&& std::ranges::equal(memory.extra_roots, std::span{ order.roots }.subspan(order.roots.empty() ? 0 : 1))
			&& std::ranges::equal(memory.transformed, transformed) && memory.unplaced_area == unplaced_area && memory.grid_rows == grid_rows
			&& memory.grid_without_system == grid_without_system && memory.text_without_system == text_without_system;
		if (same) return;
		memory.problems_known = true;
		memory.no_camera = no_camera;
		memory.bad_size = bad_size;
		memory.extra_roots.assign(order.roots.begin() + (order.roots.empty() ? 0 : 1), order.roots.end());
		memory.transformed.assign(transformed.begin(), transformed.end());
		memory.unplaced_area = unplaced_area;
		memory.grid_rows = grid_rows;
		memory.grid_without_system = grid_without_system;
		memory.text_without_system = text_without_system;

		std::vector<std::string> rows;
		rows.reserve(extra + 6 + (grids ? grids->rows.size() : 0));
		for (const entt::entity root : memory.extra_roots) {
			rows.push_back(std::format("a second ui_root '{}': only one ui_root per world is laid out", ui_node_name(reg, root)));
		}
		if (no_camera) rows.push_back("ui_root without a camera: the world's node tree has no camera_component");
		if (bad_size) {
			rows.push_back(std::format("ui_root '{}' size is not positive: nothing is laid out", ui_node_name(reg, order.roots.front())));
		}
		if (!transformed.empty()) {
			std::string row = std::format("position, rotation and scale of UI element '{}' do not move what it draws: the layout places it by its ui_anchor",
				ui_node_name(reg, transformed.front()));
			if (transformed.size() > 1) row += std::format(" (and {} more)", transformed.size() - 1);
			rows.push_back(std::move(row));
		}
		if (unplaced_area != entt::null) {
			rows.push_back(std::format("ui_scroll_area '{}' has no ui_anchor: the pointer does not scroll it", ui_node_name(reg, unplaced_area)));
		}
		if (text_without_system) rows.push_back("the world has a ui_text_input but not the system 'scn::ui_text_input': its fields take no text");
		if (grid_without_system) rows.push_back("the world has a ui_grid but not the system 'scn::ui_grid': its grids stay empty");
		if (grids) rows.insert(rows.end(), grids->rows.begin(), grids->rows.end());
		publish_problems(reg, std::move(rows));
	}

	// Takes the pointer: an element with a ui_capture, and a container that has somewhere to scroll, so the wheel over it
	// does not reach the world below.
	bool takes_capture_region(const entt::registry& reg, entt::entity e)
	{
		if (reg.all_of<scn::ui_capture>(e)) return true;
		if (const auto* area = reg.try_get<scn::ui_scroll_area>(e); area && (area->max.x > 0.f || area->max.y > 0.f)) return true;
		const auto* scroll = reg.try_get<scn::ui_scroll>(e);
		return scroll && scroll->max > 0.f;
	}

	void write_capture(entt::registry& reg, ui_layout_memory& memory, std::span<const laid_element> laid, scn::detail::ui_view view,
		glm::ivec2 viewport_size)
	{
		if (!memory.wrote_capture
			&& std::ranges::none_of(laid, [&](const laid_element& element) { return takes_capture_region(reg, element.entity); })) {
			return;
		}
		auto* capture = reg.ctx().find<inp::input_capture>();
		if (!capture) capture = &reg.ctx().emplace<inp::input_capture>();
		capture->regions.clear();
		capture->keyboard = false;
		memory.wrote_capture = true;
		const bool sized = viewport_size.x > 0 && viewport_size.y > 0;
		const glm::vec2 to_px = sized ? glm::vec2{ viewport_size } / view.size : glm::vec2{ 0.f };
		for (const laid_element& element : laid) {
			if (!takes_capture_region(reg, element.entity)) continue;
			const auto* takes = reg.try_get<scn::ui_capture>(element.entity);
			capture->keyboard = capture->keyboard
				|| (takes && takes->keyboard && !scn::ui_states_of(reg, element.entity).has(scn::ui_state_flag::disabled));
			if (!sized) continue;
			if (element.clip && cut_clip(element.clip, element.rect).empty()) continue;
			glm::ivec4 region{ glm::ivec2{ glm::floor((element.rect.min - view.origin) * to_px) },
				glm::ivec2{ glm::ceil((element.rect.max - view.origin) * to_px) } - 1 };
			if (element.clip) {
				// The scissor's own pixels, those whose centres are inside: one it cuts away does not take the pointer.
				const glm::ivec2 first{ glm::ceil((element.clip->min - view.origin) * to_px - 0.5f) };
				const glm::ivec2 last = glm::ivec2{ glm::ceil((element.clip->max - view.origin) * to_px - 0.5f) } - 1;
				region = { glm::max(glm::ivec2{ region }, first), glm::min(glm::ivec2{ region.z, region.w }, last) };
			}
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
		const auto* grids = reg.ctx().find<scn::detail::ui_grid_rows>();
		const bool grid_problems = grids && !grids->rows.empty();
		if (!memory && !grid_problems && reg.view<scn::ui_root>().empty()) return;
		const world_order order = scn::detail::walk_ui_world(reg);
		if (!memory && !grid_problems && order.roots.empty()) return;
		if (!memory) memory = &reg.ctx().emplace<ui_layout_memory>();

		const bool has_root = !order.roots.empty();
		const bool has_camera = order.camera != entt::null;
		const glm::vec2 root_size = has_root ? reg.get<scn::ui_root>(order.roots.front()).size : glm::vec2{ 0.f };
		const bool root_valid = has_root && finite(root_size) && root_size.x > 0.f && root_size.y > 0.f;

		const auto base = scn::detail::ui_layout_base_of(reg, order);
		const bool laid_out = base.has_value();
		const glm::ivec2 viewport_size = laid_out ? reg.get<scn::camera_component>(order.camera).m_viewport.size : glm::ivec2{ -1 };

		laid_tree tree;
		if (laid_out) tree = lay_out(reg, base->root, base->size);
		// The offset and the max alone: an observer of an earlier area may have written the rest, or removed this one.
		for (const auto& [area, kept] : tree.scrolled) {
			if (!reg.valid(area) || !reg.all_of<scn::ui_scroll_area>(area)) continue;
			reg.patch<scn::ui_scroll_area>(area, [&kept](scn::ui_scroll_area& now) {
				now.offset = kept.offset;
				now.max = kept.max;
			});
		}
		const std::pmr::vector<laid_element>& laid = tree.elements;

		std::pmr::vector<std::pair<entt::entity, scn::ui_rect>> rects(ds::frame_allocator());
		std::pmr::vector<entt::entity> transformed(ds::frame_allocator());
		rects.reserve(laid.size());
		transformed.reserve(laid.size());
		for (const laid_element& element : laid) {
			rects.emplace_back(element.entity, element.rect);
			const auto* own = reg.any_of<scn::ui_image, scn::text_component>(element.entity) ? reg.try_get<scn::local_transform>(element.entity) : nullptr;
			if (own && has_own_transform(own->local)) transformed.push_back(element.entity);
		}
		entt::entity unplaced_area = entt::null;
		for (const entt::entity area : reg.view<scn::ui_scroll_area>()) {
			if (!reg.all_of<scn::ui_anchor>(area)) unplaced_area = area;
		}
		update_problems(reg, *memory, order, has_root && !has_camera, has_root && !root_valid, transformed, unplaced_area);

		bool changed = root_valid != memory->root_valid || (root_valid && root_size != memory->root_size)
			|| viewport_size != memory->viewport_size || rects.size() != memory->rects || tree.clips.size() != memory->clips;
		changed = write_derived<scn::ui_rect>(reg, rects,
			[&](entt::entity e, const scn::ui_rect& rect) { reg.emplace_or_replace<scn::ui_rect>(e, rect); }) || changed;
		changed = write_derived<scn::ui_clip_rect>(reg, tree.clips,
			[&](entt::entity e, const scn::ui_clip_rect& clip) { reg.emplace_or_replace<scn::ui_clip_rect>(e, clip); }) || changed;

		memory->root_valid = root_valid;
		memory->root_size = root_valid ? root_size : glm::vec2{ 0.f };
		memory->viewport_size = viewport_size;
		memory->rects = rects.size();
		memory->clips = tree.clips.size();
		if (changed) {
			auto* state = reg.ctx().find<scn::ui_layout_state>();
			if (!state) state = &reg.ctx().emplace<scn::ui_layout_state>();
			++state->generation;
			for (auto [e, camera, view] : reg.view<const scn::camera_component, scn::camera_pipeline>().each()) view.redraw = true;
		}

		// Edit only previews the layout: the Scene View draws and routes no input to the world (UI_SURFACES 5.3).
		const auto* run = reg.ctx().find<scn::world_run_mode>();
		const bool edit = run && run->mode == ecs::run_mode::edit;
		if (laid_out && !edit) {
			write_capture(reg, *memory, laid, scn::detail::ui_view_of(reg, order.camera, root_size), viewport_size);
		} else {
			clear_capture(reg, *memory);
		}
	}
}

scn::detail::ui_world_order scn::detail::walk_ui_world(entt::registry& reg)
{
	ui_world_order out;
	out.roots.reserve(4);
	std::pmr::vector<std::pair<entt::entity, std::size_t>> stack(ds::frame_allocator());
	stack.reserve(64);
	for (const entt::entity world_root : reg.view<world_root_component>()) stack.emplace_back(world_root, 0);
	std::reverse(stack.begin(), stack.end());
	while (!stack.empty()) {
		const auto [e, depth] = stack.back();
		stack.pop_back();
		if (!reg.valid(e)) continue;
		++out.nodes;
		if (reg.all_of<ui_root>(e)) out.roots.push_back(e);
		if (out.camera == entt::null && reg.all_of<camera_component>(e)) out.camera = e;
		if (depth + 1 >= max_ui_depth) continue;
		if (const auto* kids = reg.try_get<children_component>(e)) {
			for (auto it = kids->children.rbegin(); it != kids->children.rend(); ++it) stack.emplace_back(*it, depth + 1);
		}
	}
	return out;
}

scn::detail::ui_view scn::detail::ui_view_of(const entt::registry& reg, entt::entity camera, glm::vec2 root_size)
{
	const auto* drawn = reg.try_get<camera_pipeline>(camera);
	const auto* shown = reg.try_get<camera_component>(camera);
	if (drawn && drawn->rect && has_area(*drawn->rect) && shown && shown->projection == camera_projection::ortho) {
		return { { drawn->rect->left, drawn->rect->top }, { drawn->rect->right - drawn->rect->left, drawn->rect->bottom - drawn->rect->top } };
	}
	return { glm::vec2{ 0.f }, root_size };
}

std::optional<scn::detail::ui_layout_base> scn::detail::ui_layout_base_of(const entt::registry& reg, const ui_world_order& order)
{
	if (order.roots.empty() || order.camera == entt::null) return std::nullopt;
	const glm::vec2 size = reg.get<ui_root>(order.roots.front()).size;
	if (!finite(size) || size.x <= 0.f || size.y <= 0.f) return std::nullopt;
	return ui_layout_base{ order.roots.front(), size };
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
	reg.emplace_or_replace<ui_capture>(e, ui_capture{ .keyboard = desc.keyboard, .disabled = desc.disabled, .focusable = desc.focusable,
		.draggable = desc.draggable });
}

void scn::assemble_ui_clip(entt::registry& reg, entt::entity e, const ui_clip_desc&, std::string_view)
{
	reg.emplace_or_replace<ui_clip>(e);
}

void scn::assemble_ui_image(entt::registry& reg, entt::entity e, const ui_image_desc& desc, std::string_view)
{
	reg.emplace_or_replace<ui_image>(e, ui_image{ .texture = desc.texture, .uv_rect = desc.uv_rect, .color = desc.color,
		.border = desc.border, .uv_border = desc.uv_border, .premultiplied = desc.premultiplied, .size = desc.size });
}

bool scn::ui_scroll_area_to(entt::registry& reg, entt::entity area, glm::vec2 point)
{
	if (!reg.valid(area) || !finite(point)) return false;
	const auto* now = reg.try_get<ui_scroll_area>(area);
	const auto* rect = reg.try_get<ui_rect>(area);
	if (!now || !rect) return false;
	ui_scroll_area next = *now;
	next.offset = point - (rect->max - rect->min) * 0.5f;
	next = kept_in(next, *rect);
	if (next.offset != now->offset || next.max != now->max) reg.replace<ui_scroll_area>(area, next);
	return true;
}

void scn::assemble_ui_scroll_area(entt::registry& reg, entt::entity e, const ui_scroll_area_desc& desc, std::string_view)
{
	// A reload of the desc leaves the player where they scrolled to.
	const auto* before = reg.try_get<ui_scroll_area>(e);
	reg.emplace_or_replace<ui_scroll_area>(e, ui_scroll_area{ .content = desc.content, .offset = before ? before->offset : glm::vec2{ 0.f } });
}

glm::mat4 scn::ui_element_matrix(const ui_rect& rect)
{
	return glm::translate(glm::mat4{ 1.f }, glm::vec3{ rect.min.x, -rect.min.y, 0.f });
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
