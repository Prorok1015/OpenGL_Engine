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
#include <algorithm>
#include <atomic>
#include <array>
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
	// A distinct `target` of the timeline: tracks of one node share it, so a spawn looks each node up once.
	struct target_state
	{
		std::vector<std::uint64_t> ids;
		entt::entity entity = entt::null;
		// The node_index::spawn_generation the entity was looked up at.
		std::uint64_t looked_at = std::numeric_limits<std::uint64_t>::max();
	};

	struct track_state
	{
		bool disabled = false;

		// Resolved once per bind of the timeline: what the track writes.
		const component_entry* entry = nullptr;
		bool trs = false;
		std::uint8_t trs_bit = 0;
		bool blob = false;
		std::uint32_t offset = desc::k_not_animatable;
		std::size_t target = 0;
		// Enum and tag tracks: the field's ops and where the structure holding it starts (component_entry::patch_field).
		const desc::field_ops* leaf = nullptr;
		std::uint32_t parent_offset = desc::k_not_animatable;
		// The JSON of each key of an enum or tag track, and the descs a desc_ref track's keys name, loaded at the bind.
		std::vector<json::value> step_values;
		std::vector<res::res_handle<desc::desc_base>> held;

		// Where the track writes; parked while the node or its component is missing.
		bool parked = true;
		entt::entity entity = entt::null;
		entt::sparse_set* pool = nullptr;

		std::size_t hint = 0;
		// Enum and tag tracks: the key last written, and the entity in `shadow` whose component holds what that write left in
		// the field, to see without allocating that someone else changed it.
		std::size_t last_key = std::numeric_limits<std::size_t>::max();
		entt::entity shadow = entt::null;
		entt::sparse_set* shadow_pool = nullptr;
	};

	// Where a value a preview overwrites lives: one per entity and field, or per channel of its local_transform.
	struct kept_key
	{
		entt::entity entity = entt::null;
		// The component's pool; 0 for a channel of local_transform.
		entt::id_type pool = 0;
		// k_trs_position, k_trs_rotation or k_trs_scale for a channel.
		std::uint8_t channel = 0;
		// A number's offset, or where the structure holding an enum or tag field starts.
		std::uint32_t offset = 0;
		// Enum and tag fields: their ops.
		const desc::field_ops* leaf = nullptr;
		bool operator==(const kept_key&) const = default;
	};

	std::shared_ptr<const timeline_desc> timeline;
	std::uint64_t layer_generation = 0;
	const component_catalog* catalog = nullptr;
	std::uint64_t catalog_version = 0;
	entt::registry* registry = nullptr;
	entt::entity root = entt::null;
	std::vector<target_state> targets;
	std::vector<track_state> tracks;
	std::vector<timeline_bind_error> errors;
	desc::desc_system* descs = nullptr;
	bool keep_originals = false;
	// The values of the world's kept store this binding takes part in (keep_originals).
	std::vector<kept_key> held;
	// One copy of a component per enum or tag track. It holds the layer's component types: the bound timeline must not
	// outlive the worlds of the layer it plays in.
	entt::registry shadow;
};

namespace
{
	using track_state = scn::bound_timeline::track_state;
	using kept_key = scn::bound_timeline::kept_key;

	void decompose(const glm::mat4& matrix, glm::vec3& position, glm::quat& rotation, glm::vec3& scale)
	{
		const glm::vec3 axis[3] = { glm::vec3(matrix[0]), glm::vec3(matrix[1]), glm::vec3(matrix[2]) };
		scale = glm::vec3{ glm::length(axis[0]), glm::length(axis[1]), glm::length(axis[2]) };
		if (glm::dot(glm::cross(axis[0], axis[1]), axis[2]) < 0.0f) {
			scale.x = -scale.x;
		}
		rotation = glm::quat_cast(glm::mat3(1.0f));
		if (scale.x != 0.0f && scale.y != 0.0f && scale.z != 0.0f) {
			rotation = glm::normalize(glm::quat_cast(glm::mat3(axis[0] / scale.x, axis[1] / scale.y, axis[2] / scale.z)));
		}
		position = glm::vec3(matrix[3]);
	}

	glm::mat4 compose(const glm::vec3& position, const glm::quat& rotation, const glm::vec3& scale)
	{
		return glm::translate(glm::mat4(1.0f), position) * glm::mat4_cast(rotation) * glm::scale(glm::mat4(1.0f), scale);
	}

	std::array<float, 4> channel_of(const glm::mat4& matrix, std::uint8_t channel)
	{
		glm::vec3 position;
		glm::quat rotation;
		glm::vec3 scale;
		decompose(matrix, position, rotation, scale);
		if (channel == scn::k_trs_rotation) {
			return { rotation.x, rotation.y, rotation.z, rotation.w };
		}
		const glm::vec3& value = channel == scn::k_trs_position ? position : scale;
		return { value.x, value.y, value.z, 0.0f };
	}

	// A channel read back from a composed matrix differs from what was written by rounding: equal within a small tolerance,
	// a rotation also as its negation (the same rotation).
	bool same_channel(const std::array<float, 4>& a, const std::array<float, 4>& b, std::uint8_t channel)
	{
		const auto near = [](const std::array<float, 4>& x, const std::array<float, 4>& y, float sign) {
			for (std::size_t i = 0; i < 4; ++i) {
				if (std::fabs(x[i] - sign * y[i]) > 1e-4f * std::max(1.0f, std::fabs(x[i]))) {
					return false;
				}
			}
			return true;
		};
		return near(a, b, 1.0f) || (channel == scn::k_trs_rotation && near(a, b, -1.0f));
	}

	// What a preview overwrote, kept once per world however many previews write it (the first keeps it, the last one to let
	// go puts it back), with what was last written there: a value someone changed since is theirs, and stays.
	struct kept_value
	{
		kept_key key{};
		std::vector<const scn::bound_timeline*> holders{};
		// Numbers: their bytes. Channels: x, y, z (w of a rotation) as floats.
		std::array<std::byte, 16> original{};
		std::array<std::byte, 16> last{};
		std::array<std::byte, 16> previous{};
		std::size_t size = 0;
		// Enum and tag fields: their JSON, written back through the component's patch_field.
		json::value original_json{};
		json::value last_json{};
		json::value previous_json{};
		bool blob = false;
		std::size_t layout_size = 0;
		std::shared_ptr<const desc::schema_binding> schema{};
		scn::component_entry::patch_field_fn patch = nullptr;
		desc::desc_system* descs = nullptr;
		std::shared_ptr<const scn::timeline_desc> owner{};
	};

	// In the world's ctx: the values its previews overwrote.
	struct kept_store
	{
		std::vector<kept_value> values;
	};

	std::array<float, 4> floats_of(const std::array<std::byte, 16>& bytes)
	{
		std::array<float, 4> out{};
		std::memcpy(out.data(), bytes.data(), sizeof(out));
		return out;
	}

	std::array<std::byte, 16> bytes_of(const std::array<float, 4>& floats)
	{
		std::array<std::byte, 16> out{};
		std::memcpy(out.data(), floats.data(), sizeof(floats));
		return out;
	}

	kept_value* find_kept(entt::registry& reg, const kept_key& key)
	{
		auto* store = reg.ctx().find<kept_store>();
		if (!store) {
			return nullptr;
		}
		const auto it = std::ranges::find(store->values, key, &kept_value::key);
		return it == store->values.end() ? nullptr : &*it;
	}

	// The value at `key`, kept by `snapshot` when no preview keeps it yet (false: nothing to keep); the binding holds it.
	template<class Snapshot>
	kept_value* acquire(scn::bound_timeline& bound, entt::registry& reg, const kept_key& key, Snapshot&& snapshot)
	{
		auto& store = reg.ctx().emplace<kept_store>();
		auto it = std::ranges::find(store.values, key, &kept_value::key);
		if (it == store.values.end()) {
			kept_value value;
			value.key = key;
			if (!snapshot(value)) {
				return nullptr;
			}
			value.last = value.original;
			value.previous = value.original;
			value.last_json = value.original_json;
			value.previous_json = value.original_json;
			store.values.push_back(std::move(value));
			it = std::prev(store.values.end());
		}
		if (std::ranges::find(it->holders, &bound) == it->holders.end()) {
			it->holders.push_back(&bound);
		}
		if (std::ranges::find(bound.held, key) == bound.held.end()) {
			bound.held.push_back(key);
		}
		return &*it;
	}

	void note_written(kept_value& value, const std::array<std::byte, 16>& written)
	{
		value.previous = value.last;
		value.last = written;
	}

	void note_written(kept_value& value, json::value written)
	{
		value.previous_json = std::move(value.last_json);
		value.last_json = std::move(written);
	}

	void dispatch_updated(entt::registry& reg, entt::entity entity)
	{
		if (auto* updated = reg.ctx().find<ecs::event<scn::transform_updated>>()) {
			updated->emit(entity);
		}
	}

	// The last binding let go: the original goes back where it still holds what a preview wrote there last (this frame's
	// write or the one before, as the transform phase may not have run since).
	void put_back(entt::registry& reg, const kept_value& value)
	{
		const entt::entity entity = value.key.entity;
		if (!reg.valid(entity)) {
			return;
		}
		if (value.key.pool == 0) {
			auto* local = reg.try_get<scn::local_transform>(entity);
			if (!local) {
				return;
			}
			const std::uint8_t channel = value.key.channel;
			const std::array<float, 4> now = channel_of(local->local, channel);
			if (!same_channel(now, floats_of(value.last), channel) && !same_channel(now, floats_of(value.previous), channel)) {
				return;
			}
			glm::vec3 position;
			glm::quat rotation;
			glm::vec3 scale;
			decompose(local->local, position, rotation, scale);
			const std::array<float, 4> original = floats_of(value.original);
			if (channel == scn::k_trs_rotation) {
				rotation.x = original[0];
				rotation.y = original[1];
				rotation.z = original[2];
				rotation.w = original[3];
			} else {
				(channel == scn::k_trs_position ? position : scale) = glm::vec3{ original[0], original[1], original[2] };
			}
			local->local = compose(position, rotation, scale);
			dispatch_updated(reg, entity);
			return;
		}
		entt::sparse_set* pool = reg.storage(value.key.pool);
		if (!pool || !pool->contains(entity)) {
			return;
		}
		void* component = pool->value(entity);
		desc::dyn_blob* blob = value.blob ? static_cast<desc::dyn_blob*>(component) : nullptr;
		if (blob && blob->bytes.size() != value.layout_size) {
			return;
		}
		if (!value.key.leaf) {
			std::byte* address = (blob ? blob->bytes.data() : static_cast<std::byte*>(component)) + value.key.offset;
			if (std::memcmp(address, value.last.data(), value.size) == 0 || std::memcmp(address, value.previous.data(), value.size) == 0) {
				std::memcpy(address, value.original.data(), value.size);
			}
			return;
		}
		json::value now;
		if (blob) {
			const desc::dyn_ref from{ blob, value.key.offset };
			value.key.leaf->to_json(*value.key.leaf, &from, now);
		} else {
			value.key.leaf->to_json(*value.key.leaf, static_cast<const std::byte*>(component) + value.key.offset, now);
		}
		if ((now != value.last_json && now != value.previous_json) || !value.patch || !value.schema) {
			return;
		}
		desc::read_context read;
		read.system = value.descs;
		read.owner = value.owner.get();
		value.patch(*value.schema, reg, entity, value.key.offset, *value.key.leaf, value.original_json, read);
	}

	// Lets go of the kept values `which` names; the last binding to let go of one puts it back.
	template<class Which>
	void release_kept(scn::bound_timeline& bound, entt::registry& reg, Which&& which)
	{
		auto* store = reg.ctx().find<kept_store>();
		for (auto held = bound.held.begin(); held != bound.held.end();) {
			if (!which(*held)) {
				++held;
				continue;
			}
			if (store) {
				const auto it = std::ranges::find(store->values, *held, &kept_value::key);
				if (it != store->values.end()) {
					std::erase(it->holders, &bound);
					if (it->holders.empty()) {
						const kept_value value = std::move(*it);
						store->values.erase(it);
						put_back(reg, value);
					}
				}
			}
			held = bound.held.erase(held);
		}
	}

	void release_all_kept(scn::bound_timeline& bound, entt::registry& reg)
	{
		release_kept(bound, reg, [](const kept_key&) { return true; });
	}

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

	std::size_t target_of(scn::bound_timeline& bound, std::vector<std::uint64_t> ids)
	{
		for (std::size_t i = 0; i < bound.targets.size(); ++i) {
			if (bound.targets[i].ids == ids) {
				return i;
			}
		}
		bound.targets.push_back({ std::move(ids) });
		return bound.targets.size() - 1;
	}

	std::string not_animatable(const desc::resolved_field& field, const scn::timeline_track& track)
	{
		if (!field.addressable) {
			return std::format("'{}' of '{}' is not animatable: its type, or a structure on the way, is polymorphic or has no default constructor, so its members have no known offset", track.path, track.component);
		}
		if (field.schema && field.schema->nullable) {
			return std::format("'{}' of '{}' is not animatable: it is an optional value, which may be absent", track.path, track.component);
		}
		return std::format("'{}' of '{}' is not animatable: only a plain bool, float, vector, color or quat member is", track.path, track.component);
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
		std::vector<std::uint64_t> ids;
		ids.reserve(track.target.size());
		for (std::size_t i = 0; i < track.target.size(); ++i) {
			const std::optional<std::uint64_t> id = desc::parse_node_id(track.target[i]);
			if (!id) {
				fail(bound, index, std::format("/target/{}", i), std::format("'{}' is no node id", track.target[i]));
				return;
			}
			ids.push_back(*id);
		}
		state.target = target_of(bound, std::move(ids));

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
		state.blob = scn::is_schema_component(*state.entry);

		if (!written_through_entry(track.type)) {
			if (field.offset == desc::k_not_animatable) {
				fail(bound, index, "/path", not_animatable(field, track));
				return;
			}
			state.offset = field.offset;
			if (state.blob && field.offset + field_bytes(track.type) > state.entry->schema->schema->layout.size) {
				fail(bound, index, "/path", std::format("'{}' of '{}' lies outside the component", track.path, track.component));
			}
			return;
		}

		if (field.parent_offset == desc::k_not_animatable || !field.leaf || !field.leaf->equal || !field.leaf->assign || !state.entry->patch_field) {
			fail(bound, index, "/path", field.addressable ? std::format("'{}' of '{}' is not animatable: the structure that holds it has no known place in the component", track.path, track.component)
				: not_animatable(field, track));
			return;
		}
		if (field.kind == desc::field_kind::desc_ref && !ctx.descs) {
			fail(bound, index, "/path", std::format("'{}' of '{}' references descs: the bind has no desc_system to read them", track.path, track.component));
			return;
		}
		state.leaf = field.leaf;
		state.parent_offset = field.parent_offset;

		if (track.type == scn::timeline_value_type::enum_) {
			state.step_values.reserve(track.enums.size());
			for (std::size_t i = 0; i < track.enums.size(); ++i) {
				if (field.leaf->enumeration && !field.leaf->enumeration->find(track.enums[i])) {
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

	// The node of a target, looked up again only when a node got its path since the last look.
	entt::entity target_entity(scn::bound_timeline& bound, const scn::timeline_bind_context& ctx, std::uint64_t spawn, std::size_t target)
	{
		scn::bound_timeline::target_state& state = bound.targets[target];
		if (state.looked_at == spawn) {
			return state.entity;
		}
		entity_lookups.fetch_add(1, std::memory_order_relaxed);
		state.looked_at = spawn;
		state.entity = entt::null;
		entt::registry& reg = *ctx.registry;
		if (!reg.valid(ctx.root)) {
			return state.entity;
		}
		if (state.ids.empty()) {
			state.entity = ctx.root;
		} else if (const auto* root_id = reg.try_get<scn::node_id_component>(ctx.root)) {
			std::vector<std::uint64_t> path = root_id->path;
			path.insert(path.end(), state.ids.begin(), state.ids.end());
			state.entity = scn::node_index::get(reg).find(path);
		}
		return state.entity;
	}

	entt::sparse_set* pool_of(entt::registry& reg, const track_state& state)
	{
		// A component without a C++ type lives in a pool of desc::dyn_blob under its own id: the same lookup finds it.
		return reg.storage(state.trs ? entt::type_hash<scn::local_transform>::value() : state.entry->id);
	}

	void forget_place(track_state& state)
	{
		state.parked = true;
		state.entity = entt::null;
		state.pool = nullptr;
		state.last_key = k_no_key;
	}

	// Where a track writes this frame: its node (looked up again after a spawn) and the component on it. False: parked.
	bool place(scn::bound_timeline& bound, const scn::timeline_bind_context& ctx, std::uint64_t spawn, track_state& state)
	{
		const entt::entity entity = target_entity(bound, ctx, spawn, state.target);
		if (entity != state.entity) {
			const entt::entity before = state.entity;
			forget_place(state);
			state.entity = entity;
			// A preview's values on the node the track left go back now, once no other track of the timeline writes it.
			const bool still_written = std::ranges::any_of(bound.tracks, [before](const track_state& other) { return other.entity == before; });
			if (before != entt::null && !bound.held.empty() && !still_written) {
				release_kept(bound, *ctx.registry, [before](const kept_key& key) { return key.entity == before; });
			}
		}
		if (entity == entt::null) {
			return false;
		}
		if (!state.pool) {
			state.pool = pool_of(*ctx.registry, state);
		}
		if (!state.pool || !state.pool->contains(entity)) {
			if (!state.parked) {
				state.parked = true;
				state.last_key = k_no_key;
			}
			return false;
		}
		state.parked = false;
		return true;
	}

	void bind_all(scn::bound_timeline& bound, const scn::timeline_bind_context& ctx)
	{
		bound.timeline = ctx.timeline;
		bound.layer_generation = ctx.layer_generation;
		bound.catalog = ctx.catalog;
		bound.catalog_version = ctx.catalog ? ctx.catalog->version() : 0;
		bound.registry = ctx.registry;
		bound.root = ctx.root;
		bound.descs = ctx.descs;
		bound.errors.clear();
		bound.targets.clear();
		bound.tracks.clear();
		bound.shadow.clear();
		if (!ctx.timeline) {
			return;
		}
		bound.tracks.resize(ctx.timeline->tracks.size());
		for (std::size_t i = 0; i < bound.tracks.size(); ++i) {
			resolve_track(bound, ctx, i);
		}
		if (!ctx.registry) {
			return;
		}
		const std::uint64_t spawn = scn::node_index::get(*ctx.registry).spawn_generation();
		for (track_state& state : bound.tracks) {
			if (!state.disabled) {
				place(bound, ctx, spawn, state);
			}
		}
	}

	// The blob of a component without a C++ type, when it is laid out by the schema the track was bound with.
	desc::dyn_blob* blob_of(const track_state& state)
	{
		auto* blob = static_cast<desc::dyn_blob*>(state.pool->value(state.entity));
		return blob->bytes.size() == state.entry->schema->schema->layout.size ? blob : nullptr;
	}

	// The address of a numeric field; null for a blob of another layout (and for a transform track, which has none).
	std::byte* number_address(const track_state& state)
	{
		if (state.trs) {
			return nullptr;
		}
		if (state.blob) {
			desc::dyn_blob* blob = blob_of(state);
			return blob ? blob->bytes.data() + state.offset : nullptr;
		}
		return static_cast<std::byte*>(state.pool->value(state.entity)) + state.offset;
	}

	// The value a numeric track is about to overwrite, kept while the binding keeps originals.
	kept_value* keep_number(scn::bound_timeline& bound, entt::registry& reg, const track_state& state, std::size_t size)
	{
		if (!bound.keep_originals) {
			return nullptr;
		}
		if (state.trs) {
			const kept_key key{ state.entity, 0, state.trs_bit, 0, nullptr };
			return acquire(bound, reg, key, [&](kept_value& value) {
				const auto* local = reg.try_get<scn::local_transform>(state.entity);
				if (!local) {
					return false;
				}
				value.size = sizeof(float) * 4;
				value.original = bytes_of(channel_of(local->local, state.trs_bit));
				return true;
			});
		}
		const kept_key key{ state.entity, state.entry->id, 0, state.offset, nullptr };
		return acquire(bound, reg, key, [&](kept_value& value) {
			const std::byte* address = number_address(state);
			if (!address) {
				return false;
			}
			value.size = size;
			std::memcpy(value.original.data(), address, size);
			value.blob = state.blob;
			value.layout_size = state.blob ? state.entry->schema->schema->layout.size : 0;
			value.schema = state.entry->schema;
			return true;
		});
	}

	std::array<std::byte, 16> bytes_at(const std::byte* address, std::size_t size)
	{
		std::array<std::byte, 16> out{};
		std::memcpy(out.data(), address, size);
		return out;
	}

	// False: a blob laid out by another version of the component's schema, which the track's offset does not fit.
	bool write_numbers(scn::bound_timeline& bound, entt::registry& reg, track_state& state, const scn::timeline_track& track, float t)
	{
		std::byte* address = number_address(state);
		if (!state.trs && !address) {
			return false;
		}
		const std::size_t size = field_bytes(track.type);
		kept_value* kept = keep_number(bound, reg, state, size);
		if (track.type == scn::timeline_value_type::bool_) {
			const std::size_t key = scn::step_index(track, t, state.hint);
			const bool value = track.values[key] != 0.0f;
			std::memcpy(address, &value, sizeof(bool));
			if (kept) {
				note_written(*kept, bytes_at(address, size));
			}
			return true;
		}
		std::array<float, 4> numbers{};
		const std::size_t stride = scn::stride_of(track.type);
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
				if (kept) {
					const glm::quat unit = glm::normalize(rotation);
					note_written(*kept, bytes_of({ unit.x, unit.y, unit.z, unit.w }));
				}
			} else if (state.blob) {
				const std::array<float, 4> stored{ rotation.x, rotation.y, rotation.z, rotation.w };
				std::memcpy(address, stored.data(), sizeof(stored));
			} else {
				std::memcpy(address, &rotation, sizeof(glm::quat));
			}
			if (kept && !state.trs) {
				note_written(*kept, bytes_at(address, size));
			}
			return true;
		}
		if (state.trs) {
			auto& trs = reg.get_or_emplace<scn::animated_trs>(state.entity);
			const glm::vec3 value{ numbers[0], numbers[1], numbers[2] };
			(state.trs_bit == scn::k_trs_position ? trs.position : trs.scale) = value;
			trs.mask = static_cast<std::uint8_t>(trs.mask | state.trs_bit);
			if (kept) {
				note_written(*kept, bytes_of({ value.x, value.y, value.z, 0.0f }));
			}
			return true;
		}
		std::memcpy(address, numbers.data(), stride * sizeof(float));
		if (kept) {
			note_written(*kept, bytes_at(address, size));
		}
		return true;
	}

	// A field of a blob: the 32-bit enum value, or the handle a res_tag or desc_ref field points at. No allocation.
	bool blob_field_equal(const desc::dyn_blob& a, const desc::dyn_blob& b, std::uint32_t at, desc::field_kind kind)
	{
		std::uint32_t left = 0;
		std::uint32_t right = 0;
		std::memcpy(&left, a.bytes.data() + at, sizeof(left));
		std::memcpy(&right, b.bytes.data() + at, sizeof(right));
		if (kind == desc::field_kind::enumeration) {
			return left == right;
		}
		// Handle kinds hold slot + 1 into the blob's handle table, 0 for never set.
		const json::value* first = left != 0 && left <= a.handles.size() ? &a.handles[left - 1] : nullptr;
		const json::value* second = right != 0 && right <= b.handles.size() ? &b.handles[right - 1] : nullptr;
		if (!first || !second) {
			return first == second;
		}
		return *first == *second;
	}

	// Whether the field still holds what the last write left there (its copy in the shadow component).
	bool field_unchanged(const track_state& state)
	{
		if (state.shadow == entt::null || !state.shadow_pool || !state.shadow_pool->contains(state.shadow)) {
			return false;
		}
		const void* copy = state.shadow_pool->value(state.shadow);
		if (state.blob) {
			const desc::dyn_blob* live = blob_of(state);
			const auto* written = static_cast<const desc::dyn_blob*>(copy);
			return live && written->bytes.size() == live->bytes.size()
				&& blob_field_equal(*live, *written, state.parent_offset + state.leaf->offset, state.leaf->kind);
		}
		return state.leaf->equal(*state.leaf, static_cast<const std::byte*>(state.pool->value(state.entity)) + state.parent_offset,
			static_cast<const std::byte*>(copy) + state.parent_offset);
	}

	// Copies the field just written into the shadow component, made on the first write from the component's defaults.
	void remember_field(scn::bound_timeline& bound, const desc::read_context& read, track_state& state)
	{
		const scn::component_entry& entry = *state.entry;
		if (state.shadow == entt::null) {
			state.shadow = bound.shadow.create();
			entry.read(*entry.schema, bound.shadow, state.shadow, json::object{}, read);
			state.shadow_pool = bound.shadow.storage(entry.id);
		}
		if (!state.shadow_pool || !state.shadow_pool->contains(state.shadow)) {
			return;
		}
		void* copy = state.shadow_pool->value(state.shadow);
		if (state.blob) {
			desc::dyn_blob* live = blob_of(state);
			auto* written = static_cast<desc::dyn_blob*>(copy);
			if (live && written->bytes.size() == live->bytes.size()) {
				desc::dyn_ref to{ written, state.parent_offset };
				const desc::dyn_ref from{ live, state.parent_offset };
				state.leaf->assign(*state.leaf, &to, &from);
			}
			return;
		}
		state.leaf->assign(*state.leaf, static_cast<std::byte*>(copy) + state.parent_offset,
			static_cast<const std::byte*>(state.pool->value(state.entity)) + state.parent_offset);
	}

	enum class key_write : std::uint8_t { done, refused, bad_layout };

	// Enum and tag keys. Each frame the field is compared, typed, with what the last write left there, so a component
	// replaced or edited between two frames gets the key's value again; patch_field changes nothing when it is equal.
	key_write write_key(scn::bound_timeline& bound, const scn::timeline_bind_context& ctx, std::size_t index, track_state& state,
		const scn::timeline_track& track, float t)
	{
		const std::size_t key = scn::step_index(track, t, state.hint);
		if (state.blob && !blob_of(state)) {
			return key_write::bad_layout;
		}
		if (key == state.last_key && field_unchanged(state)) {
			return key_write::done;
		}
		const std::string pointer = std::format("/tracks/{}/{}/{}", index, track.type == scn::timeline_value_type::enum_ ? "enums" : "tags", key);
		desc::read_context read;
		read.system = ctx.descs;
		read.owner = ctx.timeline.get();
		read.field_pointer = pointer;
		const scn::component_entry& entry = *state.entry;
		const auto field_json = [&state]() {
			json::value out;
			if (state.blob) {
				const desc::dyn_ref from{ blob_of(state), state.parent_offset };
				state.leaf->to_json(*state.leaf, &from, out);
			} else {
				state.leaf->to_json(*state.leaf, static_cast<const std::byte*>(state.pool->value(state.entity)) + state.parent_offset, out);
			}
			return out;
		};
		if (bound.keep_originals) {
			const kept_key kept{ state.entity, entry.id, 0, state.parent_offset, state.leaf };
			acquire(bound, *ctx.registry, kept, [&](kept_value& value) {
				value.original_json = field_json();
				value.blob = state.blob;
				value.layout_size = state.blob ? entry.schema->schema->layout.size : 0;
				value.schema = entry.schema;
				value.patch = entry.patch_field;
				value.descs = bound.descs;
				value.owner = bound.timeline;
				return true;
			});
		}

		if (!entry.patch_field(*entry.schema, *ctx.registry, state.entity, state.parent_offset, *state.leaf, state.step_values[key], read)) {
			return key_write::refused;
		}
		state.last_key = key;
		remember_field(bound, read, state);
		if (bound.keep_originals) {
			if (kept_value* kept = find_kept(*ctx.registry, kept_key{ state.entity, entry.id, 0, state.parent_offset, state.leaf })) {
				note_written(*kept, field_json());
			}
		}
		return key_write::done;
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
	if (ctx.timeline != bound.timeline || ctx.layer_generation != bound.layer_generation || ctx.catalog != bound.catalog
		|| (ctx.catalog && ctx.catalog->version() != bound.catalog_version)) {
		// A reloaded desc, another game layer or a catalog entry that came or went: no slot of the old bind may be used,
		// and a track that named a component unknown then may find it now. What a preview kept goes back first (the kept
		// store does not depend on the tracks); the new binding keeps afresh on its first write.
		if (!bound.held.empty()) {
			if (bound.registry == ctx.registry) {
				release_all_kept(bound, *ctx.registry);
			}
			bound.held.clear();
		}
		bind_all(bound, ctx);
	} else if (ctx.registry != bound.registry || ctx.root != bound.root) {
		if (!bound.held.empty()) {
			if (bound.registry == ctx.registry) {
				release_all_kept(bound, *ctx.registry);
			}
			bound.held.clear();
		}
		bound.registry = ctx.registry;
		bound.root = ctx.root;
		for (auto& target : bound.targets) {
			target.looked_at = std::numeric_limits<std::uint64_t>::max();
		}
		for (auto& state : bound.tracks) {
			forget_place(state);
		}
	}

	entt::registry& reg = *ctx.registry;
	const auto* index = reg.ctx().find<node_index>();
	const std::uint64_t spawn = index ? index->spawn_generation() : 0;
	for (std::size_t i = 0; i < bound.tracks.size(); ++i) {
		track_state& state = bound.tracks[i];
		if (state.disabled || !place(bound, ctx, spawn, state)) {
			continue;
		}
		const timeline_track& track = ctx.timeline->tracks[i];
		if (!written_through_entry(track.type)) {
			if (!write_numbers(bound, reg, state, track, t)) {
				fail(bound, i, "/component", std::format("the '{}' of this node was laid out by another version of its schema", track.component));
			}
			continue;
		}
		switch (write_key(bound, ctx, i, state, track, t)) {
		case key_write::done:
			break;
		case key_write::bad_layout:
			fail(bound, i, "/component", std::format("the '{}' of this node was laid out by another version of its schema", track.component));
			break;
		case key_write::refused: {
			const std::size_t key = scn::step_index(track, t, state.hint);
			fail(bound, i, std::format("/{}/{}", track.type == timeline_value_type::enum_ ? "enums" : "tags", key),
				std::format("the key's value does not fit '{}' of '{}'", track.path, track.component));
			break;
		}
		}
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

void scn::keep_originals(bound_timeline& bound, bool keep)
{
	if (!bound.held.empty() && bound.registry) {
		release_all_kept(bound, *bound.registry);
	}
	bound.held.clear();
	bound.keep_originals = keep;
}

void scn::restore_originals(bound_timeline& bound, entt::registry& reg)
{
	release_all_kept(bound, reg);
}

std::vector<entt::entity> scn::animated_trs_targets(const bound_timeline& bound)
{
	std::vector<entt::entity> out;
	for (const auto& state : bound.tracks) {
		if (state.trs && state.entity != entt::null && std::ranges::find(out, state.entity) == out.end()) {
			out.push_back(state.entity);
		}
	}
	return out;
}

std::uint64_t scn::timeline_entity_lookups_for_tests()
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
