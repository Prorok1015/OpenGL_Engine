#include <snk/render/text/rnd_font_desc.h>

#include <algorithm>
#include <cmath>
#include <format>

namespace
{
	// Hex digits of `text` as a codepoint; false for no digit, a non-digit or more than six of them.
	bool parse_hex(std::string_view text, char32_t& value)
	{
		if (text.empty() || text.size() > 6) {
			return false;
		}
		char32_t result = 0;
		for (const char c : text) {
			int digit = 0;
			if (c >= '0' && c <= '9') digit = c - '0';
			else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
			else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
			else return false;
			result = result * 16 + static_cast<char32_t>(digit);
		}
		value = result;
		return true;
	}

	std::string reason_for(std::string_view entry, std::string_view why)
	{
		return std::format("charset entry '{}': {}", entry, why);
	}

	// The problem of one entry, or nothing and its range.
	std::optional<std::string> parse_entry(std::string_view entry, rnd::codepoint_range& range)
	{
		constexpr std::string_view form = "write \"U+XXXX\" or \"U+XXXX-YYYY\": the prefix is an upper case U+, the hex digits are in any case";
		if (!entry.starts_with("U+")) {
			return reason_for(entry, form);
		}
		const std::string_view body = entry.substr(2);
		const std::size_t dash = body.find('-');
		const bool one = dash == std::string_view::npos;
		if (!parse_hex(one ? body : body.substr(0, dash), range.first) || (!one && !parse_hex(body.substr(dash + 1), range.last))) {
			return reason_for(entry, form);
		}
		if (one) {
			range.last = range.first;
		}
		if (range.first > range.last) {
			return reason_for(entry, "the range is backwards");
		}
		if (range.last > 0x10FFFF) {
			return reason_for(entry, "past U+10FFFF");
		}
		if (range.first <= 0xDFFF && range.last >= 0xD800) {
			return reason_for(entry, "the surrogates U+D800-DFFF are not characters");
		}
		return std::nullopt;
	}

	std::string canonical(const rnd::codepoint_range& range)
	{
		return range.first == range.last ? std::format("U+{:04X}", static_cast<unsigned>(range.first))
			: std::format("U+{:04X}-{:04X}", static_cast<unsigned>(range.first), static_cast<unsigned>(range.last));
	}
}

rnd::font_desc::font_desc()
	: charset(default_font_charset())
{
}

void rnd::font_desc::deserialize(desc::desc_system& desc_system, const json::object& data)
{
	desc::schema_desc<font_desc, desc::schema_kind::desc>::deserialize(desc_system, data);
	for (std::string& entry : charset) {
		rnd::codepoint_range range;
		if (!parse_entry(entry, range)) {
			entry = canonical(range);
		}
	}
}

std::vector<std::string> rnd::default_font_charset()
{
	// Part of the format (font_desc version 1): a file without a charset means this one, so changing it changes what every such file
	// rasterizes and kerns. That is a version of the format and a migration that writes the old set into the files, not an edit here.
	// EPIC-68 section 4.1: Basic Latin, Latin-1 (the guillemets and the soft hyphen are in it), Cyrillic, the ellipsis, the dashes,
	// the numero sign, the double quotes, and what the layout uses: the non-breaking hyphen and narrow space, the replacement
	// character and the Ukrainian apostrophe.
	return { "U+0020-007E", "U+00A0-00FF", "U+0400-04FF", "U+2011", "U+2013-2014", "U+2019", "U+201C-201E", "U+2026",
		"U+202F", "U+2116", "U+FFFD" };
}

std::optional<rnd::font_desc_problem> rnd::parse_font_charset(std::span<const std::string> entries, std::vector<codepoint_range>& ranges)
{
	if (entries.empty()) {
		return font_desc_problem{ "/charset", "'charset' is empty: leave it out for the default one, or list at least one range" };
	}
	std::vector<codepoint_range> parsed;
	parsed.reserve(entries.size());
	for (std::size_t i = 0; i < entries.size(); ++i) {
		codepoint_range range;
		if (const auto problem = parse_entry(entries[i], range)) {
			return font_desc_problem{ std::format("/charset/{}", i), *problem };
		}
		parsed.push_back(range);
	}
	std::ranges::sort(parsed, {}, &codepoint_range::first);
	std::vector<codepoint_range> merged;
	std::size_t count = 0;
	for (const codepoint_range& range : parsed) {
		if (!merged.empty() && range.first <= merged.back().last + 1) {
			merged.back().last = std::max(merged.back().last, range.last);
		} else {
			merged.push_back(range);
		}
	}
	for (const codepoint_range& range : merged) {
		count += static_cast<std::size_t>(range.last - range.first) + 1;
	}
	if (count > k_max_charset_codepoints) {
		return font_desc_problem{ "/charset", std::format("'charset' names {} codepoints, at most {} are allowed (kerning is asked for every pair of them): name fewer ranges",
			count, k_max_charset_codepoints) };
	}
	ranges = std::move(merged);
	return std::nullopt;
}

std::optional<rnd::font_desc_problem> rnd::check_font_desc(const font_desc& font, const res::tag& self, std::vector<codepoint_range>& ranges)
{
	if (!font.source.is_valid()) {
		return font_desc_problem{ "/source", "'source' names no file: write the .ttf the font is read from" };
	}
	if (const std::string why = res::reference_problem(font.source, self.protocol()); !why.empty()) {
		return font_desc_problem{ "/source", why };
	}
	if (font.face_index < 0 || font.face_index > k_max_font_face_index) {
		return font_desc_problem{ "/face_index", std::format("'face_index' is {}: it counts from 0 and at most {} (FreeType reads the bits above as a named instance)",
			font.face_index, k_max_font_face_index) };
	}
	if (!std::isfinite(font.line_height) || !(font.line_height > 0.f) || font.line_height > k_max_font_line_height) {
		return font_desc_problem{ "/line_height", std::format("'line_height' is {}: it is a multiplier above 0 and at most {}", font.line_height, k_max_font_line_height) };
	}
	for (std::size_t i = 0; i < font.fallback.size(); ++i) {
		const res::tag& next = font.fallback[i];
		const std::string path = std::format("/fallback/{}", i);
		if (!next.is_valid()) {
			return font_desc_problem{ path, "a fallback names no file" };
		}
		if (next == self) {
			return font_desc_problem{ path, std::format("'{}' is its own fallback", self.view()) };
		}
		if (const std::string why = res::reference_problem(next, self.protocol()); !why.empty()) {
			return font_desc_problem{ path, why };
		}
	}
	return parse_font_charset(font.charset, ranges);
}
