#pragma once

#include <snk/render/text/rnd_font_resource.h>
#include <snk/common/snk_api.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace rnd
{
	// The most fonts a chain holds, the head included; a longer one is cut (and said).
	inline constexpr std::size_t k_max_font_chain = 8;

	// The fonts a glyph is looked for in, in order: `head`, then its fallbacks, each followed by its own, no font twice.
	struct font_chain
	{
		std::vector<std::shared_ptr<const font_resource>> fonts;
		// What was cut and why, one line each: a cycle (the chain stops at the font that would repeat), a font that is not
		// loaded (failed or still loading), a chain past k_max_font_chain.
		std::vector<std::string> problems;
	};

	// The loaded font of a tag, or null when it is not (yet) loaded or failed.
	using font_lookup = std::function<std::shared_ptr<const font_resource>(const res::tag&)>;

	// Walks the fallbacks of `head` through `lookup`. Never loops: a font already in the chain is not entered again.
	[[nodiscard]] SNK_API font_chain walk_font_chain(const res::tag& head, const font_lookup& lookup);
}
