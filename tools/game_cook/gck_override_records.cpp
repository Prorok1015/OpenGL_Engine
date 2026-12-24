#include "gck_override_records.h"
#include <snk/desc/desc_node_id.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_level_desc.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/level/scn_world_desc.h>
#include <boost/json.hpp>
#include <algorithm>
#include <format>
#include <set>

namespace json = boost::json;

namespace
{
	using prefab_node = scn::prefab_desc::prefab_node;

	std::string_view text_of(const json::value* value)
	{
		if (!value || !value->is_string()) return {};
		return { value->get_string().data(), value->get_string().size() };
	}

	const prefab_node* child_of(const prefab_node& parent, const json::object& child, std::set<const prefab_node*>& taken)
	{
		const std::string_view id = text_of(child.if_contains("__id"));
		const std::string_view name = text_of(child.if_contains("name"));
		for (const prefab_node& node : parent.children) {
			const bool same = id.empty() ? node.name == name : desc::format_node_id(node.node_id) == id;
			if (same && taken.insert(&node).second) return &node;
		}
		return nullptr;
	}

	class cleaner
	{
	public:
		cleaner(const scn::ecs_assembler& assembler, const res::tag& file, gck::record_cleanup& out)
			: m_assembler(assembler), m_file(file), m_out(out) {}

		void walk(json::object& text, const prefab_node& node, const std::string& pointer)
		{
			for (const auto& entry : node.components) entry.second.parent_desc.wait();
			if (json::value* records = text.if_contains("overrides"); records && records->is_array()) {
				clean(records->get_array(), node, pointer + "/overrides");
			}
			json::value* children = text.if_contains("children");
			if (!children || !children->is_array()) return;
			std::set<const prefab_node*> taken;
			for (std::size_t i = 0; i < children->get_array().size(); ++i) {
				json::value& child = children->get_array()[i];
				if (!child.is_object()) continue;
				if (const prefab_node* loaded = child_of(node, child.get_object(), taken)) {
					walk(child.get_object(), *loaded, std::format("{}/children/{}", pointer, i));
				}
			}
		}

	private:
		// `node` as loaded may hold records of a __parent before the file's own, so a record of the text is found by value.
		void clean(json::array& records, const prefab_node& node, const std::string& pointer)
		{
			if (records.empty()) return;
			prefab_node current = node;
			scn::migrate_records(m_assembler, current);
			std::vector<const scn::stale_override*> stale(current.overrides.size(), nullptr);
			const std::vector<scn::stale_override> found = scn::find_stale_records(m_assembler, current);
			for (const scn::stale_override& entry : found) stale[entry.index] = &entry;

			std::vector<json::object> loaded;
			loaded.reserve(node.overrides.size());
			for (const scn::override_record& record : node.overrides) loaded.push_back(scn::override_record_to_json(record));
			std::vector<bool> used(loaded.size(), false);

			json::array out;
			for (std::size_t i = 0; i < records.size(); ++i) {
				const std::optional<scn::override_record> parsed = scn::parse_override_record(records[i]);
				const json::object written = parsed ? scn::override_record_to_json(*parsed) : json::object{};
				std::size_t at = 0;
				while (at < loaded.size() && (!parsed || used[at] || loaded[at] != written)) ++at;
				if (at == loaded.size()) {
					out.push_back(records[i]);
					continue;
				}
				used[at] = true;
				if (const scn::stale_override* why = stale[at]) {
					const std::string where = std::format("{}/{}", pointer, i);
					using reason = scn::stale_override::reason;
					if (why->why != reason::duplicated_by_migration && why->why != reason::not_migrated) {
						m_out.removed.push_back({ std::string{ m_file.view() }, where, why->what });
						continue;
					}
					m_out.kept.push_back({ where, why->what });
				}
				json::object now = scn::override_record_to_json(current.overrides[at]);
				out.push_back(now == written ? records[i] : json::value{ std::move(now) });
			}
			records = std::move(out);
		}

		const scn::ecs_assembler& m_assembler;
		const res::tag& m_file;
		gck::record_cleanup& m_out;
	};

	template<class T>
	bool clean_root(res::resource_system& resources, const res::tag& file, json::object& text, cleaner& records)
	{
		const std::shared_ptr<T> loaded = resources.require_sync<T>(file).get_sync();
		if (!loaded) return false;
		records.walk(text, loaded->get_root(), {});
		return true;
	}
}

bool gck::has_override_records(const json::value& document)
{
	if (const json::array* list = document.if_array()) {
		return std::ranges::any_of(*list, has_override_records);
	}
	const json::object* object = document.if_object();
	if (!object) return false;
	return std::ranges::any_of(*object, [](const json::key_value_pair& field) {
		if (field.key() == "overrides" && field.value().is_array() && !field.value().get_array().empty()) return true;
		return has_override_records(field.value());
	});
}

gck::record_cleanup gck::clean_override_records(res::resource_system& resources, const scn::ecs_assembler& assembler,
	const res::tag& file, json::value& document)
{
	record_cleanup out;
	cleaner records{ assembler, file, out };
	json::object* root = document.if_object();
	const std::string_view type = root ? text_of(root->if_contains("__type")) : std::string_view{};
	const auto failed = [&out] { out.error = "its override records cannot be checked: the file does not load"; };
	if (type == scn::prefab_desc::__type) {
		if (!clean_root<scn::prefab_desc>(resources, file, *root, records)) failed();
	} else if (type == scn::world_desc::__type) {
		if (!clean_root<scn::world_desc>(resources, file, *root, records)) failed();
	} else if (type == scn::level_desc::__type) {
		const std::shared_ptr<scn::level_desc> level = resources.require_sync<scn::level_desc>(file).get_sync();
		json::value* worlds = root->if_contains("worlds");
		if (!level || !worlds || !worlds->is_array()) {
			failed();
			return out;
		}
		const auto& loaded = level->get_worlds();
		for (std::size_t i = 0; i < worlds->get_array().size() && i < loaded.size(); ++i) {
			json::value& world = worlds->get_array()[i];
			// A world named by a reference is a file of its own, which the walk visits.
			if (!world.is_object()) continue;
			if (const std::shared_ptr<scn::world_desc> desc = loaded[i].get_sync()) {
				records.walk(world.get_object(), desc->get_root(), std::format("/worlds/{}", i));
			}
		}
	}
	return out;
}
