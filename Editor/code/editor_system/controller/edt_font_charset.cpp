#include "edt_font_charset.h"
#include <algorithm>
#include <format>

edt::font_charset_report edt::font_charset_report_of(const res::tag& head, const rnd::font_lookup& lookup)
{
	return font_charset_report_of(rnd::walk_font_chain(head, lookup));
}

edt::font_charset_report edt::font_charset_report_of(const rnd::font_chain& chain)
{
	font_charset_report report;
	report.chain_problems = chain.problems;
	report.chain_cut = !chain.problems.empty();
	for (const auto& font : chain.fonts) {
		report.chain.push_back(font->get_tag());
	}
	if (chain.fonts.empty()) {
		return report;
	}
	std::vector<char32_t> missing;
	for (const rnd::codepoint_range& range : chain.fonts.front()->charset()) {
		for (char32_t codepoint = range.first; codepoint <= range.last; ++codepoint) {
			++report.requested;
			const bool found = std::ranges::any_of(chain.fonts, [codepoint](const auto& font) { return font->metrics().glyph_of(codepoint) != 0; });
			if (!found) missing.push_back(codepoint);
			if (codepoint == range.last) break;
		}
	}
	report.missing_count = missing.size();
	for (const char32_t codepoint : missing) {
		if (!report.missing.empty() && report.missing.back().last + 1 == codepoint) {
			report.missing.back().last = codepoint;
		} else {
			report.missing.push_back({ codepoint, codepoint });
		}
	}
	return report;
}

std::string edt::codepoint_ranges_text(std::span<const rnd::codepoint_range> ranges, std::size_t max_runs)
{
	std::string text;
	const std::size_t shown = std::min(ranges.size(), max_runs);
	for (std::size_t i = 0; i < shown; ++i) {
		if (i) text += ", ";
		text += ranges[i].first == ranges[i].last ? std::format("U+{:04X}", static_cast<unsigned>(ranges[i].first))
			: std::format("U+{:04X}-{:04X}", static_cast<unsigned>(ranges[i].first), static_cast<unsigned>(ranges[i].last));
	}
	if (ranges.size() > shown) text += std::format(", ... {} more", ranges.size() - shown);
	return text;
}
