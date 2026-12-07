#pragma once

#include <snk/common/snk_api.h>
#include <snk/model_codec/res_tag.h>
#include <snk/render/text/rnd_font_resource.h>
#include <snk/render/text/rnd_text_shaper.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <memory_resource>
#include <string_view>
#include <vector>

namespace rnd
{
	// What a shaper knows of one font of a chain.
	struct font_state
	{
		// Null while the font loads and when it failed to load.
		std::shared_ptr<const font_resource> font;
		bool loading = false;
	};

	// Called from any thread the shaper runs on; it only reads what is loaded and starts no load.
	using font_state_lookup = std::function<font_state(const res::tag&)>;

	// The v1 shaper (EPIC-68 section 4.4): one glyph per character from the cmap of the first font of the chain that
	// has it, .notdef of the first loaded font when none has, advance and kerning from the metrics table, no
	// ligatures; the right glyph of a kerned pair is unsafe to break before. U+0439, U+0451 and their capitals
	// written as a letter and a combining mark are drawn with the precomposed glyph when the font has one. A font
	// that failed to load is passed over; one still loading makes the whole call not_ready.
	class SNK_API basic_shaper final : public text_shaper_interface
	{
	public:
		explicit basic_shaper(font_state_lookup lookup);

		shape_status shape(std::string_view utf8, const shape_params& params,
			std::pmr::vector<shaped_glyph>& out) const override;
		// Of the first loaded font of the chain; zero when no font of it loaded.
		shape_status line_metrics(const shape_params& params, font_line_metrics& out) const override;
		// Zero for a font that is not loaded or a glyph past its table.
		glyph_box box(const shape_params& params, std::uint16_t font_index,
			std::uint32_t glyph_index) const override;

	private:
		font_state_lookup m_lookup;
	};
}
