#include <snk/scene/level/scn_world_context.h>
#include "scn_prefab_spawning.h"
#include "../scn_debug_draw_list.h"
#include <snk/input/inp_action_state.h>
#include <snk/ecs/ecs_command_buffer.hpp>
#include <snk/ecs/ecs_entity_changer.hpp>
#include <snk/ecs/ecs_component.h>
#include <snk/ecs/ecs_random.hpp>
#include <snk/common/eng_frame_metrics.h>
#include <snk/common/eng_profiler.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/logger/engine_log_operation.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_schema_components.h>
#include <entt/entity/snapshot.hpp>
#include <entt/meta/meta.hpp>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <type_traits>
#include <unordered_set>
#include <vector>

namespace
{
	using sandbox_blob_pool = entt::storage_for_t<desc::dyn_blob, ecs::sandbox_entity>;

	// What entt::basic_continuous_loader::get reads, served from a sandbox storage. Every archive(entity) is the next
	// packed slot, from 0 up: the loader asks for an entity once per element, then for its value only when the type
	// has one, so the entity read is what advances (#708). The entity storage's live ids are its first free_list()
	// slots; the rest are ids the sandbox released, which the loader reads after `in_use` and must not restore. Only
	// the engine reads through it (the entity pool and dyn_blob pools); a module's C++ component goes through
	// load_component_pool (#784).
	template<typename Storage>
	struct sandbox_loader_archive {
		static constexpr bool is_entity_storage = std::is_same_v<typename Storage::element_type, ecs::sandbox_entity>;
		// The loader's counts are entity_type: were it std::size_t, `in_use` would reach operator()(std::size_t&) and
		// every released id would be restored as live.
		static_assert(!std::is_same_v<typename entt::entt_traits<entt::entity>::entity_type, std::size_t>,
			"sandbox_loader_archive tells the element count from the in-use count by the entity_type overload");

		entt::continuous_loader& loader;
		const Storage& storage;
		std::size_t next = 0;
		ecs::sandbox_entity current = entt::null;
		int counts_read = 0;

		sandbox_loader_archive(entt::continuous_loader& l, const Storage& s)
			: loader(l), storage(s) {
		}

		void operator()(std::size_t& len) {
			len = storage.size();
		}

		// The element count, then, for the entity storage only, how many of them are live.
		template<typename Type>
			requires (std::is_same_v<Type, typename entt::entt_traits<entt::entity>::entity_type> && !std::is_same_v<Type, std::size_t>)
		void operator()(Type& count) {
			if constexpr (is_entity_storage) {
				count = static_cast<Type>(counts_read++ == 0 ? storage.size() : storage.free_list());
			} else {
				count = static_cast<Type>(storage.size());
			}
		}

		void operator()(entt::entity& ent) {
			if (next < storage.size()) {
				current = storage.data()[next++];
				ent = ecs::to_main(current);
			} else {
				current = entt::null;
				ent = entt::null;
			}
		}

		template<typename T>
		void operator()(T& out_component) {
			if constexpr (std::is_same_v<std::remove_cvref_t<T>, entt::entity>) {
				out_component = entt::null;
			} else if (current != entt::null) {
				out_component = storage.get(current);
			}
		}
	};

	bool has_entity_fields(const entt::meta_type& type)
	{
		for (auto&& [id, data] : type.data()) {
			const entt::type_info field = data.type().info();
			if (field == entt::type_id<entt::entity>() || field == entt::type_id<ecs::sandbox_entity>()) {
				return true;
			}
		}
		return false;
	}

	// Writes the world ids of the sandbox ids into the entity fields of `handle`, by the meta of the context the
	// component is registered in (the layer's or the engine's, #738), not by the default one.
	void remap_entity_fields(const entt::meta_type& type, entt::meta_any& handle, const entt::continuous_loader& loader)
	{
		for (auto&& [id, data] : type.data()) {
			const entt::type_info field = data.type().info();
			if (field == entt::type_id<entt::entity>()) {
				const entt::meta_any value = data.get(handle);
				if (const auto* raw = value.try_cast<entt::entity>()) {
					data.set(handle, loader.map(*raw));
				}
			} else if (field == entt::type_id<ecs::sandbox_entity>()) {
				const entt::meta_any value = data.get(handle);
				if (const auto* raw = value.try_cast<ecs::sandbox_entity>()) {
					data.set(handle, static_cast<ecs::sandbox_entity>(loader.map(ecs::to_main(*raw))));
				}
			}
		}
	}

	// What loader.get<T> did with the module's archive, with T's code reduced to `emplace`: every owner was made by the
	// entity pass of this loader (a new one per apply_commands), so it has no T to remove first. A value is remapped
	// before it is placed, so an on_construct observer sees the world's ids (scn_component_catalog.h). An owner the
	// loader has no world entity for is skipped: the sandbox holds a component only on a live entity, which the entity
	// pass maps; restore() of the loader would have made a new, empty world entity for it.
	void load_component_pool(entt::continuous_loader& loader, entt::registry& state, entt::id_type id,
		const entt::basic_sparse_set<ecs::sandbox_entity>& pool, const entt::meta_type& type, ecs::sandbox_emplace_fn emplace)
	{
		const bool remap = has_entity_fields(type);
		for (std::size_t i = 0; i < pool.size(); ++i) {
			const ecs::sandbox_entity owner = pool.data()[i];
			const entt::entity mapped = loader.map(ecs::to_main(owner));
			if (mapped == entt::null) {
				continue;
			}
			const void* value = pool.value(owner);
			if (remap && value) {
				// A copy of the value: copying a meta_any that refers to an object copies the object.
				const entt::meta_any sandbox_value = type.from_void(value);
				entt::meta_any copy = sandbox_value;
				if (copy) {
					remap_entity_fields(type, copy, loader);
					emplace(state, id, mapped, copy.base().data());
					continue;
				}
			}
			emplace(state, id, mapped, value);
		}
	}

	// The world entities the loader made for the sandbox ones. A raw id the sandbox does not have may name another
	// entity of the world: it reads as none, as an entity member of a C++ component does.
	class loader_remap final : public desc::entity_remap
	{
	public:
		explicit loader_remap(const entt::continuous_loader& loader) : m_loader(loader) {}

		std::optional<std::uint32_t> find(std::uint32_t saved) const override
		{
			const auto entity = static_cast<entt::entity>(saved);
			if (!m_loader.contains(entity)) {
				return std::nullopt;
			}
			return entt::to_integral(m_loader.map(entity));
		}

	private:
		const entt::continuous_loader& m_loader;
	};

	struct schema_pool
	{
		const sandbox_blob_pool* pool = nullptr;
		entt::id_type id = 0;
		const desc::schema_binding* schema = nullptr;
	};

	// After every pool is in, so an entity field may name a sandbox entity whose world counterpart a later pool made:
	// the loader makes the world entity of an owner only when it loads one of its pools.
	void map_schema_pool(entt::registry& state, const entt::continuous_loader& loader, const schema_pool& moved)
	{
		const loader_remap entities{ loader };
		auto& placed = state.storage<desc::dyn_blob>(moved.id);
		for (const ecs::sandbox_entity owner : static_cast<const entt::basic_sparse_set<ecs::sandbox_entity>&>(*moved.pool)) {
			const auto remote = static_cast<entt::entity>(entt::to_integral(owner));
			if (!loader.contains(remote)) {
				continue;
			}
			const entt::entity local = loader.map(remote);
			if (!placed.contains(local)) {
				continue;
			}
			desc::dyn_blob& blob = placed.get(local);
			// Of another size it was made against another layout of the schema: reading it by this one's offsets overruns
			// it. Known gap: a blob of another layout of the same size passes, and its bytes are read (and its "entities"
			// mapped) where this layout places them; the data is wrong, the memory stays in bounds (DESC_SCHEMA.md).
			desc::dyn_ref ref{ &blob, 0 };
			if (blob.bytes.size() != moved.schema->schema->layout.size || !desc::remap_entities(*moved.schema, &ref, entities)) {
				egLOG_ERROR("ecs", "a '{}' component from the commands is dropped: its blob is not laid out by the registered schema", moved.schema->schema->name);
				placed.remove(local);
			}
		}
	}
}

scn::world_context::world_context(uint32_t id, std::string_view name)
	: m_id(id), m_name(name)
{
	// Present from the start, so a system never sees a missing time resource.
	m_state.ctx().insert_or_assign(scn::delta_time{ 0.0f });
	m_state.ctx().insert_or_assign(scn::unscaled_delta_time{ 0.0f });
	m_state.ctx().insert_or_assign(scn::world_run_mode{ m_mode });
	m_state.ctx().insert_or_assign(scn::update_alpha{ 0.0f });
	m_state.ctx().insert_or_assign(scn::world_time{ 0.0 });
	m_state.ctx().insert_or_assign(scn::fixed_time{ m_stepper.step() });
	m_state.ctx().emplace<detail::debug_draw_port>();
}

void scn::world_context::seed(uint64_t base_seed)
{
	m_state.ctx().insert_or_assign(ecs::rng{ ecs::derive_seed(base_seed, m_id) });
}

void scn::world_context::begin_frame(std::chrono::duration<float> dt)
{
	float frame_dt = 0.0f;
	float unscaled_dt = 0.0f;
	m_fixed_steps = 0;
	switch (m_mode) {
	case ecs::run_mode::pause:
		unscaled_dt = static_cast<float>(m_stepper.clamp_dt(static_cast<double>(dt.count())));
		break; // time is frozen
	case ecs::run_mode::step:
		frame_dt = m_stepper.step();
		unscaled_dt = frame_dt;
		m_fixed_steps = 1;
		break;
	case ecs::run_mode::edit:
	case ecs::run_mode::play:
		// Scaled before the clamp: max_frame_dt keeps bounding the simulated time of one frame.
		frame_dt = static_cast<float>(m_stepper.clamp_dt(static_cast<double>(dt.count())
			* (m_time == world_time_scale::unscaled ? 1.0f : m_time_scale)));
		unscaled_dt = static_cast<float>(m_stepper.clamp_dt(static_cast<double>(dt.count())));
		m_fixed_steps = m_stepper.advance(frame_dt);
		break;
	}
	m_state.ctx().insert_or_assign(scn::delta_time{ frame_dt });
	m_state.ctx().insert_or_assign(scn::unscaled_delta_time{ unscaled_dt });
	m_state.ctx().insert_or_assign(scn::world_run_mode{ m_mode });
	m_state.ctx().insert_or_assign(scn::update_alpha{ m_stepper.alpha() });
	double& seconds = m_state.ctx().get<scn::world_time>().seconds;
	seconds += frame_dt;
	detail::find_debug_draw(m_state)->begin_frame(m_mode, seconds);
}

void scn::world_context::write_fixed_time()
{
	m_state.ctx().insert_or_assign(scn::fixed_time{ m_stepper.step() });
	detail::find_debug_draw(m_state)->begin_fixed_step();
	// The one place every fixed step starts, also before the first system of the phase: no step can miss its edges.
	if (auto* actions = m_state.ctx().find<inp::fixed_action_state>()) actions->begin_step();
}

void scn::world_context::reset_time()
{
	m_stepper.reset();
	m_state.ctx().insert_or_assign(scn::update_alpha{ 0.0f });
	m_state.ctx().insert_or_assign(scn::world_time{ 0.0 });
	detail::find_debug_draw(m_state)->clear();
}

void scn::world_context::restore_time(double world_time, double fixed_accumulator)
{
	m_stepper.set_accumulator(fixed_accumulator);
	m_state.ctx().insert_or_assign(scn::update_alpha{ m_stepper.alpha() });
	m_state.ctx().insert_or_assign(scn::world_time{ world_time });
	detail::find_debug_draw(m_state)->clear();
}

void scn::world_context::set_stepper(const ecs::fixed_stepper& stepper)
{
	m_stepper = stepper;
	m_state.ctx().insert_or_assign(scn::update_alpha{ m_stepper.alpha() });
}

void scn::world_context::rebuild_plan(const ecs::system_registry& registry)
{
	if (m_systems) {
		m_plan = ecs::build_system_plan(registry, *m_systems);
	} else {
		m_plan.reset();
		m_slots.clear();
	}
}

void scn::world_context::resolve_slots(const std::vector<ecs::phase_id>& phase_order)
{
	m_slots.clear();
	m_zone_names.clear();
	if (!m_plan) return;
	m_slots.reserve(phase_order.size());
	for (const auto& pid : phase_order) {
		m_slots.push_back(m_plan->find_phase(pid));
	}
#if defined(ENGINE_PROFILE_ENABLED)
	m_zone_names.resize(m_slots.size());
	for (size_t i = 0; i < m_slots.size(); ++i) {
		if (!m_slots[i]) continue;
		m_zone_names[i].phase = ds::profiler_name(m_slots[i]->id.name());
		for (const auto& node : m_slots[i]->nodes) {
			m_zone_names[i].systems.push_back(ds::profiler_name(node.name));
		}
	}
#endif
}

bool scn::world_context::has_phase_work(size_t order_index) const
{
	return order_index < m_slots.size() && m_slots[order_index] && !m_slots[order_index]->nodes.empty();
}

void scn::world_context::run_phase(size_t order_index, ecs::run_mode mode, const ecs::runtime_context& ctx) const
{
	run_phase(order_index, mode, ctx, nullptr);
}

void scn::world_context::run_phase(size_t order_index, ecs::run_mode mode, const ecs::runtime_context& ctx, ds::frame_metrics* metrics) const
{
	if (!has_phase_work(order_index)) return;
	const ecs::phase_plan& phase = *m_slots[order_index];
	PROFILE_SCOPE(m_zone_names[order_index].phase);
	for (size_t i = 0; i < phase.nodes.size(); ++i) {
		const ecs::system_node& node = phase.nodes[i];
		if (!ecs::mode_runs_system(mode, node.run_in_edit)) continue;
		PROFILE_SCOPE(m_zone_names[order_index].systems[i]);
		const engine::log_operation operation("system", node.name, "world", m_name);
		const ds::metric_scope timed(metrics, ds::metric_kind::system, node.name);
		node(ctx);
	}
}

void scn::world_context::apply_commands(entt::registry& state, const entt::meta_ctx* layer_meta)
{
	apply_commands(state, layer_meta, nullptr);
}

void scn::world_context::apply_commands(entt::registry& state, const entt::meta_ctx* layer_meta, const component_catalog* catalog)
{
	if (auto* changer = state.ctx().find<ecs::entity_changer>()) {
		changer->apply(state);
	}
	// After the changer: its batches may still name an entity of a tree removed here.
	scn::detail::flush_despawns(state);

	if (auto* sandbox = state.ctx().find<ecs::entity_spawner>()) {
		entt::continuous_loader loader{ state };
		{
			const auto& entity_storage = sandbox->storage<ecs::sandbox_entity>();
			sandbox_loader_archive archive{ loader, entity_storage };
			loader.get<entt::entity>(archive);
		}

		std::vector<schema_pool> schema_pools;
		for (auto [id, storage] : sandbox->storage()) {
			if (id == entt::type_hash<ecs::sandbox_entity>::value()) continue;
			if (storage.empty()) continue;

			if (auto type = ecs::find_meta(layer_meta, id)) {
				if (auto func = type.func(ecs::loader_get_h)) {
					const entt::meta_any adapter = func.invoke({});
					if (const auto* emplace = adapter.try_cast<ecs::sandbox_emplace_fn>(); emplace && *emplace) {
						load_component_pool(loader, state, id, storage, type, *emplace);
						continue;
					}
				}
			}
			if (catalog && storage.type() == entt::type_id<desc::dyn_blob>()) {
				if (const scn::component_entry* entry = catalog->find(id); entry && scn::is_schema_component(*entry)) {
					// Through the loader, as a C++ component goes: it makes the world entities of the owners.
					const auto& pool = static_cast<const sandbox_blob_pool&>(storage);
					sandbox_loader_archive archive{ loader, pool };
					loader.get<desc::dyn_blob>(archive, id);
					schema_pools.push_back({ &pool, id, entry->schema.get() });
					continue;
				}
			}
			// Not silent (#606): a component without meta, or one without a C++ type the catalog does not know, loses
			// what the commands gave it. Once per storage id, the drop repeats every frame. Unsynchronized:
			// apply_commands runs on the main thread only.
			static std::unordered_set<entt::id_type> warned;
			if (warned.insert(id).second) {
				egLOG_WARN("ecs", "commands for the component of storage id {} are dropped: it has no meta to move it into the world", id);
			}
		}

		for (const schema_pool& moved : schema_pools) {
			map_schema_pool(state, loader, moved);
		}
		sandbox->clear();
	}
}

entt::registry& scn::world_context::state()
{
	return m_state;
}

entt::registry const& scn::world_context::state() const
{
	return m_state;
}

uint32_t scn::world_context::get_id() const
{
	return m_id;
}

const std::string_view scn::world_context::get_name() const
{
	return m_name;
}

scn::context_kind scn::world_context::kind() const
{
	return m_kind;
}

void scn::world_context::set_kind(context_kind kind)
{
	m_kind = kind;
}

bool scn::world_context::extract() const
{
	return m_extract;
}

void scn::world_context::set_extract(bool extract)
{
	m_extract = extract;
}

int scn::world_context::input_layer() const
{
	return m_input_layer;
}

void scn::world_context::set_input_layer(int layer)
{
	m_input_layer = layer;
}

uint32_t scn::world_context::desc_index() const
{
	return m_desc_index;
}

void scn::world_context::set_desc_index(uint32_t index)
{
	m_desc_index = index;
}

const std::optional<scn::input_stack_desc>& scn::world_context::input_stack() const
{
	return m_input_stack;
}

void scn::world_context::set_input_stack(std::optional<input_stack_desc> stack)
{
	m_input_stack = std::move(stack);
}

void scn::world_context::set_systems(std::vector<std::string> systems)
{
	m_systems = std::move(systems);
}

const std::optional<std::vector<std::string>>& scn::world_context::systems() const
{
	return m_systems;
}

const ecs::system_plan* scn::world_context::plan() const
{
	return m_plan ? &*m_plan : nullptr;
}

void scn::world_context::apply_commands()
{
	apply_commands(m_state, m_meta, m_catalog);
}

void scn::world_context::set_meta(const entt::meta_ctx* meta)
{
	m_meta = meta;
}

void scn::world_context::set_catalog(const component_catalog* catalog)
{
	m_catalog = catalog;
}

int scn::world_context::fixed_steps() const
{
	return m_fixed_steps;
}

void scn::world_context::set_mode(ecs::run_mode mode)
{
	m_mode = mode;
}

const ecs::fixed_stepper& scn::world_context::stepper() const
{
	return m_stepper;
}

ecs::run_mode scn::world_context::mode() const
{
	return m_mode;
}

float scn::world_context::time_scale() const
{
	return m_time_scale;
}

void scn::world_context::set_time_scale(float scale)
{
	m_time_scale = scale;
}

scn::world_time_scale scn::world_context::time_mode() const
{
	return m_time;
}

void scn::world_context::set_time_mode(world_time_scale mode)
{
	m_time = mode;
}
