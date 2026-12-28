#include "scn_view_refresh.h"
#include "scn_own_targets.h"
#include "../scn_debug_draw_list.h"
#include <snk/scene/level/scn_camera_marks.h>
#include <snk/scene/level/scn_screen_anchor.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/level/scn_world_display.h>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_model.h>
#include <snk/common/mem_allocator.h>
#include <snk/render/rnd_frame_context.h>
#include <snk/render/rnd_material_instance_cache.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/rnd_view_content.h>
#include <snk/render/shader/rnd_material_params.h>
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
		// What a linear view decodes; an edit of the shader's desc may change that alone.
		mix(material.color_slots);
		mix(material.knows_colors);
		for (const rnd::material_block_member& member : material.params_block->members) mix(member.color);
		return hash;
	}

	// compiled_material::source is the description the instance was asked for with.
	std::shared_ptr<rnd::material_desc> desc_of(const std::shared_ptr<const void>& source)
	{
		return std::static_pointer_cast<rnd::material_desc>(std::const_pointer_cast<void>(source));
	}

	const void* token_of(const scn::world_context& world)
	{
		const auto* token = world.state().ctx().find<scn::detail::view_registry_token>();
		return token ? token->id.get() : nullptr;
	}

	std::shared_ptr<const void> make_token(scn::world_context& world)
	{
		if (const auto* token = world.state().ctx().find<scn::detail::view_registry_token>()) {
			return token->id;
		}
		return world.state().ctx().emplace<scn::detail::view_registry_token>().id;
	}

	// A display{screen} lies over a view of the window, which is drawn every frame.
	bool is_in_view_of(const scn::detail::shown_texture& display, const scn::world_context& world)
	{
		return display.world == &world && display.display->output == scn::display_output::object;
	}

	template<class T>
	bool take(T& kept, const T& now)
	{
		if (kept == now) {
			return false;
		}
		kept = now;
		return true;
	}

	// Whether what the display shows has a pixel of the rectangle.
	bool shows(const scn::detail::shown_texture& display, const glm::ivec4& viewport, const rnd::texture_manager& textures)
	{
		// Without a desc the target is as large as each of its views.
		if (!textures.is_described_target(display.texture)) {
			return true;
		}
		// The rect comes from pixels through a division and may miss them by a little.
		constexpr float k_slack = 0.01f;
		const auto& extent = textures.info(display.texture).data.extent;
		const glm::vec2 size{ static_cast<float>(extent.width), static_cast<float>(extent.height) };
		const glm::vec2 from = glm::vec2{ display.uv_rect } * size;
		const glm::vec2 to = from + glm::vec2{ display.uv_rect.z, display.uv_rect.w } * size;
		const glm::vec2 low = glm::min(from, to);
		const glm::vec2 high = glm::max(from, to);
		// Outside the texture the sampler repeats or clamps it.
		const bool inside = low.x >= -k_slack && low.y >= -k_slack && high.x <= size.x + k_slack && high.y <= size.y + k_slack;
		const glm::vec2 first{ static_cast<float>(viewport.x), static_cast<float>(viewport.y) };
		const glm::vec2 last = first + glm::vec2{ static_cast<float>(viewport.z), static_cast<float>(viewport.w) };
		return !inside || (low.x < last.x - k_slack && first.x + k_slack < high.x && low.y < last.y - k_slack && first.y + k_slack < high.y);
	}
}

struct scn::detail::view_refresh::candidate
{
	const texture_view* view = nullptr;
	const camera_pipeline* pipeline = nullptr;
	bool on_request = false;
	bool drawn = true;

	const res::tag& target() const { return *view->target; }
};

scn::detail::view_refresh::view_state* scn::detail::view_refresh::find(const world_context& world, entt::entity camera)
{
	const void* registry = token_of(world);
	const auto found = std::ranges::find_if(m_views, [&](const view_state& state) {
		return state.registry.get() == registry && state.entity == camera;
	});
	return found == m_views.end() ? nullptr : &*found;
}

bool scn::detail::view_refresh::update_camera(camera_state& state, const texture_view& view, const own_targets& targets)
{
	const entt::registry& reg = view.world->state();
	const camera_component& camera = *view.camera;
	const auto* pipeline = reg.try_get<camera_pipeline>(view.entity);
	camera_values out;
	if (const auto* transform = reg.try_get<world_transform>(view.entity)) {
		out.world = transform->world;
	}
	out.projection = camera_projection_matrix(reg, view.entity, view.viewport);
	out.viewport = view.viewport;
	if (pipeline) {
		out.cull_mask = pipeline->cull_mask.raw();
	}
	out.layer = camera.layer;
	out.clear = static_cast<std::uint8_t>(camera.clear);
	out.wireframe = camera.wireframe;
	out.linear_output = view.linear_output;

	bool changed = take(state.values, out);
	const auto drawn_into = [&](const res::tag& target) -> const res::tag& { return targets.of(reg, view.entity, target); };
	if (state.color_targets.size() != camera.color_targets.size()) {
		state.color_targets = camera.color_targets;
		changed = true;
	}
	for (std::size_t i = 0; i < camera.color_targets.size(); ++i) {
		changed = take(state.color_targets[i], drawn_into(camera.color_targets[i])) || changed;
	}
	changed = take(state.depth_target, drawn_into(camera.depth_target)) || changed;
	changed = take(state.tp_accum_target, drawn_into(camera.tp_accum_target)) || changed;
	changed = take(state.tp_reveal_target, drawn_into(camera.tp_reveal_target)) || changed;
	return (pipeline && take(state.pipeline, pipeline->pipeline)) || changed;
}

bool scn::detail::view_refresh::displays_changed(const view_state& state, const world_context& world,
	const std::pmr::vector<shown_texture>& shown)
{
	auto kept = state.shown.begin();
	for (const shown_texture& each : shown) {
		if (!is_in_view_of(each, world)) continue;
		if (kept == state.shown.end() || kept->entity != each.entity || kept->texture != each.texture || kept->uv_rect != each.uv_rect) {
			return true;
		}
		++kept;
	}
	return kept != state.shown.end();
}

bool scn::detail::view_refresh::target_changed(view_state& state, const rnd::frame_context& context)
{
	const rnd::texture_id target = context.textures->id_of(state.camera.target());
	if (!context.textures->is_ready(target)) {
		return true;
	}
	const std::uint32_t generation = context.textures->generation_of(target);
	// A target without a desc is made while the frame is drawn. All its views have one viewport and are drawn together, so the
	// one made in a frame that drew this view has its picture.
	if (state.drawn && !rnd::render_targets::sized_by_desc(state.camera.target())) {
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
	const own_targets& targets, std::uint64_t font_changes, rnd::frame_context& context)
{
	if (!context.content) {
		m_views.clear();
		return;
	}
	for (view_state& state : m_views) state.seen = false;

	std::pmr::vector<candidate> candidates(ds::frame_allocator());
	candidates.reserve(views.size());
	bool any_on_request = false;
	bool any_left_out = false;
	for (const texture_view& view : views) {
		if (rnd::targets_backbuffer(view.camera->color_targets)) {
			continue;
		}
		// Left out of the frame (its target still loads, say): it is known when it comes back.
		if (!view.drawn) {
			if (view_state* state = find(*view.world, view.entity)) {
				state->seen = true;
				state->drawn = false;
				any_left_out = true;
			}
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
	if (!any_on_request && !any_left_out) {
		m_views.clear();
		return;
	}

	for (candidate& each : candidates) {
		if (!each.on_request) continue;
		view_state* state = find(*each.view->world, each.view->entity);
		const bool is_new = !state;
		if (is_new) {
			state = &m_views.emplace_back();
			state->registry = make_token(*each.view->world);
			state->entity = each.view->entity;
		}
		state->seen = true;
		const bool moved = update_camera(state->camera, *each.view, targets) || is_new || displays_changed(*state, *each.view->world, shown);
		const bool font_changed = state->has_text && state->font_changes != font_changes;
		const bool debug_changed = state->had_debug_draw || shows_debug_draw(each.view->world->state());
		each.drawn = each.pipeline->redraw || moved || debug_changed || font_changed || target_changed(*state, context) || content_changed(*state, context);
	}

	// Views of one target whose rectangles overlap are layers of one picture: drawn alone, a lower one would wipe the upper ones
	// and an upper one that clears nothing would lie over itself. And a view that shows a picture is old once that one is drawn.
	const auto draws_with = [&](const candidate& idle, const candidate& drawn) {
		if (idle.target() == drawn.target()) {
			return overlap(idle.view->viewport, drawn.view->viewport);
		}
		return std::ranges::any_of(shown, [&](const shown_texture& each) {
			return is_in_view_of(each, *idle.view->world) && each.target && *each.target == drawn.target()
				&& shows(each, drawn.view->viewport, *context.textures);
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
			state.target_generation = context.textures->generation_of(context.textures->id_of(state.camera.target()));
			state.pipeline = context.content->pipeline(state.camera.pipeline);
			state.shader_files = context.content->shader_files();
			state.font_changes = font_changes;
			state.had_debug_draw = shows_debug_draw(each.view->world->state());
			state.shown.clear();
			for (const shown_texture& display : shown) {
				if (is_in_view_of(display, *each.view->world)) state.shown.push_back({ display.entity, display.texture, display.uv_rect });
			}
		}
	}
	if (any_left_out) {
		// Another view drew over the picture of one that is left out: it is a new view when it comes back.
		for (const texture_view& view : views) {
			if (view.drawn) continue;
			view_state* state = find(*view.world, view.entity);
			if (state && std::ranges::any_of(candidates, [&](const candidate& other) {
				return other.drawn && other.target() == state->camera.target() && overlap(other.view->viewport, state->camera.values.viewport);
			})) {
				state->seen = false;
			}
		}
	}
	std::erase_if(m_views, [](const view_state& state) { return !state.seen; });
}

bool scn::detail::view_refresh::is_idle(const world_context& world, entt::entity camera) const
{
	const void* registry = token_of(world);
	return std::ranges::any_of(m_views, [&](const view_state& state) {
		return !state.drawn && state.registry.get() == registry && state.entity == camera;
	});
}

bool scn::detail::view_refresh::keeps_lights_left_out(const world_context& world, entt::entity camera) const
{
	const void* registry = token_of(world);
	return std::ranges::any_of(m_views, [&](const view_state& state) {
		return !state.drawn && state.lights_left_out && state.registry.get() == registry && state.entity == camera;
	});
}

void scn::detail::view_refresh::remember(const world_context& world, entt::entity camera, const rnd::render_packet_t& packet,
	bool has_text, bool lights_left_out, rnd::frame_context& context)
{
	view_state* state = find(world, camera);
	if (!state) {
		return;
	}
	state->has_text = has_text;
	state->lights_left_out = lights_left_out;
	std::pmr::vector<std::uint32_t> materials(ds::frame_allocator());
	materials.reserve(packet.opaque_draws.size() + packet.transparent_draws.size() + packet.shadow_draws.size() +
		packet.additive_draws.size() + 1);
	const auto add_material = [&](rnd::material_instance_id id) {
		if (id.is_valid()) materials.push_back(id.index);
	};
	for (const rnd::draw_call_t& draw : packet.opaque_draws) add_material(draw.material);
	for (const rnd::draw_call_t& draw : packet.transparent_draws) add_material(draw.material);
	// What casts from outside the view changes the picture too.
	for (const rnd::draw_call_t& draw : packet.shadow_draws) add_material(draw.material);
	for (const rnd::draw_call_t& draw : packet.additive_draws) add_material(draw.material);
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
