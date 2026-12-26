#include "scn_engine_components_detail.h"
#include <snk/desc/desc_schema_ops.h>
#include <snk/scene/scn_component_schema.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_animated_trs.h>
#include <snk/scene/scn_material_params_override.h>
#include <snk/scene/scn_animation_collection_desc.h>
#include <snk/scene/scn_ecs_assembler.h>
#include <snk/scene/scn_timeline_player.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <algorithm>
#include <string>
#include <unordered_map>
#include <vector>

// The animation and prefab components of the engine catalog (see scn_engine_components.cpp).

namespace scn
{
	BOOST_DESCRIBE_STRUCT(animation_collection_component, (), (clips))
	BOOST_DESCRIBE_STRUCT(animated_node_component, (), (node_name))
	BOOST_DESCRIBE_STRUCT(prefab_instance, (), (source_prefab, local_overrides, content_of))
	BOOST_DESCRIBE_STRUCT(component_tracker, (), (tracked_components))
	// `runtime` is the engine's (the loaded clip and its binding): a restored player binds again.
	BOOST_DESCRIBE_STRUCT(timeline_player, (), (clip, playing, paused, speed, time, unscaled, preview, wrap))
}

namespace desc
{
	template<>
	struct json_codec<scn::animation_clip_ref>
	{
		using timeline_traits = desc_ref_traits<res::res_handle<scn::timeline_desc>>;

		static json::value to_json(const scn::animation_clip_ref& clip)
		{
			return json::object{ { "name", clip.name }, { "timeline", timeline_traits::to_json(clip.timeline) } };
		}

		static bool from_json(scn::animation_clip_ref& clip, const json::value& in, const read_context& ctx)
		{
			const json::object* data = in.if_object();
			const json::value* name = data ? data->if_contains("name") : nullptr;
			const json::value* timeline = data ? data->if_contains("timeline") : nullptr;
			if (!name || !name->is_string() || !timeline || !timeline_traits::from_json(clip.timeline, *timeline, ctx)) {
				return false;
			}
			clip.name = std::string{ name->as_string() };
			return true;
		}
	};

	// The node a prefab instance remembers, written the way a prefab desc writes its root (the descs of module types
	// become JSON there, before the module goes). Spawning leaves it empty (assemble_prefab), which is written as null.
	template<>
	struct json_codec<scn::prefab_desc::prefab_node>
	{
		using node = scn::prefab_desc::prefab_node;

		static json::value to_json(const node& value)
		{
			if (value.components.empty() && value.children.empty() && value.overrides.empty()) {
				return json::value(nullptr);
			}
			scn::prefab_desc holder;
			holder.get_root() = value;
			json::object out;
			holder.serialize(out);
			// A prefab desc does not write the name of its root; the remembered node has one.
			out["__root_name"] = value.name;
			return json::value(std::move(out));
		}

		static bool from_json(node& value, const json::value& in, const read_context& ctx)
		{
			if (in.is_null()) {
				value = node{};
				return true;
			}
			if (!in.is_object() || !ctx.system) {
				return false;
			}
			json::object data = in.as_object();
			std::string name;
			if (const auto* root_name = data.if_contains("__root_name"); root_name && root_name->is_string()) {
				name = std::string{ root_name->as_string() };
			}
			data.erase("__root_name");
			scn::prefab_desc holder;
			holder.deserialize(*ctx.system, data);
			value = std::move(holder.get_root());
			value.name = std::move(name);
			return true;
		}
	};
}

// Keyed by component name, written in name order so that two snapshots of the same world are equal.
json::value desc::json_codec<std::unordered_map<std::string, scn::tracked_component_info>>::to_json(const map& tracked)
{
	std::vector<const map::value_type*> entries;
	entries.reserve(tracked.size());
	for (const auto& entry : tracked) {
		entries.push_back(&entry);
	}
	std::ranges::sort(entries, {}, [](const map::value_type* entry) { return entry->first; });
	json::object out;
	for (const auto* entry : entries) {
		json::object info;
		info["type_name"] = entry->second.type_name;
		info["source_desc"] = entry->second.source_desc.view();
		info["local_overrides"] = entry->second.local_overrides;
		out[entry->first] = std::move(info);
	}
	return json::value(std::move(out));
}

bool desc::json_codec<std::unordered_map<std::string, scn::tracked_component_info>>::from_json(map& tracked, const json::value& in)
{
	return from_json(tracked, in, read_context{});
}

bool desc::json_codec<std::unordered_map<std::string, scn::tracked_component_info>>::from_json(map& tracked, const json::value& in,
	const read_context& ctx)
{
	if (!in.is_object()) {
		return false;
	}
	map parsed;
	for (const auto& [name, value] : in.as_object()) {
		const json::object* info = value.if_object();
		if (!info) {
			return false;
		}
		scn::tracked_component_info item;
		if (const auto* type = info->if_contains("type_name"); type && type->is_string()) {
			item.type_name = std::string{ type->as_string() };
		}
		// Written as a path here; read in either form a reference has, the guid first, as every other reference (#920).
		if (const auto* source = info->if_contains("source_desc")) {
			if (const auto resolved = desc::reference_tag(*source, ctx); resolved && resolved->is_valid()) {
				item.source_desc = *resolved;
			}
		}
		if (const auto* overrides = info->if_contains("local_overrides"); overrides && overrides->is_object()) {
			item.local_overrides = overrides->as_object();
		}
		parsed.emplace(std::string{ name }, std::move(item));
	}
	tracked = std::move(parsed);
	return true;
}

void scn::detail::register_animation_components(component_catalog& catalog)
{
	add_engine_component<animation_collection_component>(catalog, "scn.animation_collection");
	add_engine_component<animated_node_component>(catalog, "scn.animated_node");
	add_engine_component<prefab_instance>(catalog, "scn.prefab_instance");
	add_engine_component<component_tracker>(catalog, "scn.component_tracker");
	add_engine_derived<animated_trs>(catalog, "scn.animated_trs");
	add_engine_component<timeline_player>(catalog, "scn.timeline_player");
	add_engine_derived<material_params_override>(catalog, material_params_override_name);
}

std::optional<scn::material_param_slot> scn::material_param_of(std::string_view path)
{
	if (path == "/uniforms/albedo") {
		return material_param_slot{ 0, timeline_value_type::color };
	}
	if (path == "/uniforms/emissive") {
		return material_param_slot{ 1, timeline_value_type::color };
	}
	if (path == "/uniforms/shininess") {
		return material_param_slot{ 2, timeline_value_type::float_ };
	}
	if (path == "/uniforms/alpha_cutoff") {
		return material_param_slot{ 3, timeline_value_type::float_ };
	}
	return std::nullopt;
}
