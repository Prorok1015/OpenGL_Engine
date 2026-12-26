#include "edt_timeline_node_preview.h"
#include "edt_preview_clip.h"
#include "edt_scene_commands.h"
#include <snk/desc/desc_node_id.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/scn_timeline_player.h>
#include <entt/entt.hpp>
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
	into.reason.clear();
	return true;
}

void edt::timeline_node_preview::apply(preview& shown, float time)
{
	const live_node node = find_node(m_services, shown.node);
	if (!node.registry) return;
	entt::registry& reg = *node.registry;
	if (!reg.all_of<scn::timeline_player>(node.entity)) {
		reg.emplace<scn::timeline_player>(node.entity);
		shown.temporary = true;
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
	for (auto& [other, shown] : m_previews) {
		if (shown.active && shown.node == node) end(shown, "another window previews this node now");
	}
	preview& made = m_previews[owner];
	made = preview{};
	made.node = node;
	if (!take_version(owner, made, clip)) return made.reason;
	made.active = true;
	apply(made, time);
	return {};
}

void edt::timeline_node_preview::publish(std::uint64_t owner, const std::vector<std::byte>& clip)
{
	const auto found = m_previews.find(owner);
	if (found == m_previews.end() || !found->second.active) return;
	const float time = status_of(owner).time;
	if (take_version(owner, found->second, clip)) apply(found->second, time);
}

void edt::timeline_node_preview::seek(std::uint64_t owner, float time)
{
	const auto found = m_previews.find(owner);
	if (found == m_previews.end() || !found->second.active) return;
	found->second.playing = false;
	const live_node node = find_node(m_services, found->second.node);
	if (!node.registry || !node.registry->all_of<scn::timeline_player>(node.entity)) return;
	scn::pause_timeline(*node.registry, node.entity);
	scn::seek_timeline(*node.registry, node.entity, time);
}

void edt::timeline_node_preview::set_playing(std::uint64_t owner, bool playing)
{
	const auto found = m_previews.find(owner);
	if (found == m_previews.end() || !found->second.active || found->second.playing == playing) return;
	found->second.playing = playing;
	const live_node node = find_node(m_services, found->second.node);
	if (!node.registry || !node.registry->all_of<scn::timeline_player>(node.entity)) return;
	if (playing) scn::resume_timeline(*node.registry, node.entity);
	else scn::pause_timeline(*node.registry, node.entity);
}

void edt::timeline_node_preview::end(preview& shown, std::string_view reason)
{
	if (const live_node node = find_node(m_services, shown.node); node.registry) {
		entt::registry& reg = *node.registry;
		if (const auto* player = reg.try_get<scn::timeline_player>(node.entity)) {
			// Only what this preview shows: another one (an agent's) may have taken the player since.
			if (player->clip == shown.clip || !player->preview) {
				reg.patch<scn::timeline_player>(node.entity, [&](scn::timeline_player& held) {
					held.preview = false;
					put_own_clip_back(reg, node.entity, held);
					held.runtime.reset();
				});
				if (shown.temporary) reg.remove<scn::timeline_player>(node.entity);
			}
		}
	}
	erase(shown.previous);
	erase(shown.clip);
	shown.previous = res::tag{};
	shown.clip = res::tag{};
	shown.held = {};
	shown.active = false;
	shown.temporary = false;
	shown.playing = false;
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
		}
	}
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
	if (!shown.active) return out;
	const live_node node = find_node(m_services, shown.node);
	if (!node.registry) return out;
	if (const auto* player = node.registry->try_get<scn::timeline_player>(node.entity)) out.time = static_cast<float>(player->time);
	const std::shared_ptr<scn::timeline_desc> clip = shown.held.get();
	if (!clip) return out;
	std::set<std::size_t> unbound;
	// A track whose node is not there is parked without a problem: looked for here.
	const scn::node_index& nodes = scn::node_index::get(*node.registry);
	for (std::size_t i = 0; i < clip->tracks.size(); ++i) {
		std::vector<std::uint64_t> path = shown.node.path;
		for (const std::string& id : clip->tracks[i].target) {
			const std::optional<std::uint64_t> parsed = desc::parse_node_id(id);
			path.push_back(parsed.value_or(0));
		}
		if (nodes.find(path) == entt::null) unbound.insert(i);
	}
	for (const scn::timeline_player_problem& problem : scn::timeline_player_problems(*node.registry)) {
		if (problem.entity != node.entity || problem.warning || !problem.pointer.starts_with("/tracks/")) continue;
		unbound.insert(static_cast<std::size_t>(std::strtoull(problem.pointer.c_str() + std::string_view{ "/tracks/" }.size(), nullptr, 10)));
	}
	out.unbound = unbound.size();
	return out;
}
