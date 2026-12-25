#include "edt_world_problems.h"
#include "edt_scene_document.h"
#include <snk/ecs/ecs_system_plan.hpp>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/level/scn_view_problems.h>
#include <snk/scene/level/scn_embedded_world.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/level/scn_world_desc.h>
#include <boost/json/object.hpp>
#include <boost/json/value.hpp>
#include <algorithm>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

namespace {
	const char* kind_name(ecs::diagnostic_kind kind)
	{
		switch (kind) {
		case ecs::diagnostic_kind::unknown_system: return "unknown_system";
		case ecs::diagnostic_kind::duplicate_system: return "duplicate_system";
		case ecs::diagnostic_kind::unknown_phase: return "unknown_phase";
		case ecs::diagnostic_kind::unknown_constraint_target: return "unknown_constraint_target";
		case ecs::diagnostic_kind::wrong_phase_constraint: return "wrong_phase_constraint";
		case ecs::diagnostic_kind::cycle: return "cycle";
		case ecs::diagnostic_kind::access_conflict: return "access_conflict";
		}
		return "";
	}

	// The text between the first pair of single quotes of `message`, empty when there is none.
	std::string first_quoted(const std::string& message)
	{
		const std::size_t open = message.find('\'');
		const std::size_t close = open == std::string::npos ? open : message.find('\'', open + 1);
		return close == std::string::npos ? std::string{} : message.substr(open + 1, close - open - 1);
	}

	bool same(const edt::problem& a, const edt::problem& b)
	{
		return a.severity == b.severity && a.file == b.file && a.code == b.code && a.message == b.message && a.notes == b.notes;
	}
}

std::vector<edt::problem> edt::world_problem_publisher::collect(const scene_document& scene, const scn::context_set* level)
{
	std::vector<problem> out;
	for (auto& entry : collect_by_world(scene, level)) out.push_back(std::move(entry.item));
	return out;
}

std::vector<edt::world_problem_publisher::world_problem> edt::world_problem_publisher::collect_by_world(const scene_document& scene,
	const scn::context_set* level)
{
	std::vector<world_problem> out;
	if (!level) return out;
	const std::string file(scene.level_tag.relative());
	const std::size_t count = std::min(scene.world_names.size(), scene.world_descs.size());
	for (std::size_t world = 0; world < count; ++world) {
		const scn::world_context* context = level->find(scene.world_names[world]);
		const ecs::system_plan* plan = context ? context->plan() : nullptr;
		if (!plan) continue;
		const std::vector<std::string>& listed = scene.world_descs[world].get_systems();
		for (const ecs::plan_diagnostic& diagnostic : plan->diagnostics) {
			// The debug check of unordered access is advice for the author of a system, not a fault of the level.
			if (diagnostic.kind == ecs::diagnostic_kind::access_conflict) continue;
			problem item;
			item.severity = diagnostic.is_error() ? problem_severity::error : problem_severity::warning;
			item.file = file;
			item.code = kind_name(diagnostic.kind);
			item.message = std::format("world '{}': {}", scene.world_names[world], diagnostic.message);
			// Only a fault of one name in the list has a place in the file; the message names it between quotes.
			const bool names_one_system = diagnostic.kind == ecs::diagnostic_kind::unknown_system || diagnostic.kind == ecs::diagnostic_kind::duplicate_system;
			if (names_one_system) {
				const std::string name = first_quoted(diagnostic.message);
				// A duplicate is skipped where it comes the second time.
				std::size_t seen = 0;
				for (std::size_t i = 0; i < listed.size(); ++i) {
					if (listed[i] != name) continue;
					if (diagnostic.kind == ecs::diagnostic_kind::duplicate_system && ++seen < 2) continue;
					item.notes.push_back(std::format("/worlds/{}/systems/{}", world, i));
					break;
				}
			}
			out.push_back({ std::move(item), scene.world_names[world] });
		}
		// scn::timeline writes animated_trs; only scn::timeline_trs turns it into local_transform (#1472 PR 3a).
		const auto timeline = std::ranges::find(listed, std::string_view{ "scn::timeline" });
		if (timeline != listed.end() && std::ranges::find(listed, std::string_view{ "scn::timeline_trs" }) == listed.end()) {
			problem item;
			item.severity = problem_severity::warning;
			item.file = file;
			item.code = "missing_companion_system";
			item.message = std::format("world '{}': 'scn::timeline' is listed without 'scn::timeline_trs': transform tracks "
				"write animated_trs and nothing builds local_transform from it", scene.world_names[world]);
			item.notes.push_back(std::format("/worlds/{}/systems/{}", world, timeline - listed.begin()));
			out.push_back({ std::move(item), scene.world_names[world] });
		}
	}
	// An embedded world the set did not make (#1630): "Go to" makes the world of its entity active.
	for (const scn::embedded_world_problem& embedded : level->embedded_world_problems()) {
		problem item;
		item.severity = problem_severity::warning;
		item.file = file;
		item.code = "embedded_world";
		item.message = std::format("world '{}': the embedded world '{}' is not made: {}", embedded.source_world, embedded.world,
			embedded.message);
		out.push_back({ std::move(item), embedded.source_world });
	}
	// What the UI layout of a world could not do as written (#1635).
	level->for_each([&](const scn::world_context& context) {
		const auto* layout = context.state().ctx().find<scn::ui_layout_problems>();
		if (!layout) return;
		const std::string world(context.get_name());
		for (const std::string& row : layout->rows) {
			problem item;
			item.severity = problem_severity::warning;
			item.file = file;
			item.code = "ui_layout";
			item.message = std::format("world '{}': {}", world, row);
			out.push_back({ std::move(item), world });
		}
	});
	// A camera that cannot draw into its texture, or clears what another one drew there, and a display that shows nothing (#1624).
	level->for_each([&](const scn::world_context& context) {
		const auto* views = context.state().ctx().find<scn::view_problems>();
		if (!views) return;
		const std::string world(context.get_name());
		for (const std::string& row : views->rows) {
			problem item;
			item.severity = problem_severity::warning;
			item.file = file;
			item.code = "view_target";
			item.message = row;
			out.push_back({ std::move(item), world });
		}
	});
	return out;
}

void edt::world_problem_publisher::refresh(problem_list& problems, const scene_document& scene, const scn::context_set* level)
{
	std::vector<problem> now;
	std::vector<std::string> worlds;
	for (auto& entry : collect_by_world(scene, level)) {
		now.push_back(std::move(entry.item));
		worlds.push_back(std::move(entry.world));
	}
	if (m_published && now.size() == m_last.size() && std::equal(now.begin(), now.end(), m_last.begin(), same)) {
		m_worlds = std::move(worlds);
		return;
	}
	if (now.empty()) {
		if (m_published) problems.clear(source);
		m_published = false;
	} else {
		problems.set(source, now);
		m_published = true;
	}
	m_last = std::move(now);
	m_worlds = std::move(worlds);
}

std::optional<std::string> edt::world_problem_publisher::world_of(const problem& row) const
{
	if (!m_published) return std::nullopt;
	for (std::size_t i = 0; i < m_last.size() && i < m_worlds.size(); ++i) {
		if (same(m_last[i], row)) return m_worlds[i];
	}
	return std::nullopt;
}

namespace
{
	bool embeds(const scn::prefab_desc::prefab_node& node, const res::tag& content)
	{
		for (const auto& [key, component] : node.components) {
			if (component.type_name != scn::embedded_world_desc::__type) continue;
			const boost::json::value* value = component.overrides.if_contains("content");
			if (!value) continue;
			if (const boost::json::object* reference = value->if_object()) value = reference->if_contains("path");
			if (value && value->is_string() && res::tag{ std::string(value->get_string()) } == content) return true;
		}
		return false;
	}

	bool find_embedding(const scn::prefab_desc::prefab_node& node, const res::tag& content, std::vector<std::uint64_t>& path)
	{
		if (embeds(node, content)) return true;
		for (const scn::prefab_desc::prefab_node& child : node.children) {
			path.push_back(child.node_id);
			if (find_embedding(child, content, path)) return true;
			path.pop_back();
		}
		return false;
	}
}

std::optional<edt::desc_target> edt::embedding_node(const scene_document& scene, const res::tag& content)
{
	const std::size_t count = std::min(scene.world_names.size(), scene.world_descs.size());
	for (std::size_t i = 0; i < count; ++i) {
		std::vector<std::uint64_t> path;
		if (!find_embedding(scene.world_descs[i].get_root(), content, path)) continue;
		desc_target target;
		target.level = scene.level_tag.string();
		target.world = scene.world_names[i];
		target.path = std::move(path);
		return target;
	}
	return std::nullopt;
}
