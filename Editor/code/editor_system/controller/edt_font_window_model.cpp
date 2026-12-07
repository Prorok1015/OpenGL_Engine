#include "edt_font_window_model.h"
#include <format>

bool edt::font_window_model::update(const rnd::font_lookup& lookup)
{
	const rnd::font_chain chain = rnd::walk_font_chain(m_font, lookup);
	std::vector<std::pair<std::string, std::uint64_t>> key;
	key.reserve(chain.fonts.size());
	for (const auto& font : chain.fonts) {
		key.emplace_back(std::string(font->get_tag().view()), font->generation());
	}
	if (m_made && key == m_key && chain.problems == m_report.chain_problems) {
		return false;
	}
	m_key = std::move(key);
	m_made = true;
	m_report = font_charset_report_of(m_font, lookup);
	return true;
}

std::string edt::font_window_model::summary() const
{
	if (!loaded()) return {};
	if (m_report.missing_count == 0) {
		return m_report.chain_cut ? "no glyph is missing among the fonts that are loaded" : "no glyph is missing";
	}
	return std::format("{} of {} codepoints have no glyph in the font or its fallbacks: {}", m_report.missing_count, m_report.requested,
		codepoint_ranges_text(m_report.missing));
}
