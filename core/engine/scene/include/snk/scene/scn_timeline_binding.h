#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <entt/entity/entity.hpp>
#include <entt/entity/fwd.hpp>
#include <snk/common/snk_api.h>

namespace desc { class desc_system; }
namespace res { class resource_system; }
namespace ecs { template<typename T> struct event; }

// Binding a timeline to the fields it animates (EPIC-83 section 6, #1472 PR 2). A track's address (target, component,
// path) is resolved once into a slot: the component's pool, the entity, the field's kind and its offset. A frame then
// writes each track by that slot without any lookup by name. The player and its systems come in PR 3.
namespace scn
{
	class component_catalog;
	class timeline_desc;
	struct transform_updated;

	// What a timeline is bound against. Every pointer must outlive the calls it is passed to. `root` is the node the
	// timeline plays on: an empty target is that node, any other is the node ids below it (node_index). `layer_generation`
	// is context_manager::game_layer_generation(): when it or `timeline` (a reloaded .anim.desc is a new desc) differs from
	// the bind, every track is resolved again before anything is written.
	struct timeline_bind_context
	{
		entt::registry* registry = nullptr;
		entt::entity root = entt::null;
		const timeline_desc* timeline = nullptr;
		const component_catalog* catalog = nullptr;
		res::resource_system* resources = nullptr;
		desc::desc_system* descs = nullptr;
		std::uint64_t layer_generation = 0;
	};

	// A track that cannot be bound: it stays off until the timeline is bound again. Logged once, when it is found.
	struct timeline_bind_error
	{
		std::size_t track = 0;
		// A JSON pointer into the timeline file: "/tracks/2/path".
		std::string pointer;
		std::string reason;
	};

	// The bound state of one timeline. The engine keeps it behind a pointer: its layout is not part of the module ABI.
	struct bound_timeline;

	// Resolves every track of ctx.timeline. A track whose node or component is missing now is parked: it writes nothing.
	// It looks for its node again only after a node was spawned (node_index::spawn_generation); a known node is asked once
	// per apply whether it has the component (one contains() of the pool).
	SNK_API std::shared_ptr<bound_timeline> bind_timeline(const timeline_bind_context& ctx);

	// Writes every live track at time `t` (seconds, clamped to the keys). Float, vector, color, quat and bool fields are
	// written in place by their offset: no patch, on_update is not raised. Enum and tag fields are read into the component
	// through component_entry::patch_field, only when the key changes: that field alone changes and on_update is raised.
	// Tracks of the pseudo-component "transform" write animated_trs; finish_transforms builds local_transform from it.
	SNK_API void apply_timeline(bound_timeline& bound, const timeline_bind_context& ctx, float t);

	SNK_API std::span<const timeline_bind_error> bind_errors(const bound_timeline& bound);
	// Tracks bound to a field now, and tracks waiting for their node or component.
	SNK_API std::size_t live_tracks(const bound_timeline& bound);
	SNK_API std::size_t parked_tracks(const bound_timeline& bound);

	// How many times a track looked up its node and pool in this process: a test counts the lookups of a frame.
	SNK_API std::uint64_t timeline_entity_lookups();

	// Builds local_transform for every entity whose animated_trs has channels this frame, then clears them: a channel not
	// animated keeps what local_transform holds (taken apart into translation, rotation and scale; a shear is lost, a
	// mirror becomes a negative x scale). Emits one transform_updated per entity.
	SNK_API void finish_transforms(entt::registry& reg, ecs::event<transform_updated>& updated);
}
