#pragma once
#include <snk/editor/edt_problem_list.h>
#include <snk/model_codec/res_tag.h>
#include <snk/render/text/rnd_glyph_atlas.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

namespace edt
{
	// What the glyph atlas reported (an atlas full, a glyph that cannot be rasterized, a page without storage) as the problems of the
	// source "fonts.atlas" (#1658, EPIC-68 section 4.8): a warning row per (font, reason), the file the font's tag when the atlas still
	// knows it. Other sources ("fonts.files") are never touched. Main thread only.
	class atlas_problem_publisher
	{
	public:
		static constexpr const char* source = "fonts.atlas";
		static constexpr std::size_t k_max_rows = 100;

		// The font's tag of an atlas id; an empty tag for an id never given out.
		using font_namer = std::function<res::tag(std::uint64_t)>;

		static std::vector<problem> to_problems(std::span<const rnd::atlas_problem> items, const font_namer& name_of);

		// Sets the source when `generation` moved since the last call; clears it when the atlas has nothing to say.
		void follow(problem_list& problems, std::uint64_t generation, std::span<const rnd::atlas_problem> items, const font_namer& name_of);
		// Takes the rows away; the next follow() publishes again whatever the generation is.
		void clear(problem_list& problems);

	private:
		void drop(problem_list& problems);

		std::uint64_t m_generation = ~std::uint64_t{ 0 };
		bool m_published = false;
	};
}
