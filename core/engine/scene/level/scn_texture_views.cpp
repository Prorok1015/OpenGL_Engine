#include "scn_texture_views.h"
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_view_problems.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/scn_model.h>
#include <snk/common/mem_allocator.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/texture/rnd_render_targets.h>
#include <snk/render/texture/rnd_texture_manager.h>

#include <entt/entt.hpp>

#include <algorithm>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

namespace
{
	using scn::detail::texture_view;

	struct problem_row
	{
		const scn::world_context* world = nullptr;
		std::string text;
	};

	const res::tag& target_of(const texture_view& view)
	{
		return view.camera->color_targets[0];
	}

	// The names from the root of the world to the node, "monitor/screen/camera"; a node without a name is its id.
	std::string node_path_of(const entt::registry& reg, entt::entity node)
	{
		// A parent loop is a broken world, not a reason to hang.
		constexpr int k_max_depth = 64;
		std::string path;
		for (int depth = 0; depth < k_max_depth && reg.valid(node); ++depth) {
			const auto* name = reg.try_get<scn::name_component>(node);
			const auto* id = reg.try_get<scn::node_id_component>(node);
			std::string part = name && !name->name.empty() ? name->name
				: id && !id->path.empty() ? std::format("#{}", id->path.back()) : std::string{ "?" };
			path = path.empty() ? std::move(part) : std::format("{}/{}", part, path);
			const auto* parent = reg.try_get<scn::parent_component>(node);
			node = parent ? parent->parent : entt::null;
		}
		return path;
	}

	std::string name_of(const texture_view& view)
	{
		return std::format("camera '{}' of world '{}'", node_path_of(view.world->state(), view.entity), view.world->get_name());
	}

	std::string text_of(const glm::ivec4& rect)
	{
		return std::format("{{{}, {}, {}, {}}}", rect.x, rect.y, rect.z, rect.w);
	}

	// 64 bits: a file can put a viewport anywhere in 32.
	bool is_inside(const glm::ivec4& rect, std::uint32_t width, std::uint32_t height)
	{
		return rect.x >= 0 && rect.y >= 0 && std::int64_t{ rect.x } + rect.z <= std::int64_t{ width }
			&& std::int64_t{ rect.y } + rect.w <= std::int64_t{ height };
	}

	bool overlap(const glm::ivec4& a, const glm::ivec4& b)
	{
		return std::int64_t{ a.x } < std::int64_t{ b.x } + b.z && std::int64_t{ b.x } < std::int64_t{ a.x } + a.z
			&& std::int64_t{ a.y } < std::int64_t{ b.y } + b.w && std::int64_t{ b.y } < std::int64_t{ a.y } + a.w;
	}

	// A texture desc describes a colour target of a size of its own, which none of these can be.
	std::string_view own_target_with_a_desc(const scn::camera_component& camera)
	{
		if (rnd::render_targets::sized_by_desc(camera.depth_target)) return "depth_target";
		if (rnd::render_targets::sized_by_desc(camera.tp_accum_target)) return "tp_accum_target";
		if (rnd::render_targets::sized_by_desc(camera.tp_reveal_target)) return "tp_reveal_target";
		return {};
	}

	void check_own_targets(texture_view& view, std::vector<problem_row>& rows)
	{
		if (const std::string_view field = own_target_with_a_desc(*view.camera); !field.empty()) {
			view.drawn = false;
			rows.push_back({ view.world, std::format("{} is not drawn: its {} names a file, and only color_targets may name a texture desc: "
				"use a memory:// tag or leave it empty", name_of(view), field) });
		}
	}

	void check_described_target(texture_view& view, rnd::texture_manager& textures, std::vector<problem_row>& rows)
	{
		const res::tag& target = target_of(view);
		const rnd::texture_id id = textures.require(target);
		if (const std::string_view problem = textures.render_target_problem(id); !problem.empty()) {
			view.drawn = false;
			rows.push_back({ view.world, std::format("{} is not drawn: its target '{}' is no render target: {}", name_of(view), target.view(), problem) });
			return;
		}
		if (!textures.is_ready(id)) {
			view.drawn = false;
			return;
		}
		const auto& extent = textures.info(id).data.extent;
		if (!is_inside(view.viewport, extent.width, extent.height)) {
			view.drawn = false;
			rows.push_back({ view.world, std::format("{} is not drawn: its viewport {} is not inside its target '{}' of {}x{}", name_of(view),
				text_of(view.viewport), target.view(), extent.width, extent.height) });
		}
	}

	void check_against_earlier(texture_view& view, std::span<const texture_view> earlier, std::vector<problem_row>& rows)
	{
		const res::tag& target = target_of(view);
		for (const texture_view& other : earlier) {
			if (!other.drawn || !(target_of(other) == target)) {
				continue;
			}
			if (!rnd::render_targets::sized_by_desc(target) && other.viewport != view.viewport) {
				view.drawn = false;
				rows.push_back({ view.world, std::format("{} is not drawn: {} draws into '{}' with another viewport ({}, not {}), and a target "
					"without a texture desc is as large as its view: give it a desc with a size", name_of(view), name_of(other), target.view(),
					text_of(other.viewport), text_of(view.viewport)) });
				return;
			}
			// Another layer, or a camera that keeps the colour, draws over the picture below on purpose.
			if (other.camera->layer == view.camera->layer && other.camera->clear == scn::camera_clear::all
				&& view.camera->clear == scn::camera_clear::all && overlap(other.viewport, view.viewport)) {
				rows.push_back({ view.world, std::format("{} clears what {} drew into '{}': their viewports {} and {} overlap on layer {}",
					name_of(view), name_of(other), target.view(), text_of(view.viewport), text_of(other.viewport), view.camera->layer) });
				return;
			}
		}
	}

	void publish(scn::context_manager& contexts, std::vector<problem_row>& rows)
	{
		contexts.for_each([&](scn::world_context& world) {
			auto& ctx = world.state().ctx();
			auto* known = ctx.find<scn::view_problems>();
			const auto of_world = [&world](const problem_row& row) { return row.world == &world; };
			if (!known && std::ranges::none_of(rows, of_world)) {
				return;
			}
			std::vector<std::string> now;
			for (problem_row& row : rows) {
				if (of_world(row)) now.push_back(std::move(row.text));
			}
			if (!known) {
				known = &ctx.emplace<scn::view_problems>();
			}
			if (known->rows != now) {
				known->rows = std::move(now);
				++known->generation;
			}
		});
	}
}

std::pmr::vector<scn::detail::texture_view> scn::detail::collect_texture_views(context_manager& contexts, rnd::texture_manager& textures)
{
	std::size_t count = 0;
	contexts.for_each([&](world_context& world) {
		if (world.extract()) count += world.state().view<camera_component>().size();
	});
	std::pmr::vector<texture_view> views(ds::frame_allocator());
	views.reserve(count);
	contexts.for_each([&](world_context& world) {
		if (!world.extract()) return;
		for (auto [entity, camera] : world.state().view<camera_component>().each()) {
			const glm::ivec4 viewport = camera.m_viewport;
			const bool has_viewport = viewport.z >= 1 && viewport.w >= 1;
			// A window camera without a viewport covers the window.
			const bool listed = rnd::targets_backbuffer(camera.color_targets) ? !own_target_with_a_desc(camera).empty() : has_viewport;
			if (!listed) continue;
			views.push_back({ &world, entity, &camera, viewport, static_cast<std::uint32_t>(views.size()) });
		}
	});
	std::ranges::sort(views, {}, [](const texture_view& view) { return std::tuple{ view.camera->layer, view.order }; });

	std::vector<problem_row> rows;
	for (std::size_t i = 0; i < views.size(); ++i) {
		check_own_targets(views[i], rows);
		if (views[i].drawn && rnd::render_targets::sized_by_desc(target_of(views[i]))) {
			check_described_target(views[i], textures, rows);
		}
		if (views[i].drawn) {
			check_against_earlier(views[i], std::span<const texture_view>(views).first(i), rows);
		}
	}
	publish(contexts, rows);
	return views;
}

bool scn::detail::is_left_out(const std::pmr::vector<texture_view>& views, const world_context& world, entt::entity camera)
{
	const auto found = std::ranges::find_if(views, [&](const texture_view& view) { return view.world == &world && view.entity == camera; });
	return found != views.end() && !found->drawn;
}
