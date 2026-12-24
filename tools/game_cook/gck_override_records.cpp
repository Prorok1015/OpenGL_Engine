#include "gck_override_records.h"
#include <snk/desc/desc_node_id.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_level_desc.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/level/scn_world_desc.h>
#include <boost/json.hpp>
#include <algorithm>
#include <format>
#include <optional>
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
		const std::string_view text = text_of(child.if_contains("__id"));
		const std::optional<std::uint64_t> id = text.empty() ? std::nullopt : desc::parse_node_id(text);
		const std::string_view name = text_of(child.if_contains("name"));
		for (const prefab_node& node : parent.children) {
			const bool same = id ? node.node_id == *id : node.name == name;
			if (same && taken.insert(&node).second) return &node;
		}
		return nullptr;
	}

	// The "overrides" lists of a node of a file and of the nodes below it, by their pointers.
	void record_lists(const json::object& node, const std::string& pointer, std::vector<std::string>& out)
	{
		if (const json::value* records = node.if_contains("overrides"); records && records->is_array() && !records->get_array().empty()) {
			out.push_back(pointer + "/overrides");
		}
		const json::value* children = node.if_contains("children");
		if (!children || !children->is_array()) return;
		for (std::size_t i = 0; i < children->get_array().size(); ++i) {
			if (const json::object* child = children->get_array()[i].if_object()) {
				record_lists(*child, std::format("{}/children/{}", pointer, i), out);
			}
		}
	}

	std::vector<std::string> record_lists_of(const json::object& root)
	{
		std::vector<std::string> out;
		record_lists(root, {}, out);
		if (const json::value* worlds = root.if_contains("worlds"); worlds && worlds->is_array()) {
			for (std::size_t i = 0; i < worlds->get_array().size(); ++i) {
				if (const json::object* world = worlds->get_array()[i].if_object()) {
					record_lists(*world, std::format("/worlds/{}", i), out);
				}
			}
		}
		return out;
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

		// Every list of `lists` the walk did not come to: its node is not in what was loaded.
		void report_unvisited(const std::vector<std::string>& lists)
		{
			for (const std::string& list : lists) {
				if (!m_visited.contains(list)) m_out.unchecked.push_back({ list, "its node is not among the loaded ones" });
			}
		}

	private:
		// `node` as loaded may hold records of a __parent before the file's own, so a record of the text is found by value,
		// from the end.
		void clean(json::array& records, const prefab_node& node, const std::string& pointer)
		{
			m_visited.insert(pointer);
			if (records.empty()) return;
			prefab_node current = node;
			scn::migrate_records(m_assembler, current, m_file);
			std::vector<const scn::stale_override*> stale(current.overrides.size(), nullptr);
			std::vector<const scn::stale_override*> unjudged(current.overrides.size(), nullptr);
			std::vector<scn::stale_override> unjudged_found;
			const std::vector<scn::stale_override> found = scn::find_stale_records(m_assembler, current, m_file, unjudged_found);
			for (const scn::stale_override& entry : found) stale[entry.index] = &entry;
			for (const scn::stale_override& entry : unjudged_found) unjudged[entry.index] = &entry;

			std::vector<json::object> loaded;
			loaded.reserve(node.overrides.size());
			for (const scn::override_record& record : node.overrides) loaded.push_back(scn::override_record_to_json(record));
			std::vector<bool> used(loaded.size(), false);
			std::vector<std::optional<std::size_t>> at(records.size());
			std::vector<json::object> written(records.size());
			for (std::size_t i = records.size(); i-- > 0;) {
				const std::optional<scn::override_record> parsed = scn::parse_override_record(records[i]);
				if (!parsed) continue;
				written[i] = scn::override_record_to_json(*parsed);
				for (std::size_t k = loaded.size(); k-- > 0;) {
					if (used[k] || loaded[k] != written[i]) continue;
					used[k] = true;
					at[i] = k;
					break;
				}
			}

			json::array out;
			for (std::size_t i = 0; i < records.size(); ++i) {
				const std::string where = std::format("{}/{}", pointer, i);
				if (!at[i]) {
					m_out.unchecked.push_back({ where, "the loaded node has no such record" });
					out.push_back(records[i]);
					continue;
				}
				if (const scn::stale_override* why = unjudged[*at[i]]) {
					m_out.unchecked.push_back({ where, why->what });
					out.push_back(records[i]);
					continue;
				}
				if (const scn::stale_override* why = stale[*at[i]]) {
					using reason = scn::stale_override::reason;
					if (why->why != reason::duplicated_by_migration && why->why != reason::not_migrated) {
						m_out.removed.push_back({ std::string{ m_file.view() }, where, why->what });
						continue;
					}
					m_out.kept.push_back({ where, why->what });
				}
				json::object now = scn::override_record_to_json(current.overrides[*at[i]]);
				out.push_back(now == written[i] ? records[i] : json::value{ std::move(now) });
			}
			records = std::move(out);
		}

		const scn::ecs_assembler& m_assembler;
		const res::tag& m_file;
		gck::record_cleanup& m_out;
		std::set<std::string> m_visited;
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
	// Taken before the walk, which takes records out.
	const std::vector<std::string> lists = root ? record_lists_of(*root) : std::vector<std::string>{};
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
	if (out.error.empty()) records.report_unvisited(lists);
	return out;
}
