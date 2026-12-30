#pragma once
#include <string>
#include <vector>

namespace scn
{
	// The rows of Problems about bones of a world that got no matrix, kept in its registry's context (#2237).
	struct bone_place_problems
	{
		std::vector<std::string> rows;
	};
}
