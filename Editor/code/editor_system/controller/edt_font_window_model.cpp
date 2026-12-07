#include "edt_font_window_model.h"
#include <format>

bool edt::font_window_model::update(const rnd::font_lookup& lookup)
{
	const rnd::font_chain chain = rnd::walk_font_chain(m_font, lookup);
	if (m_made && chain.fonts == m_fonts && chain.problems == m_report.chain_problems) {
		return false;
	}
	m_fonts = chain.fonts;
	m_made = true;
	m_report = font_charset_report_of(chain);
	return true;
}

std::string edt::font_window_model::summary() const
{
	if (!loaded()) return {};
	if (m_report.missing_count == 0) {
		return m_report.chain_cut ? "no glyph is missing among the fonts that are loaded" : "no glyph is missing";
	}
	return std::format("{} of {} codepoints have no glyph in the font or its fallbacks: {}{}", m_report.missing_count, m_report.requested,
		codepoint_ranges_text(m_report.missing), m_report.chain_cut ? " (the chain is cut: a font past the cut may have them)" : "");
}
