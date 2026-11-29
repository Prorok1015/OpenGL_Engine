#include <snk/scene/scn_timeline_binding.h>
#include <snk/common/logger/engine_log.h>
#include <snk/desc/desc_base.hpp>
#include <snk/desc/desc_node_id.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/ecs/ecs_event.hpp>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_override_record.h>
#include <snk/scene/scn_animated_trs.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_schema_components.h>
#include <snk/scene/scn_timeline_desc.h>
#include <snk/scene/scn_timeline_sample.h>
#include <atomic>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>
#include <boost/json.hpp>
#include <entt/entity/registry.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

namespace json = boost::json;

struct scn::bound_timeline
{
	struct track_state
	{
		bool disabled = false;

		// Resolved once per bind of the timeline: what the track writes.
		const component_entry* entry = nullptr;
		bool trs = false;
		std::uint8_t trs_bit = 0;
		bool blob = false;
		desc::field_kind kind = desc::field_kind::custom;
		std::uint32_t offset = desc::k_not_animatable;
		// Enum and tag tracks: the field's ops and where the structure holding it starts (component_entry::patch_field).
		const desc::field_ops* leaf = nullptr;
		std::uint32_t parent_offset = desc::k_not_animatable;
		std::vector<std::uint64_t> target;
		// The JSON of each key of an enum or tag track, and the descs a desc_ref track's keys name, loaded at the bind.
		std::vector<json::value> step_values;
		std::vector<res::res_handle<desc::desc_base>> held;

		// Resolved again when a node is spawned: where the track writes. A parked track whose node is known waits for the
		// component on it.
		bool parked = true;
		entt::entity entity = entt::null;
		entt::sparse_set* pool = nullptr;
		std::uint64_t parked_spawn = std::numeric_limits<std::uint64_t>::max();

		std::size_t hint = 0;
		std::size_t last_key = std::numeric_limits<std::size_t>::max();
	};

	const timeline_desc* timeline = nullptr;
	std::uint64_t layer_generation = 0;
	entt::registry* registry = nullptr;
	entt::entity root = entt::null;
	std::vector<track_state> tracks;
	std::vector<timeline_bind_error> errors;
};

namespace
{
	using track_state = scn::bound_timeline::track_state;

	std::atomic<std::uint64_t> entity_lookups{ 0 };

	constexpr std::size_t k_no_key = std::numeric_limits<std::size_t>::max();

	bool kind_fits(scn::timeline_value_type type, desc::field_kind kind)
	{
		using scn::timeline_value_type;
		switch (type) {
		case timeline_value_type::float_: return kind == desc::field_kind::f32;
		case timeline_value_type::vec2: return kind == desc::field_kind::vec2;
		case timeline_value_type::vec3: return kind == desc::field_kind::vec3;
		case timeline_value_type::vec4:
		case timeline_value_type::color: return kind == desc::field_kind::vec4 || kind == desc::field_kind::color;
		case timeline_value_type::quat: return kind == desc::field_kind::quat;
		case timeline_value_type::bool_: return kind == desc::field_kind::boolean;
		case timeline_value_type::enum_: return kind == desc::field_kind::enumeration;
		case timeline_value_type::tag: return kind == desc::field_kind::res_tag || kind == desc::field_kind::desc_ref;
		}
		return false;
	}

	bool written_through_entry(scn::timeline_value_type type)
	{
		return type == scn::timeline_value_type::enum_ || type == scn::timeline_value_type::tag;
	}

	std::size_t field_bytes(scn::timeline_value_type type)
	{
		return type == scn::timeline_value_type::bool_ ? sizeof(bool) : scn::stride_of(type) * sizeof(float);
	}

	void fail(scn::bound_timeline& bound, std::size_t index, std::string_view field, std::string reason)
	{
		track_state& state = bound.tracks[index];
		state.disabled = true;
		scn::timeline_bind_error error{ index, std::format("/tracks/{}{}", index, field), std::move(reason) };
		egLOG_WARN("timeline", "track {} of a timeline is off: {} ({})", index, error.reason, error.pointer);
		bound.errors.push_back(std::move(error));
	}

	// The schema part: what the track's component and path are, checked against the track's type.
	void resolve_track(scn::bound_timeline& bound, const scn::timeline_bind_context& ctx, std::size_t index)
	{
		const scn::timeline_track& track = ctx.timeline->tracks[index];
		track_state& state = bound.tracks[index];
		if (track.invalid) {
			// The load already warned about it.
			state.disabled = true;
			bound.errors.push_back({ index, std::format("/tracks/{}", index), "the track has a problem the load reported" });
			return;
		}
		state.target.reserve(track.target.size());
		for (std::size_t i = 0; i < track.target.size(); ++i) {
			const std::optional<std::uint64_t> id = desc::parse_node_id(track.target[i]);
			if (!id) {
				fail(bound, index, std::format("/target/{}", i), std::format("'{}' is no node id", track.target[i]));
				return;
			}
			state.target.push_back(*id);
		}

		if (track.component == scn::transform_pseudo_component) {
			state.trs = true;
			if (track.path == "/position" && track.type == scn::timeline_value_type::vec3) {
				state.trs_bit = scn::k_trs_position;
			} else if (track.path == "/rotation" && track.type == scn::timeline_value_type::quat) {
				state.trs_bit = scn::k_trs_rotation;
			} else if (track.path == "/scale" && track.type == scn::timeline_value_type::vec3) {
				state.trs_bit = scn::k_trs_scale;
			} else {
				fail(bound, index, "/path", std::format("a transform track is /position (vec3), /rotation (quat) or /scale (vec3), not {}", track.path));
				return;
			}
			return;
		}

		state.entry = ctx.catalog ? ctx.catalog->find(track.component) : nullptr;
		if (!state.entry) {
			fail(bound, index, "/component", std::format("no component '{}'", track.component));
			return;
		}
		if (!state.entry->schema) {
			fail(bound, index, "/component", std::format("component '{}' has no schema: none of its fields can be animated", track.component));
			return;
		}
		const desc::resolved_field field = desc::resolve_field(*state.entry->schema, track.path);
		if (!field.reason.empty()) {
			fail(bound, index, "/path", field.reason);
			return;
		}
		if (!kind_fits(track.type, field.kind)) {
			fail(bound, index, "/type", std::format("'{}' of '{}' is a {} field, the track's keys do not fit it", track.path, track.component, desc::to_string(field.kind)));
			return;
		}
		state.kind = field.kind;
		state.blob = scn::is_schema_component(*state.entry);

		if (!written_through_entry(track.type)) {
			if (field.offset == desc::k_not_animatable) {
				fail(bound, index, "/path", std::format("'{}' of '{}' is not animatable: only a plain bool, float, vector, color or quat member is", track.path, track.component));
				return;
			}
			state.offset = field.offset;
			if (state.blob && field.offset + field_bytes(track.type) > state.entry->schema->schema->layout.size) {
				fail(bound, index, "/path", std::format("'{}' of '{}' lies outside the component", track.path, track.component));
				return;
			}
			return;
		}

		if (field.parent_offset == desc::k_not_animatable || !field.leaf || !state.entry->patch_field) {
			fail(bound, index, "/path", std::format("'{}' of '{}' is not animatable: the structure that holds it has no known place in the component", track.path, track.component));
			return;
		}
		state.leaf = field.leaf;
		state.parent_offset = field.parent_offset;

		if (track.type == scn::timeline_value_type::enum_) {
			state.step_values.reserve(track.enums.size());
			for (std::size_t i = 0; i < track.enums.size(); ++i) {
				if (field.leaf && field.leaf->enumeration && !field.leaf->enumeration->find(track.enums[i])) {
					fail(bound, index, std::format("/enums/{}", i), std::format("'{}' is no value of {}", track.enums[i], field.leaf->enumeration->name));
					return;
				}
				state.step_values.emplace_back(std::string_view(track.enums[i]));
			}
			return;
		}
		state.step_values.reserve(track.tags.size());
		for (const res::tag& tag : track.tags) {
			state.step_values.emplace_back(tag.view());
			if (field.kind == desc::field_kind::desc_ref && ctx.resources && tag.is_valid()) {
				state.held.push_back(ctx.resources->require<desc::desc_base>(tag));
			}
		}
	}

	entt::id_type pool_id_of(const track_state& state)
	{
		return state.trs ? entt::type_hash<scn::local_transform>::value() : state.entry->id;
	}

	void park(track_state& state, entt::registry& reg, entt::sparse_set* pool)
	{
		state.parked = true;
		state.pool = pool;
		state.parked_spawn = scn::node_index::get(reg).spawn_generation();
	}

	// The entity part: the node the track writes and its pool. Parks the track when either is missing; a found node is kept,
	// so that the component's arrival is one contains() away.
	void find_entity(const scn::timeline_bind_context& ctx, track_state& state)
	{
		entity_lookups.fetch_add(1, std::memory_order_relaxed);
		entt::registry& reg = *ctx.registry;
		state.entity = entt::null;
		state.last_key = k_no_key;

		entt::sparse_set* pool = nullptr;
		if (state.trs) {
			pool = reg.storage(entt::type_hash<scn::local_transform>::value());
		} else if (state.blob) {
			pool = &reg.storage<desc::dyn_blob>(state.entry->id);
		} else {
			pool = reg.storage(state.entry->id);
		}

		entt::entity entity = entt::null;
		if (reg.valid(ctx.root)) {
			if (state.target.empty()) {
				entity = ctx.root;
			} else if (const auto* root_id = reg.try_get<scn::node_id_component>(ctx.root)) {
				std::vector<std::uint64_t> path = root_id->path;
				path.insert(path.end(), state.target.begin(), state.target.end());
				entity = scn::node_index::get(reg).find(path);
			}
		}
		state.entity = entity;
		if (entity == entt::null || !pool || !pool->contains(entity)) {
			park(state, reg, pool);
			return;
		}
		state.pool = pool;
		state.parked = false;
	}

	// A parked track resolves its node again only after a spawn; a known node is asked whether it has the component now.
	void try_wake(const scn::timeline_bind_context& ctx, track_state& state)
	{
		entt::registry& reg = *ctx.registry;
		if (const auto* index = reg.ctx().find<scn::node_index>(); index && index->spawn_generation() != state.parked_spawn) {
			find_entity(ctx, state);
			return;
		}
		if (state.entity == entt::null) {
			return;
		}
		if (!state.pool) {
			// No pool yet: one appears with the first component of its type.
			state.pool = reg.storage(pool_id_of(state));
		}
		if (state.pool && state.pool->contains(state.entity)) {
			state.parked = false;
			state.last_key = k_no_key;
		}
	}

	void bind_all(scn::bound_timeline& bound, const scn::timeline_bind_context& ctx)
	{
		bound.timeline = ctx.timeline;
		bound.layer_generation = ctx.layer_generation;
		bound.registry = ctx.registry;
		bound.root = ctx.root;
		bound.errors.clear();
		bound.tracks.clear();
		if (!ctx.timeline) {
			return;
		}
		bound.tracks.resize(ctx.timeline->tracks.size());
		for (std::size_t i = 0; i < bound.tracks.size(); ++i) {
			resolve_track(bound, ctx, i);
			if (!bound.tracks[i].disabled && ctx.registry) {
				find_entity(ctx, bound.tracks[i]);
			}
		}
	}

	std::byte* field_address(const track_state& state)
	{
		void* value = state.pool->value(state.entity);
		if (state.blob) {
			return static_cast<desc::dyn_blob*>(value)->bytes.data() + state.offset;
		}
		return static_cast<std::byte*>(value) + state.offset;
	}

	void write_numbers(entt::registry& reg, track_state& state, const scn::timeline_track& track, float t)
	{
		std::array<float, 4> numbers{};
		const std::size_t stride = scn::stride_of(track.type);
		if (track.type == scn::timeline_value_type::bool_) {
			const std::size_t key = scn::step_index(track, t, state.hint);
			const bool value = track.values[key] != 0.0f;
			std::memcpy(field_address(state), &value, sizeof(bool));
			return;
		}
		scn::sample(track, t, std::span<float>(numbers.data(), stride), state.hint);
		if (track.type == scn::timeline_value_type::quat) {
			// The file writes w, x, y, z. Set by name, a glm::quat does not depend on how GLM orders its storage; a runtime
			// blob holds x, y, z, w (the JSON order of a quat field).
			glm::quat rotation;
			rotation.w = numbers[0];
			rotation.x = numbers[1];
			rotation.y = numbers[2];
			rotation.z = numbers[3];
			if (state.trs) {
				auto& trs = reg.get_or_emplace<scn::animated_trs>(state.entity);
				trs.rotation = rotation;
				trs.mask = static_cast<std::uint8_t>(trs.mask | state.trs_bit);
			} else if (state.blob) {
				const std::array<float, 4> stored{ rotation.x, rotation.y, rotation.z, rotation.w };
				std::memcpy(field_address(state), stored.data(), sizeof(stored));
			} else {
				std::memcpy(field_address(state), &rotation, sizeof(glm::quat));
			}
			return;
		}
		if (state.trs) {
			auto& trs = reg.get_or_emplace<scn::animated_trs>(state.entity);
			const glm::vec3 value{ numbers[0], numbers[1], numbers[2] };
			(state.trs_bit == scn::k_trs_position ? trs.position : trs.scale) = value;
			trs.mask = static_cast<std::uint8_t>(trs.mask | state.trs_bit);
			return;
		}
		std::memcpy(field_address(state), numbers.data(), stride * sizeof(float));
	}

	// Enum and tag keys: only that field of the component is read, through its catalog entry, which raises on_update.
	bool write_key(const scn::timeline_bind_context& ctx, track_state& state, const scn::timeline_track& track, float t)
	{
		const std::size_t key = scn::step_index(track, t, state.hint);
		if (key == state.last_key) {
			return true;
		}
		const scn::component_entry& entry = *state.entry;
		desc::read_context read;
		read.system = ctx.descs;
		if (!entry.patch_field(*entry.schema, *ctx.registry, state.entity, state.parent_offset, *state.leaf, state.step_values[key], read)) {
			return false;
		}
		state.last_key = key;
		return true;
	}
}

std::shared_ptr<scn::bound_timeline> scn::bind_timeline(const timeline_bind_context& ctx)
{
	auto bound = std::make_shared<bound_timeline>();
	bind_all(*bound, ctx);
	return bound;
}

void scn::apply_timeline(bound_timeline& bound, const timeline_bind_context& ctx, float t)
{
	if (!ctx.registry || !ctx.timeline) {
		return;
	}
	if (ctx.timeline != bound.timeline || ctx.layer_generation != bound.layer_generation) {
		// A reloaded desc or another game layer: no slot of the old bind may be used, its entries may be gone.
		bind_all(bound, ctx);
	} else if (ctx.registry != bound.registry || ctx.root != bound.root) {
		bound.registry = ctx.registry;
		bound.root = ctx.root;
		for (std::size_t i = 0; i < bound.tracks.size(); ++i) {
			if (!bound.tracks[i].disabled) {
				find_entity(ctx, bound.tracks[i]);
			}
		}
	}

	entt::registry& reg = *ctx.registry;
	for (std::size_t i = 0; i < bound.tracks.size(); ++i) {
		track_state& state = bound.tracks[i];
		if (state.disabled) {
			continue;
		}
		const timeline_track& track = ctx.timeline->tracks[i];
		if (state.parked) {
			try_wake(ctx, state);
			if (state.parked) {
				continue;
			}
		}
		if (!state.pool->contains(state.entity)) {
			park(state, reg, state.pool);
			continue;
		}
		if (written_through_entry(track.type)) {
			if (!write_key(ctx, state, track, t)) {
				fail(bound, i, "/path", std::format("'{}' of '{}' did not take the key's value", track.path, track.component));
			}
			continue;
		}
		write_numbers(reg, state, track, t);
	}
}

std::span<const scn::timeline_bind_error> scn::bind_errors(const bound_timeline& bound)
{
	return bound.errors;
}

std::size_t scn::live_tracks(const bound_timeline& bound)
{
	std::size_t count = 0;
	for (const auto& state : bound.tracks) {
		count += !state.disabled && !state.parked ? 1 : 0;
	}
	return count;
}

std::size_t scn::parked_tracks(const bound_timeline& bound)
{
	std::size_t count = 0;
	for (const auto& state : bound.tracks) {
		count += !state.disabled && state.parked ? 1 : 0;
	}
	return count;
}

std::uint64_t scn::timeline_entity_lookups()
{
	return entity_lookups.load(std::memory_order_relaxed);
}

void scn::finish_transforms(entt::registry& reg, ecs::event<transform_updated>& updated)
{
	for (auto [entity, trs, local] : reg.view<animated_trs, local_transform>().each()) {
		if (trs.mask == 0) {
			continue;
		}
		glm::vec3 position = trs.position;
		glm::quat rotation = trs.rotation;
		glm::vec3 scale = trs.scale;
		if ((trs.mask & k_trs_all) != k_trs_all) {
			const glm::mat4& live = local.local;
			glm::vec3 axis[3] = { glm::vec3(live[0]), glm::vec3(live[1]), glm::vec3(live[2]) };
			glm::vec3 live_scale{ glm::length(axis[0]), glm::length(axis[1]), glm::length(axis[2]) };
			if (glm::dot(glm::cross(axis[0], axis[1]), axis[2]) < 0.0f) {
				live_scale.x = -live_scale.x;
			}
			glm::quat live_rotation = glm::quat_cast(glm::mat3(1.0f));
			if (live_scale.x != 0.0f && live_scale.y != 0.0f && live_scale.z != 0.0f) {
				live_rotation = glm::normalize(glm::quat_cast(glm::mat3(axis[0] / live_scale.x, axis[1] / live_scale.y, axis[2] / live_scale.z)));
			}
			if ((trs.mask & k_trs_position) == 0) {
				position = glm::vec3(live[3]);
			}
			if ((trs.mask & k_trs_rotation) == 0) {
				rotation = live_rotation;
			}
			if ((trs.mask & k_trs_scale) == 0) {
				scale = live_scale;
			}
		}
		const glm::mat4 composed = glm::translate(glm::mat4(1.0f), position) * glm::mat4_cast(rotation) * glm::scale(glm::mat4(1.0f), scale);
		local.set(entity, composed, updated);
		trs.mask = 0;
	}
}
