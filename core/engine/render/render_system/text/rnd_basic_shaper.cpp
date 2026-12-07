#include <snk/render/text/rnd_basic_shaper.h>

#include "rnd_utf8.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>

namespace
{
	struct composition
	{
		char32_t base = 0;
		char32_t mark = 0;
		char32_t composed = 0;
	};

	// The NFC pairs of the letters the game writes that keyboards and pasted text often give decomposed; any other
	// decomposed form is drawn as the base and the mark (a v1 limit, EPIC-68 section 4.4).
	constexpr std::array<composition, 4> k_compositions{ {
		{ 0x0435, 0x0308, 0x0451 },
		{ 0x0415, 0x0308, 0x0401 },
		{ 0x0438, 0x0306, 0x0439 },
		{ 0x0418, 0x0306, 0x0419 },
	} };

	char32_t composed_of(char32_t base, char32_t mark)
	{
		for (const composition& pair : k_compositions) {
			if (pair.base == base && pair.mark == mark) {
				return pair.composed;
			}
		}
		return 0;
	}

	float em_of(const rnd::font_metrics_table& metrics)
	{
		return metrics.units_per_em != 0 ? 1.0f / static_cast<float>(metrics.units_per_em) : 0.0f;
	}

	struct glyph_hit
	{
		std::uint16_t font = 0;
		std::uint32_t glyph = 0;
	};

	using font_list = std::pmr::vector<std::shared_ptr<const rnd::font_resource>>;

	// A mark after a space or a control character is a cluster of its own: the layout would take the pair for a
	// space that hangs at the end of a line.
	bool carries_marks(char32_t codepoint)
	{
		const bool control = codepoint < 0x20 || (codepoint >= 0x7F && codepoint <= 0x9F);
		const bool space = codepoint == U' ' || codepoint == 0x00A0 || codepoint == 0x202F || codepoint == 0x3000;
		return !control && !space;
	}

	std::optional<glyph_hit> find_glyph(const font_list& fonts, char32_t codepoint)
	{
		for (std::size_t index = 0; index < fonts.size(); ++index) {
			if (!fonts[index]) {
				continue;
			}
			if (const std::uint32_t glyph = fonts[index]->metrics().glyph_of(codepoint); glyph != 0) {
				return glyph_hit{ static_cast<std::uint16_t>(index), glyph };
			}
		}
		return std::nullopt;
	}
}

rnd::basic_shaper::basic_shaper(font_state_lookup lookup)
	: m_lookup(std::move(lookup))
{
}

rnd::shape_status rnd::basic_shaper::shape(std::string_view utf8, const shape_params& params,
	std::pmr::vector<shaped_glyph>& out) const
{
	const std::size_t chain_size = std::min<std::size_t>(params.font_chain.size(),
		std::numeric_limits<std::uint16_t>::max());
	font_list fonts(out.get_allocator().resource());
	fonts.reserve(chain_size);
	for (std::size_t index = 0; index < chain_size; ++index) {
		font_state state = m_lookup(params.font_chain[index]);
		if (state.loading) {
			return shape_status::not_ready;
		}
		fonts.push_back(std::move(state.font));
	}
	const auto first_loaded = std::ranges::find_if(fonts, [](const auto& font) { return font != nullptr; });
	if (first_loaded == fonts.end()) {
		return shape_status::ok;
	}
	const auto notdef_font = static_cast<std::uint16_t>(first_loaded - fonts.begin());

	const std::size_t start = out.size();
	out.reserve(start + utf8.size());
	std::uint32_t base_cluster = 0;
	bool has_base = false;
	for (std::size_t at = 0; at < utf8.size();) {
		const auto cluster = static_cast<std::uint32_t>(at);
		const rnd::utf8::decoded current = rnd::utf8::decode_one(utf8, at);
		at += current.length;
		char32_t codepoint = current.codepoint;
		std::optional<glyph_hit> hit;
		if (at < utf8.size()) {
			const rnd::utf8::decoded next = rnd::utf8::decode_one(utf8, at);
			if (const char32_t composed = composed_of(codepoint, next.codepoint); composed != 0) {
				hit = find_glyph(fonts, composed);
				if (hit) {
					codepoint = composed;
					at += next.length;
				}
			}
		}
		if (!hit) {
			hit = find_glyph(fonts, codepoint);
		}
		const glyph_hit glyph = hit.value_or(glyph_hit{ notdef_font, 0 });

		const bool joins_base = has_base && rnd::utf8::combining_mark(codepoint);
		if (!joins_base) {
			base_cluster = cluster;
			has_base = carries_marks(codepoint);
		}

		const font_metrics_table& metrics = fonts[glyph.font]->metrics();
		const float em = em_of(metrics);
		const glyph_metrics* drawn = metrics.glyph(glyph.glyph);
		bool kerned = false;
		if (out.size() > start && out.back().font_index == glyph.font) {
			shaped_glyph& previous = out.back();
			const std::int16_t kerning = metrics.kerning_of(previous.glyph_index, glyph.glyph);
			previous.advance += static_cast<float>(kerning) * em;
			kerned = kerning != 0;
		}
		shaped_glyph shaped;
		// The kerning sits in the left glyph's advance: a line ending there must be shaped again without it.
		shaped.unsafe_to_break = kerned;
		shaped.font_index = glyph.font;
		shaped.glyph_index = glyph.glyph;
		shaped.advance = drawn ? static_cast<float>(drawn->advance) * em : 0.0f;
		shaped.cluster = base_cluster;
		out.push_back(shaped);
	}
	return shape_status::ok;
}

rnd::shape_status rnd::basic_shaper::line_metrics(const shape_params& params, font_line_metrics& out) const
{
	out = {};
	std::shared_ptr<const font_resource> first;
	for (const res::tag& tag : params.font_chain) {
		font_state state = m_lookup(tag);
		if (state.loading) {
			return shape_status::not_ready;
		}
		if (!first) {
			first = std::move(state.font);
		}
	}
	if (first) {
		const font_metrics_table& metrics = first->metrics();
		const float em = em_of(metrics);
		out.ascent = std::max(0.0f, static_cast<float>(metrics.ascent) * em);
		out.descent = std::max(0.0f, -static_cast<float>(metrics.descent) * em);
		out.line_gap = std::max(0.0f, static_cast<float>(metrics.line_gap) * em);
	}
	return shape_status::ok;
}

rnd::glyph_box rnd::basic_shaper::box(const shape_params& params, std::uint16_t font_index,
	std::uint32_t glyph_index) const
{
	if (font_index >= params.font_chain.size()) {
		return {};
	}
	const font_state state = m_lookup(params.font_chain[font_index]);
	if (!state.font) {
		return {};
	}
	const font_metrics_table& metrics = state.font->metrics();
	const glyph_metrics* glyph = metrics.glyph(glyph_index);
	if (!glyph) {
		return {};
	}
	const float em = em_of(metrics);
	glyph_box result;
	result.bearing = { static_cast<float>(glyph->bearing_x) * em, static_cast<float>(glyph->bearing_y) * em };
	result.extent = { static_cast<float>(glyph->width) * em, static_cast<float>(glyph->height) * em };
	return result;
}
