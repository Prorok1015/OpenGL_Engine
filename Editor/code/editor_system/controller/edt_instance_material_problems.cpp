#include "edt_instance_material_problems.h"
#include "edt_data_document.h"
#include "edt_document_cast.h"
#include "edt_scene_document.h"
#include "edt_search_text.h"
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/editor/edt_problem_list.h>
#include <snk/resource/res_system.h>
#include <boost/json.hpp>
#include <format>
#include <set>
#include <unordered_map>

namespace {

	using prefab_node = scn::prefab_desc::prefab_node;

	constexpr std::string_view k_material_pointer = "/material";

	struct walk_state
	{
		edt::instance_material_scan& out;
		edt::editor_services& services;
		const res::tag& file;
		const res::tag& level;
		// The reason a value cannot be read, by its text: empty = readable. One read of the chain per different value.
		std::unordered_map<std::string, std::string> problems;
		std::string world;
	};

	std::string hex_path(const std::vector<std::uint64_t>& ids)
	{
		std::string text;
		for (const std::uint64_t id : ids) {
			text += std::format("{}{:x}", text.empty() ? "" : ".", id);
		}
		return text;
	}

	std::string chain_problem_of(edt::editor_services& services, const boost::json::object& value, std::set<std::string>& parents)
	{
		if (const boost::json::value* parent = value.if_contains("__parent"); parent && parent->is_string()) {
			parents.emplace(parent->as_string());
		}
		edt::data_document probe(services, {});
		edt::data_document::embedded_value from;
		from.value = value;
		from.label = "instance material";
		probe.open_embedded(std::move(from));
		for (const res::tag& parent : probe.parents()) {
			parents.emplace(parent.view());
		}
		return probe.chain_problem();
	}

	void walk(walk_state& state, const prefab_node& node, std::vector<std::uint64_t>& path)
	{
		for (const auto& record : node.overrides) {
			if (record.path != k_material_pointer || !record.value.is_object()) {
				continue;
			}
			const std::string text = boost::json::serialize(record.value);
			const auto known = state.problems.find(text);
			const std::string& problem = known != state.problems.end() ? known->second
				: state.problems.emplace(text, chain_problem_of(state.services, record.value.as_object(), state.out.parents)).first->second;
			if (problem.empty()) {
				continue;
			}
			const std::string key = std::format("/{}/{}", state.world, hex_path(path));
			state.out.rows.push_back({ res::diagnostic_severity::error, std::string(res::diagnostic_kind::reference), std::string(state.file.view()), key,
				std::format("{}: the material of this instance cannot be read: {}", edt::one_line(node.name), edt::one_line(problem, 200)) });
			if (state.world.empty()) {
				state.out.targets[key] = { {}, {}, {}, std::string(state.file.view()) };
			} else {
				state.out.targets[key] = { std::string(state.level.view()), state.world, path, {} };
			}
		}
		for (const auto& child : node.children) {
			path.push_back(child.node_id);
			walk(state, child, path);
			path.pop_back();
		}
	}

	void count(const prefab_node& node, std::unordered_map<std::string, std::size_t>& values)
	{
		for (const auto& record : node.overrides) {
			if (record.path == k_material_pointer && record.value.is_object()) {
				values.try_emplace(boost::json::serialize(record.value), 0);
			}
		}
		for (const auto& child : node.children) {
			count(child, values);
		}
	}

}

edt::instance_material_scan edt::scan_instance_materials(editor_services& services, std::span<const instance_material_scan_root> roots, const res::tag& file,
	const res::tag& level, std::size_t limit)
{
	instance_material_scan out;
	walk_state state{ out, services, file, level, {}, {} };
	std::unordered_map<std::string, std::size_t> values;
	for (const instance_material_scan_root& root : roots) {
		if (!root.root) {
			continue;
		}
		state.world = root.world;
		std::vector<std::uint64_t> path;
		for (const auto& child : root.root->children) {
			path.push_back(child.node_id);
			walk(state, child, path);
			path.pop_back();
		}
		count(*root.root, values);
	}
	out.distinct = values.size();
	if (limit != 0 && out.distinct > limit) {
		out.rows.push_back({ res::diagnostic_severity::warning, std::string(res::diagnostic_kind::reference), std::string(file.view()), {},
			std::format("{} different instance materials, more than the {} the editor allows (editor/instance_material_limit): merge edits into a variant (Save as new...)",
				out.distinct, limit) });
	}
	return out;
}

void edt::instance_material_problem_source::publish(const std::string& scope, instance_material_scan scan)
{
	keep_watching(scan.parents);
	const std::map<std::string, desc_target> targets = std::move(scan.targets);
	m_ports.publisher.report(m_ports.problems, scope, scan.rows, {}, {}, [&targets](const res::diagnostic& item) {
		if (const auto found = targets.find(item.json_path); found != targets.end()) {
			return found->second;
		}
		desc_target file_only;
		file_only.resource = item.resource;
		return file_only;
	});
}

void edt::instance_material_problem_source::scan_level()
{
	if (m_level_generation == m_ports.scene.desc_generation && m_level_tag == m_ports.scene.level_tag) {
		return;
	}
	m_level_generation = m_ports.scene.desc_generation;
	m_level_tag = m_ports.scene.level_tag;
	std::vector<instance_material_scan_root> roots;
	roots.reserve(m_ports.scene.world_descs.size());
	for (std::size_t i = 0; i < m_ports.scene.world_descs.size() && i < m_ports.scene.world_names.size(); ++i) {
		roots.push_back({ m_ports.scene.world_names[i], &m_ports.scene.world_descs[i].get_root() });
	}
	publish("instance materials", scan_instance_materials(m_ports.services, roots, m_ports.scene.level_tag, m_ports.scene.level_tag, m_ports.limit()));
}

void edt::instance_material_problem_source::scan_prefabs()
{
	std::map<document_id, std::string> open;
	for (prefab_document* prefab : prefabs_of(m_ports.documents)) {
		const document_id id = prefab->id();
		const std::string scope = std::format("instance materials {}", prefab->source().view());
		open.emplace(id, scope);
		const std::uint64_t generation = prefab->generation() + prefab->working_replaced();
		const auto seen = m_prefab_generations.find(id);
		if (seen != m_prefab_generations.end() && seen->second == generation && m_prefab_scopes[id] == scope) {
			continue;
		}
		m_prefab_generations[id] = generation;
		m_prefab_scopes[id] = scope;
		const scn::prefab_desc* working = prefab->working();
		if (!working) {
			continue;
		}
		const instance_material_scan_root root{ {}, &working->get_root() };
		publish(scope, scan_instance_materials(m_ports.services, { &root, 1 }, prefab->source(), m_ports.scene.level_tag, m_ports.limit()));
	}
	for (auto gone = m_prefab_scopes.begin(); gone != m_prefab_scopes.end();) {
		if (open.contains(gone->first)) {
			++gone;
			continue;
		}
		m_ports.publisher.clear(m_ports.problems, gone->second);
		m_prefab_generations.erase(gone->first);
		gone = m_prefab_scopes.erase(gone);
	}
}

edt::instance_material_problem_source::~instance_material_problem_source()
{
	if (m_watching) {
		for (const std::string& tag : m_watched) {
			m_watching->unwatch(res::tag{ tag }, this);
		}
	}
}

void edt::instance_material_problem_source::keep_watching(const std::set<std::string>& wanted)
{
	res::resource_system* resources = m_ports.services.writable_resources();
	if (m_watching != resources) {
		m_watched.clear();
		m_watching = resources;
	}
	if (!m_watching) {
		return;
	}
	for (const std::string& tag : wanted) {
		if (m_watched.insert(tag).second) {
			m_watching->watch(res::tag{ tag }, this, [this](const res::tag&) { m_files_changed = true; });
		}
	}
}

void edt::instance_material_problem_source::tick()
{
	if (m_files_changed) {
		m_files_changed = false;
		m_level_generation = 0;
		m_prefab_generations.clear();
	}
	scan_level();
	scan_prefabs();
}
