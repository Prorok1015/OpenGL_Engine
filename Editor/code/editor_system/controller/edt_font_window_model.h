#pragma once
#include "edt_font_charset.h"
#include <snk/model_codec/res_tag.h>
#include <snk/render/text/rnd_font_chain.h>
#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace edt
{
	// What the font window shows about the font file it edits, without ImGui (#1658): the charset against the glyphs of the font and
	// its fallbacks. The file as it was loaded is judged, not unsaved edits. The report is made again only when the chain changes (a font
	// loaded, a file reloaded: its `generation()`), so a quiet frame walks the chain and compares numbers.
	class font_window_model
	{
	public:
		explicit font_window_model(res::tag font) : m_font(std::move(font)) {}

		const res::tag& font() const { return m_font; }

		// Asks `lookup` for the chain; true when the report changed.
		bool update(const rnd::font_lookup& lookup);

		const font_charset_report& report() const { return m_report; }
		// The head is loaded (the chain is not empty).
		bool loaded() const { return !m_report.chain.empty(); }
		// The atlas page the window shows, kept inside the pages the atlas has now (0 while it has none).
		std::uint32_t selected_page(std::uint32_t pages) const noexcept { return pages == 0 ? 0 : std::min(m_page, pages - 1); }
		void select_page(std::uint32_t page) noexcept { m_page = page; }
		// The texture of an atlas page: the tag rnd::glyph_atlas_gpu_pages::page_tag gives it (an R8 texture, the SDF in its red channel).
		static res::tag atlas_page_tag(std::uint32_t page);
		// "2 pages of 2048 px, 3.5 MiB; SDF, red channel"
		static std::string atlas_text(std::uint32_t pages, int page_size, std::uint64_t bytes);

		// "no glyph is missing", "3 of 200 codepoints have no glyph in the font or its fallbacks: U+..." (a cut chain says a font past the cut may have them) or "" while not loaded.
		std::string summary() const;

	private:
		res::tag m_font;
		// The fonts of the last chain: a reload is another object, so the same pointers are the same report.
		std::vector<std::shared_ptr<const rnd::font_resource>> m_fonts;
		bool m_made = false;
		std::uint32_t m_page = 0;
		font_charset_report m_report;
	};
}
