#pragma once
#include <entt/entity/entity.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace scn
{
	// What is wrong with the text of one entity as it is laid out now (#1658, EPIC-68 section 4.10).
	struct text_problem
	{
		entt::entity entity = entt::null;
		// No font of the chain loaded: nothing is drawn. The rest is then not known.
		bool font_missing = false;
		// rnd::glyph_run::sticks_out, missing_glyphs and missing_examples.
		bool sticks_out = false;
		std::uint32_t missing_glyphs = 0;
		std::array<char32_t, 4> missing_examples{};
		// The entity has a text_key that is not shown: the world does not list "scn::localize_text" (one row a world), or the
		// entity has no text_component to draw it.
		bool key_without_system = false;
		bool key_without_text = false;

		bool operator==(const text_problem&) const = default;
	};

	// World ctx: the texts of the world with a problem, a row for each entity, by its index. The render extractor writes it, only
	// when there is something to say; `generation` grows when the rows change. A world that is not extracted keeps its rows, and so
	// does a text while its font loads.
	struct text_problems
	{
		static constexpr std::size_t k_max_rows = 50;

		std::vector<text_problem> rows;
		// Texts with a problem past k_max_rows.
		std::size_t left_out = 0;
		std::uint64_t generation = 0;
	};
}
