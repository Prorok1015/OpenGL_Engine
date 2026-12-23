#include "scn_view_refresh.h"
#include <snk/scene/level/scn_camera_marks.h>
#include <snk/scene/level/scn_screen_anchor.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_model.h>
#include <snk/common/mem_allocator.h>
#include <snk/render/rnd_frame_context.h>
#include <snk/render/rnd_material_instance_cache.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/rnd_view_content.h>
#include <snk/render/texture/rnd_render_targets.h>
#include <snk/render/texture/rnd_texture_manager.h>

#include <entt/entt.hpp>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <span>
#include <utility>

namespace
{
	// 64 bits: a file can put a viewport anywhere in 32.
	bool overlap(const glm::ivec4& a, const glm::ivec4& b)
	{
		return std::int64_t{ a.x } < std::int64_t{ b.x } + b.z && std::int64_t{ b.x } < std::int64_t{ a.x } + a.z
			&& std::int64_t{ a.y } < std::int64_t{ b.y } + b.w && std::int64_t{ b.y } < std::int64_t{ a.y } + a.w;
	}

	// What a draw takes from the instance. The serial alone would not do: any texture destroyed anywhere compiles every instance
	// again, mostly into the same thing.
	std::uint64_t content_of(const rnd::compiled_material& material, const rnd::texture_manager& textures)
	{
		std::uint64_t hash = 0xcbf29ce484222325ull;
		const auto mix = [&hash](std::uint64_t value) { hash = (hash ^ value) * 0x100000001b3ull; };
		mix(material.base.value);
		mix(material.opaque.value);
		for (const std::byte value : material.runtime.material_params) mix(std::to_integer<std::uint64_t>(value));
		for (const glm::vec4& rect : material.runtime.sampler_uv_rects) {
			for (glm::length_t i = 0; i < 4; ++i) mix(std::bit_cast<std::uint32_t>(rect[i]));
		}
		for (const rnd::texture_id texture : material.runtime.samplers) {
			mix(texture.index);
			mix(textures.generation_of(texture));
		}
		return hash;
	}

	// compiled_material::source is the description the instance was asked for with.
	std::shared_ptr<rnd::material_desc> desc_of(const std::shared_ptr<const void>& source)
	{
		return std::static_pointer_cast<rnd::material_desc>(std::const_pointer_cast<void>(source));
	}
}

struct scn::detail::view_refresh::candidate
{
	const texture_view* view = nullptr;
	const camera_pipeline* pipeline = nullptr;
	bool on_request = false;
	bool drawn = true;

	const res::tag& target() const { return view->camera->color_targets[0]; }
};

scn::detail::view_refresh::view_state* scn::detail::view_refresh::find(const world_context& world, entt::entity camera)
{
	const auto found = std::ranges::find_if(m_views, [&](const view_state& state) {
		return state.world == &world && state.world_id == world.get_id() && state.entity == camera;
	});
	return found == m_views.end() ? nullptr : &*found;
}

scn::detail::view_refresh::camera_state scn::detail::view_refresh::state_of(const texture_view& view)
{
	const entt::registry& reg = view.world->state();
	camera_state out;
	if (const auto* transform = reg.try_get<world_transform>(view.entity)) {
		out.world = transform->world;
	}
	out.projection = camera_projection_matrix(reg, view.entity, view.viewport);
	out.viewport = view.viewport;
	out.target = view.camera->color_targets[0];
	if (const auto* pipeline = reg.try_get<camera_pipeline>(view.entity)) {
		out.pipeline = pipeline->pipeline;
		out.cull_mask = pipeline->cull_mask.raw();
	}
	out.layer = view.camera->layer;
	out.clear = static_cast<std::uint8_t>(view.camera->clear);
	out.wireframe = view.camera->wireframe;
	return out;
}

bool scn::detail::view_refresh::target_changed(view_state& state, const rnd::frame_context& context)
{
	const rnd::texture_id target = context.textures->id_of(state.camera.target);
	if (!context.textures->is_ready(target)) {
		return true;
	}
	const std::uint32_t generation = context.textures->generation_of(target);
	// A target without a desc is made while the frame is drawn. All its views have one viewport and are drawn together, so the
	// one made in a frame that drew this view has its picture.
	if (state.drawn && !rnd::render_targets::sized_by_desc(state.camera.target)) {
		state.target_generation = generation;
	}
	return generation != state.target_generation;
}

bool scn::detail::view_refresh::content_changed(view_state& state, rnd::frame_context& context)
{
	// Everything is asked for, not up to the first change: that keeps it in use.
	bool changed = context.content->pipeline(state.camera.pipeline) != state.pipeline;
	changed = context.content->shader_files() != state.shader_files || changed;
	for (const used_geometry& used : state.geometries) {
		changed = context.content->geometry(used.tag) != used.version || changed;
	}
	for (const used_texture& used : state.textures) {
		changed = context.textures->use(used.id) != used.generation || changed;
	}
	for (used_material& used : state.materials) {
		const auto& material = context.materials->get(context.materials->acquire(desc_of(used.desc), used.skinned, false));
		if (material.serial != used.serial) {
			used.serial = material.serial;
			changed = content_of(material, *context.textures) != used.content || changed;
		}
	}
	return changed;
}

void scn::detail::view_refresh::begin_frame(const std::pmr::vector<texture_view>& views, const std::pmr::vector<shown_texture>& shown,
	std::uint64_t font_changes, rnd::frame_context& context)
{
	for (view_state& state : m_views) state.seen = false;

	std::pmr::vector<candidate> candidates(ds::frame_allocator());
	candidates.reserve(views.size());
	bool any_on_request = false;
	for (const texture_view& view : views) {
		if (!view.drawn || rnd::targets_backbuffer(view.camera->color_targets)) {
			continue;
		}
		const entt::registry& reg = view.world->state();
		candidate& added = candidates.emplace_back();
		added.view = &view;
		added.pipeline = reg.try_get<camera_pipeline>(view.entity);
		// The editor draws the window's cameras into textures; they are drawn every frame there as in the game.
		added.on_request = added.pipeline && added.pipeline->refresh == camera_refresh::on_request && !reg.all_of<window_camera>(view.entity);
		any_on_request = any_on_request || added.on_request;
	}
	if (!any_on_request) {
		m_views.clear();
		return;
	}

	for (candidate& each : candidates) {
		if (!each.on_request) continue;
		view_state* state = find(*each.view->world, each.view->entity);
		const bool is_new = !state;
		if (is_new) {
			state = &m_views.emplace_back();
			state->world = each.view->world;
			state->world_id = each.view->world->get_id();
			state->entity = each.view->entity;
		}
		state->seen = true;
		const camera_state camera = state_of(*each.view);
		const bool moved = is_new || camera != state->camera;
		if (moved) state->camera = camera;
		const bool font_changed = state->has_text && state->font_changes != font_changes;
		each.drawn = each.pipeline->redraw || moved || font_changed || target_changed(*state, context) || content_changed(*state, context);
	}

	// Views of one target whose rectangles overlap are layers of one picture: drawn alone, a lower one would wipe the upper ones
	// and an upper one that clears nothing would lie over itself. And a view that shows a texture is old once that one is drawn.
	const auto draws_with = [&](const candidate& idle, const candidate& drawn) {
		if (idle.target() == drawn.target()) {
			return overlap(idle.view->viewport, drawn.view->viewport);
		}
		return std::ranges::any_of(shown, [&](const shown_texture& each) {
			return each.world == idle.view->world && each.target && *each.target == drawn.target();
		});
	};
	for (bool grew = true; grew;) {
		grew = false;
		for (candidate& idle : candidates) {
			if (idle.drawn) continue;
			idle.drawn = std::ranges::any_of(candidates, [&](const candidate& other) { return other.drawn && draws_with(idle, other); });
			grew = grew || idle.drawn;
		}
	}

	for (const candidate& each : candidates) {
		if (!each.on_request) continue;
		view_state& state = *find(*each.view->world, each.view->entity);
		state.drawn = each.drawn;
		if (each.drawn) {
			state.target_generation = context.textures->generation_of(context.textures->id_of(state.camera.target));
			state.pipeline = context.content->pipeline(state.camera.pipeline);
			state.shader_files = context.content->shader_files();
			state.font_changes = font_changes;
		}
	}
	std::erase_if(m_views, [](const view_state& state) { return !state.seen; });
}

bool scn::detail::view_refresh::is_idle(const world_context& world, entt::entity camera) const
{
	return std::ranges::any_of(m_views, [&](const view_state& state) {
		return !state.drawn && state.world == &world && state.entity == camera;
	});
}

void scn::detail::view_refresh::remember(const world_context& world, entt::entity camera, const rnd::render_packet_t& packet,
	bool has_text, rnd::frame_context& context)
{
	view_state* state = find(world, camera);
	if (!state) {
		return;
	}
	state->has_text = has_text;
	std::pmr::vector<std::uint32_t> materials(ds::frame_allocator());
	materials.reserve(packet.opaque_draws.size() + packet.transparent_draws.size() + 1);
	const auto add_material = [&](rnd::material_instance_id id) {
		if (id.is_valid()) materials.push_back(id.index);
	};
	for (const rnd::draw_call_t& draw : packet.opaque_draws) add_material(draw.material);
	for (const rnd::draw_call_t& draw : packet.transparent_draws) add_material(draw.material);
	if (packet.skybox_material) add_material(packet.skybox_material->material);
	std::ranges::sort(materials);
	const auto repeated = std::ranges::unique(materials);
	materials.erase(repeated.begin(), repeated.end());

	state->materials.clear();
	for (const std::uint32_t index : materials) {
		const rnd::compiled_material& material = context.materials->get(rnd::material_instance_id{ index });
		state->materials.push_back({ material.source, material.skinned, material.serial, content_of(material, *context.textures) });
	}
	state->textures.clear();
	for (const rnd::per_draw_params& own : packet.per_draw) {
		if (own.texture.is_valid() && std::ranges::find(state->textures, own.texture, &used_texture::id) == state->textures.end()) {
			state->textures.push_back({ own.texture, context.textures->generation_of(own.texture) });
		}
	}
	state->geometries.clear();
	for (const res::tag& geometry : packet.geometries) {
		state->geometries.push_back({ geometry, context.content->geometry(geometry) });
	}
}
