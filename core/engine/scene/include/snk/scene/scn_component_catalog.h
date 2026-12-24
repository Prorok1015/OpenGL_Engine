#pragma once
#include <snk/common/snk_api.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/scene/scn_component_schema.h>
#include <boost/json/object.hpp>
#include <entt/core/type_info.hpp>
#include <entt/entity/registry.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <typeinfo>
#include <unordered_map>
#include <utility>
#include <vector>

namespace scn
{
	// What a snapshot of a live world does with a registered type (HOT_RELOAD_PLAY.md section 4.2-4.3).
	enum class component_category : std::uint8_t
	{
		data, // saved through its schema; without one it is reported as lost
		derived, // never saved: the engine rebuilds it from the data after a restore
		editor_only, // never saved: the editor puts it back itself
		ctx, // a ctx resource of the world, saved through its schema
	};

	struct component_entry;

	// What a timeline preview connects to the destruction of a component in one pool (#1472): what it kept of the
	// component goes with it, as a component added in its place is another value. Only the engine builds one; module code
	// reads it (detail::forward_destroyed): fields are only ever appended.
	struct component_watch
	{
		void (*destroyed)(component_watch&, entt::registry&, entt::entity) = nullptr;
	};

	namespace detail
	{
		inline void forward_destroyed(component_watch& watch, entt::registry& reg, entt::entity entity)
		{
			watch.destroyed(watch, reg, entity);
		}

		template<typename T>
		void watch_destroy(entt::registry& reg, entt::id_type pool, component_watch& watch)
		{
			reg.on_destroy<T>(pool).template connect<&forward_destroyed>(watch);
		}

		template<typename T>
		bool contains(const entt::registry& reg, entt::entity entity)
		{
			return reg.all_of<T>(entity);
		}

		template<typename T>
		bool contains_ctx(const entt::registry& reg, entt::entity)
		{
			return reg.ctx().contains<T>();
		}

		template<typename T>
		bool write_value(const desc::schema_binding& schema, const T& value, json::object& out)
		{
			desc::serialize(schema, &value, out);
			return true;
		}

		template<typename T>
		bool write(const desc::schema_binding& schema, const entt::registry& reg, entt::entity entity, json::object& out)
		{
			if (!reg.all_of<T>(entity)) {
				return false;
			}
			if constexpr (std::is_empty_v<T>) {
				return write_value(schema, T{}, out);
			} else {
				return write_value(schema, reg.get<T>(entity), out);
			}
		}

		template<typename T>
		bool write_ctx(const desc::schema_binding& schema, const entt::registry& reg, entt::entity, json::object& out)
		{
			const T* value = reg.ctx().find<T>();
			return value && write_value(schema, *value, out);
		}

		// False when a value of `in` does not fit its field: that field keeps its default, the rest is read.
		inline bool fits(const desc::schema_binding& schema, const json::object& in)
		{
			return desc::check_override_object(*schema.schema, in).status == desc::override_status::valid;
		}

		// The value is complete before it is placed: an on_construct observer never sees a default-built component.
		template<typename T>
		bool read(const desc::schema_binding& schema, entt::registry& reg, entt::entity entity, const json::object& in, const desc::read_context& ctx)
		{
			T value{};
			desc::deserialize(schema, &value, in, ctx);
			reg.emplace_or_replace<T>(entity, std::move(value));
			return fits(schema, in);
		}

		// Whether a desc reference read into `parent` was refused (resource_system::refused): such a handle has an error and
		// no tag of its own, so it writes back as "" though the value named a file (#1472). The read keeps it for its holders,
		// but a timeline key must not put it into a component.
		inline bool refused_reference(const desc::field_ops& leaf, const void* parent, const json::value& value)
		{
			if (leaf.kind != desc::field_kind::desc_ref || !leaf.to_json || value.is_null() || (value.is_string() && value.as_string().empty())) {
				return false;
			}
			json::value read;
			leaf.to_json(leaf, parent, read);
			return read.is_string() && read.as_string().empty();
		}

		// One field of the component (#1472): `leaf` reads `value` into a copy of the component, at the structure that starts
		// `parent_offset` bytes into it (desc::resolve_field). A value that does not fit, one equal to the field's, or a
		// refused desc reference changes nothing; any other is assigned to that field alone inside a patch (on_update).
		template<typename T>
		bool patch_field(const desc::schema_binding&, entt::registry& reg, entt::entity entity, std::uint32_t parent_offset,
			const desc::field_ops& leaf, const json::value& value, const desc::read_context& ctx)
		{
			if constexpr (std::is_empty_v<T> || !std::is_copy_constructible_v<T>) {
				return false;
			} else {
				if (!leaf.from_json || !leaf.equal || !leaf.assign || !reg.all_of<T>(entity)) {
					return false;
				}
				T& live = reg.get<T>(entity);
				T copy = live;
				std::byte* read_parent = reinterpret_cast<std::byte*>(std::addressof(copy)) + parent_offset;
				if (!leaf.from_json(leaf, read_parent, value, ctx) || refused_reference(leaf, read_parent, value)) {
					return false;
				}
				if (leaf.equal(leaf, read_parent, reinterpret_cast<const std::byte*>(std::addressof(live)) + parent_offset)) {
					return true;
				}
				reg.patch<T>(entity, [&](T& component) {
					leaf.assign(leaf, reinterpret_cast<std::byte*>(std::addressof(component)) + parent_offset, read_parent);
				});
				return true;
			}
		}

		template<typename T>
		bool read_ctx(const desc::schema_binding& schema, entt::registry& reg, entt::entity, const json::object& in, const desc::read_context& ctx)
		{
			T value{};
			desc::deserialize(schema, &value, in, ctx);
			reg.ctx().insert_or_assign(std::move(value));
			return fits(schema, in);
		}
	}

	struct component_entry
	{
		using contains_fn = bool (*)(const entt::registry&, entt::entity);
		using write_fn = bool (*)(const desc::schema_binding&, const entt::registry&, entt::entity, json::object&);
		// False: the component was placed, but a value of the input did not fit its field (logged).
		using read_fn = bool (*)(const desc::schema_binding&, entt::registry&, entt::entity, const json::object&, const desc::read_context&);
		// False: the entity has no such component, the value does not fit the field, or it is a desc reference that was refused
		// (nothing changes). An equal value is true and changes nothing.
		using patch_field_fn = bool (*)(const desc::schema_binding&, entt::registry&, entt::entity, std::uint32_t parent_offset,
			const desc::field_ops& leaf, const json::value& value, const desc::read_context&);
		using watch_destroy_fn = void (*)(entt::registry&, entt::id_type pool, component_watch&);

		std::string name;
		entt::id_type id = 0;
		component_category category = component_category::data;
		// Null: the type has no schema and is not saved.
		std::shared_ptr<const desc::schema_binding> schema;
		// The entity is ignored for a ctx resource.
		contains_fn contains = nullptr;
		write_fn write = nullptr;
		read_fn read = nullptr;
		const std::type_info* object_type = nullptr;
		// Null for a ctx resource. A timeline writes its enum and tag keys through it (#1472).
		patch_field_fn patch_field = nullptr;
		// Null for a ctx resource. Connects `watch` to the component's removal from the pool (#1472).
		watch_destroy_fn watch_destroy = nullptr;
		// sizeof the C++ type, 0 for an empty one; 0 too for a component without a C++ type, whose values differ in size (#1816).
		std::size_t object_size = 0;

		// Whether an entity has it: scn::holds (scn_schema_components.h), which also answers for a component without a
		// C++ type, whose `contains` cannot.
		bool saved() const { return schema && (category == component_category::data || category == component_category::ctx); }
	};

	// The runtime components and ctx resources a snapshot knows, by stable name, in registration order. A layer over
	// `parent` (MODULE_LAYER.md) sees the parent's entries first; a name or type the parent has (also one the parent got
	// after the layer) is the parent's, and the layer's own entry for it is not listed. This is the schema side of the
	// names in ecs::component_registry; main thread, between frames.
	//
	// The entries of a module point into its binary (the typed functions, the schema's deleters): the module's layer
	// clears its catalog before the module is unloaded, and the parent must outlive the layer.
	class SNK_API component_catalog
	{
	public:
		component_catalog() = default;
		explicit component_catalog(const component_catalog* parent)
			: m_parent(parent)
		{
		}
		component_catalog(const component_catalog&) = delete;
		component_catalog& operator=(const component_catalog&) = delete;

		// `schema` must be bound to T (desc::bind_described<T>); null registers T as a type without a schema.
		// Each returns nullptr (logged, nothing added) when the name or the type is taken here or in the parent.
		template<typename T>
		const component_entry* add(std::string name, std::shared_ptr<const desc::schema_binding> schema)
		{
			return add_typed<T>(std::move(name), component_category::data, std::move(schema));
		}

		template<typename T>
		const component_entry* add_derived(std::string name)
		{
			return add_typed<T>(std::move(name), component_category::derived, nullptr);
		}

		template<typename T>
		const component_entry* add_editor_only(std::string name)
		{
			return add_typed<T>(std::move(name), component_category::editor_only, nullptr);
		}

		template<typename T>
		const component_entry* add_ctx(std::string name, std::shared_ptr<const desc::schema_binding> schema)
		{
			static_assert(!std::is_empty_v<T>, "an empty ctx resource carries nothing to save");
			component_entry entry = make_entry<T>(std::move(name), component_category::ctx, std::move(schema));
			entry.contains = &detail::contains_ctx<T>;
			entry.write = &detail::write_ctx<T>;
			entry.read = &detail::read_ctx<T>;
			return add_entry(std::move(entry));
		}

		// A component without a C++ type (#606, scn_schema_components.h): `schema` is a runtime binding
		// (desc::bind_runtime), the id is schema_component_id(name). Its functions are the engine's, never a module's.
		// Ask scn::holds whether an entity has it: the entry's `contains` cannot answer for it. nullptr as above.
		const component_entry* add_schema_component(std::string name, std::shared_ptr<const desc::schema_binding> schema);

		// Removes one of this layer's entries; false for an unknown name or one of the parent's. Pointers to the entry
		// handed out before are dangling afterwards.
		bool remove(std::string_view name);
		// Removes all of this layer's entries.
		void clear();

		const component_entry* find(std::string_view name) const;
		const component_entry* find(entt::id_type id) const;

		// The parent's entries, then this layer's, each in registration order.
		template<typename F>
		void for_each(F&& visit) const
		{
			if (m_parent) {
				m_parent->for_each(visit);
			}
			for (const auto& entry : m_entries) {
				if (!shadowed(*entry)) {
					visit(*entry);
				}
			}
		}

		// This layer's own entries, without the parent's.
		std::size_t size() const { return m_by_name.size(); }

		// Grows each time an entry of this layer or of a parent comes or goes (add, remove, clear): what was resolved
		// against the entries before may be stale, a pointer to one may dangle (#1472).
		std::uint64_t version() const;

	private:
		template<typename T>
		component_entry make_entry(std::string name, component_category category, std::shared_ptr<const desc::schema_binding> schema)
		{
			component_entry entry;
			entry.name = std::move(name);
			entry.id = entt::type_hash<T>::value();
			entry.category = category;
			entry.schema = std::move(schema);
			entry.object_type = &typeid(T);
			entry.object_size = std::is_empty_v<T> ? 0 : sizeof(T);
			return entry;
		}

		template<typename T>
		const component_entry* add_typed(std::string name, component_category category, std::shared_ptr<const desc::schema_binding> schema)
		{
			component_entry entry = make_entry<T>(std::move(name), category, std::move(schema));
			entry.contains = &detail::contains<T>;
			entry.write = &detail::write<T>;
			entry.read = &detail::read<T>;
			entry.patch_field = &detail::patch_field<T>;
			entry.watch_destroy = &detail::watch_destroy<T>;
			return add_entry(std::move(entry));
		}

		const component_entry* add_entry(component_entry entry);
		// The parent registered the same name or type after this layer did.
		bool shadowed(const component_entry& entry) const;

		const component_catalog* m_parent = nullptr;
		// Registration order; the entries themselves stay where they are while others come and go.
		std::vector<std::unique_ptr<component_entry>> m_entries;
		std::unordered_map<std::string, const component_entry*> m_by_name;
		std::unordered_map<entt::id_type, const component_entry*> m_by_id;
		// Last: the inline code of a module built before it reads the members above at their offsets.
		std::uint64_t m_version = 0;
	};

	// A storage of `reg` holding at least one component whose type `catalog` does not know. entt's own entity
	// storage and storages left empty (a type no entity has any more) are not listed. `type` is entt's type name, or names
	// the id of a pool of a component without a C++ type.
	struct unregistered_storage
	{
		entt::id_type id = 0;
		std::string type;
	};

	SNK_API std::vector<unregistered_storage> unregistered_storages(const entt::registry& reg, const component_catalog& catalog);

	// Every runtime component of the engine (HOT_RELOAD_PLAY.md section 4.3): data types with their schema, derived
	// ones marked as such. Registered once in the base catalog (scn::scene_init).
	SNK_API void register_engine_components(component_catalog& catalog);
}
