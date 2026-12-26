#include "scn_text_problem_rows.h"
#include <snk/common/mem_allocator.h>
#include <snk/render/text/rnd_text_services.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/scn_text_key.h>
#include <entt/entity/registry.hpp>
#include <algorithm>
#include <tuple>

scn::detail::text_problem_rows::text_problem_rows(entt::registry& world)
	: m_world(world)
	, m_known(world.ctx().find<text_problems>())
	, m_rows(ds::frame_allocator())
{
}

void scn::detail::text_problem_rows::add(entt::entity entity, const rnd::text_layout& layout)
{
	if (layout.run.status != rnd::layout_status::ok) {
		if (!m_known) return;
		const auto before = std::ranges::find_if(m_known->rows, [entity](const text_problem& row) {
			return row.entity == entity && !row.key_without_system && !row.key_without_text;
		});
		if (before != m_known->rows.end()) push(*before);
		return;
	}
	if (!layout.fonts.empty() && !layout.run.sticks_out && layout.run.missing_glyphs == 0) {
		return;
	}
	text_problem row;
	row.entity = entity;
	row.font_missing = layout.fonts.empty();
	if (!row.font_missing) {
		row.sticks_out = layout.run.sticks_out;
		row.missing_glyphs = layout.run.missing_glyphs;
		row.missing_examples = layout.run.missing_examples;
	}
	push(row);
}

void scn::detail::text_problem_rows::add(const text_problem& row)
{
	push(row);
}

void scn::detail::text_problem_rows::push(const text_problem& row)
{
	// At most one row a text, a row kept from the frame before included, and the rows of the keys.
	if (m_rows.capacity() == 0) {
		m_rows.reserve(m_world.view<const text_component>().size() + m_world.view<const text_key>().size() + 1);
	}
	m_rows.push_back(row);
}

void scn::detail::text_problem_rows::publish()
{
	if (!m_known && m_rows.empty()) {
		return;
	}
	// The order of a storage changes when another text goes.
	std::ranges::sort(m_rows, {}, [](const text_problem& row) {
		return std::tuple{ entt::to_entity(row.entity), row.key_without_system, row.key_without_text };
	});
	const std::size_t kept = std::min(m_rows.size(), text_problems::k_max_rows);
	const std::size_t left_out = m_rows.size() - kept;
	m_rows.resize(kept);
	if (m_known && m_known->left_out == left_out && std::ranges::equal(m_known->rows, m_rows)) {
		return;
	}
	auto* const known = m_world.ctx().find<text_problems>();
	text_problems& written = known ? *known : m_world.ctx().emplace<scn::text_problems>();
	written.rows.assign(m_rows.begin(), m_rows.end());
	written.left_out = left_out;
	++written.generation;
}
