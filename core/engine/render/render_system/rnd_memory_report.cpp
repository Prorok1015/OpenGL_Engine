#include "rnd_memory_report.h"
#include <snk/render/geom/rnd_geometry_desc.h>
#include <snk/render/text/rnd_font_resource.h>

std::optional<res::resource_size> rnd::size_of_render_resource(const res::resource_entry& resource)
{
	if (const auto* geometry = dynamic_cast<const geometry_desc*>(&resource)) {
		return res::resource_size{ .what = "geometry", .bytes = geometry->vertices.size()
			+ geometry->indices.size() * sizeof(geometry->indices[0]) + geometry->bounds.size() * sizeof(geometry->bounds[0]) };
	}
	if (const auto* font = dynamic_cast<const font_resource*>(&resource)) {
		std::uint64_t bytes = 0;
		if (const auto& metrics = font->metrics_ptr()) {
			bytes = metrics->glyphs.size() * sizeof(glyph_metrics) + metrics->cmap.size() * sizeof(cmap_entry)
				+ metrics->kerning.size() * sizeof(kerning_pair);
		}
		return res::resource_size{ .what = "font metrics", .bytes = bytes, .part = font->file() };
	}
	return std::nullopt;
}
