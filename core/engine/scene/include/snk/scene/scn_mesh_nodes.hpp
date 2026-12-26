#pragma once
#include <snk/common/common.h>
#include <snk/model_codec/res_tag.h>
#include <cstddef>
#include <string>
#include <vector>

namespace scn
{
	struct mesh_view
	{
		std::size_t vx_begin = 0;
		std::size_t vx_end = 0;
		std::size_t ind_begin = 0;
		std::size_t ind_end = 0;

		std::size_t get_vertices_count() const { return vx_end - vx_begin; }
		std::size_t get_indices_count() const { return ind_end - ind_begin; }
	};
}