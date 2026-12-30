#include <snk/scene/ui/scn_ui_grid.h>
#include "level/scn_prefab_spawning.h"
#include "scn_ui_rects.h"
#include <snk/common/logger/engine_log.h>
#include <snk/common/mem_allocator.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/level/scn_prefab_spawn.h>
#include <snk/scene/scn_ecs_assembler.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_tween.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <entt/entt.hpp>
#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <memory_resource>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{
	// Rows kept above and below the visible ones: their pictures load before they show.
	constexpr std::int64_t k_spare_rows = 1;
	// The elements one grid may have: a tiny item_size must not spawn thousands of prefabs.
	constexpr std::int64_t k_max_elements = 1024;

	enum class grid_problem : std::uint8_t
	{
		none,
		no_layout,
		bad_size,
		negative,
		too_many,
		no_prefab,
		prefab_failed,
		recursive,
	};

	struct grid_state
	{
		grid_problem problem = grid_problem::none;
		bool known = false;
		// The component as the elements were last made for. Kept here, so an unchanged grid copies no tag.
		scn::ui_grid seen;
		// The author changed a field: the elements come down to what the grid needs now. A container that changes its size
		// leaves them, or an animated one would spawn and remove them all the time.
		bool trim = false;
		// Elements that were there when the grid was first seen (a restored snapshot): the game was not told of them yet.
		std::vector<entt::entity> untold;
	};

	struct item_prefab
	{
		res::res_handle<scn::prefab_desc> handle;
		// The file changed since the handle was taken.
		bool stale = false;
		// It loaded and could not be built: not tried again before the file changes.
		bool refused = false;
		bool used = false;
	};

	// World ctx, not saved: a world restored from a snapshot has none, so its elements are filled again.
	class ui_grid_memory
	{
	public:
		ui_grid_memory() = default;
		~ui_grid_memory()
		{
			if (!m_resources) return;
			for (const auto& [tag, prefab] : m_prefabs) m_resources->unwatch(tag, this);
		}
		ui_grid_memory(const ui_grid_memory&) = delete;
		ui_grid_memory& operator=(const ui_grid_memory&) = delete;

		item_prefab& prefab(res::resource_system& resources, const res::tag& tag)
		{
			m_resources = &resources;
			auto found = m_prefabs.find(tag);
			const bool added = found == m_prefabs.end();
			if (added) found = m_prefabs.try_emplace(tag).first;
			item_prefab& prefab = found->second;
			if (added) {
				resources.watch(tag, this, [this, tag](const res::tag&) {
					if (const auto changed = m_prefabs.find(tag); changed != m_prefabs.end()) changed->second.stale = true;
				});
			}
			if (added || prefab.stale) {
				prefab.handle = resources.require<scn::prefab_desc>(tag);
				prefab.stale = false;
				prefab.refused = false;
			}
			prefab.used = true;
			return prefab;
		}

		// Lets go of the prefabs no grid asked for since the last call.
		void drop_unused_prefabs()
		{
			std::erase_if(m_prefabs, [this](auto& entry) {
				if (std::exchange(entry.second.used, false)) return false;
				m_resources->unwatch(entry.first, this);
				return true;
			});
		}

		std::unordered_map<entt::entity, grid_state> grids;

	private:
		res::resource_system* m_resources = nullptr;
		std::unordered_map<res::tag, item_prefab> m_prefabs;
	};

	bool finite(glm::vec2 v)
	{
		return std::isfinite(v.x) && std::isfinite(v.y);
	}

	// A double past the floats is the furthest float.
	float to_float(double value)
	{
		constexpr double limit = std::numeric_limits<float>::max();
		return static_cast<float>(std::clamp(value, -limit, limit));
	}

	// The rect the layout of this frame is about to give the node: its ui_rect is the last frame's, and a container that was
	// just made or resized has to get its elements now. None: the layout does not reach it. No area where an anchor is not finite.
	std::optional<scn::ui_rect> rect_from_anchors(const entt::registry& reg, entt::entity node, const scn::detail::ui_layout_base& base)
	{
		std::pmr::vector<const scn::ui_anchor*> anchors(ds::frame_allocator());
		anchors.reserve(scn::detail::max_ui_depth);
		entt::entity at = node;
		for (std::size_t depth = 0; depth < scn::detail::max_ui_depth; ++depth) {
			if (reg.all_of<scn::ui_root>(at)) {
				if (at != base.root) return std::nullopt;
				scn::ui_rect rect{ glm::vec2{ 0.f }, base.size };
				for (auto anchor = anchors.rbegin(); anchor != anchors.rend(); ++anchor) {
					rect = scn::detail::anchored_rect(rect, **anchor);
					if (!finite(rect.min) || !finite(rect.max)) return scn::ui_rect{};
				}
				return rect;
			}
			if (const auto* anchor = reg.try_get<scn::ui_anchor>(at)) anchors.push_back(anchor);
			const auto* parent = reg.try_get<scn::parent_component>(at);
			if (!parent || !reg.valid(parent->parent)) break;
			at = parent->parent;
		}
		return std::nullopt;
	}

	// Where the items of a grid are in its container. 64 bits: count is whatever a file says.
	struct grid_metrics
	{
		glm::vec2 container{ 0.f };
		glm::vec2 pitch{ 0.f };
		std::int64_t columns = 1;
		float max_scroll = 0.f;
	};

	grid_problem data_problem(const scn::ui_grid& grid)
	{
		const glm::vec2 pitch = grid.item_size + grid.spacing;
		if (!finite(grid.item_size) || !finite(grid.spacing) || !finite(pitch)) return grid_problem::bad_size;
		if (grid.item_size.x <= 0.f || grid.item_size.y <= 0.f || pitch.x <= 0.f || pitch.y <= 0.f) return grid_problem::bad_size;
		return grid.count < 0 || grid.columns < 0 ? grid_problem::negative : grid_problem::none;
	}

	// None for a container with no area. The grid's data is good (data_problem).
	std::optional<grid_metrics> metrics_of(const scn::ui_grid& grid, const scn::ui_rect& rect)
	{
		grid_metrics out;
		out.container = rect.max - rect.min;
		if (!finite(out.container) || out.container.x <= 0.f || out.container.y <= 0.f) return std::nullopt;
		out.pitch = grid.item_size + grid.spacing;
		const double fit = std::floor((static_cast<double>(out.container.x) + grid.spacing.x) / out.pitch.x);
		out.columns = grid.columns > 0 ? grid.columns : static_cast<std::int64_t>(std::clamp(fit, 1.0, static_cast<double>(k_max_elements)));
		const std::int64_t rows = (grid.count + out.columns - 1) / out.columns;
		const double height = static_cast<double>(rows) * out.pitch.y - (rows > 0 ? grid.spacing.y : 0.f);
		out.max_scroll = to_float(std::max(0.0, height - out.container.y));
		return out;
	}

	struct item_window
	{
		std::int64_t first = 0;
		std::int64_t size = 0;
		bool cut = false;
	};

	// The consecutive items the elements show: the visible rows and the spare ones, or all of `live` elements when there are
	// more, so a container that shrank and grew again spawns nothing.
	item_window window_of(const scn::ui_grid& grid, const grid_metrics& metrics, float offset, std::int64_t live)
	{
		const double visible = std::ceil(static_cast<double>(metrics.container.y) / metrics.pitch.y) + 1.0 + 2.0 * k_spare_rows;
		const std::int64_t rows = static_cast<std::int64_t>(std::min(visible, static_cast<double>(grid.count) + 1.0));
		const std::int64_t wanted = std::min<std::int64_t>(rows * std::min<std::int64_t>(metrics.columns, grid.count), grid.count);
		item_window out;
		out.cut = wanted > k_max_elements;
		out.size = std::min({ std::max(wanted, live), std::int64_t{ grid.count }, k_max_elements });
		const auto row = static_cast<std::int64_t>(std::min(std::floor(static_cast<double>(offset) / metrics.pitch.y), static_cast<double>(grid.count)));
		out.first = std::clamp<std::int64_t>((row - k_spare_rows) * metrics.columns, 0, grid.count - out.size);
		return out;
	}

	scn::ui_anchor place_of(const scn::ui_grid& grid, const grid_metrics& metrics, float offset, std::int64_t index)
	{
		const glm::vec2 min{ to_float(static_cast<double>(index % metrics.columns) * metrics.pitch.x),
			to_float(static_cast<double>(index / metrics.columns) * metrics.pitch.y - offset) };
		return scn::ui_anchor{ .offset_min = min, .offset_max = min + grid.item_size };
	}

	bool builds_itself(const entt::registry& reg, entt::entity grid, const res::tag& prefab)
	{
		entt::entity at = grid;
		for (std::size_t depth = 0; depth < scn::detail::max_ui_depth && reg.valid(at); ++depth) {
			if (const auto* instance = reg.try_get<scn::prefab_instance>(at); instance && instance->source_prefab == prefab) return true;
			const auto* parent = reg.try_get<scn::parent_component>(at);
			if (!parent) break;
			at = parent->parent;
		}
		return false;
	}

	// The children are copied: ending a tween may remove a component, and an observer of that is the game's.
	void cancel_tweens_below(entt::registry& reg, entt::entity e, std::size_t depth = 0)
	{
		if (!reg.valid(e) || depth >= scn::detail::max_ui_depth) return;
		scn::cancel_tweens(reg, e);
		const auto* found = reg.valid(e) ? reg.try_get<scn::children_component>(e) : nullptr;
		if (!found) return;
		const std::pmr::vector<entt::entity> kids(found->children.begin(), found->children.end(), ds::frame_allocator());
		for (const entt::entity kid : kids) cancel_tweens_below(reg, kid, depth + 1);
	}

	struct grid_result
	{
		grid_problem problem = grid_problem::none;
		// False: something the game's observers did changed the grid, so what is left to do has to be worked out again.
		bool done = true;
	};

	// What the registry holds is looked up again after every write: an observer of what is written here may change the grid,
	// remove an element or the grid itself, or make entities.
	class grid_update
	{
	public:
		grid_update(entt::registry& reg, ui_grid_memory& memory, const std::optional<scn::detail::ui_layout_base>& base, entt::entity grid,
			grid_state& state)
			: m_reg(reg), m_memory(memory), m_base(base), m_entity(grid), m_state(state), m_grid(state.seen)
		{
		}

		grid_result run()
		{
			take_grid();
			if (const grid_problem bad = data_problem(m_grid); bad != grid_problem::none) return empty(bad);
			const auto rect = m_base && m_reg.valid(m_base->root) ? rect_from_anchors(m_reg, m_entity, *m_base) : std::nullopt;
			if (!rect) return empty(grid_problem::no_layout);
			item_prefab* prefab = nullptr;
			const grid_problem without = find_prefab(prefab);
			const auto metrics = metrics_of(m_grid, *rect);
			if (!metrics) return empty(without);

			const auto* scroll = m_reg.try_get<scn::ui_scroll>(m_entity);
			const float asked = scroll && std::isfinite(scroll->offset) ? scroll->offset : 0.f;
			const scn::ui_scroll kept{ std::clamp(asked, 0.f, metrics->max_scroll), metrics->max_scroll };
			if (!scroll || *scroll != kept) {
				m_reg.emplace_or_replace<scn::ui_scroll>(m_entity, kept);
				if (!intact()) return { grid_problem::none, false };
			}

			collect_elements();
			const item_window window = window_of(m_grid, *metrics, kept.offset, m_state.trim ? 0 : static_cast<std::int64_t>(m_elements.size()));
			const bool done = show(window, *metrics, kept.offset, prefab);
			if (done) m_state.trim = false;
			return { without != grid_problem::none ? without : window.cut ? grid_problem::too_many : grid_problem::none, done };
		}

	private:
		bool intact() const
		{
			if (!m_reg.valid(m_entity)) return false;
			const auto* now = m_reg.try_get<scn::ui_grid>(m_entity);
			return now && *now == m_grid;
		}

		void take_grid()
		{
			const auto& now = m_reg.get<scn::ui_grid>(m_entity);
			if (!m_state.known) {
				m_state.known = true;
				m_state.seen = now;
				collect_elements();
				m_state.untold.assign(m_elements.begin(), m_elements.end());
				return;
			}
			if (m_state.seen == now) return;
			const bool other_prefab = m_state.seen.item_prefab != now.item_prefab;
			m_state.seen = now;
			m_state.trim = true;
			if (other_prefab) empty(grid_problem::none);
		}

		void collect_elements()
		{
			m_elements.clear();
			const auto* kids = m_reg.try_get<scn::children_component>(m_entity);
			if (!kids) return;
			const auto* leaving = m_reg.ctx().find<scn::despawn_queue>();
			m_elements.reserve(kids->children.size());
			for (const entt::entity e : kids->children) {
				if (!m_reg.valid(e) || !m_reg.all_of<scn::ui_item>(e)) continue;
				if (leaving && std::ranges::find(leaving->roots, e) != leaving->roots.end()) continue;
				m_elements.push_back(e);
			}
		}

		grid_result empty(grid_problem problem)
		{
			collect_elements();
			for (const entt::entity e : m_elements) scn::despawn(m_reg, e);
			m_elements.clear();
			return { problem };
		}

		// `out` only when elements can be spawned now; none of a problem: it still loads, or there is nothing to show.
		grid_problem find_prefab(item_prefab*& out)
		{
			const bool empty = m_grid.count == 0;
			if (!m_grid.item_prefab.is_valid()) return empty ? grid_problem::none : grid_problem::no_prefab;
			if (builds_itself(m_reg, m_entity, m_grid.item_prefab)) return grid_problem::recursive;
			const auto* spawning = m_reg.ctx().find<scn::prefab_spawning>();
			if (!spawning || !spawning->assembler) return grid_problem::prefab_failed;
			item_prefab& prefab = m_memory.prefab(spawning->assembler->get_resource_system(), m_grid.item_prefab);
			if (prefab.refused || prefab.handle.has_error()) return grid_problem::prefab_failed;
			if (prefab.handle.is_ready()) out = &prefab;
			return grid_problem::none;
		}

		// An element keeps its item while the window has it; the others take the items that are missing.
		bool show(const item_window& window, const grid_metrics& metrics, float offset, item_prefab* prefab)
		{
			std::pmr::vector<bool> shown(static_cast<std::size_t>(window.size), false, ds::frame_allocator());
			std::pmr::vector<std::pair<entt::entity, std::int64_t>> kept(ds::frame_allocator());
			std::pmr::vector<entt::entity> free(ds::frame_allocator());
			kept.reserve(m_elements.size());
			free.reserve(m_elements.size());
			for (const entt::entity e : m_elements) {
				const std::int64_t index = m_reg.get<scn::ui_item>(e).index;
				const std::int64_t slot = index - window.first;
				if (slot >= 0 && slot < window.size && !shown[static_cast<std::size_t>(slot)]) {
					shown[static_cast<std::size_t>(slot)] = true;
					kept.emplace_back(e, index);
				} else {
					free.push_back(e);
				}
			}

			for (const auto& [e, index] : kept) {
				if (!place(e, place_of(m_grid, metrics, offset, index))) return false;
				if (take_untold(e) && !signal(e, index)) return false;
			}
			std::size_t next_free = 0;
			for (std::int64_t slot = 0; slot < window.size; ++slot) {
				if (shown[static_cast<std::size_t>(slot)]) continue;
				const std::int64_t index = window.first + slot;
				const scn::ui_anchor anchor = place_of(m_grid, metrics, offset, index);
				if (next_free < free.size()) {
					const entt::entity e = free[next_free++];
					if (!place(e, anchor)) return false;
					cancel_tweens_below(m_reg, e);
					take_untold(e);
					if (!signal(e, index)) return false;
				} else {
					if (!prefab) break;
					if (!spawn(*prefab, anchor, index)) return false;
					if (prefab->refused) break;
				}
			}
			for (; next_free < free.size(); ++next_free) scn::despawn(m_reg, free[next_free]);
			return true;
		}

		// Whether the game was not told of the element yet. Each is taken once, so a repeated attempt fills none again.
		bool take_untold(entt::entity e)
		{
			const auto found = std::ranges::find(m_state.untold, e);
			if (found == m_state.untold.end()) return false;
			m_state.untold.erase(found);
			return true;
		}

		bool place(entt::entity e, const scn::ui_anchor& anchor)
		{
			if (!m_reg.valid(e)) return false;
			const auto* now = m_reg.try_get<scn::ui_anchor>(e);
			if (now && *now == anchor) return true;
			m_reg.emplace_or_replace<scn::ui_anchor>(e, anchor);
			return intact() && m_reg.valid(e);
		}

		bool signal(entt::entity e, std::int64_t index)
		{
			if (!m_reg.valid(e) || !m_reg.all_of<scn::ui_item>(e)) return false;
			m_reg.replace<scn::ui_item>(e, scn::ui_item{ static_cast<std::int32_t>(index) });
			return intact();
		}

		bool spawn(item_prefab& prefab, const scn::ui_anchor& anchor, std::int64_t index)
		{
			// A copy: an observer may change the file's handle.
			const res::res_handle<scn::prefab_desc> handle = prefab.handle;
			const entt::entity e = scn::spawn_prefab(m_reg, handle, std::nullopt, m_entity);
			if (e == entt::null) {
				prefab.refused = true;
				return intact();
			}
			if (!m_reg.valid(e)) return false;
			m_reg.emplace_or_replace<scn::ui_anchor>(e, anchor);
			if (!m_reg.valid(e)) return false;
			m_reg.emplace_or_replace<scn::ui_item>(e, scn::ui_item{ static_cast<std::int32_t>(index) });
			return intact();
		}

		entt::registry& m_reg;
		ui_grid_memory& m_memory;
		const std::optional<scn::detail::ui_layout_base>& m_base;
		entt::entity m_entity;
		grid_state& m_state;
		const scn::ui_grid& m_grid;
		std::pmr::vector<entt::entity> m_elements{ ds::frame_allocator() };
	};

	std::string row_of(const entt::registry& reg, entt::entity e, grid_problem problem)
	{
		const std::string name = scn::detail::ui_node_name(reg, e);
		const auto& grid = reg.get<scn::ui_grid>(e);
		switch (problem) {
		case grid_problem::no_layout: return std::format("ui_grid '{}' is not in the world's layout (its ui_root needs a camera and a size): nothing is shown", name);
		case grid_problem::bad_size:
			return std::format("ui_grid '{}': item_size and item_size + spacing must be positive and finite: nothing is shown", name);
		case grid_problem::negative: return std::format("ui_grid '{}': count and columns cannot be negative: nothing is shown", name);
		case grid_problem::too_many:
			return std::format("ui_grid '{}' would need more than {} elements at once: the rest is not shown; is item_size too small?",
				name, k_max_elements);
		case grid_problem::no_prefab: return std::format("ui_grid '{}' has no item_prefab: nothing is shown", name);
		case grid_problem::prefab_failed:
			return std::format("ui_grid '{}': the item_prefab '{}' did not load or cannot be built", name, grid.item_prefab.view());
		case grid_problem::recursive:
			return std::format("ui_grid '{}' is inside its own item_prefab '{}': it is not filled", name, grid.item_prefab.view());
		case grid_problem::none: break;
		}
		return {};
	}

	void write_rows(entt::registry& reg, const ui_grid_memory& memory)
	{
		std::vector<std::pair<entt::entity, grid_problem>> wrong;
		for (const auto& [e, state] : memory.grids) {
			if (state.problem != grid_problem::none && reg.valid(e) && reg.all_of<scn::ui_grid>(e)) wrong.emplace_back(e, state.problem);
		}
		std::ranges::sort(wrong);
		auto* out = &reg.ctx().get<scn::detail::ui_grid_rows>();
		out->rows.clear();
		for (const auto& [e, problem] : wrong) out->rows.push_back(row_of(reg, e, problem));
		++out->generation;
	}

	void ui_grid_system(entt::registry& reg)
	{
		// From the first run, with grids or without: the layout takes it for "the system is listed", and a grid may be
		// spawned after this run of the same frame (#2250).
		if (!reg.ctx().contains<scn::detail::ui_grid_rows>()) reg.ctx().emplace<scn::detail::ui_grid_rows>();
		auto* memory = reg.ctx().find<ui_grid_memory>();
		const auto view = reg.view<scn::ui_grid>();
		if (!memory && view.empty()) return;
		if (!memory) memory = &reg.ctx().emplace<ui_grid_memory>();

		std::pmr::vector<entt::entity> grids(ds::frame_allocator());
		grids.reserve(view.size());
		for (const entt::entity e : view) grids.push_back(e);
		bool rows_changed = std::erase_if(memory->grids, [&](const auto& seen) {
			if (!reg.valid(seen.first)) return true;
			if (reg.all_of<scn::ui_grid>(seen.first)) return false;
			// The node stays without its grid: the elements go with the component.
			if (const auto* kids = reg.try_get<scn::children_component>(seen.first)) {
				for (const entt::entity kid : kids->children) {
					if (reg.valid(kid) && reg.all_of<scn::ui_item>(kid)) scn::despawn(reg, kid);
				}
			}
			return true;
		}) != 0;

		const auto base = scn::detail::ui_layout_base_of(reg, scn::detail::walk_ui_world(reg));
		for (const entt::entity e : grids) {
			if (!reg.valid(e) || !reg.all_of<scn::ui_grid>(e)) continue;
			grid_state& state = memory->grids[e];
			grid_result result;
			// An observer that changes the grid every time it is called gets the rest on the next frames.
			constexpr int k_attempts = 3;
			for (int attempt = 0; attempt < k_attempts; ++attempt) {
				if (!reg.valid(e) || !reg.all_of<scn::ui_grid>(e)) break;
				result = grid_update(reg, *memory, base, e, state).run();
				if (result.done) break;
			}
			if (state.problem != result.problem) {
				state.problem = result.problem;
				rows_changed = true;
			}
		}
		memory->drop_unused_prefabs();
		if (rows_changed) write_rows(reg, *memory);
	}
}

void scn::detail::refill_ui_items(entt::registry& reg, std::span<const entt::entity> rebuilt)
{
	if (reg.view<ui_item>().empty()) return;
	std::vector<entt::entity> items;
	for (entt::entity at : rebuilt) {
		for (std::size_t depth = 0; depth < max_ui_depth && reg.valid(at) && !reg.all_of<ui_item>(at); ++depth) {
			const auto* parent = reg.try_get<parent_component>(at);
			at = parent ? parent->parent : entt::entity{ entt::null };
		}
		if (reg.valid(at) && reg.all_of<ui_item>(at) && std::ranges::find(items, at) == items.end()) items.push_back(at);
	}
	for (const entt::entity e : items) {
		if (reg.valid(e) && reg.all_of<ui_item>(e)) reg.patch<ui_item>(e);
	}
}

void scn::assemble_ui_grid(entt::registry& reg, entt::entity e, const ui_grid_desc& desc, std::string_view)
{
	reg.emplace_or_replace<ui_grid>(e, ui_grid{ .item_prefab = desc.item_prefab, .item_size = desc.item_size,
		.spacing = desc.spacing, .count = desc.count, .columns = desc.columns });
}

bool scn::ui_scroll_to(entt::registry& reg, entt::entity grid, std::int32_t index)
{
	const auto* found = reg.valid(grid) ? reg.try_get<ui_grid>(grid) : nullptr;
	if (!found || index < 0 || index >= found->count || data_problem(*found) != grid_problem::none) return false;
	const auto base = detail::ui_layout_base_of(reg, detail::walk_ui_world(reg));
	const auto rect = base ? rect_from_anchors(reg, grid, *base) : std::nullopt;
	const auto metrics = rect ? metrics_of(*found, *rect) : std::nullopt;
	if (!metrics) return false;
	const float top = to_float(static_cast<double>(index / metrics->columns) * metrics->pitch.y);
	const float bottom = top + found->item_size.y;
	const auto* scroll = reg.try_get<ui_scroll>(grid);
	float offset = scroll && std::isfinite(scroll->offset) ? scroll->offset : 0.f;
	offset = std::min(std::max(offset, bottom - metrics->container.y), top);
	reg.emplace_or_replace<ui_scroll>(grid, ui_scroll{ std::clamp(offset, 0.f, metrics->max_scroll), metrics->max_scroll });
	return true;
}

void scn::init_ui_grid_system(ecs::system_factory& factory)
{
	factory.register_system<&ui_grid_system>("scn::ui_grid", { .phase = ecs::phase::post_update, .before = { "scn::ui_layout" } });
}
