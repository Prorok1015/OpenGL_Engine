#pragma once

#include <snk/render/text/rnd_font_metrics.h>
#include <snk/resource/resources/res_resource_base.h>
#include <snk/resource/resources/res_resource_binary.h>
#include <snk/model_codec/res_tag.h>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace rnd
{
	// A font as the engine uses it (EPIC-68 section 4.1, #1652): the bytes of its file, the metrics of the whole font, the order
	// its glyphs are looked for in. Made by the font adapter of snk::font_rasterizer_freetype from a `font.desc`; after that it only
	// is read, from any thread. A change of the file or of the desc loads a new one with a higher `generation`.
	class font_resource : public res::resource_entry
	{
	public:
		font_resource(const res::tag& tag, std::shared_ptr<const res::binary_resource> file, std::shared_ptr<const font_metrics_table> metrics,
			std::vector<res::tag> fallback, float line_height, std::uint64_t generation, res::tag parent = {})
			: res::resource_entry(tag)
			, m_file(std::move(file))
			, m_metrics(std::move(metrics))
			, m_fallback(std::move(fallback))
			, m_line_height(line_height)
			, m_generation(generation)
			, m_parent(std::move(parent))
		{
		}

		std::string_view kind_name() const override { return "font_resource"; }

		// The font file: the rasterizer of a glyph batch opens its own face over these bytes.
		const std::shared_ptr<const res::binary_resource>& file() const { return m_file; }
		const std::vector<std::byte>& bytes() const { return m_file->bytes(); }
		const font_metrics_table& metrics() const { return *m_metrics; }
		const std::shared_ptr<const font_metrics_table>& metrics_ptr() const { return m_metrics; }
		// The other fonts, in the order a glyph is looked for when this one has none.
		const std::vector<res::tag>& fallback() const { return m_fallback; }
		float line_height() const { return m_line_height; }
		// Grows with every load of any font in the process: a larger number is a later load.
		std::uint64_t generation() const { return m_generation; }
		// The desc this one names as its `__parent`; an empty tag: none.
		const res::tag& parent() const { return m_parent; }

	private:
		std::shared_ptr<const res::binary_resource> m_file;
		std::shared_ptr<const font_metrics_table> m_metrics;
		std::vector<res::tag> m_fallback;
		float m_line_height = 1.f;
		std::uint64_t m_generation = 0;
		res::tag m_parent;
	};
}
