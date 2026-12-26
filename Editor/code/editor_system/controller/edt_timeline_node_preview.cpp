#include "edt_timeline_node_preview.h"
#include "edt_preview_clip.h"
#include "edt_scene_commands.h"
#include <snk/desc/desc_node_id.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_timeline_player.h>
#include <entt/entt.hpp>
#include <algorithm>
#include <cstdlib>
#include <format>
#include <set>

namespace
{
	struct live_node
	{
		entt::registry* registry = nullptr;
		entt::entity entity = entt::null;
		bool runs_timeline = false;
	};

	live_node find_node(const edt::editor_services& services, const edt::timeline_node_preview::target& node)
	{
		live_node out;
		scn::context_set* level = services.level_set();
		if (!level || node.path.empty() || !level->has(node.world)) return out;
		scn::world_context& context = level->get(node.world);
		entt::registry& reg = context.state();
		const entt::entity entity = scn::node_index::get(reg).find(node.path);
		if (entity == entt::null || !reg.valid(entity)) return out;
		out.registry = &reg;
		out.entity = entity;
		const auto& systems = context.systems();
		out.runs_timeline = systems && std::ranges::find(*systems, std::string_view{ "scn::timeline" }) != systems->end();
		return out;
	}
}

edt::timeline_node_preview::timeline_node_preview(const editor_services& services, std::function<bool()> locked)
	: m_services(services)
	, m_locked(std::move(locked))
{
}

edt::timeline_node_preview::~timeline_node_preview()
{
	end_all({});
}

void edt::timeline_node_preview::erase(const res::tag& tag) const
{
	if (res::resource_system* resources = m_services.writable_resources(); resources && tag.is_valid()) resources->erase(tag);
}

bool edt::timeline_node_preview::take_version(std::uint64_t owner, preview& into, const std::vector<std::byte>& clip)
{
	res::resource_system* writer = m_services.writable_resources();
	res::resource_system* reader = m_services.resources();
	if (!writer || !reader) {
		into.reason = "the resources are not available";
		return false;
	}
	const res::tag tag{ std::format("{}{}-{}.anim.desc", k_timeline_mirror_prefix, owner, ++m_versions) };
	if (!writer->store_sync(tag, clip)) {
		into.reason = "the clip could not be written into memory://";
		return false;
	}
	// Loaded before the player takes it, so no frame goes by without a clip.
	auto held = reader->require_sync<scn::timeline_desc>(tag);
	if (!held.get()) {
		into.reason = std::format("the last good version is shown: {}", held.error_text());
		erase(tag);
		return false;
	}
	// The one before the current goes now: the player has long taken the current one.
	erase(into.previous);
	into.previous = into.clip;
	into.clip = tag;
	into.held = std::move(held);
	into.age = 0;
	into.reason.clear();
	return true;
}

void edt::timeline_node_preview::apply(preview& shown, double time, bool clamp)
{
	const live_node node = find_node(m_services, shown.node);
	if (!node.registry) return;
	entt::registry& reg = *node.registry;
	if (!reg.all_of<scn::timeline_player>(node.entity)) {
		reg.emplace<scn::timeline_player>(node.entity);
		reg.emplace_or_replace<preview_temporary_player>(node.entity);
	}
	// A version published goes on from the player's own clock: wrapped, a ping-pong on its way back would turn round.
	if (const std::shared_ptr<scn::timeline_desc> clip = shown.held.get(); clip && clamp) {
		const auto wrap = scn::wrap_of(reg.get<scn::timeline_player>(node.entity).wrap, clip->wrap);
		time = held_time(wrap, clip->duration, time);
	}
	reg.patch<scn::timeline_player>(node.entity, [&](scn::timeline_player& player) {
		player.preview = true;
		show_preview_clip(reg, node.entity, player, shown.clip);
		player.time = time;
		player.playing = true;
		player.paused = false;
		player.runtime.reset();
	});
	if (!shown.playing) {
		// A scrub: the paused player writes the pose of that time and holds it, without events.
		scn::pause_timeline(reg, node.entity);
		scn::seek_timeline(reg, node.entity, time);
	}
}

std::string edt::timeline_node_preview::start(std::uint64_t owner, const target& node, const std::vector<std::byte>& clip, float time)
{
	if (m_locked && m_locked()) return "Play is running: stop it first";
	const live_node found = find_node(m_services, node);
	if (!found.registry) return "the node is not in the live world";
	if (!found.runs_timeline) return std::format("the world '{}' does not run scn::timeline: add it to the world's systems", node.world);
	stop(owner);
	preview made;
	made.node = node;
	// Another window's preview goes only once this one has a clip to show.
	if (!take_version(owner, made, clip)) return made.reason;
	for (auto& [other, shown] : m_previews) {
		if (shown.active && shown.node == node) end(shown, "another window previews this node now");
	}
	made.active = true;
	preview& placed = m_previews[owner] = std::move(made);
	apply(placed, time, true);
	return {};
}

namespace
{
	// The node's player while it still shows this preview; null: ended or taken from outside.
	scn::timeline_player* shown_player(const live_node& node, const res::tag& clip)
	{
		if (!node.registry) return nullptr;
		scn::timeline_player* player = node.registry->try_get<scn::timeline_player>(node.entity);
		return player && player->preview && player->clip == clip ? player : nullptr;
	}
}

void edt::timeline_node_preview::publish(std::uint64_t owner, const std::vector<std::byte>& clip)
{
	const auto found = m_previews.find(owner);
	if (found == m_previews.end() || !found->second.active) return;
	preview& shown = found->second;
	const scn::timeline_player* player = shown_player(find_node(m_services, shown.node), shown.clip);
	if (!player) return;
	const double time = player->time;
	if (take_version(owner, shown, clip)) apply(shown, time, false);
}

void edt::timeline_node_preview::seek(std::uint64_t owner, float time)
{
	const auto found = m_previews.find(owner);
	if (found == m_previews.end() || !found->second.active) return;
	preview& shown = found->second;
	shown.playing = false;
	const live_node node = find_node(m_services, shown.node);
	const scn::timeline_player* player = shown_player(node, shown.clip);
	const std::shared_ptr<scn::timeline_desc> clip = shown.held.get();
	if (!player || !clip) return;
	scn::pause_timeline(*node.registry, node.entity);
	scn::seek_timeline(*node.registry, node.entity, held_time(scn::wrap_of(player->wrap, clip->wrap), clip->duration, time));
}

void edt::timeline_node_preview::set_playing(std::uint64_t owner, bool playing)
{
	const auto found = m_previews.find(owner);
	if (found == m_previews.end() || !found->second.active || found->second.playing == playing) return;
	preview& shown = found->second;
	const live_node node = find_node(m_services, shown.node);
	const scn::timeline_player* player = shown_player(node, shown.clip);
	const std::shared_ptr<scn::timeline_desc> clip = shown.held.get();
	if (!player || !clip) return;
	shown.playing = playing;
	if (!playing) {
		scn::pause_timeline(*node.registry, node.entity);
		return;
	}
	// A once clip held at its end plays from the start again.
	if (scn::wrap_of(player->wrap, clip->wrap) == scn::timeline_wrap::once && player->time >= clip->duration) {
		scn::seek_timeline(*node.registry, node.entity, 0.0);
	}
	scn::resume_timeline(*node.registry, node.entity);
}

void edt::timeline_node_preview::end(preview& shown, std::string_view reason)
{
	if (const live_node node = find_node(m_services, shown.node); node.registry) {
		entt::registry& reg = *node.registry;
		if (const auto* player = reg.try_get<scn::timeline_player>(node.entity)) {
			// Another preview (an agent's) may have taken the player since: it is left alone, a temporary one with its
			// mark, so whoever ends that preview removes it.
			if (player->clip == shown.clip || !player->preview) {
				reg.patch<scn::timeline_player>(node.entity, [&](scn::timeline_player& held) {
					held.preview = false;
					put_own_clip_back(reg, node.entity, held);
					held.runtime.reset();
				});
				drop_temporary_player(reg, node.entity);
			}
		}
	}
	erase(shown.previous);
	erase(shown.clip);
	shown.previous = res::tag{};
	shown.clip = res::tag{};
	shown.held = {};
	shown.active = false;
	shown.playing = false;
	shown.unbound = 0;
	shown.reason = reason;
}

void edt::timeline_node_preview::stop(std::uint64_t owner)
{
	if (const auto found = m_previews.find(owner); found != m_previews.end() && found->second.active) end(found->second, {});
}

void edt::timeline_node_preview::end_all(std::string_view reason)
{
	for (auto& [owner, shown] : m_previews) {
		if (shown.active) end(shown, reason);
	}
}

void edt::timeline_node_preview::tick()
{
	for (auto& [owner, shown] : m_previews) {
		if (!shown.active) continue;
		if (m_locked && m_locked()) {
			end(shown, "Play started");
			continue;
		}
		const live_node node = find_node(m_services, shown.node);
		const auto* player = node.registry ? node.registry->try_get<scn::timeline_player>(node.entity) : nullptr;
		if (!player) {
			end(shown, "the node is gone");
		} else if (!player->preview) {
			end(shown, "the preview ended: the level was edited or the clip reached its end");
		} else if (!(player->clip == shown.clip)) {
			end(shown, "another preview took the node");
		} else if (++shown.age == 2) {
			// The player binds on the frame after it takes a version.
			count_unbound(shown);
		}
	}
}

void edt::timeline_node_preview::count_unbound(preview& shown) const
{
	const live_node node = find_node(m_services, shown.node);
	const std::shared_ptr<scn::timeline_desc> clip = shown.held.get();
	if (!node.registry || !clip) return;
	std::set<std::size_t> unbound;
	// A track whose node is not there is parked without a problem: looked for here.
	const scn::node_index& nodes = scn::node_index::get(*node.registry);
	for (std::size_t i = 0; i < clip->tracks.size(); ++i) {
		std::vector<std::uint64_t> path = shown.node.path;
		for (const std::string& id : clip->tracks[i].target) path.push_back(desc::parse_node_id(id).value_or(0));
		if (nodes.find(path) == entt::null) unbound.insert(i);
	}
	for (const scn::timeline_player_problem& problem : scn::timeline_player_problems(*node.registry)) {
		if (problem.entity != node.entity || problem.warning || !problem.pointer.starts_with("/tracks/")) continue;
		unbound.insert(static_cast<std::size_t>(std::strtoull(problem.pointer.c_str() + std::string_view{ "/tracks/" }.size(), nullptr, 10)));
	}
	shown.unbound = unbound.size();
}

std::string edt::timeline_node_preview::node_name(const target& node) const
{
	const live_node found = find_node(m_services, node);
	const auto* name = found.registry ? found.registry->try_get<scn::name_component>(found.entity) : nullptr;
	return name ? name->name : std::string{};
}

std::optional<edt::timeline_node_preview::target> edt::timeline_node_preview::node_playing(const res::tag& clip) const
{
	std::optional<target> out;
	scn::context_set* level = m_services.level_set();
	if (!level || !clip.is_valid()) return out;
	level->for_each([&](scn::world_context& world) {
		const entt::registry& reg = world.state();
		for (auto [entity, id, player] : reg.view<const scn::node_id_component, const scn::timeline_player>().each()) {
			if (!out && !id.path.empty() && own_clip_of(reg, entity, player) == clip) {
				out = target{ std::string{ world.get_name() }, { id.path.begin(), id.path.end() } };
			}
		}
	});
	return out;
}

std::optional<edt::timeline_node_preview::target> edt::timeline_node_preview::previewed(std::uint64_t owner) const
{
	const auto found = m_previews.find(owner);
	if (found == m_previews.end() || !found->second.active) return std::nullopt;
	return found->second.node;
}

std::optional<edt::timeline_node_preview::target> edt::timeline_node_preview::player_above(const res::tag& clip, const target& node) const
{
	for (target at = node; clip.is_valid() && !at.path.empty(); at.path.pop_back()) {
		const live_node found = find_node(m_services, at);
		if (!found.registry) continue;
		const auto* player = found.registry->try_get<scn::timeline_player>(found.entity);
		if (player && own_clip_of(*found.registry, found.entity, *player) == clip) return at;
	}
	return std::nullopt;
}

std::string edt::timeline_node_preview::key_refusal(std::uint64_t owner, const target& node) const
{
	if (m_locked && m_locked()) return "Play is running: stop it first";
	scn::context_set* level = m_services.level_set();
	if (!level || !level->has(node.world)) return {};
	const std::string own = std::format("{}{}-", k_timeline_mirror_prefix, owner);
	const entt::registry& reg = level->get(node.world).state();
	for (auto [entity, id, player] : reg.view<const scn::node_id_component, const scn::timeline_player>().each()) {
		const std::size_t shared = std::min(id.path.size(), node.path.size());
		const bool related = std::equal(node.path.begin(), node.path.begin() + static_cast<std::ptrdiff_t>(shared), id.path.begin());
		if (player.preview && related && !player.clip.view().starts_with(own)) {
			return "another preview shows this object: stop it first";
		}
	}
	return {};
}

edt::timeline_node_preview::status edt::timeline_node_preview::status_of(std::uint64_t owner) const
{
	status out;
	const auto found = m_previews.find(owner);
	if (found == m_previews.end()) return out;
	const preview& shown = found->second;
	out.reason = shown.reason;
	out.active = shown.active;
	out.playing = shown.playing;
	out.unbound = shown.unbound;
	if (!shown.active) return out;
	const live_node node = find_node(m_services, shown.node);
	if (!node.registry) return out;
	if (const auto* name = node.registry->try_get<scn::name_component>(node.entity)) out.node_name = name->name;
	const auto* player = node.registry->try_get<scn::timeline_player>(node.entity);
	const std::shared_ptr<scn::timeline_desc> clip = shown.held.get();
	// A loop's and a ping-pong's clock runs on: the cursor is given the place in the clip.
	if (player && clip) {
		out.time = static_cast<float>(scn::timeline_local_time(scn::wrap_of(player->wrap, clip->wrap), clip->duration, player->time));
	}
	return out;
}
