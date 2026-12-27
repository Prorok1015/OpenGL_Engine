#include "edt_text_problems.h"
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_text_problems.h>
#include <snk/scene/scn_model.h>
#include <entt/entity/registry.hpp>
#include <algorithm>
#include <format>
#include <string_view>
#include <utility>

namespace
{
	bool same(const edt::problem& a, const edt::problem& b)
	{
		return a.severity == b.severity && a.file == b.file && a.code == b.code && a.message == b.message && a.notes == b.notes;
	}

	std::string names_of(const entt::registry& world, entt::entity node)
	{
		// A parent loop is a broken world, not a reason to hang.
		constexpr int k_max_depth = 64;
		std::string out;
		for (int depth = 0; depth < k_max_depth && world.valid(node) && !world.all_of<scn::world_root_component>(node); ++depth) {
			const auto* name = world.try_get<scn::name_component>(node);
			const std::string part = name && !name->name.empty() ? name->name : std::string{ "(unnamed)" };
			out = out.empty() ? part : std::format("{}/{}", part, out);
			const auto* parent = world.try_get<scn::parent_component>(node);
			node = parent ? parent->parent : entt::null;
		}
		return out;
	}

	std::string missing_text(const scn::text_problem& row)
	{
		std::string examples;
		for (const char32_t codepoint : row.missing_examples) {
			if (codepoint == 0) break;
			examples += std::format("{}U+{:04X}", examples.empty() ? "" : ", ", static_cast<std::uint32_t>(codepoint));
		}
		return std::format("{} character(s) have no glyph in the font or its fallbacks: {}", row.missing_glyphs, examples);
	}
}

std::vector<edt::text_problem_publisher::row> edt::text_problem_publisher::to_rows(const text_problem_world& world)
{
	std::vector<row> out;
	const auto* found = world.state ? world.state->ctx().find<scn::text_problems>() : nullptr;
	if (!found) {
		return out;
	}
	const std::string& file = world.prefab.empty() ? world.level : world.prefab;
	for (const scn::text_problem& text : found->rows) {
		// It went after the frame that wrote the row; the next frame writes the rows without it.
		if (!world.state->valid(text.entity)) continue;
		row made;
		made.item.severity = problem_severity::warning;
		made.item.file = file;
		if (world.prefab.empty()) {
			made.target.level = world.level;
			made.target.world = world.name;
		} else {
			made.target.resource = world.prefab;
		}
		if (const auto* node = world.state->try_get<scn::node_id_component>(text.entity)) made.target.path = node->path;
		if (!made.target.path.empty()) {
			// Nodes of one name give rows that differ.
			std::string ids;
			for (const std::uint64_t id : made.target.path) ids += std::format("/{:016x}", id);
			made.item.notes.push_back("node " + ids);
		}
		made.item.notes.emplace_back("A text that exists only in Play is not listed.");
		const std::string where = std::format("text '{}' of world '{}': ", names_of(*world.state, text.entity), world.name);
		const auto add = [&](std::string_view code, const std::string& what) {
			row& added = out.emplace_back(made);
			added.item.code = code;
			added.item.message = where + what;
		};
		if (text.font_missing) add("text_without_font", "no font of it loaded, nothing is drawn");
		if (text.missing_glyphs > 0) add("text_without_glyphs", missing_text(text));
		if (text.sticks_out) add("text_overflows", "it does not fit its box (overflow: visible)");
		if (text.key_without_system) {
			add("text_key_without_system", "its key is not shown: add \"scn::localize_text\" to the \"systems\" of the world");
		}
		if (text.key_without_text) add("text_key_without_text", "it has a text_key and no text_component, nothing is drawn");
	}
	if (found->left_out > 0) {
		row rest;
		rest.item.severity = problem_severity::warning;
		rest.item.file = file;
		rest.item.message = std::format("world '{}': {} more text(s) with a problem", world.name, found->left_out);
		out.push_back(std::move(rest));
	}
	return out;
}

void edt::text_problem_publisher::publish(problem_list& problems, std::uint64_t key, const std::vector<text_problem_world>& worlds)
{
	m_key = key;
	std::vector<row> now;
	for (const text_problem_world& world : worlds) {
		std::vector<row> found = to_rows(world);
		now.insert(now.end(), std::make_move_iterator(found.begin()), std::make_move_iterator(found.end()));
	}
	const bool changed = !std::ranges::equal(now, m_rows, [](const row& a, const row& b) { return same(a.item, b.item); });
	m_rows = std::move(now);
	if (!changed) {
		return;
	}
	if (m_rows.empty()) {
		problems.clear(source);
		return;
	}
	std::vector<problem> items;
	items.reserve(m_rows.size());
	for (const row& each : m_rows) items.push_back(each.item);
	problems.set(source, std::move(items));
}

void edt::text_problem_publisher::clear(problem_list& problems)
{
	m_key.reset();
	if (std::exchange(m_rows, {}).empty()) {
		return;
	}
	problems.clear(source);
}

std::optional<edt::desc_target> edt::text_problem_publisher::target_of(const problem& item) const
{
	const auto found = std::ranges::find_if(m_rows, [&](const row& each) { return same(each.item, item); });
	if (found == m_rows.end() || found->target.empty()) {
		return std::nullopt;
	}
	return found->target;
}
