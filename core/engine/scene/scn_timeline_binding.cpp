#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_timeline_binding.h>
#include "scn_timeline_binding_detail.h"
#include "scn_timeline_sample_detail.h"
#include <snk/common/engine_assert.h>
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
#include <snk/render/rnd_shader_desc.h>
#include <snk/render/shader/rnd_material_params.h>
#include <snk/render/shader/rnd_shader_object_params.h>
#include <snk/scene/scn_material_desc.h>
#include <snk/scene/scn_material_params_override.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_schema_components.h>
#include <snk/scene/scn_timeline_desc.h>
#include <snk/scene/scn_timeline_fields.h>
#include <snk/scene/scn_timeline_sample.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <array>
#include <bit>
#include <cstring>
#include <format>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>
#include <boost/json.hpp>
#include <entt/entity/registry.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

namespace json = boost::json;

struct scn::bound_timeline
{
	// What a track writes, resolved once per clip and world: the same for every binding of the clip.
	struct track_info
	{
		const component_entry* entry = nullptr;
		// Enum and tag tracks: the field's ops and where the structure holding it starts (component_entry::patch_field).
		const desc::field_ops* leaf = nullptr;
		std::size_t target = 0;
		std::uint32_t parent_offset = desc::k_not_animatable;
		std::uint32_t offset = desc::k_not_animatable;
		std::uint8_t trs_bit = 0;
		bool trs = false;
		// A track of the pseudo-component "material" (#1473): where it writes is each object's own (material_track).
		bool material = false;
		bool blob = false;
		bool disabled = false;
		// The JSON of each key of an enum or tag track.
		std::vector<json::value> step_values;
	};

	// What a material track knows of the object it writes. The block of the object's shader says where the parameter lies
	// (#1676), so it is looked up again when the object gets another material (a reload, another mlt_desc), its material is
	// edited (material_desc_component::dirty) or its shader changes.
	struct material_track
	{
		// Weak: a track does not keep an unloaded material alive.
		std::weak_ptr<const scn::material_desc> checked_material;
		std::weak_ptr<const rnd::shader_desc> checked_shader;
		// The generation of the world's shader_object_params at that check: a program built since may tell what the shader
		// reads (#1556).
		std::uint64_t checked_reads = 0;
		// The material's block and the parameter in it; null while the material or its shader loads: the value is then kept
		// in a block of the object's own (provisional_block).
		std::shared_ptr<const rnd::material_block> block;
		rnd::object_param_place at{};
		bool checked = false;
		// The shader has no such parameter for an object: nothing is written.
		bool refused = false;
		bool wrote = false;
		// What this track wrote last: a rebind without it takes the value off only if no one wrote it since.
		std::array<std::byte, 16> last{};
	};

	// A distinct `target` of the timeline: tracks of one node share it, so a spawn looks each node up once.
	struct target_state
	{
		entt::entity entity = entt::null;
		// The node_index::spawn_generation the entity was looked up at.
		std::uint64_t looked_at = std::numeric_limits<std::uint64_t>::max();
	};

	struct track_state
	{
		// In the clip_table the binding holds.
		const track_info* info = nullptr;
		// Where the track writes; parked while the node or its component is missing.
		entt::sparse_set* pool = nullptr;
		entt::entity entity = entt::null;
		bool parked = true;
		bool disabled = false;
		// A transition's start value (detail::begin_blend_bases): read on the track's first weighted write, x, y, z, w of a
		// quat. `base_checked`: that write came, `from_base`: its field had a value to take.
		bool base_checked = false;
		bool from_base = false;
		std::size_t hint = 0;
		std::array<float, 4> base{};
		// The track of the clip left that writes the field too (its index there): while it writes, the field blends from
		// it; once it parks or goes off, the field takes its start value then.
		std::size_t base_partner = std::numeric_limits<std::size_t>::max();
		// Of a material track only: a skeleton has thousands of the others.
		std::unique_ptr<material_track> material;
		// Enum and tag tracks: the key last written, and the entity in `shadow` whose component holds what that write left in
		// the field, to see without allocating that someone else changed it.
		std::size_t last_key = std::numeric_limits<std::size_t>::max();
		entt::entity shadow = entt::null;
		entt::sparse_set* shadow_pool = nullptr;
	};

	// Transform tracks of one node that follow each other, as the clips of a skeleton have them. A frame that writes whole
	// values and keeps none (no blend, no preview) reads only this, not the track_state of each: with many skeletons those
	// do not fit the cache.
	struct pose_run
	{
		entt::entity entity = entt::null;
		std::uint32_t first = 0;
		std::uint8_t count = 0;
		// The tracks have the same times: one look for the segment serves them all.
		bool same_times = false;
		// Every track of the run is placed on `entity` since the last spawn.
		bool live = false;
		std::array<std::uint8_t, 3> channels{};
		std::array<std::uint32_t, 3> hints{};
	};

	// A clip resolved against a catalog. The bindings of the clip in one world share it and own it together: the last one
	// to go takes it along. Nothing of a single binding belongs here.
	struct clip_table
	{
		// Held, so the address stays the clip's own while the table lives: a reloaded clip is another object.
		std::shared_ptr<const timeline_desc> timeline;
		const component_catalog* catalog = nullptr;
		std::uint64_t catalog_version = 0;
		std::uint64_t layer_generation = 0;
		std::uint64_t material_generation = 0;
		bool with_descs = false;
		bool with_resources = false;
		// A track of the pseudo-component "material": only such a clip minds the generation above.
		bool has_material = false;

		std::vector<track_info> tracks;
		// The node ids of each distinct target.
		std::vector<std::vector<std::uint64_t>> targets;
		std::vector<pose_run> runs;
		std::vector<timeline_bind_error> errors;
		// What the keys of desc_ref tracks name: each binding loads and holds them itself.
		std::vector<res::tag> refs;
	};

	// In the world's ctx: the tables its bindings hold now.
	struct clip_tables;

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
		// A number's bytes.
		std::uint32_t size = 0;
		// Enum and tag fields: their ops.
		const desc::field_ops* leaf = nullptr;
		// A material parameter: the hash of its name, which stays while its place moves with the material.
		std::size_t param = 0;
		bool operator==(const kept_key&) const = default;
	};

	// In the world's ctx: the values its previews overwrote.
	struct kept_store;

	bound_timeline() = default;
	bound_timeline(const bound_timeline&) = delete;
	bound_timeline& operator=(const bound_timeline&) = delete;
	~bound_timeline();

	std::shared_ptr<const timeline_desc> timeline;
	std::shared_ptr<const clip_table> table;
	std::uint64_t layer_generation = 0;
	// The world's material_params_state::generation at the bind: another material compiler binds again (#1473).
	std::uint64_t material_generation = 0;
	// A track of the pseudo-component "material": only such a binding minds the generation above.
	bool has_material = false;
	const component_catalog* catalog = nullptr;
	std::uint64_t catalog_version = 0;
	entt::registry* registry = nullptr;
	entt::entity root = entt::null;
	std::vector<target_state> targets;
	std::vector<track_state> tracks;
	std::vector<pose_run> runs;
	// The node_index::spawn_generation the runs are live for.
	std::uint64_t runs_placed_at = std::numeric_limits<std::uint64_t>::max();
	std::vector<timeline_bind_error> errors;
	// The descs the keys of desc_ref tracks name.
	std::vector<res::res_handle<desc::desc_base>> loaded_refs;
	// The path of the target looked up last: one buffer for all of them.
	std::vector<std::uint64_t> lookup_path;
	desc::desc_system* descs = nullptr;
	bool keep_originals = false;
	// A transition of the player (detail::begin_blend_bases): a weighted write blends from the field's start value, of
	// every field, or of those `bases_against` (the clip it leaves) does not write.
	bool bases_on = false;
	std::shared_ptr<const bound_timeline> bases_against;
	// The store of the world this binding keeps values in, and the values it takes part in (keep_originals). Null while
	// it holds none; a store that goes with its world clears both.
	kept_store* store = nullptr;
	std::vector<kept_key> held;
	// One copy of a component per enum or tag track. It holds the layer's component types: the bound timeline must not
	// outlive the worlds of the layer it plays in.
	entt::registry shadow;
};

namespace
{
	using track_state = scn::bound_timeline::track_state;
	using track_info = scn::bound_timeline::track_info;
	using clip_table = scn::bound_timeline::clip_table;
	using pose_run = scn::bound_timeline::pose_run;
	using kept_key = scn::bound_timeline::kept_key;
	using kept_store = scn::bound_timeline::kept_store;
	using material_track = scn::bound_timeline::material_track;

	struct pose
	{
		glm::vec3 position{ 0.0f };
		glm::quat rotation = glm::quat_cast(glm::mat3(1.0f));
		glm::vec3 scale{ 1.0f };
	};

	enum class pose_read : std::uint8_t
	{
		exact,
		// An axis has no length: the matrix holds no rotation (the identity is read).
		flat,
		// The axes are not at right angles: no position, rotation and scale make the matrix (the nearest is read).
		sheared,
	};

	constexpr float k_flat_axis = 1e-6f;

	pose_read read_pose(const glm::mat4& matrix, pose& out)
	{
		glm::vec3 axis[3] = { glm::vec3(matrix[0]), glm::vec3(matrix[1]), glm::vec3(matrix[2]) };
		out.position = glm::vec3(matrix[3]);
		out.scale = glm::vec3{ glm::length(axis[0]), glm::length(axis[1]), glm::length(axis[2]) };
		out.rotation = glm::quat_cast(glm::mat3(1.0f));
		if (out.scale.x < k_flat_axis || out.scale.y < k_flat_axis || out.scale.z < k_flat_axis) {
			return pose_read::flat;
		}
		for (std::size_t i = 0; i < 3; ++i) {
			axis[i] /= out.scale[static_cast<glm::length_t>(i)];
		}
		// A mirror is kept as a negative x scale.
		if (glm::dot(glm::cross(axis[0], axis[1]), axis[2]) < 0.0f) {
			out.scale.x = -out.scale.x;
			axis[0] = -axis[0];
		}
		out.rotation = glm::normalize(glm::quat_cast(glm::mat3(axis[0], axis[1], axis[2])));
		constexpr float k_right_angle = 1e-3f;
		const bool sheared = std::fabs(glm::dot(axis[0], axis[1])) > k_right_angle || std::fabs(glm::dot(axis[0], axis[2])) > k_right_angle
			|| std::fabs(glm::dot(axis[1], axis[2])) > k_right_angle;
		return sheared ? pose_read::sheared : pose_read::exact;
	}

	glm::mat4 compose(const pose& at)
	{
		return glm::translate(glm::mat4(1.0f), at.position) * glm::mat4_cast(at.rotation) * glm::scale(glm::mat4(1.0f), at.scale);
	}

	bool flat_scale(const glm::vec3& scale)
	{
		return std::fabs(scale.x) < k_flat_axis || std::fabs(scale.y) < k_flat_axis || std::fabs(scale.z) < k_flat_axis;
	}

	std::array<float, 4> channel_floats(const pose& at, std::uint8_t channel)
	{
		if (channel == scn::k_trs_rotation) {
			return { at.rotation.x, at.rotation.y, at.rotation.z, at.rotation.w };
		}
		const glm::vec3& value = channel == scn::k_trs_position ? at.position : at.scale;
		return { value.x, value.y, value.z, 0.0f };
	}

	void assign_channel(pose& at, std::uint8_t channel, const std::array<float, 4>& value)
	{
		if (channel == scn::k_trs_rotation) {
			at.rotation.x = value[0];
			at.rotation.y = value[1];
			at.rotation.z = value[2];
			at.rotation.w = value[3];
			return;
		}
		(channel == scn::k_trs_position ? at.position : at.scale) = glm::vec3{ value[0], value[1], value[2] };
	}

	// A channel read back from a composed matrix differs from what was written by rounding: equal within a small tolerance,
	// a rotation also as its negation (the same rotation).
	bool same_channel(const std::array<float, 4>& a, const std::array<float, 4>& b, std::uint8_t channel)
	{
		const auto close_to = [](const std::array<float, 4>& x, const std::array<float, 4>& y, float sign) {
			for (std::size_t i = 0; i < 4; ++i) {
				if (std::fabs(x[i] - sign * y[i]) > 1e-4f * std::max(1.0f, std::fabs(x[i]))) {
					return false;
				}
			}
			return true;
		};
		return close_to(a, b, 1.0f) || (channel == scn::k_trs_rotation && close_to(a, b, -1.0f));
	}

	// What a preview overwrote, kept once per world however many previews write it (the first keeps it, the last one to let
	// go puts it back), with what a preview wrote there last: a value someone changed since is theirs, and stays.
	struct kept_value
	{
		kept_key key{};
		std::vector<scn::bound_timeline*> holders{};
		// Numbers: their bytes. Channels: x, y, z (w of a rotation) as floats, the last one as the matrix holds it.
		std::array<std::byte, 16> original{};
		std::array<std::byte, 16> last{};
		// Enum and tag fields: their JSON, written back through the component's patch_field.
		json::value original_json{};
		json::value last_json{};
		bool blob = false;
		std::size_t layout_size = 0;
		std::shared_ptr<const desc::schema_binding> schema{};
		scn::component_entry::patch_field_fn patch = nullptr;
		desc::desc_system* descs = nullptr;
		std::shared_ptr<const scn::timeline_desc> owner{};
		// Numbers: the track that kept it, named to a preview whose bytes would overlap.
		std::string writer{};
		// A parameter of material_params_override (#1473): `original` is its value when `had_bit`, else it was not set and
		// putting back takes the bit off (the component with it when no bit is left).
		bool material = false;
		std::string param{};
		bool had_bit = false;
	};

	struct kept_hash
	{
		std::size_t operator()(const kept_key& key) const noexcept
		{
			std::size_t seed = std::hash<std::uint32_t>{}(entt::to_integral(key.entity));
			const auto mix = [&seed](std::size_t value) { seed ^= value + 0x9e3779b97f4a7c15ull + (seed << 6) + (seed >> 2); };
			mix(key.pool);
			mix(key.channel);
			mix(key.offset);
			mix(key.size);
			mix(std::hash<const void*>{}(key.leaf));
			mix(key.param);
			return seed;
		}
	};

	// A node's whole local transform when a preview first wrote one of its channels: a channel put back takes the ones
	// it does not hold from the matrix, or from here where the matrix shows none (an axis scaled to 0).
	struct rest_pose
	{
		pose at{};
		std::uint32_t channels = 0;
	};

	// The store's watch on one pool: the values of a component removed from it go without being put back.
	struct pool_watch : scn::component_watch
	{
		kept_store* store = nullptr;
		entt::id_type pool = 0;
	};

	// The ctx slot of the store, which bindings and watches point at: it stays where it is.
	struct kept_slot
	{
		std::unique_ptr<kept_store> store;
	};
}

struct scn::bound_timeline::clip_tables
{
	std::unordered_map<const timeline_desc*, std::weak_ptr<const clip_table>> by_clip;
	// The size at which the entries of tables that are gone are dropped.
	std::size_t sweep_at = 16;
};

struct scn::bound_timeline::kept_store
{
	explicit kept_store(entt::registry& reg)
		: owner(&reg)
	{
	}
	kept_store(const kept_store&) = delete;
	kept_store& operator=(const kept_store&) = delete;
	~kept_store()
	{
		for (bound_timeline* member : members) {
			member->store = nullptr;
			member->held.clear();
		}
	}

	entt::registry* owner = nullptr;
	std::unordered_map<kept_key, kept_value, kept_hash> values;
	// How many values each entity has: a removal elsewhere is passed over without a look at the values.
	std::unordered_map<entt::entity, std::uint32_t> per_entity;
	std::unordered_map<entt::entity, rest_pose> rests;
	// By the pool of kept_key (0: local_transform). Connected for as long as the world lives.
	std::unordered_map<entt::id_type, std::unique_ptr<pool_watch>> watches;
	std::vector<bound_timeline*> members;
};

namespace
{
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

	kept_key channel_key(entt::entity entity, std::uint8_t channel)
	{
		return kept_key{ entity, 0, channel, 0, 0, nullptr };
	}

	kept_store* find_store(entt::registry& reg)
	{
		auto* slot = reg.ctx().find<kept_slot>();
		return slot ? slot->store.get() : nullptr;
	}

	kept_store& store_of(entt::registry& reg)
	{
		auto& slot = reg.ctx().emplace<kept_slot>();
		if (!slot.store) {
			slot.store = std::make_unique<kept_store>(reg);
		}
		return *slot.store;
	}

	using kept_iterator = std::unordered_map<kept_key, kept_value, kept_hash>::iterator;

	kept_iterator erase_value(kept_store& store, kept_iterator it)
	{
		const kept_key& key = it->first;
		if (const auto count = store.per_entity.find(key.entity); count != store.per_entity.end() && --count->second == 0) {
			store.per_entity.erase(count);
		}
		if (key.pool == 0) {
			if (const auto rest = store.rests.find(key.entity); rest != store.rests.end() && --rest->second.channels == 0) {
				store.rests.erase(rest);
			}
		}
		return store.values.erase(it);
	}

	// A component removed (its entity destroyed too): another one added in its place is not what was kept.
	void on_kept_destroyed(scn::component_watch& watch, entt::registry&, entt::entity entity)
	{
		const auto& pool = static_cast<pool_watch&>(watch);
		kept_store& store = *pool.store;
		if (!store.per_entity.contains(entity)) {
			return;
		}
		for (auto it = store.values.begin(); it != store.values.end();) {
			it = it->first.entity == entity && it->first.pool == pool.pool ? erase_value(store, it) : std::next(it);
		}
	}

	void watch_pool(kept_store& store, entt::id_type pool, const scn::component_entry* entry)
	{
		if (store.watches.contains(pool)) {
			return;
		}
		auto watch = std::make_unique<pool_watch>();
		watch->destroyed = &on_kept_destroyed;
		watch->store = &store;
		watch->pool = pool;
		if (pool == 0) {
			scn::detail::watch_destroy<scn::local_transform>(*store.owner, entt::type_hash<scn::local_transform>::value(), *watch);
		} else {
			ASSERT_MSG(entry && entry->watch_destroy, "a kept component has no watch_destroy: its removal would leave its kept value behind");
			if (entry && entry->watch_destroy) {
				entry->watch_destroy(*store.owner, entry->id, *watch);
			}
		}
		store.watches.emplace(pool, std::move(watch));
	}

	void leave_store(scn::bound_timeline& bound)
	{
		if (bound.store) {
			std::erase(bound.store->members, &bound);
			bound.store = nullptr;
		}
	}

	void dispatch_updated(entt::registry& reg, entt::entity entity)
	{
		if (auto* updated = reg.ctx().find<ecs::event<scn::transform_updated>>()) {
			updated->emit(entity);
		}
	}

	std::string node_name(const entt::registry& reg, entt::entity entity)
	{
		if (const auto* name = reg.try_get<scn::name_component>(entity); name && !name->name.empty()) {
			return name->name;
		}
		return std::format("entity {}", entt::to_integral(entity));
	}

	std::string_view channel_name(std::uint8_t channel)
	{
		return channel == scn::k_trs_position ? "position" : channel == scn::k_trs_rotation ? "rotation" : "scale";
	}

	void put_back_channel(entt::registry& reg, const kept_value& value, const rest_pose* rest)
	{
		const entt::entity entity = value.key.entity;
		auto* local = reg.try_get<scn::local_transform>(entity);
		if (!local) {
			return;
		}
		const std::uint8_t channel = value.key.channel;
		// A write of this frame the transform phase has not made yet is the preview's too.
		if (auto* trs = reg.try_get<scn::animated_trs>(entity)) {
			trs->mask = static_cast<std::uint8_t>(trs->mask & ~channel);
		}
		const std::array<float, 4> original = floats_of(value.original);
		if (channel == scn::k_trs_position) {
			// The translation column alone: a matrix that is no position, rotation and scale keeps the rest of itself.
			const glm::vec3 now(local->local[3]);
			if (same_channel({ now.x, now.y, now.z, 0.0f }, floats_of(value.last), channel)) {
				local->local[3] = glm::vec4(original[0], original[1], original[2], 1.0f);
				dispatch_updated(reg, entity);
			}
			return;
		}
		pose now;
		const pose_read read = read_pose(local->local, now);
		if (read == pose_read::sheared) {
			egLOG_WARN("timeline", "node '{}': its transform is sheared, the {} a preview wrote there is left as it is", node_name(reg, entity), channel_name(channel));
			return;
		}
		if (!same_channel(channel_floats(now, channel), floats_of(value.last), channel)) {
			return;
		}
		if (read == pose_read::flat) {
			// The rotation the node last showed; its rest pose when nothing animated it since.
			if (const auto* trs = reg.try_get<scn::animated_trs>(entity)) {
				now.rotation = trs->held_rotation;
			} else if (rest) {
				now.rotation = rest->at.rotation;
			}
		}
		assign_channel(now, channel, original);
		local->local = compose(now);
		dispatch_updated(reg, entity);
	}

	std::byte* param_bytes(scn::material_params_override& own, const rnd::object_param_place& at)
	{
		return reinterpret_cast<std::byte*>(own.values) + at.offset;
	}

	const std::byte* param_bytes(const scn::material_params_override& own, const rnd::object_param_place& at)
	{
		return reinterpret_cast<const std::byte*>(own.values) + at.offset;
	}

	// Where the object holds a value of its own for the parameter; nullopt: it has none.
	std::optional<rnd::object_param_place> held_param(const scn::material_params_override* own, std::string_view name)
	{
		if (!own || !own->block) {
			return std::nullopt;
		}
		const std::optional<rnd::object_param_place> at = rnd::object_param_place_of(*own->block, name);
		return at && (own->mask & (1u << at->bit)) != 0 ? at : std::nullopt;
	}

	void drop_param(entt::registry& reg, entt::entity entity, scn::material_params_override& own, const rnd::object_param_place& at)
	{
		own.mask &= ~(1u << at.bit);
		if (own.mask == 0) {
			reg.remove<scn::material_params_override>(entity);
		}
	}

	// The last binding let go: the original goes back where it still holds what a preview wrote there last.
	void put_back(entt::registry& reg, const kept_value& value, const rest_pose* rest)
	{
		const entt::entity entity = value.key.entity;
		if (!reg.valid(entity)) {
			return;
		}
		if (value.key.pool == 0) {
			put_back_channel(reg, value, rest);
			return;
		}
		if (value.material) {
			auto* own = reg.try_get<scn::material_params_override>(entity);
			const std::optional<rnd::object_param_place> at = held_param(own, value.param);
			if (!at || std::memcmp(param_bytes(*own, *at), value.last.data(), at->size) != 0) {
				return;
			}
			if (value.had_bit) {
				std::memcpy(param_bytes(*own, *at), value.original.data(), at->size);
				return;
			}
			drop_param(reg, entity, *own, *at);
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
			if (std::memcmp(address, value.last.data(), value.key.size) == 0) {
				std::memcpy(address, value.original.data(), value.key.size);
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
		if (now != value.last_json || !value.patch || !value.schema) {
			return;
		}
		desc::read_context read;
		read.system = value.descs;
		read.owner = value.owner.get();
		value.patch(*value.schema, reg, entity, value.key.offset, *value.key.leaf, value.original_json, read);
	}

	// Lets go of the kept values `which` names; the last binding to let go of one puts it back.
	template<class Which>
	void release_kept(scn::bound_timeline& bound, Which&& which)
	{
		kept_store* store = bound.store;
		for (auto held = bound.held.begin(); held != bound.held.end();) {
			if (!which(*held)) {
				++held;
				continue;
			}
			const kept_key key = *held;
			held = bound.held.erase(held);
			if (!store) {
				continue;
			}
			const auto it = store->values.find(key);
			if (it == store->values.end()) {
				continue;
			}
			std::erase(it->second.holders, &bound);
			if (!it->second.holders.empty()) {
				continue;
			}
			std::optional<rest_pose> rest;
			if (key.pool == 0) {
				if (const auto found = store->rests.find(key.entity); found != store->rests.end()) {
					rest = found->second;
				}
			}
			const kept_value value = std::move(it->second);
			erase_value(*store, it);
			// Putting back may run handlers that change the store: nothing of it is held across.
			put_back(*store->owner, value, rest ? &*rest : nullptr);
		}
		if (bound.held.empty()) {
			leave_store(bound);
		}
	}

	void release_all_kept(scn::bound_timeline& bound)
	{
		release_kept(bound, [](const kept_key&) { return true; });
	}

	// The value at `key`, kept by `snapshot` when no preview keeps it yet (false: nothing to keep); the binding holds it.
	template<class Snapshot>
	kept_value* acquire(scn::bound_timeline& bound, entt::registry& reg, const kept_key& key, const scn::component_entry* entry, Snapshot&& snapshot)
	{
		kept_store& store = store_of(reg);
		if (bound.store && bound.store != &store) {
			release_all_kept(bound);
		}
		auto it = store.values.find(key);
		if (it == store.values.end()) {
			kept_value value;
			value.key = key;
			if (!snapshot(value, store)) {
				return nullptr;
			}
			value.last = value.original;
			value.last_json = value.original_json;
			it = store.values.emplace(key, std::move(value)).first;
			++store.per_entity[key.entity];
			if (key.pool == 0) {
				++store.rests[key.entity].channels;
			}
			watch_pool(store, key.pool, entry);
		}
		if (std::ranges::find(it->second.holders, &bound) == it->second.holders.end()) {
			it->second.holders.push_back(&bound);
		}
		if (std::ranges::find(bound.held, key) == bound.held.end()) {
			bound.held.push_back(key);
		}
		if (!bound.store) {
			bound.store = &store;
			store.members.push_back(&bound);
		}
		return &it->second;
	}

	kept_value* find_kept(entt::registry& reg, const kept_key& key)
	{
		kept_store* store = find_store(reg);
		if (!store) {
			return nullptr;
		}
		const auto it = store->values.find(key);
		return it == store->values.end() ? nullptr : &it->second;
	}

	std::uint64_t material_generation_of(const entt::registry* reg)
	{
		const auto* layout = reg ? reg->ctx().find<scn::material_params_layout>() : nullptr;
		return layout && layout->state ? layout->state->generation : 0;
	}

	std::atomic<std::uint64_t> entity_lookups{ 0 };

	constexpr std::size_t k_no_key = std::numeric_limits<std::size_t>::max();

	void log_off(const scn::timeline_bind_error& error)
	{
		egLOG_WARN("timeline", "track {} of a timeline is off: {} ({})", error.track, error.reason, error.pointer);
	}

	void fail(scn::bound_timeline& bound, std::size_t index, std::string_view field, std::string reason)
	{
		bound.tracks[index].disabled = true;
		bound.errors.push_back({ index, std::format("/tracks/{}{}", index, field), std::move(reason) });
		log_off(bound.errors.back());
	}

	// Each binding of the clip logs it (bind_all).
	void fail(clip_table& table, std::size_t index, std::string_view field, std::string reason)
	{
		table.tracks[index].disabled = true;
		table.errors.push_back({ index, std::format("/tracks/{}{}", index, field), std::move(reason) });
	}

	// What one bind works with: the ids of the track at hand, and the targets found so far by the hash of their ids.
	struct bind_scratch
	{
		static constexpr std::uint32_t k_none = std::numeric_limits<std::uint32_t>::max();

		std::vector<std::uint64_t> ids;
		// A target per bucket, and for a target the one before it in its bucket.
		std::vector<std::uint32_t> buckets;
		std::vector<std::uint32_t> before;
		std::size_t last = 0;

		explicit bind_scratch(std::size_t tracks) : buckets(std::bit_ceil(tracks + 1), k_none) {}

		std::uint32_t& bucket()
		{
			std::uint64_t seed = ids.size();
			for (const std::uint64_t id : ids) {
				seed = (seed ^ id) * 0x9e3779b97f4a7c15ull;
				seed ^= seed >> 32;
			}
			return buckets[static_cast<std::size_t>(seed) & (buckets.size() - 1)];
		}
	};

	std::size_t target_of(clip_table& table, bind_scratch& scratch)
	{
		// The tracks of a node usually follow each other.
		if (!table.targets.empty() && table.targets[scratch.last] == scratch.ids) {
			return scratch.last;
		}
		std::uint32_t& head = scratch.bucket();
		for (std::uint32_t at = head; at != bind_scratch::k_none; at = scratch.before[at]) {
			if (table.targets[at] == scratch.ids) {
				return scratch.last = at;
			}
		}
		scratch.last = table.targets.size();
		table.targets.push_back(scratch.ids);
		scratch.before.push_back(std::exchange(head, static_cast<std::uint32_t>(scratch.last)));
		return scratch.last;
	}

	// Reported, the track stays on.
	void warn(scn::bound_timeline& bound, std::size_t index, std::string_view field, std::string reason)
	{
		scn::timeline_bind_error warning{ index, std::format("/tracks/{}{}", index, field), std::move(reason), true };
		egLOG_WARN("timeline", "track {} of a timeline: {} ({})", index, warning.reason, warning.pointer);
		bound.errors.push_back(std::move(warning));
	}

	// The schema part: what the track's component and path are, checked against the track's type.
	void resolve_track(clip_table& table, const scn::timeline_bind_context& ctx, bind_scratch& scratch, std::size_t index)
	{
		const scn::timeline_track& track = ctx.timeline->tracks[index];
		track_info& state = table.tracks[index];
		if (track.invalid) {
			// The load already warned about it.
			state.disabled = true;
			table.errors.push_back({ index, std::format("/tracks/{}", index), "the track has a problem the load reported" });
			return;
		}
		scratch.ids.clear();
		for (std::size_t i = 0; i < track.target.size(); ++i) {
			const std::optional<std::uint64_t> id = desc::parse_node_id(track.target[i]);
			if (!id) {
				fail(table, index, std::format("/target/{}", i), std::format("'{}' is no node id", track.target[i]));
				return;
			}
			scratch.ids.push_back(*id);
		}
		state.target = target_of(table, scratch);

		if (track.component == scn::transform_pseudo_component) {
			state.trs = true;
			if (track.path == "/position" && track.type == scn::timeline_value_type::vec3) {
				state.trs_bit = scn::k_trs_position;
			} else if (track.path == "/rotation" && track.type == scn::timeline_value_type::quat) {
				state.trs_bit = scn::k_trs_rotation;
			} else if (track.path == "/scale" && track.type == scn::timeline_value_type::vec3) {
				state.trs_bit = scn::k_trs_scale;
			} else {
				fail(table, index, "/path", std::format("a transform track is /position (vec3), /rotation (quat) or /scale (vec3), not {}", track.path));
			}
			return;
		}
		if (track.component == scn::material_pseudo_component) {
			state.material = true;
			if (std::string problem = scn::material_track_problem(track.path, track.type); !problem.empty()) {
				fail(table, index, scn::material_param_of(track.path) ? "/type" : "/path", std::move(problem));
				return;
			}
			if (ctx.registry) {
				if (const auto* layout = ctx.registry->ctx().find<scn::material_params_layout>(); layout && layout->state && !layout->state->phong) {
					// Refused for now: the engine's compiler coming back (a new generation) must rebind it.
					table.has_material = true;
					fail(table, index, "/component", "the world's materials are made by a module's material compiler: in v1 an object's own material parameters are drawn only with the engine's phong_params (EPIC-83 section 7)");
					return;
				}
			}
			// The derived component's entry: a preview keeps its slots in the world's store, watched like any component. Only a
			// preview needs it.
			state.entry = ctx.catalog ? ctx.catalog->find(scn::material_params_override_name) : nullptr;
			table.has_material = true;
			return;
		}

		const scn::timeline_field field = scn::check_timeline_field(ctx.catalog, track.component, track.path, track.type, ctx.descs != nullptr);
		state.entry = field.entry;
		state.blob = field.blob;
		if (!field.reason.empty()) {
			fail(table, index, field.at, field.reason);
			return;
		}
		if (!scn::is_written_through_entry(track.type)) {
			state.offset = field.offset;
			return;
		}
		state.leaf = field.leaf;
		state.parent_offset = field.parent_offset;

		if (track.type == scn::timeline_value_type::enum_) {
			state.step_values.reserve(track.enums.size());
			for (std::size_t i = 0; i < track.enums.size(); ++i) {
				if (field.leaf->enumeration && !field.leaf->enumeration->find(track.enums[i])) {
					fail(table, index, std::format("/enums/{}", i), std::format("'{}' is no value of {}", track.enums[i], field.leaf->enumeration->name));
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
				table.refs.push_back(tag);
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
		const std::vector<std::uint64_t>& ids = bound.table->targets[target];
		if (ids.empty()) {
			state.entity = ctx.root;
		} else if (const auto* root_id = reg.try_get<scn::node_id_component>(ctx.root)) {
			std::vector<std::uint64_t>& path = bound.lookup_path;
			path.assign(root_id->path.begin(), root_id->path.end());
			path.insert(path.end(), ids.begin(), ids.end());
			state.entity = scn::node_index::get(reg).find(path);
		}
		return state.entity;
	}

	entt::sparse_set* pool_of(entt::registry& reg, const track_state& state)
	{
		// A component without a C++ type lives in a pool of desc::dyn_blob under its own id: the same lookup finds it.
		if (state.info->material) {
			// A material track writes an object that draws a material: without one it waits, parked.
			return reg.storage(entt::type_hash<scn::material_desc_component>::value());
		}
		return reg.storage(state.info->trs ? entt::type_hash<scn::local_transform>::value() : state.info->entry->id);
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
		const entt::entity entity = target_entity(bound, ctx, spawn, state.info->target);
		if (entity != state.entity) {
			const entt::entity before = state.entity;
			forget_place(state);
			state.entity = entity;
			// Another node: a transition's start value is taken again from it.
			state.base_checked = false;
			state.from_base = false;
			// A preview's values on the node the track left go back now, once no other track of the timeline writes it.
			if (before != entt::null && !bound.held.empty()
				&& std::ranges::none_of(bound.tracks, [before](const track_state& other) { return other.entity == before; })) {
				release_kept(bound, [before](const kept_key& key) { return key.entity == before; });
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

	// Two tracks writing the same bytes of a node would take turns: the later one is off.
	bool overlaps(const track_info& a, const scn::timeline_track& first, const track_info& b, const scn::timeline_track& second)
	{
		if (a.target != b.target || a.trs != b.trs || a.material != b.material) {
			return false;
		}
		if (a.trs) {
			return a.trs_bit == b.trs_bit;
		}
		if (a.material) {
			return first.path == second.path;
		}
		if (a.entry != b.entry) {
			return false;
		}
		if (a.leaf || b.leaf) {
			return a.leaf == b.leaf && a.parent_offset == b.parent_offset;
		}
		return a.offset < b.offset + scn::timeline_field_bytes(second.type) && b.offset < a.offset + scn::timeline_field_bytes(first.type);
	}

	void refuse_overlaps(clip_table& table)
	{
		constexpr std::size_t none = std::numeric_limits<std::size_t>::max();
		// The tracks that are on, chained by their node from the last to the first.
		std::vector<std::size_t> last_of(table.targets.size(), none);
		std::vector<std::size_t> before(table.tracks.size(), none);
		for (std::size_t later = 0; later < table.tracks.size(); ++later) {
			const track_info& state = table.tracks[later];
			if (state.disabled) {
				continue;
			}
			std::size_t first = none;
			for (std::size_t earlier = last_of[state.target]; earlier != none; earlier = before[earlier]) {
				if (overlaps(table.tracks[earlier], table.timeline->tracks[earlier], state, table.timeline->tracks[later])) {
					first = earlier;
				}
			}
			if (first != none) {
				fail(table, later, "/path", std::format("'{}' of '{}' overlaps what /tracks/{}/path ('{}') writes on the same node",
					table.timeline->tracks[later].path, table.timeline->tracks[later].component, first, table.timeline->tracks[first].path));
				continue;
			}
			before[later] = std::exchange(last_of[state.target], later);
		}
	}

	void find_runs(clip_table& table)
	{
		const auto fits = [&](std::size_t index) {
			return table.tracks[index].trs && !table.tracks[index].disabled && scn::detail::has_samples(table.timeline->tracks[index]);
		};
		for (std::size_t first = 0; first < table.tracks.size();) {
			if (!fits(first)) {
				++first;
				continue;
			}
			pose_run run;
			run.first = static_cast<std::uint32_t>(first);
			run.same_times = true;
			std::size_t next = first;
			// No more than three: a node has three channels, and two tracks of one channel do not both stay on.
			while (next < table.tracks.size() && run.count < run.hints.size() && fits(next) && table.tracks[next].target == table.tracks[first].target) {
				run.same_times = run.same_times && table.timeline->tracks[next].times == table.timeline->tracks[first].times;
				run.channels[run.count] = table.tracks[next].trs_bit;
				++run.count;
				++next;
			}
			table.runs.push_back(run);
			first = next;
		}
	}

	void check_material(scn::bound_timeline& bound, entt::registry& reg, std::size_t index, track_state& state, const scn::timeline_track& track);

	// The parameter a material track names; empty for a path a bind refused.
	std::string_view param_of(const scn::timeline_track& track)
	{
		return scn::material_param_of(track.path).value_or(std::string_view{});
	}

	bool writes_now(const track_state& other)
	{
		return !other.disabled && !other.parked && other.entity != entt::null && (!other.material || !other.material->refused);
	}

	// The table of the clip in this world: one that a binding holds already, or a new one.
	std::shared_ptr<const clip_table> table_of(const scn::timeline_bind_context& ctx)
	{
		const std::uint64_t catalog_version = ctx.catalog ? ctx.catalog->version() : 0;
		const std::uint64_t material_generation = material_generation_of(ctx.registry);
		scn::bound_timeline::clip_tables* tables = ctx.registry ? &ctx.registry->ctx().emplace<scn::bound_timeline::clip_tables>() : nullptr;
		if (tables) {
			if (const auto it = tables->by_clip.find(ctx.timeline.get()); it != tables->by_clip.end()) {
				std::shared_ptr<const clip_table> known = it->second.lock();
				if (known && known->catalog == ctx.catalog && known->catalog_version == catalog_version && known->layer_generation == ctx.layer_generation
					&& (!known->has_material || known->material_generation == material_generation)
					&& known->with_descs == (ctx.descs != nullptr) && known->with_resources == (ctx.resources != nullptr)) {
					return known;
				}
			}
		}
		// Not make_shared: the entry left in clip_tables would keep the memory of a table that is gone.
		std::unique_ptr<clip_table> made = std::make_unique<clip_table>();
		made->timeline = ctx.timeline;
		made->catalog = ctx.catalog;
		made->catalog_version = catalog_version;
		made->layer_generation = ctx.layer_generation;
		made->material_generation = material_generation;
		made->with_descs = ctx.descs != nullptr;
		made->with_resources = ctx.resources != nullptr;
		made->tracks.resize(ctx.timeline->tracks.size());
		bind_scratch scratch(made->tracks.size());
		for (std::size_t i = 0; i < made->tracks.size(); ++i) {
			resolve_track(*made, ctx, scratch, i);
		}
		refuse_overlaps(*made);
		find_runs(*made);
		std::shared_ptr<const clip_table> table = std::move(made);
		if (tables) {
			if (tables->by_clip.size() >= tables->sweep_at) {
				std::erase_if(tables->by_clip, [](const auto& known) { return known.second.expired(); });
				tables->sweep_at = std::max<std::size_t>(16, tables->by_clip.size() * 2);
			}
			tables->by_clip[ctx.timeline.get()] = table;
		}
		return table;
	}

	// Places the tracks and leaves the runs ready, so the first frame writes them in one pass already.
	void place_all(scn::bound_timeline& bound, const scn::timeline_bind_context& ctx)
	{
		const std::uint64_t spawn = scn::node_index::get(*ctx.registry).spawn_generation();
		for (std::size_t i = 0; i < bound.tracks.size(); ++i) {
			track_state& state = bound.tracks[i];
			if (state.disabled) {
				continue;
			}
			// The transform tracks of a node stand at one place.
			if (const track_state* before = i > 0 ? &bound.tracks[i - 1] : nullptr;
				before && !before->disabled && before->info->trs && state.info->trs && before->info->target == state.info->target) {
				state.entity = before->entity;
				state.pool = before->pool;
				state.parked = before->parked;
				continue;
			}
			if (place(bound, ctx, spawn, state) && state.info->material) {
				// At the bind already, so tween() and the first frame see the warning.
				check_material(bound, *ctx.registry, i, state, ctx.timeline->tracks[i]);
			}
		}
		for (pose_run& run : bound.runs) {
			run.entity = bound.tracks[run.first].entity;
			run.live = writes_now(bound.tracks[run.first]);
		}
		bound.runs_placed_at = spawn;
	}

	void bind_all(scn::bound_timeline& bound, const scn::timeline_bind_context& ctx)
	{
		// What the material tracks of the old bind set in this world: a value the new bind does not write goes off at once
		// (a preview's went back already, through the store).
		struct material_value
		{
			entt::entity entity = entt::null;
			std::string param;
			std::array<std::byte, 16> last{};
		};
		std::vector<material_value> material_values;
		if (!bound.keep_originals && ctx.registry && bound.registry == ctx.registry) {
			for (std::size_t i = 0; i < bound.tracks.size(); ++i) {
				const track_state& state = bound.tracks[i];
				if (state.material && state.material->wrote && state.entity != entt::null) {
					material_values.push_back({ state.entity, std::string{ param_of(bound.timeline->tracks[i]) }, state.material->last });
				}
			}
		}
		bound.timeline = ctx.timeline;
		bound.layer_generation = ctx.layer_generation;
		bound.material_generation = material_generation_of(ctx.registry);
		bound.catalog = ctx.catalog;
		bound.catalog_version = ctx.catalog ? ctx.catalog->version() : 0;
		bound.registry = ctx.registry;
		bound.root = ctx.root;
		bound.descs = ctx.descs;
		bound.errors.clear();
		bound.has_material = false;
		bound.targets.clear();
		bound.tracks.clear();
		bound.loaded_refs.clear();
		bound.table.reset();
		bound.runs.clear();
		bound.shadow.clear();
		if (!ctx.timeline) {
			return;
		}
		bound.table = table_of(ctx);
		const clip_table& table = *bound.table;
		bound.has_material = table.has_material;
		bound.errors = table.errors;
		for (const scn::timeline_bind_error& error : bound.errors) {
			// The load warned about an invalid track.
			if (!ctx.timeline->tracks[error.track].invalid) {
				log_off(error);
			}
		}
		for (const res::tag& ref : table.refs) {
			bound.loaded_refs.push_back(ctx.resources->require<desc::desc_base>(ref));
		}
		bound.targets.resize(table.targets.size());
		bound.runs = table.runs;
		bound.tracks.resize(table.tracks.size());
		for (std::size_t i = 0; i < bound.tracks.size(); ++i) {
			bound.tracks[i].info = &table.tracks[i];
			bound.tracks[i].disabled = table.tracks[i].disabled;
			if (table.tracks[i].material) {
				bound.tracks[i].material = std::make_unique<material_track>();
			}
		}
		if (!ctx.registry) {
			return;
		}
		place_all(bound, ctx);
		for (const material_value& dropped : material_values) {
			const entt::entity entity = dropped.entity;
			bool written = false;
			for (std::size_t i = 0; i < bound.tracks.size() && !written; ++i) {
				const track_state& state = bound.tracks[i];
				written = state.material && writes_now(state) && state.entity == entity && param_of(ctx.timeline->tracks[i]) == dropped.param;
			}
			auto* own = written || !ctx.registry->valid(entity) ? nullptr : ctx.registry->try_get<scn::material_params_override>(entity);
			const std::optional<rnd::object_param_place> at = held_param(own, dropped.param);
			// Someone wrote the value after this binding (a tween, another player): theirs stays.
			if (at && std::memcmp(param_bytes(*own, *at), dropped.last.data(), at->size) == 0) {
				drop_param(*ctx.registry, entity, *own, *at);
			}
		}
	}

	// The blob of a component without a C++ type, when it is laid out by the schema the track was bound with.
	desc::dyn_blob* blob_of(const track_state& state)
	{
		auto* blob = static_cast<desc::dyn_blob*>(state.pool->value(state.entity));
		return blob->bytes.size() == state.info->entry->schema->schema->layout.size ? blob : nullptr;
	}

	// The address of a numeric field; null for a blob of another layout (and for a transform track, which has none).
	std::byte* number_address(const track_state& state)
	{
		if (state.info->trs || state.info->material) {
			return nullptr;
		}
		if (state.info->blob) {
			desc::dyn_blob* blob = blob_of(state);
			return blob ? blob->bytes.data() + state.info->offset : nullptr;
		}
		return static_cast<std::byte*>(state.pool->value(state.entity)) + state.info->offset;
	}

	// Another preview keeps bytes of the same component of the node that overlap these, under another key: one of them
	// would put back a value the other changed.
	const kept_value* overlapping(entt::registry& reg, const kept_key& key)
	{
		const kept_store* store = find_store(reg);
		if (!store || !store->per_entity.contains(key.entity) || store->values.contains(key)) {
			return nullptr;
		}
		for (const auto& [other, value] : store->values) {
			if (other.entity == key.entity && other.pool == key.pool && !other.leaf && other.offset < key.offset + key.size
				&& key.offset < other.offset + other.size) {
				return &value;
			}
		}
		return nullptr;
	}

	// The value a numeric track is about to overwrite, kept while the binding keeps originals. `refused`: the reason it
	// may not write.
	kept_value* keep_number(scn::bound_timeline& bound, entt::registry& reg, const track_state& state, std::size_t size, std::size_t index,
		std::string& refused)
	{
		if (!bound.keep_originals || state.info->material) {
			return nullptr;
		}
		if (state.info->trs) {
			return acquire(bound, reg, channel_key(state.entity, state.info->trs_bit), nullptr, [&](kept_value& value, kept_store& store) {
				const auto* local = reg.try_get<scn::local_transform>(state.entity);
				if (!local) {
					return false;
				}
				const auto [rest, made] = store.rests.try_emplace(state.entity);
				if (made && read_pose(local->local, rest->second.at) == pose_read::flat) {
					if (const auto* trs = reg.try_get<scn::animated_trs>(state.entity)) {
						rest->second.at.rotation = trs->held_rotation;
					}
				}
				// The channel as it is now: another preview may have kept the node earlier, and someone changed it since.
				pose now;
				if (read_pose(local->local, now) == pose_read::flat) {
					now.rotation = rest->second.at.rotation;
				}
				value.original = bytes_of(channel_floats(now, state.info->trs_bit));
				return true;
			});
		}
		const kept_key key{ state.entity, state.info->entry->id, 0, state.info->offset, static_cast<std::uint32_t>(size), nullptr };
		if (const kept_value* other = overlapping(reg, key)) {
			refused = std::format("another preview on this node writes bytes of '{}' that overlap these ({})", state.info->entry->name, other->writer);
			return nullptr;
		}
		return acquire(bound, reg, key, state.info->entry, [&](kept_value& value, kept_store&) {
			const std::byte* address = number_address(state);
			if (!address) {
				return false;
			}
			value.writer = std::format("/tracks/{}/path of '{}'", index, bound.timeline ? bound.timeline->get_tag().view() : std::string_view{});
			std::memcpy(value.original.data(), address, size);
			value.blob = state.info->blob;
			value.layout_size = state.info->blob ? state.info->entry->schema->schema->layout.size : 0;
			value.schema = state.info->entry->schema;
			return true;
		});
	}

	// The animated_trs of a node, made on its first write with the rotation its matrix shows.
	scn::animated_trs& trs_of(entt::registry& reg, entt::entity entity)
	{
		if (auto* trs = reg.try_get<scn::animated_trs>(entity)) {
			return *trs;
		}
		scn::animated_trs made;
		if (const auto* local = reg.try_get<scn::local_transform>(entity)) {
			pose now;
			if (read_pose(local->local, now) != pose_read::flat) {
				made.held_rotation = now.rotation;
			}
		}
		return reg.emplace<scn::animated_trs>(entity, made);
	}

	void note_written(kept_value& value, const std::array<std::byte, 16>& written)
	{
		value.last = written;
	}

	void note_written(kept_value& value, json::value written)
	{
		value.last_json = std::move(written);
	}

	std::array<std::byte, 16> bytes_at(const std::byte* address, std::size_t size)
	{
		std::array<std::byte, 16> out{};
		std::memcpy(out.data(), address, size);
		return out;
	}

	// `refused` set: the track may not write (it is not written). False: a blob laid out by another version of the
	// component's schema, which the track's offset does not fit.
	// What a channel of a node holds before a track of this frame writes it: what an earlier binding wrote this frame
	// (animated_trs), else what local_transform shows.
	std::array<float, 4> channel_now(const entt::registry& reg, entt::entity entity, std::uint8_t channel)
	{
		if (const auto* trs = reg.try_get<scn::animated_trs>(entity); trs && (trs->mask & channel) != 0) {
			if (channel == scn::k_trs_rotation) {
				return { trs->rotation.x, trs->rotation.y, trs->rotation.z, trs->rotation.w };
			}
			const glm::vec3& value = channel == scn::k_trs_position ? trs->position : trs->scale;
			return { value.x, value.y, value.z, 0.0f };
		}
		pose now;
		if (const auto* local = reg.try_get<scn::local_transform>(entity)) {
			if (read_pose(local->local, now) == pose_read::flat) {
				if (const auto* trs = reg.try_get<scn::animated_trs>(entity)) {
					now.rotation = trs->held_rotation;
				}
			}
		}
		return channel_floats(now, channel);
	}

	glm::quat quat_of(const std::array<float, 4>& xyzw)
	{
		glm::quat out;
		out.x = xyzw[0];
		out.y = xyzw[1];
		out.z = xyzw[2];
		out.w = xyzw[3];
		return out;
	}

	// `defines` has NAME or "NAME VALUE".
	bool names_define(const std::vector<std::string>& defines, std::string_view name)
	{
		return std::ranges::any_of(defines, [name](const std::string& define) {
			return define == name || (define.size() > name.size() && define.starts_with(name) && define[name.size()] == ' ');
		});
	}

	// The material's defines and its shader's, as the material compiler joins them.
	std::vector<std::string> material_defines(const scn::material_desc& material)
	{
		std::vector<std::string> defines = material.defines;
		if (const auto shader = material.shader.get()) {
			defines.insert(defines.end(), shader->defines.begin(), shader->defines.end());
		}
		return defines;
	}

	// A parameter as the material compiler packs it (pack_material_params, #1461). A shader that declares no
	// parameters takes the material's value of the right type, else phong's default. One that declares some draws the
	// material's value of the right type, else the declared default; a name it does not declare is the const fallback of
	// phong_model_lib.frag, which is phong's default.
	glm::vec4 material_param(const scn::material_desc& material, std::string_view name, std::size_t components, glm::vec4 phong_default)
	{
		const auto with = [&](glm::vec4 value, const std::vector<float>& floats) {
			for (std::size_t i = 0; i < std::min(floats.size(), components); ++i) {
				value[static_cast<glm::length_t>(i)] = floats[i];
			}
			return value;
		};
		std::optional<glm::vec4> own;
		if (const std::optional<std::vector<float>> floats = material.uniform_floats(name); floats && (components == 4 ? floats->size() >= 4 : floats->size() == components)) {
			own = with(phong_default, *floats);
		}
		const auto shader = material.shader.get();
		const bool declares = shader && std::ranges::any_of(shader->parameters, [](const rnd::shader_parameter& parameter) { return parameter.usable; });
		if (!declares) {
			return own.value_or(phong_default);
		}
		const auto declared = std::ranges::find_if(shader->parameters, [&](const rnd::shader_parameter& parameter) {
			return parameter.usable && parameter.name == name;
		});
		if (declared == shader->parameters.end()) {
			return phong_default;
		}
		return own ? *own : with(glm::vec4{ 0.0f }, declared->default_value);
	}

	// The cutoff that decides the ALPHA_TEST variant (rnd_material_compiler.cpp, alpha_cutoff_of): the material's number,
	// else the declared default, else phong's.
	float alpha_cutoff_of(const scn::material_desc& material)
	{
		if (const std::optional<std::vector<float>> floats = material.uniform_floats("alpha_cutoff"); floats && floats->size() == 1) {
			return floats->front();
		}
		if (const auto shader = material.shader.get()) {
			const auto declared = std::ranges::find_if(shader->parameters, [](const rnd::shader_parameter& parameter) {
				return parameter.usable && parameter.name == "alpha_cutoff" && parameter.type == rnd::param_type::f32;
			});
			if (declared != shader->parameters.end() && !declared->default_value.empty()) {
				return declared->default_value.front();
			}
		}
		return rnd::material_params{}.alpha_cutoff;
	}

	// Why the material draws nothing different with this parameter of the object (a warning, the track stays on); empty
	// when it does. The same conditions as rnd::build_compiled_material and the shaders.
	std::string material_ignores(const scn::material_desc& material, std::string_view name, const scn::timeline_track& track,
		const rnd::shader_object_params* programs)
	{
		// Known once a program of the shader was built; until then, as while the material loads, no warning.
		if (const auto shader = programs ? material.shader.get() : nullptr) {
			if (const std::optional<rnd::object_param_reads> reads = programs->of(*shader); reads && !reads->reads(name)) {
				return std::format("the material's shader '{0}' does not read an object's {1}: its fragment program names no param_{1}(), "
					"the track changes nothing", shader->display_name(), name);
			}
		}
		if (name == "alpha_cutoff") {
			const std::vector<std::string> defines = material_defines(material);
			const bool split = names_define(defines, "ALPHA_SPLIT");
			if (split || (alpha_cutoff_of(material) <= 0.0f && !names_define(defines, "ALPHA_TEST"))) {
				return split ? "the material's shader splits by alpha itself: an object's alpha_cutoff changes nothing"
							 : "the material has no alpha test (its alpha_cutoff is 0 or below): an object's alpha_cutoff changes nothing";
			}
			return {};
		}
		if (name == "albedo" && material.queue == scn::pass_queue::OPAQUE) {
			for (std::size_t i = 3; i < track.values.size(); i += 4) {
				if (track.values[i] < 1.0f) {
					return "alpha has no effect in the opaque queue";
				}
			}
		}
		return {};
	}

	// The object's material as far as it says which parameters there are.
	struct material_state
	{
		std::shared_ptr<const scn::material_desc> material;
		std::shared_ptr<const rnd::shader_desc> shader;
		// Nothing of it is still loading. A material or shader that failed, or an object with none, has the phong block.
		bool known = false;
	};

	material_state material_of(const scn::material_desc_component* drawn)
	{
		material_state out;
		if (!drawn) {
			return out;
		}
		out.material = drawn->mlt_desc.get();
		if (!out.material) {
			out.known = !drawn->mlt_desc.is_valid() || drawn->mlt_desc.has_error();
			return out;
		}
		out.shader = out.material->shader.get();
		out.known = out.shader || !out.material->shader.is_valid() || out.material->shader.has_error();
		return out;
	}

	const rnd::shader_object_params* programs_of(const entt::registry& reg)
	{
		const auto* layout = reg.ctx().find<scn::material_params_layout>();
		return layout ? layout->object_reads : nullptr;
	}

	// The MaterialParams block the object's material is drawn with.
	std::shared_ptr<const rnd::material_block> block_of(const material_state& state, const rnd::shader_object_params* programs)
	{
		if (state.shader) {
			if (std::shared_ptr<const rnd::material_block> drawn = programs ? programs->block_of(state.shader->get_tag()) : nullptr) {
				return drawn;
			}
			if (rnd::material_block declared = state.shader->material(); !declared.empty()) {
				return std::make_shared<const rnd::material_block>(std::move(declared));
			}
		}
		return rnd::shared_phong_block();
	}

	// The shader as an error names it.
	std::string shader_text(const material_state& state)
	{
		return state.shader ? std::format("the material's shader '{}'", state.shader->display_name()) : std::string{ "the engine's phong shader" };
	}

	const rnd::material_block_member* member_of(const rnd::material_block& block, std::string_view name)
	{
		const auto found = std::ranges::find(block.members, name, &rnd::material_block_member::name);
		return found != block.members.end() ? &*found : nullptr;
	}

	bool fits_param(scn::timeline_value_type track, rnd::param_type param)
	{
		switch (param) {
		case rnd::param_type::f32: return track == scn::timeline_value_type::float_;
		case rnd::param_type::vec2: return track == scn::timeline_value_type::vec2;
		case rnd::param_type::vec3: return track == scn::timeline_value_type::vec3;
		case rnd::param_type::vec4: return track == scn::timeline_value_type::vec4 || track == scn::timeline_value_type::color;
		}
		return false;
	}

	rnd::param_type param_type_of(scn::timeline_value_type track)
	{
		switch (track) {
		case scn::timeline_value_type::float_: return rnd::param_type::f32;
		case scn::timeline_value_type::vec2: return rnd::param_type::vec2;
		case scn::timeline_value_type::vec3: return rnd::param_type::vec3;
		default: return rnd::param_type::vec4;
		}
	}

	// A block for a value written before the object's material loaded: the object's own one, with the parameter added when it
	// is not in it. The material draws the values by name. Null: no place is left.
	std::shared_ptr<const rnd::material_block> provisional_block(const scn::material_params_override* own, std::string_view name,
		rnd::param_type type)
	{
		std::vector<rnd::material_block_member> members;
		if (own && own->block) {
			if (const rnd::material_block_member* member = member_of(*own->block, name)) {
				return member->type == type && rnd::object_param_place_of(*own->block, name) ? own->block : nullptr;
			}
			members = own->block->members;
		}
		members.push_back({ std::string{ name }, type, 0 });
		auto block = std::make_shared<const rnd::material_block>(rnd::layout_material_block(std::move(members)));
		return rnd::object_param_place_of(*block, name) ? block : nullptr;
	}

	// What an object draws a material parameter with now: its own value where it set one, else its material's.
	std::array<float, 4> material_now(const entt::registry& reg, entt::entity entity, std::string_view name, std::size_t components)
	{
		std::array<float, 4> out{};
		const auto* own = reg.try_get<scn::material_params_override>(entity);
		if (const std::optional<rnd::object_param_place> at = held_param(own, name)) {
			std::memcpy(out.data(), param_bytes(*own, *at), at->size);
			return out;
		}
		// phong's defaults while the material loads.
		const rnd::material_params phong;
		glm::vec4 value = name == "albedo" ? phong.diffuse_color : name == "emissive" ? phong.emissive_color
			: name == "shininess" ? glm::vec4{ phong.shininess, 0.0f, 0.0f, 0.0f }
			: name == "alpha_cutoff" ? glm::vec4{ phong.alpha_cutoff, 0.0f, 0.0f, 0.0f } : glm::vec4{ 0.0f };
		if (const auto* drawn = reg.try_get<scn::material_desc_component>(entity)) {
			const auto material = drawn->mlt_desc.get();
			// A diffuse map is the color: the object's albedo tints it (phong_model_lib.frag), so it starts at no tint.
			if (material && !(name == "albedo" && names_define(material_defines(*material), "USE_TXM_AS_DIFFUSE"))) {
				value = material_param(*material, name, components, value);
			}
		}
		return { value.x, value.y, value.z, value.w };
	}

	std::array<float, 4> material_now(const entt::registry& reg, const track_state& state, const scn::timeline_track& track)
	{
		return material_now(reg, state.entity, param_of(track), scn::stride_of(track.type));
	}

	// What a number track's field holds now: x, y, z, w of a quat, else its floats.
	std::array<float, 4> field_now(entt::registry& reg, const track_state& state, const scn::timeline_track& track, const std::byte* address)
	{
		std::array<float, 4> out{};
		if (state.info->trs) {
			return channel_now(reg, state.entity, state.info->trs_bit);
		}
		if (state.info->material) {
			return material_now(reg, state, track);
		}
		if (track.type == scn::timeline_value_type::quat && !state.info->blob) {
			glm::quat now;
			std::memcpy(&now, address, sizeof(glm::quat));
			return { now.x, now.y, now.z, now.w };
		}
		std::memcpy(out.data(), address, scn::stride_of(track.type) * sizeof(float));
		return out;
	}

	// The track of `against` that writes what this track writes too (the same node and channel, or bytes of the same
	// component), or max.
	std::size_t written_by(const scn::bound_timeline& against, const track_state& state, const scn::timeline_track& track)
	{
		for (std::size_t i = 0; i < against.tracks.size(); ++i) {
			const track_state& other = against.tracks[i];
			if (!writes_now(other) || other.entity != state.entity || other.info->trs != state.info->trs || other.info->material != state.info->material) {
				continue;
			}
			if (state.info->material) {
				if (against.timeline && i < against.timeline->tracks.size() && against.timeline->tracks[i].path == track.path) {
					return i;
				}
				continue;
			}
			if (state.info->trs ? other.info->trs_bit == state.info->trs_bit
					: other.info->entry && state.info->entry && other.info->entry->id == state.info->entry->id && !other.info->leaf && against.timeline
						&& i < against.timeline->tracks.size() && other.info->offset < state.info->offset + scn::timeline_field_bytes(track.type)
						&& state.info->offset < other.info->offset + scn::timeline_field_bytes(against.timeline->tracks[i].type)) {
				return i;
			}
		}
		return std::numeric_limits<std::size_t>::max();
	}

	// Where a weighted write starts: the field's value at the start of the transition when it has one (read now, on the
	// track's first weighted write, unless the clip left writes the field too), else what it holds now.
	std::array<float, 4> blend_from(scn::bound_timeline& bound, entt::registry& reg, track_state& state, const scn::timeline_track& track,
		const std::byte* address)
	{
		if (bound.bases_on && !state.base_checked) {
			state.base_checked = true;
			state.base_partner = bound.bases_against ? written_by(*bound.bases_against, state, track) : std::numeric_limits<std::size_t>::max();
			state.from_base = state.base_partner == std::numeric_limits<std::size_t>::max();
			if (state.from_base) {
				state.base = field_now(reg, state, track, address);
			}
		} else if (bound.bases_on && !state.from_base && bound.bases_against) {
			// The clip left stopped writing the field (its track parked or went off): what it left there is the start.
			const auto& partners = bound.bases_against->tracks;
			if (state.base_partner >= partners.size() || !writes_now(partners[state.base_partner])
				|| partners[state.base_partner].entity != state.entity) {
				state.base = field_now(reg, state, track, address);
				state.from_base = true;
			}
		}
		return state.from_base && bound.bases_on ? state.base : field_now(reg, state, track, address);
	}

	// Where the track writes, and whether the object's material draws with the parameter at all: again when it is another
	// material, was edited, or its shader changed. The track's error or warning comes and goes with it.
	void check_material(scn::bound_timeline& bound, entt::registry& reg, std::size_t index, track_state& state, const scn::timeline_track& track)
	{
		material_track& known = *state.material;
		const auto* drawn = reg.try_get<scn::material_desc_component>(state.entity);
		const material_state now = material_of(drawn);
		const rnd::shader_object_params* programs = programs_of(reg);
		const std::uint64_t reads = programs ? programs->generation() : 0;
		const bool same_block = known.checked && now.known == (known.block != nullptr) && reads == known.checked_reads
			&& now.shader == known.checked_shader.lock();
		if (same_block && !(drawn && drawn->dirty) && now.material == known.checked_material.lock()) {
			return;
		}
		known.checked = true;
		known.checked_material = now.material;
		known.checked_shader = now.shader;
		known.checked_reads = reads;
		if (!same_block) {
			known.block = now.known ? block_of(now, programs) : nullptr;
		}

		const std::string_view name = param_of(track);
		const rnd::material_block_member* member = known.block ? member_of(*known.block, name) : nullptr;
		std::string_view at = "/path";
		std::string refused;
		std::string ignored;
		if (member && fits_param(track.type, member->type)) {
			const std::optional<rnd::object_param_place> place = rnd::object_param_place_of(*known.block, name);
			known.at = place.value_or(rnd::object_param_place{});
			if (!place) {
				refused = std::format("the parameter '{}' lies past the first {} bytes of the parameters of {}, which is as much as an object sets for "
					"itself: move it up in the shader's \"parameters\"", name, rnd::object_param_bytes, shader_text(now));
			} else if (now.material) {
				ignored = material_ignores(*now.material, name, track, programs);
			}
		} else if (member) {
			at = "/type";
			refused = std::format("the parameter '{}' is a {} in {}, the track's keys do not fit it", name, rnd::param_type_name(member->type), shader_text(now));
		} else if (known.block) {
			refused = std::format("{} declares no parameter '{}'", shader_text(now), name);
		}
		known.refused = !refused.empty();

		const bool warning = refused.empty();
		std::string why = warning ? std::move(ignored) : std::move(refused);
		const auto said = std::ranges::find(bound.errors, index, &scn::timeline_bind_error::track);
		// An edited material stays dirty until it is drawn: the same row is not logged again every frame till then.
		if (said != bound.errors.end() ? said->reason == why : why.empty()) {
			return;
		}
		if (said != bound.errors.end()) {
			bound.errors.erase(said);
		}
		if (why.empty()) {
			return;
		}
		if (warning) {
			warn(bound, index, at, std::move(why));
			return;
		}
		// Not disabled: another material may have the parameter.
		bound.errors.push_back({ index, std::format("/tracks/{}{}", index, at), std::move(why) });
		log_off(bound.errors.back());
	}

	// A material track: the object's own value of the parameter and its bit (material_params_override). A preview keeps
	// the value as it was in the world's store, as a number (kept_value::material).
	void write_material(scn::bound_timeline& bound, entt::registry& reg, std::size_t index, track_state& state,
		const scn::timeline_track& track, float t, float weight)
	{
		if (bound.keep_originals && !state.info->entry) {
			fail(bound, index, "/component", std::format("a preview keeps the value in the world: the catalog has no '{}'", scn::material_params_override_name));
			return;
		}
		check_material(bound, reg, index, state, track);
		material_track& known = *state.material;
		if (known.refused) {
			return;
		}
		const std::string_view name = param_of(track);
		const auto* before = reg.try_get<scn::material_params_override>(state.entity);
		const std::shared_ptr<const rnd::material_block> block = known.block ? known.block : provisional_block(before, name, param_type_of(track.type));
		if (!block || (!known.block && weight < 1.0f && !held_param(before, name))) {
			// A blend starts from the material's value, which is not known yet; the object is not drawn till then.
			return;
		}
		const rnd::object_param_place at = known.block ? known.at : *rnd::object_param_place_of(*block, name);
		std::array<float, 4> numbers{};
		const std::size_t stride = scn::stride_of(track.type);
		scn::sample(track, t, std::span<float>(numbers.data(), stride), state.hint);
		if (weight < 1.0f) {
			const std::array<float, 4> from = blend_from(bound, reg, state, track, nullptr);
			for (std::size_t i = 0; i < stride; ++i) {
				numbers[i] = from[i] + (numbers[i] - from[i]) * weight;
			}
		}
		kept_value* kept = nullptr;
		if (bound.keep_originals) {
			const kept_key key{ state.entity, state.info->entry->id, 0, 0, 0, nullptr, std::hash<std::string_view>{}(name) };
			kept = acquire(bound, reg, key, state.info->entry, [&](kept_value& value, kept_store&) {
				value.material = true;
				value.param = name;
				const auto* own = reg.try_get<scn::material_params_override>(state.entity);
				if (const std::optional<rnd::object_param_place> held = held_param(own, name)) {
					value.had_bit = true;
					std::memcpy(value.original.data(), param_bytes(*own, *held), held->size);
				}
				return true;
			});
		}
		auto& own = reg.get_or_emplace<scn::material_params_override>(state.entity);
		if (own.block != block) {
			// Values written for another block lie elsewhere in this one.
			if (own.block && own.block->layout != block->layout) {
				scn::material_params_override moved;
				moved.mask = rnd::move_object_params(*own.block, own.mask, own.values, *block, moved.values);
				own = std::move(moved);
			}
			own.block = block;
		}
		std::memcpy(param_bytes(own, at), numbers.data(), at.size);
		own.mask |= 1u << at.bit;
		known.last = bytes_at(param_bytes(own, at), at.size);
		known.wrote = true;
		if (kept) {
			note_written(*kept, known.last);
		}
	}

	// `weight` below 1: the value goes that far from where blend_from says towards the sample (a rotation slerps). A bool
	// is a step: written only with `steps`.
	bool write_numbers(scn::bound_timeline& bound, entt::registry& reg, std::size_t index, track_state& state, const scn::timeline_track& track,
		float t, float weight, bool steps, std::string& refused)
	{
		if (state.info->material) {
			write_material(bound, reg, index, state, track, t, weight);
			return true;
		}
		std::byte* address = number_address(state);
		if (!state.info->trs && !address) {
			return false;
		}
		if (track.type == scn::timeline_value_type::bool_ && !steps) {
			return true;
		}
		const bool blend = weight < 1.0f;
		const std::size_t size = scn::timeline_field_bytes(track.type);
		kept_value* kept = keep_number(bound, reg, state, size, index, refused);
		if (!refused.empty()) {
			return true;
		}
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
			if (blend) {
				const glm::quat from = quat_of(blend_from(bound, reg, state, track, address));
				// A zero quat has no rotation to start from: the sample stands.
				if (glm::dot(from, from) > 1e-12f && glm::dot(rotation, rotation) > 1e-12f) {
					rotation = glm::slerp(glm::normalize(from), glm::normalize(rotation), weight);
				}
			}
			if (state.info->trs) {
				// The channel's last write is noted once the transform phase made it (finish_transforms).
				auto& trs = trs_of(reg, state.entity);
				trs.rotation = rotation;
				trs.mask = static_cast<std::uint8_t>(trs.mask | state.info->trs_bit);
			} else if (state.info->blob) {
				const std::array<float, 4> stored{ rotation.x, rotation.y, rotation.z, rotation.w };
				std::memcpy(address, stored.data(), sizeof(stored));
			} else {
				std::memcpy(address, &rotation, sizeof(glm::quat));
			}
			if (kept && !state.info->trs) {
				note_written(*kept, bytes_at(address, size));
			}
			return true;
		}
		if (blend) {
			const std::array<float, 4> from = blend_from(bound, reg, state, track, address);
			for (std::size_t i = 0; i < stride; ++i) {
				numbers[i] = from[i] + (numbers[i] - from[i]) * weight;
			}
		}
		if (state.info->trs) {
			auto& trs = trs_of(reg, state.entity);
			(state.info->trs_bit == scn::k_trs_position ? trs.position : trs.scale) = glm::vec3{ numbers[0], numbers[1], numbers[2] };
			trs.mask = static_cast<std::uint8_t>(trs.mask | state.info->trs_bit);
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
		if (state.info->blob) {
			const desc::dyn_blob* live = blob_of(state);
			const auto* written = static_cast<const desc::dyn_blob*>(copy);
			return live && written->bytes.size() == live->bytes.size()
				&& blob_field_equal(*live, *written, state.info->parent_offset + state.info->leaf->offset, state.info->leaf->kind);
		}
		return state.info->leaf->equal(*state.info->leaf, static_cast<const std::byte*>(state.pool->value(state.entity)) + state.info->parent_offset,
			static_cast<const std::byte*>(copy) + state.info->parent_offset);
	}

	// Copies the field just written into the shadow component, made on the first write from the component's defaults.
	void remember_field(scn::bound_timeline& bound, const desc::read_context& read, track_state& state)
	{
		const scn::component_entry& entry = *state.info->entry;
		if (state.shadow == entt::null) {
			state.shadow = bound.shadow.create();
			entry.read(*entry.schema, bound.shadow, state.shadow, json::object{}, read);
			state.shadow_pool = bound.shadow.storage(entry.id);
		}
		if (!state.shadow_pool || !state.shadow_pool->contains(state.shadow)) {
			return;
		}
		void* copy = state.shadow_pool->value(state.shadow);
		if (state.info->blob) {
			desc::dyn_blob* live = blob_of(state);
			auto* written = static_cast<desc::dyn_blob*>(copy);
			if (live && written->bytes.size() == live->bytes.size()) {
				desc::dyn_ref to{ written, state.info->parent_offset };
				const desc::dyn_ref from{ live, state.info->parent_offset };
				state.info->leaf->assign(*state.info->leaf, &to, &from);
			}
			return;
		}
		state.info->leaf->assign(*state.info->leaf, static_cast<std::byte*>(copy) + state.info->parent_offset,
			static_cast<const std::byte*>(state.pool->value(state.entity)) + state.info->parent_offset);
	}

	enum class key_write : std::uint8_t { done, refused, bad_layout };

	// Enum and tag keys. Each frame the field is compared, typed, with what the last write left there, so a component
	// replaced or edited between two frames gets the key's value again; patch_field changes nothing when it is equal.
	key_write write_key(scn::bound_timeline& bound, const scn::timeline_bind_context& ctx, std::size_t index, track_state& state,
		const scn::timeline_track& track, float t)
	{
		const std::size_t key = scn::step_index(track, t, state.hint);
		if (state.info->blob && !blob_of(state)) {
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
		const scn::component_entry& entry = *state.info->entry;
		const auto field_json = [&state]() {
			json::value out;
			if (state.info->blob) {
				const desc::dyn_ref from{ blob_of(state), state.info->parent_offset };
				state.info->leaf->to_json(*state.info->leaf, &from, out);
			} else {
				state.info->leaf->to_json(*state.info->leaf, static_cast<const std::byte*>(state.pool->value(state.entity)) + state.info->parent_offset, out);
			}
			return out;
		};
		const kept_key kept_at{ state.entity, entry.id, 0, state.info->parent_offset, 0, state.info->leaf };
		if (bound.keep_originals) {
			acquire(bound, *ctx.registry, kept_at, &entry, [&](kept_value& value, kept_store&) {
				value.original_json = field_json();
				value.blob = state.info->blob;
				value.layout_size = state.info->blob ? entry.schema->schema->layout.size : 0;
				value.schema = entry.schema;
				value.patch = entry.patch_field;
				value.descs = bound.descs;
				value.owner = bound.timeline;
				return true;
			});
		}

		if (!entry.patch_field(*entry.schema, *ctx.registry, state.entity, state.info->parent_offset, *state.info->leaf, state.info->step_values[key], read)) {
			return key_write::refused;
		}
		state.last_key = key;
		remember_field(bound, read, state);
		if (bound.keep_originals) {
			if (kept_value* kept = find_kept(*ctx.registry, kept_at)) {
				note_written(*kept, field_json());
			}
		}
		return key_write::done;
	}

	void write_track(scn::bound_timeline& bound, const scn::timeline_bind_context& ctx, std::uint64_t spawn, std::size_t index, float t,
		float weight, bool steps)
	{
		track_state& state = bound.tracks[index];
		if (state.disabled || !place(bound, ctx, spawn, state)) {
			return;
		}
		const scn::timeline_track& track = ctx.timeline->tracks[index];
		if (!scn::is_written_through_entry(track.type)) {
			std::string refused;
			if (!write_numbers(bound, *ctx.registry, index, state, track, t, weight, steps, refused)) {
				fail(bound, index, "/component", std::format("the '{}' of this node was laid out by another version of its schema", track.component));
			} else if (!refused.empty()) {
				fail(bound, index, "/path", std::move(refused));
			}
			return;
		}
		if (!steps) {
			return;
		}
		switch (write_key(bound, ctx, index, state, track, t)) {
		case key_write::done:
			break;
		case key_write::bad_layout:
			fail(bound, index, "/component", std::format("the '{}' of this node was laid out by another version of its schema", track.component));
			break;
		case key_write::refused: {
			const std::size_t key = scn::step_index(track, t, state.hint);
			fail(bound, index, std::format("/{}/{}", track.type == scn::timeline_value_type::enum_ ? "enums" : "tags", key),
				std::format("the key's value does not fit '{}' of '{}'", track.path, track.component));
			break;
		}
		}
	}

	// What write_track does for each track of a run that is live, with weight 1 and nothing to keep.
	void write_run(pose_run& run, const scn::timeline_desc& timeline, scn::animated_trs& trs, float t)
	{
		std::size_t segment = 0;
		for (std::size_t i = 0; i < run.count; ++i) {
			const scn::timeline_track& track = timeline.tracks[run.first + i];
			if (i == 0 || !run.same_times) {
				segment = scn::find_segment(track.times, t, run.hints[i]);
				run.hints[i] = static_cast<std::uint32_t>(segment);
			}
			std::array<float, 4> numbers{};
			scn::detail::sample_segment(track, t, segment, std::span<float>(numbers.data(), scn::stride_of(track.type)));
			const std::uint8_t channel = run.channels[i];
			if (channel == scn::k_trs_rotation) {
				trs.rotation.w = numbers[0];
				trs.rotation.x = numbers[1];
				trs.rotation.y = numbers[2];
				trs.rotation.z = numbers[3];
			} else {
				(channel == scn::k_trs_position ? trs.position : trs.scale) = glm::vec3{ numbers[0], numbers[1], numbers[2] };
			}
			trs.mask = static_cast<std::uint8_t>(trs.mask | channel);
		}
	}

	// The next frame places the tracks of every run one by one.
	void forget_runs(scn::bound_timeline& bound)
	{
		for (pose_run& run : bound.runs) {
			run.live = false;
		}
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
	apply_timeline(bound, ctx, t, 1.0f, true);
}

void scn::apply_timeline(bound_timeline& bound, const timeline_bind_context& ctx, float t, float weight, bool steps)
{
	// Not a number counts as the whole weight.
	weight = weight >= 0.0f ? std::min(weight, 1.0f) : (weight < 0.0f ? 0.0f : 1.0f);
	if (!ctx.registry || !ctx.timeline) {
		return;
	}
	// The tracks write into the components in place: no observer sees it.
	request_redraw(*ctx.registry);
	if (ctx.timeline != bound.timeline || ctx.layer_generation != bound.layer_generation || ctx.catalog != bound.catalog
		|| (ctx.catalog && ctx.catalog->version() != bound.catalog_version) || (bound.has_material && material_generation_of(ctx.registry) != bound.material_generation)) {
		// A reloaded desc, another game layer or a catalog entry that came or went: no slot of the old bind may be used,
		// and a track that named a component unknown then may find it now. What a preview kept goes back first (the kept
		// store does not depend on the tracks); the new binding keeps afresh on its first write.
		release_all_kept(bound);
		bind_all(bound, ctx);
	} else if (ctx.registry != bound.registry || ctx.root != bound.root) {
		// The store knows its own world: the old one gets its values back, and the binding leaves it.
		release_all_kept(bound);
		bound.registry = ctx.registry;
		bound.root = ctx.root;
		for (auto& target : bound.targets) {
			target.looked_at = std::numeric_limits<std::uint64_t>::max();
		}
		for (auto& state : bound.tracks) {
			forget_place(state);
		}
		forget_runs(bound);
	}

	entt::registry& reg = *ctx.registry;
	const auto* index = reg.ctx().find<node_index>();
	const std::uint64_t spawn = index ? index->spawn_generation() : 0;
	// A blend reads what the field holds, a preview keeps it: both go track by track.
	const bool whole = weight >= 1.0f && !bound.keep_originals && !bound.runs.empty();
	if (!whole || bound.runs_placed_at != spawn) {
		forget_runs(bound);
		bound.runs_placed_at = spawn;
	}
	if (!whole) {
		for (std::size_t i = 0; i < bound.tracks.size(); ++i) {
			write_track(bound, ctx, spawn, i, t, weight, steps);
		}
		return;
	}
	auto& poses = reg.storage<animated_trs>();
	const auto& locals = reg.storage<local_transform>();
	auto run = bound.runs.begin();
	for (std::size_t i = 0; i < bound.tracks.size();) {
		if (run == bound.runs.end() || run->first != i) {
			write_track(bound, ctx, spawn, i, t, weight, steps);
			++i;
			continue;
		}
		if (run->live && locals.contains(run->entity)) {
			write_run(*run, *ctx.timeline, poses.contains(run->entity) ? poses.get(run->entity) : trs_of(reg, run->entity), t);
		} else {
			run->live = true;
			for (std::size_t track = i; track < i + run->count; ++track) {
				write_track(bound, ctx, spawn, track, t, weight, steps);
				run->live = run->live && writes_now(bound.tracks[track]);
			}
			run->entity = bound.tracks[i].entity;
		}
		i += run->count;
		++run;
	}
}

bool scn::read_track(bound_timeline& bound, const timeline_bind_context& ctx, std::size_t track, std::span<float> out)
{
	if (!ctx.registry || !bound.timeline || track >= bound.tracks.size() || track >= bound.timeline->tracks.size()) {
		return false;
	}
	track_state& state = bound.tracks[track];
	entt::registry& reg = *ctx.registry;
	const auto* index = reg.ctx().find<node_index>();
	if (state.disabled || !place(bound, ctx, index ? index->spawn_generation() : 0, state)) {
		// The track may have parked here, unseen by its run.
		forget_runs(bound);
		return false;
	}
	const timeline_track& keys = bound.timeline->tracks[track];
	const std::size_t stride = stride_of(keys.type);
	if (scn::is_written_through_entry(keys.type) || stride == 0 || out.size() < stride) {
		return false;
	}
	if (state.info->trs) {
		const std::array<float, 4> now = channel_now(reg, state.entity, state.info->trs_bit);
		if (state.info->trs_bit == k_trs_rotation) {
			out[0] = now[3];
			out[1] = now[0];
			out[2] = now[1];
			out[3] = now[2];
		} else {
			std::copy_n(now.begin(), 3, out.begin());
		}
		return true;
	}
	if (state.info->material) {
		// tween() reads `from` here: the object's own value, else its material's.
		const std::array<float, 4> now = material_now(reg, state, keys);
		std::copy_n(now.begin(), stride, out.begin());
		return true;
	}
	const std::byte* address = number_address(state);
	if (!address) {
		return false;
	}
	if (keys.type == timeline_value_type::bool_) {
		bool value = false;
		std::memcpy(&value, address, sizeof(bool));
		out[0] = value ? 1.0f : 0.0f;
		return true;
	}
	if (keys.type == timeline_value_type::quat) {
		glm::quat now;
		if (state.info->blob) {
			std::array<float, 4> stored{};
			std::memcpy(stored.data(), address, sizeof(stored));
			now = quat_of(stored);
		} else {
			std::memcpy(&now, address, sizeof(glm::quat));
		}
		out[0] = now.w;
		out[1] = now.x;
		out[2] = now.y;
		out[3] = now.z;
		return true;
	}
	std::memcpy(out.data(), address, stride * sizeof(float));
	return true;
}

// A rebind (a reloaded clip, a catalog change) builds the tracks afresh: each takes its start value again from what its
// field holds then, so a clip reloaded in the middle of a blend may jump once; accepted.
bool scn::detail::start_waits_for_material(bound_timeline& bound, const timeline_bind_context& ctx, std::size_t track)
{
	track_state& state = bound.tracks[track];
	if (!state.material || state.disabled || state.parked) {
		return false;
	}
	check_material(bound, *ctx.registry, track, state, bound.timeline->tracks[track]);
	return !state.material->block
		&& !held_param(ctx.registry->try_get<material_params_override>(state.entity), param_of(bound.timeline->tracks[track]));
}

void scn::detail::begin_blend_bases(bound_timeline& incoming, std::shared_ptr<const bound_timeline> against)
{
	incoming.bases_on = true;
	incoming.bases_against = std::move(against);
	for (track_state& state : incoming.tracks) {
		state.base_checked = false;
		state.from_base = false;
	}
}

void scn::detail::end_blend_bases(bound_timeline& incoming)
{
	incoming.bases_on = false;
	incoming.bases_against.reset();
	for (track_state& state : incoming.tracks) {
		state.base_checked = false;
		state.from_base = false;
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
		count += !state.disabled && !state.parked && (!state.material || !state.material->refused) ? 1 : 0;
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
	release_all_kept(bound);
	bound.keep_originals = keep;
}

void scn::restore_originals(bound_timeline& bound, entt::registry& reg)
{
	request_redraw(reg);
	release_all_kept(bound);
}

// Without putting anything back: the binding may go while its world is torn down.
scn::bound_timeline::~bound_timeline()
{
	if (!store) {
		return;
	}
	for (const kept_key& key : held) {
		const auto it = store->values.find(key);
		if (it == store->values.end()) {
			continue;
		}
		std::erase(it->second.holders, this);
		if (it->second.holders.empty()) {
			erase_value(*store, it);
		}
	}
	held.clear();
	leave_store(*this);
}

std::vector<entt::entity> scn::animated_trs_targets(const bound_timeline& bound)
{
	std::vector<entt::entity> out;
	for (const auto& state : bound.tracks) {
		if (state.info->trs && state.entity != entt::null && std::ranges::find(out, state.entity) == out.end()) {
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
	kept_store* store = find_store(reg);
	for (auto [entity, trs, local] : reg.view<animated_trs, local_transform>().each()) {
		if (trs.mask == 0) {
			continue;
		}
		glm::mat4 composed;
		if (trs.mask == k_trs_position) {
			// The translation column alone: a matrix that is no position, rotation and scale keeps the rest of itself.
			composed = local.local;
			composed[3] = glm::vec4(trs.position, 1.0f);
			if (pose live; read_pose(local.local, live) == pose_read::exact) {
				trs.held_rotation = live.rotation;
			}
		} else {
			pose next{ trs.position, trs.rotation, trs.scale };
			if ((trs.mask & k_trs_all) != k_trs_all) {
				pose live;
				if (read_pose(local.local, live) == pose_read::flat) {
					live.rotation = trs.held_rotation;
				}
				for (const std::uint8_t channel : { k_trs_position, k_trs_rotation, k_trs_scale }) {
					if ((trs.mask & channel) == 0) {
						assign_channel(next, channel, channel_floats(live, channel));
					}
				}
			}
			composed = compose(next);
			if (!flat_scale(next.scale)) {
				trs.held_rotation = glm::normalize(next.rotation);
			}
		}
		local.set(entity, composed, updated);
		if (store && store->per_entity.contains(entity)) {
			pose made;
			read_pose(composed, made);
			for (const std::uint8_t channel : { k_trs_position, k_trs_rotation, k_trs_scale }) {
				if ((trs.mask & channel) == 0) {
					continue;
				}
				if (const auto it = store->values.find(channel_key(entity, channel)); it != store->values.end()) {
					it->second.last = bytes_of(channel_floats(made, channel));
				}
			}
		}
		trs.mask = 0;
	}
}

std::array<float, 4> scn::timeline_channel_now(const entt::registry& reg, entt::entity entity, std::uint8_t channel)
{
	return channel_now(reg, entity, channel);
}

std::vector<scn::timeline_material_param> scn::timeline_material_params(const entt::registry& reg, entt::entity entity)
{
	std::vector<timeline_material_param> out;
	const material_state now = material_of(reg.try_get<material_desc_component>(entity));
	if (!now.known || !now.material) {
		return out;
	}
	const std::shared_ptr<const rnd::material_block> block = block_of(now, programs_of(reg));
	for (const rnd::material_block_member& member : block->members) {
		if (!rnd::object_param_place_of(*block, member.name)) {
			continue;
		}
		timeline_material_param param{ member.name, timeline_value_type::float_ };
		if (member.type == rnd::param_type::vec2) param.type = timeline_value_type::vec2;
		if (member.type == rnd::param_type::vec3) param.type = timeline_value_type::vec3;
		if (member.type == rnd::param_type::vec4) {
			const bool phong_color = member.name == "albedo" || member.name == "emissive";
			const bool declared_color = now.shader && std::ranges::any_of(now.shader->parameters, [&](const rnd::shader_parameter& parameter) {
				return parameter.usable && parameter.color && parameter.name == member.name;
			});
			param.type = phong_color || declared_color ? timeline_value_type::color : timeline_value_type::vec4;
		}
		out.push_back(std::move(param));
	}
	return out;
}

std::string scn::material_track_problem(std::string_view path, timeline_value_type type)
{
	if (!material_param_of(path)) {
		return std::format("a material track is /uniforms/<name> of a parameter the material's shader declares, not {}", path);
	}
	switch (type) {
	case timeline_value_type::float_:
	case timeline_value_type::vec2:
	case timeline_value_type::vec3:
	case timeline_value_type::vec4:
	case timeline_value_type::color: return {};
	default: return std::format("'{}' of a material is a float, a vector or a color, the track's keys do not fit it", path);
	}
}

std::array<float, 4> scn::timeline_material_now(const entt::registry& reg, entt::entity entity, std::string_view name)
{
	const std::shared_ptr<const rnd::material_block> block = block_of(material_of(reg.try_get<material_desc_component>(entity)), programs_of(reg));
	const rnd::material_block_member* member = member_of(*block, name);
	return material_now(reg, entity, name, member ? rnd::param_size(member->type) / sizeof(float) : 4);
}
