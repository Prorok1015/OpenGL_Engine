#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>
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
	// is context_manager::game_layer_generation(): when it, `timeline` (a reloaded .anim.desc is a new desc; the bind holds
	// the old one, so its address is not reused) or the catalog's version() differ from the bind, every track is resolved
	// again before anything is written. `descs` reads the tags of a desc reference field (the timeline is their owner).
	struct timeline_bind_context
	{
		entt::registry* registry = nullptr;
		entt::entity root = entt::null;
		std::shared_ptr<const timeline_desc> timeline;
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
		// Appended (#1473): the track stays on, it only does nothing the object shows (a material parameter its material
		// does not draw with).
		bool warning = false;
	};

	// The bound state of one timeline. The engine keeps it behind a pointer: its layout is not part of the module ABI.
	struct bound_timeline;

	// Resolves every track of ctx.timeline. A track whose node or component is missing now is parked: it writes nothing.
	// Its node is looked up again only after a node was spawned (node_index::spawn_generation), once per distinct target
	// of the timeline; a known node is asked once per apply whether it has the component (one contains() of the pool).
	// The clip must not change in place while it is bound: what is resolved here is not checked again and is shared by the
	// clip's bindings in the world. An edited clip is another timeline_desc.
	SNK_API std::shared_ptr<bound_timeline> bind_timeline(const timeline_bind_context& ctx);

	// Writes every live track at time `t` (seconds, clamped to the keys). Float, vector, color, quat and bool fields are
	// written in place by their offset: no patch, on_update is not raised. Enum and tag fields are read into the component
	// through component_entry::patch_field when the field differs from the key's value (a new key, or someone else wrote
	// it): that field alone changes and on_update is raised.
	// Tracks of the pseudo-component "transform" write animated_trs; finish_transforms builds local_transform from it.
	// Tracks of the pseudo-component "material" (/uniforms/albedo, emissive, shininess, alpha_cutoff) write the object's
	// own value of that parameter into material_params_override: the object alone draws it, its material does not change.
	SNK_API void apply_timeline(bound_timeline& bound, const timeline_bind_context& ctx, float t);
	// The same with a weight (#1472 PR 3b, a transition of the player): below 1, a float, vector or color field goes that
	// part of the way from what it holds now to the sample (a lerp), a quat slerps (a zero quat to start from gives the
	// sample); a transform channel blends from what an earlier binding wrote into animated_trs this frame, else from
	// local_transform. During the player's own transition a field blends instead from the value it had when the transition
	// first wrote it (a snapshot, unless the clip left writes it too), so the result depends on the weight alone. Enum,
	// tag and bool fields (steps) are written only when `steps`, at the whole value. Weight 1 with `steps` is the call
	// above, byte for byte; a weight out of [0, 1] is clamped, not a number counts as 1.
	SNK_API void apply_timeline(bound_timeline& bound, const timeline_bind_context& ctx, float t, float weight, bool steps);

	// What the field of track `track` holds now, in the order of its keys (a quat w, x, y, z; a bool 0 or 1); a transform
	// channel as an earlier binding wrote it into animated_trs this frame, else as local_transform shows it. False: the
	// track is off or parked, an enum or tag track, or `out` is shorter than its keys (#1472 PR 3b, a tween's start).
	SNK_API bool read_track(bound_timeline& bound, const timeline_bind_context& ctx, std::size_t track, std::span<float> out);

	SNK_API std::span<const timeline_bind_error> bind_errors(const bound_timeline& bound);
	// Tracks bound to a field now, and tracks waiting for their node or component.
	SNK_API std::size_t live_tracks(const bound_timeline& bound);
	SNK_API std::size_t parked_tracks(const bound_timeline& bound);

	// While `keep` (the editor's preview, #1472 PR 3a): before a track first writes a field or a channel of a node's
	// transform, the value there is kept in the world, once per entity and field or channel however many previews write
	// it, with what a preview last wrote there. keep_originals lets go of what this binding held (restore_originals).
	SNK_API void keep_originals(bound_timeline& bound, bool keep);
	// Lets go of the kept values this binding takes part in; the last binding to let go of one writes the original back,
	// but only where the value is still what a preview last wrote (someone's edit since is kept): numbers by their bytes,
	// enum and tag fields through component_entry::patch_field (that field alone), a transform channel into
	// local_transform with a transform_updated when the world has that event: a position as the translation column alone,
	// a rotation or scale with the other channels as they are now (the rotation of the node's rest pose where an axis is
	// scaled to 0; a sheared matrix is left as it is, with a warning). The same happens when the binding rebinds (a
	// reloaded clip, a catalog change), moves to another world or root and, for one node, when a track leaves it. A
	// component removed meanwhile takes its kept value with it. The values are put back in the world they were kept in.
	// The material parameters a preview set on objects of `reg` (pseudo-component "material", #1473) come off: their bits
	// leave material_params_override, which goes when it has none, and the objects draw their material again.
	SNK_API void restore_originals(bound_timeline& bound, entt::registry& reg);

	// The entities the "transform" tracks of the timeline write animated_trs on (#1472 PR 3a): what the player takes it off
	// again when its binding goes, unless another player still animates the node.
	SNK_API std::vector<entt::entity> animated_trs_targets(const bound_timeline& bound);

	// Tests only: how many times a timeline looked up a node by its path in this process, to count the lookups of a frame.
	SNK_API std::uint64_t timeline_entity_lookups_for_tests();

	// Builds local_transform for every entity whose animated_trs has channels this frame, then clears them: a channel not
	// animated keeps what local_transform holds (taken apart into translation, rotation and scale; a shear is lost, a
	// mirror becomes a negative x scale; where an axis is scaled to 0 the rotation is animated_trs::held_rotation). A
	// position alone replaces the translation column, the rest of the matrix stays. Emits one transform_updated per entity.
	SNK_API void finish_transforms(entt::registry& reg, ecs::event<transform_updated>& updated);
}
