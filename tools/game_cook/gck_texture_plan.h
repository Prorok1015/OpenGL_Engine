#pragma once
#include <snk/image/img_ktx2.h>
#include <boost/json.hpp>
#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace gck
{
	// A file of the pack as the plan sees it.
	struct planned_file
	{
		// "texture_2d_desc", "material_desc", or the extension of a file that is no desc.
		std::string type;
		// Null for a file that is no desc.
		boost::json::value document;
		// The files it names.
		std::vector<std::size_t> dependencies;
		// Code names it itself (package_asset, package.include), and may do anything with it.
		bool asked_by_code = false;
	};

	// Which pictures are compressed, and to what (#2103). Only a picture that nothing but 2D texture descs name: a sky's faces
	// are read by the engine, and what code asks for may be read as a file. Not one drawn with the nearest filter, which
	// is there to be exact. BC5 for a picture that is only ever the normal map of a shader that says it reads one ("type":
	// "normal" of its sampler), else BC7.
	// `resolve` gives the file a reference in a document names.
	std::map<std::size_t, img::block_format> plan_textures(const std::vector<planned_file>& files,
		const std::function<std::optional<std::size_t>(const boost::json::value& reference)>& resolve);
}
