#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace scn
{
	// World ctx: why cameras of the world that draw into textures are left out of the frame, or spoil what another camera drew
	// there (EPIC-85 section 3.1, #1624), and which effects of its texts are cut (#1660). The render extractor writes it, only when there is something to say; `generation`
	// grows when the rows change.
	struct view_problems
	{
		std::vector<std::string> rows;
		std::uint64_t generation = 0;
	};
}
