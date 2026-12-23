#include <snk/scene/level/scn_embedded_world.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_world_desc.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_scene_layer.h>
#include "scn_embedded_worlds.h"
#include "scn_level_switch_slot.h"
#include "scn_prefab_spawning.h"
#include <snk/resource/res_system.h>
#include <snk/common/engine_assert.h>
#include <snk/common/logger/engine_log.h>
#include <entt/entt.hpp>
#include <algorithm>
#include <format>
#include <iterator>
#include <utility>

void scn::assemble_embedded_world(entt::registry& reg, entt::entity e, const embedded_world_desc& desc, std::string_view)
{
	reg.emplace_or_replace<embedded_world>(e, embedded_world{
		.content = desc.content,
		.name = desc.name,
		.systems = desc.systems,
		.input_layer = desc.input_layer,
		.time = desc.time });
}

namespace
{
	void ask(entt::registry& world, entt::entity e, bool create)
	{
		const auto* port = world.ctx().find<scn::detail::level_switch_port>();
		if (port && port->set) {
			port->set->queue_embedded_world(world, e, create);
		}
	}

	void watch_failed_load(scn::detail::embedded_worlds& state, const scn::detail::embedded_source& source, const res::tag& content,
		res::resource_system& resources)
	{
		state.failed_content.insert_or_assign(source, content);
		if (state.load_watches.contains(content)) return;
		resources.watch(content, &state, [&state](const res::tag&) { state.retry_problems = true; });
		state.load_watches.emplace(content, &resources);
	}

	// Watches no content that no row waits for any more.
	void prune_load_watches(scn::detail::embedded_worlds& state)
	{
		std::erase_if(state.failed_content, [&state](const auto& entry) { return !state.problems.contains(entry.first); });
		std::erase_if(state.load_watches, [&state](const auto& entry) {
			const bool waited_for = std::ranges::any_of(state.failed_content, [&entry](const auto& failed) { return failed.second == entry.first; });
			if (!waited_for) entry.second->unwatch(entry.first, &state);
			return !waited_for;
		});
	}

	void on_constructed(entt::registry& world, entt::entity e) { ask(world, e, true); }
	void on_destroyed(entt::registry& world, entt::entity e) { ask(world, e, false); }

	// A component replaced (an edit, a patch): the world goes and comes back made from the new fields, or is taken back as it
	// is when they did not change.
	void on_updated(entt::registry& world, entt::entity e)
	{
		ask(world, e, false);
		ask(world, e, true);
	}

	// The names of the nodes from the world's root (left out) down to `e`, joined by '/'.
	std::string node_path_name(const entt::registry& world, entt::entity e)
	{
		std::vector<std::string_view> names;
		entt::entity at = e;
		// A parent chain longer than any real tree is a broken one: the walk stops there.
		for (int guard = 0; guard < 4096 && world.valid(at) && !world.all_of<scn::world_root_component>(at); ++guard) {
			const auto* named = world.try_get<scn::name_component>(at);
			names.push_back(named && !named->name.empty() ? std::string_view{ named->name } : std::string_view{ "?" });
			const auto* parent = world.try_get<scn::parent_component>(at);
			if (!parent) break;
			at = parent->parent;
		}
		std::string out;
		for (auto it = names.rbegin(); it != names.rend(); ++it) {
			if (!out.empty()) out += '/';
			out += *it;
		}
		return out.empty() ? std::string{ "root" } : out;
	}

	std::vector<std::uint64_t> node_of(const entt::registry& world, entt::entity e)
	{
		const auto* id = world.valid(e) ? world.try_get<scn::node_id_component>(e) : nullptr;
		return id ? id->path : std::vector<std::uint64_t>{};
	}
}

void scn::detail::drop_load_watches(embedded_worlds& state)
{
	for (const auto& [content, resources] : state.load_watches) resources->unwatch(content, &state);
	state.load_watches.clear();
	state.failed_content.clear();
}

void scn::detail::attach_embedded_hooks(entt::registry& world, std::uint64_t token)
{
	world.ctx().insert_or_assign(embedded_world_token{ token });
	world.on_construct<embedded_world>().connect<&on_constructed>();
	world.on_update<embedded_world>().connect<&on_updated>();
	world.on_destroy<embedded_world>().connect<&on_destroyed>();
}

void scn::context_set::queue_embedded_world(entt::registry& world, entt::entity e, bool create)
{
	if (m_embedded->closing) return;
	const auto* token = world.ctx().find<detail::embedded_world_token>();
	ASSERT_MSG(token, "set '{}': an embedded_world hook in a world the set did not make", m_name);
	if (!token) return;
	m_embedded->requests.emplace_back(detail::embedded_source{ token->value, e }, create);
}

bool scn::context_set::is_embedded(std::string_view world) const
{
	return m_embedded->live.find(world) != m_embedded->live.end();
}

scn::world_context* scn::context_set::embedded_world_of(const world_context& holder, entt::entity e) const
{
	const auto* token = holder.state().ctx().find<detail::embedded_world_token>();
	if (!token) return nullptr;
	const detail::embedded_source source{ token->value, e };
	for (const auto& [name, live] : m_embedded->live) {
		if (live.source == source && !live.leaving) return find(name);
	}
	return nullptr;
}

const std::vector<scn::embedded_world_problem>& scn::context_set::embedded_world_problems() const
{
	return m_embedded->problem_rows;
}

std::uint64_t scn::context_set::embedded_world_generation() const
{
	return m_embedded->generation;
}

void scn::context_set::set_base_services(ecs::system_factory& systems, scn::ecs_assembler& assembler, res::resource_system& resources)
{
	m_embedded->base_systems = &systems;
	m_embedded->base_assembler = &assembler;
	m_embedded->base_resources = &resources;
}

scn::world_context* scn::context_set::context_of(std::uint64_t world) const
{
	for (const auto& [id, context] : m_contexts) {
		const auto* token = context->state().ctx().find<detail::embedded_world_token>();
		if (token && token->value == world) return context.get();
	}
	return nullptr;
}

void scn::context_set::set_embedded_problem(const detail::embedded_source& source, std::string world, std::string message)
{
	const world_context* owner = context_of(source.world);
	embedded_world_problem row{
		.world = std::move(world),
		.source_world = owner ? std::string{ owner->get_name() } : std::string{},
		.source_node = owner ? node_of(owner->state(), source.entity) : std::vector<std::uint64_t>{},
		.message = std::move(message) };
	auto& problems = m_embedded->problems;
	const auto it = problems.find(source);
	if (it != problems.end() && it->second.world == row.world && it->second.message == row.message) return;
	if (it == problems.end()) {
		egLOG_WARN("scene", "set '{}': embedded world '{}' is not made: {}", m_name, row.world, row.message);
	}
	problems.insert_or_assign(source, std::move(row));
	++m_embedded->generation;
}

void scn::context_set::apply_embedded()
{
	auto& state = *m_embedded;
	if (state.requests.empty() && state.pending.empty() && state.live.empty() && state.problems.empty()) return;

	const auto alive = [this](const detail::embedded_source& source) {
		const world_context* owner = context_of(source.world);
		return owner && owner->state().valid(source.entity) && owner->state().all_of<embedded_world>(source.entity);
	};
	const auto forget_problem = [&state](const detail::embedded_source& source) {
		if (state.problems.erase(source) > 0) ++state.generation;
	};

	// A world dropped or made again fires no on_destroy for its entities: their rows go here.
	if (std::erase_if(state.problems, [&alive](const auto& entry) { return !alive(entry.first); }) > 0) ++state.generation;

	auto requests = std::exchange(state.requests, {});
	// The name a source waited for may be free now.
	if (std::exchange(state.retry_problems, false)) {
		for (const auto& [source, row] : state.problems) requests.emplace_back(source, true);
	}
	// A source that went (or whose world went) leaves its world until the creations below: one of them may take it back.
	for (auto& [name, live] : state.live) {
		if (!alive(live.source)) live.leaving = true;
	}
	std::vector<detail::embedded_pending> wanted = std::exchange(state.pending, {});
	for (const auto& [source, create] : requests) {
		if (!create) {
			for (auto& [name, live] : state.live) {
				if (live.source == source) live.leaving = true;
			}
			std::erase_if(wanted, [&source](const detail::embedded_pending& pending) { return pending.source == source; });
			forget_problem(source);
		} else if (std::ranges::none_of(wanted, [&source](const detail::embedded_pending& pending) { return pending.source == source; })) {
			wanted.push_back(detail::embedded_pending{ source, {} });
		}
	}

	ecs::system_factory* systems = m_layer ? &m_layer->systems() : state.base_systems;
	const ecs_assembler* assembler = m_layer ? &m_layer->assembler() : state.base_assembler;
	res::resource_system* resources = m_layer ? &m_layer->resources() : state.base_resources;

	for (auto& pending : wanted) {
		if (!alive(pending.source)) {
			forget_problem(pending.source);
			continue;
		}
		const world_context& owner = *context_of(pending.source.world);
		const embedded_world params = owner.state().get<embedded_world>(pending.source.entity);
		const std::string name = !params.name.empty() ? params.name
			: std::format("{}/{}", owner.get_name(), node_path_name(owner.state(), pending.source.entity));

		if (!systems || !assembler || !resources) {
			set_embedded_problem(pending.source, name, "the set has no system factory, assembler or resources to build it with");
			continue;
		}
		if (!params.content.is_valid()) {
			set_embedded_problem(pending.source, name, "no content: a world_desc or prefab tag is needed");
			continue;
		}
		// The contents from the outermost embedded world down: the owner's own chain, when it is an embedded world.
		std::vector<res::tag> chain;
		if (const auto parent = state.live.find(std::string{ owner.get_name() }); parent != state.live.end()) chain = parent->second.chain;
		if (std::ranges::find(chain, params.content) != chain.end()) {
			set_embedded_problem(pending.source, name, std::format("'{}' embeds itself through the worlds it is in", params.content.view()));
			continue;
		}
		chain.push_back(params.content);
		if (chain.size() > embedded_world_max_depth) {
			set_embedded_problem(pending.source, name, std::format("nested {} deep, at most {}", chain.size(), embedded_world_max_depth));
			continue;
		}

		if (const auto taken = state.live.find(name); taken != state.live.end()) {
			auto& live = taken->second;
			if (!live.leaving && live.source != pending.source) {
				const world_context* other = context_of(live.source.world);
				set_embedded_problem(pending.source, name, std::format("the name is taken by the embedded world of '{}' in '{}'",
					other ? node_path_name(other->state(), live.source.entity) : std::string{ "?" },
					other ? other->get_name() : std::string_view{ "?" }));
				continue;
			}
			if (live.params == params) {
				// Asked for again as it was (a respawn of the same path, a world rebuilt in place): the world stays.
				live.source = pending.source;
				live.leaving = false;
				forget_problem(pending.source);
				continue;
			}
			// Made from other fields: the world goes and is made again below.
			destroy_context(name);
		} else if (has(name)) {
			set_embedded_problem(pending.source, name, "a world of the set already has the name");
			continue;
		}

		if (!pending.content.is_valid()) pending.content = resources->require<prefab_desc>(params.content);
		if (pending.content.has_error()) {
			set_embedded_problem(pending.source, name, std::format("'{}' did not load", params.content.view()));
			watch_failed_load(state, pending.source, params.content, *resources);
			continue;
		}
		if (!pending.content.is_ready()) {
			state.pending.push_back(std::move(pending));
			continue;
		}
		const auto content = pending.content.get_sync();
		if (!content) {
			set_embedded_problem(pending.source, name, std::format("'{}' did not load", params.content.view()));
			watch_failed_load(state, pending.source, params.content, *resources);
			continue;
		}
		make_embedded(name, params, std::move(chain), *content, *systems, *assembler);
		state.live.at(name).source = pending.source;
		forget_problem(pending.source);
	}

	std::vector<std::string> gone;
	for (const auto& [name, live] : state.live) {
		if (live.leaving) gone.push_back(name);
	}
	for (const std::string& name : gone) {
		state.live.erase(name);
		if (has(name)) destroy_context(name);
	}

	prune_load_watches(state);

	if (state.rows_generation == state.generation) return;
	state.rows_generation = state.generation;
	state.problem_rows.clear();
	state.problem_rows.reserve(state.problems.size());
	for (const auto& [source, row] : state.problems) state.problem_rows.push_back(row);
}

void scn::context_set::make_embedded(const std::string& name, const embedded_world& params, std::vector<res::tag> chain,
	const prefab_desc& content, ecs::system_factory& systems, const scn::ecs_assembler& assembler)
{
	const auto* world = dynamic_cast<const world_desc*>(&content);
	auto& w = create_context(name, acquire_free_id(), context_kind::runtime);
	w.set_time_mode(params.time);
	w.set_input_layer(params.input_layer);
	if (world) w.set_input_stack(world->get_input_stack());
	add_systems(w, !params.systems.empty() ? params.systems : world ? world->get_systems() : std::vector<std::string>{}, systems);
	const entt::entity root = w.state().create();
	assembler.spawn_from_desc(w.state(), root, content, name);
	// A world_desc's spawner binds its root for spawn_prefab; a prefab's does not.
	if (!world) detail::bind_world_root(w.state(), assembler, root);
	m_embedded->live.insert_or_assign(name, detail::embedded_live{ {}, params, std::move(chain), false });
}
