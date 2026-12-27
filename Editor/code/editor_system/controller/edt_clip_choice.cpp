#include "edt_clip_choice.h"
#include <snk/desc/desc_node_id.h>
#include <snk/scene/scn_animation_collection_desc.h>
#include <boost/json.hpp>
#include <entt/entt.hpp>
#include <algorithm>

std::vector<edt::model_clip> edt::model_clips(const entt::registry& reg, entt::entity entity)
{
	std::vector<model_clip> out;
	if (!reg.valid(entity)) return out;
	const auto* collection = reg.try_get<scn::animation_collection_component>(entity);
	if (!collection) return out;
	out.reserve(collection->clips.size());
	for (const scn::animation_clip_ref& clip : collection->clips) {
		out.push_back({ clip.name, clip.timeline.get_tag() });
	}
	return out;
}

std::string_view edt::clip_label(const model_clip& clip)
{
	return clip.name.empty() ? std::string_view{ "(no name)" } : std::string_view{ clip.name };
}

void edt::clip_choice::level_is(std::string_view level)
{
	if (level == m_level) return;
	m_level = level;
	m_by_node.clear();
}

void edt::clip_choice::choose(std::string_view world, std::span<const std::uint64_t> path, std::string name, const res::tag& own)
{
	m_by_node[{ std::string{ world }, { path.begin(), path.end() } }] = choice{ std::move(name), own };
}

const edt::model_clip* edt::clip_choice::chosen(std::string_view world, std::span<const std::uint64_t> path,
	std::span<const model_clip> clips, const res::tag& own)
{
	const auto found = m_by_node.find({ std::string{ world }, { path.begin(), path.end() } });
	if (found == m_by_node.end()) return nullptr;
	if (clips.empty()) return nullptr;
	const auto clip = std::ranges::find_if(clips, [&](const model_clip& c) { return c.name == found->second.name && c.file.is_valid(); });
	if (clip != clips.end() && found->second.over == own) return &*clip;
	m_by_node.erase(found);
	return nullptr;
}

const edt::model_clip* edt::listed_clip(std::span<const model_clip> clips, const model_clip* chosen, const res::tag& previewing,
	const res::tag& own)
{
	if (!previewing.is_valid() && chosen) return chosen;
	const res::tag& file = previewing.is_valid() ? previewing : own;
	if (!file.is_valid()) return nullptr;
	const auto clip = std::ranges::find(clips, file, &model_clip::file);
	return clip == clips.end() ? nullptr : &*clip;
}

boost::json::object edt::timeline_preview_args(std::string_view world, std::span<const std::uint64_t> path, bool on, const res::tag& clip)
{
	boost::json::array ids;
	for (const std::uint64_t id : path) ids.emplace_back(desc::format_node_id(id));
	boost::json::object args{ { "ref", boost::json::object{ { "context", world }, { "path", std::move(ids) } } }, { "on", on } };
	if (on && clip.is_valid()) args["clip"] = clip.view();
	return args;
}
