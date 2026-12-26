#include <snk/scene/scn_animation_collection_desc.h>
#include <snk/scene/scn_timeline_player.h>
#include <snk/desc/desc_describe_ops.h>
#include <snk/common/logger/engine_log.h>
#include <entt/entity/registry.hpp>
#include <cstddef>
#include <string>
#include <utility>

void scn::animation_collection_desc::deserialize(desc::desc_system& desc_system, const json::object& data)
{
	const json::value* list = data.if_contains("clips");
	if (!list) {
		return;
	}
	const json::array& items = list->get_array();
	clips.reserve(items.size());
	for (std::size_t index = 0; index < items.size(); ++index) {
		const json::object* item = items[index].if_object();
		if (!item) {
			continue;
		}
		entry read;
		if (const json::value* clip_name = item->if_contains("name"); clip_name && clip_name->is_string()) {
			read.clip.name = std::string{ clip_name->as_string() };
		}
		if (const json::value* timeline = item->if_contains("timeline")) {
			read.clip.timeline = desc_system.get_field_desc<timeline_desc>(*this, *timeline, "/clips/" + std::to_string(index) + "/timeline");
		}
		if (const json::value* kept = item->if_contains("inline")) {
			read.inline_clip = *kept;
		}
		clips.push_back(std::move(read));
	}
}

void scn::animation_collection_desc::serialize(json::object& data) const
{
	json::array out;
	for (const entry& item : clips) {
		json::object written{ { "name", item.clip.name } };
		if (item.clip.timeline.get_tag().is_valid()) {
			written["timeline"] = desc::desc_ref_traits<res::res_handle<timeline_desc>>::to_json(item.clip.timeline);
		}
		if (!item.inline_clip.is_null()) {
			written["inline"] = item.inline_clip;
		}
		out.push_back(std::move(written));
	}
	data["clips"] = std::move(out);
}

void scn::assemble_animation_collection(entt::registry& reg, entt::entity e,
                                        const animation_collection_desc& desc, std::string_view name)
{
	animation_collection_component collection;
	collection.clips.reserve(desc.clips.size());
	for (const animation_collection_desc::entry& item : desc.clips) {
		collection.clips.push_back(item.clip);
	}

	// The components of a node come in no given order: an own timeline_player_desc that comes later replaces this one.
	if (!collection.clips.empty() && !reg.all_of<timeline_player>(e)) {
		const animation_clip_ref& first = collection.clips.front();
		if (first.timeline.get_tag().is_valid()) {
			timeline_player player;
			player.clip = first.timeline.get_tag();
			player.playing = true;
			player.wrap = timeline_player_wrap::loop;
			reg.emplace<timeline_player>(e, std::move(player));
		} else {
			egLOG_WARN("animation", "'{}': its first clip '{}' has no .anim.desc, the model stands still", name, first.name);
		}
	}
	reg.emplace_or_replace<animation_collection_component>(e, std::move(collection));
}
