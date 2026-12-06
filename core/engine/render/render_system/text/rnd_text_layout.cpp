#include <snk/render/text/rnd_text_layout.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory_resource>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace
{
	constexpr char32_t k_replacement = U'�';
	constexpr char32_t k_soft_hyphen = U'­';
	constexpr std::uint32_t k_no_soft_hyphen = std::numeric_limits<std::uint32_t>::max();
	constexpr std::size_t k_none = std::numeric_limits<std::size_t>::max();
	constexpr float k_epsilon = 1e-4f;
	constexpr float k_tab_spaces = 4.0f;
	// Shaping again can move the break to another unsafe glyph and back; past this the line is placed as it is.
	constexpr int k_reshapes_per_line = 4;

	struct decoded
	{
		char32_t codepoint = 0;
		std::uint32_t length = 0;
	};

	bool between(std::uint8_t value, std::uint8_t low, std::uint8_t high)
	{
		return value >= low && value <= high;
	}

	// One U+FFFD per maximal invalid subpart, as the Unicode standard recommends (section 3.9): an incomplete sequence
	// is one replacement, a stray byte is one replacement.
	decoded decode_one(std::string_view text, std::size_t at)
	{
		const auto byte = [&](std::size_t index) { return static_cast<std::uint8_t>(text[index]); };
		const std::uint8_t lead = byte(at);
		if (lead < 0x80) {
			return { lead, 1 };
		}
		std::uint32_t trailing = 0;
		char32_t codepoint = 0;
		std::uint8_t low = 0x80;
		std::uint8_t high = 0xBF;
		if (between(lead, 0xC2, 0xDF)) {
			trailing = 1;
			codepoint = lead & 0x1Fu;
		} else if (between(lead, 0xE0, 0xEF)) {
			trailing = 2;
			codepoint = lead & 0x0Fu;
			low = lead == 0xE0 ? 0xA0 : 0x80;	// overlong
			high = lead == 0xED ? 0x9F : 0xBF;	// surrogates
		} else if (between(lead, 0xF0, 0xF4)) {
			trailing = 3;
			codepoint = lead & 0x07u;
			low = lead == 0xF0 ? 0x90 : 0x80;	// overlong
			high = lead == 0xF4 ? 0x8F : 0xBF;	// past U+10FFFF
		} else {
			return { k_replacement, 1 };
		}
		std::uint32_t length = 1;
		for (std::uint32_t k = 0; k < trailing; ++k) {
			const std::size_t index = at + length;
			if (index >= text.size() || !between(byte(index), low, high)) {
				return { k_replacement, length };
			}
			codepoint = (codepoint << 6) | (byte(index) & 0x3Fu);
			++length;
			low = 0x80;
			high = 0xBF;
		}
		return { codepoint, length };
	}

	void append_utf8(std::pmr::string& out, char32_t codepoint)
	{
		const auto put = [&](std::uint32_t value) { out.push_back(static_cast<char>(value)); };
		const auto cp = static_cast<std::uint32_t>(codepoint);
		if (cp < 0x80) {
			put(cp);
		} else if (cp < 0x800) {
			put(0xC0 | (cp >> 6));
			put(0x80 | (cp & 0x3F));
		} else if (cp < 0x10000) {
			put(0xE0 | (cp >> 12));
			put(0x80 | ((cp >> 6) & 0x3F));
			put(0x80 | (cp & 0x3F));
		} else {
			put(0xF0 | (cp >> 18));
			put(0x80 | ((cp >> 12) & 0x3F));
			put(0x80 | ((cp >> 6) & 0x3F));
			put(0x80 | (cp & 0x3F));
		}
	}

	bool dropped_control(char32_t cp)
	{
		return (cp < 0x20 && cp != U'\n' && cp != U'\t') || (cp >= 0x7F && cp <= 0x9F);
	}

	bool combining_mark(char32_t cp)
	{
		return (cp >= 0x0300 && cp <= 0x036F) || (cp >= 0x1AB0 && cp <= 0x1AFF) || (cp >= 0x1DC0 && cp <= 0x1DFF)
			|| (cp >= 0x20D0 && cp <= 0x20FF) || (cp >= 0xFE20 && cp <= 0xFE2F);
	}

	bool no_break(char32_t cp)
	{
		return cp == U' ' || cp == U' ' || cp == U'‑';
	}

	bool breaks_after(char32_t cp)
	{
		return cp == U'-' || cp == U'–' || cp == U'—';
	}

	struct item
	{
		std::uint16_t font_index = 0;
		std::uint32_t glyph_index = 0;
		float advance = 0.0f;
		glm::vec2 offset{ 0.0f };
		// Index in the clean text of the first codepoint of the glyph's cluster.
		std::uint32_t cp = 0;
		bool unsafe = false;
		bool tab = false;
	};

	struct placed
	{
		std::uint16_t font_index = 0;
		std::uint32_t glyph_index = 0;
		float x = 0.0f;
		float advance = 0.0f;
		glm::vec2 offset{ 0.0f };
		std::uint32_t source = 0;
		// A space or a tab: moves the pen, hangs at the end of a line, draws nothing.
		bool blank = false;
		// The first glyph of a cluster: the ellipsis cuts only here.
		bool cluster_start = true;
		// The hyphen drawn at a soft hyphen break.
		bool hyphen = false;
	};

	struct line
	{
		explicit line(std::pmr::memory_resource* scratch)
			: glyphs(scratch)
		{
		}
		std::pmr::vector<placed> glyphs;
		float width = 0.0f;
	};

	struct opportunity
	{
		std::size_t index = 0;
		// The line's width up to the break, its trailing spaces left out.
		float width = 0.0f;
		bool soft = false;
		std::uint32_t soft_source = 0;
	};

	class layouter
	{
	public:
		layouter(const rnd::text_layout_params& params, const rnd::text_shaper_interface& shaper,
			std::pmr::memory_resource* scratch)
			: m_params(params)
			, m_shaper(shaper)
			, m_scratch(scratch)
			, m_shape{ params.font_chain }
			, m_cps(scratch)
			, m_source(scratch)
			, m_soft_before(scratch)
			, m_glyphs(scratch)
			, m_utf8(scratch)
			, m_cp_of_byte(scratch)
			, m_lines(scratch)
		{
		}

		rnd::glyph_run run()
		{
			rnd::glyph_run result;
			const float size = m_params.size;
			if (!(size > 0.0f) || !std::isfinite(size)) {
				return result;
			}
			clean();
			if (m_cps.empty()) {
				return result;
			}
			if (m_shaper.line_metrics(m_shape, m_metrics) != rnd::shape_status::ok) {
				return not_ready();
			}
			if (std::ranges::any_of(m_soft_before, [](std::uint32_t soft) { return soft != k_no_soft_hyphen; })
				&& !ensure_hyphen()) {
				return not_ready();
			}
			const auto limit = [size](float extent) {
				return std::isfinite(extent) && extent > 0.0f ? extent / size : 0.0f;
			};
			m_max_width = limit(m_params.box.x);
			m_max_height = limit(m_params.box.y);
			m_wrapping = m_params.wrap != rnd::text_wrap::none && m_max_width > 0.0f;

			const auto newlines = static_cast<std::size_t>(std::ranges::count(m_cps, U'\n'));
			m_lines.reserve(newlines + 1 + (m_wrapping ? m_cps.size() / 8 : 0));
			std::size_t paragraph_start = 0;
			for (std::size_t c = 0; c <= m_cps.size(); ++c) {
				if (c == m_cps.size() || m_cps[c] == U'\n') {
					const auto last = static_cast<std::uint32_t>(c);
					if (!lay_out_paragraph(static_cast<std::uint32_t>(paragraph_start), last)) {
						return not_ready();
					}
					paragraph_start = c + 1;
				}
			}
			if (!limit_lines(result.truncated)) {
				return not_ready();
			}
			emit(result);
			return result;
		}

	private:
		static rnd::glyph_run not_ready()
		{
			rnd::glyph_run result;
			result.status = rnd::layout_status::not_ready;
			return result;
		}

		void clean()
		{
			const std::string_view text = m_params.text;
			m_cps.reserve(text.size());
			m_source.reserve(text.size());
			m_soft_before.reserve(text.size());
			std::uint32_t pending_soft = k_no_soft_hyphen;
			for (std::size_t at = 0; at < text.size();) {
				const decoded next = decode_one(text, at);
				const auto source = static_cast<std::uint32_t>(at);
				at += next.length;
				if (next.codepoint == k_soft_hyphen) {
					pending_soft = source;
					continue;
				}
				if (dropped_control(next.codepoint)) {
					continue;
				}
				m_cps.push_back(next.codepoint);
				m_source.push_back(source);
				m_soft_before.push_back(next.codepoint == U'\n' ? k_no_soft_hyphen : pending_soft);
				pending_soft = k_no_soft_hyphen;
			}
		}

		// Shapes codepoints [first, last) of the clean text and appends their glyphs to `out`.
		bool shape_range(std::uint32_t first, std::uint32_t last, std::pmr::vector<item>& out)
		{
			if (first >= last) {
				return true;
			}
			m_utf8.clear();
			m_cp_of_byte.clear();
			m_utf8.reserve((last - first) * 4u);
			m_cp_of_byte.reserve((last - first) * 4u);
			for (std::uint32_t c = first; c < last; ++c) {
				append_utf8(m_utf8, m_cps[c]);
				m_cp_of_byte.resize(m_utf8.size(), c);
			}
			m_glyphs.clear();
			m_glyphs.reserve(last - first + 4u);
			if (m_shaper.shape(m_utf8, m_shape, m_glyphs) != rnd::shape_status::ok) {
				return false;
			}
			out.reserve(out.size() + m_glyphs.size());
			for (const rnd::shaped_glyph& glyph : m_glyphs) {
				const std::uint32_t cp = glyph.cluster < m_cp_of_byte.size() ? m_cp_of_byte[glyph.cluster] : last - 1;
				out.push_back(item{ glyph.font_index, glyph.glyph_index, glyph.advance, glyph.offset, cp,
					glyph.unsafe_to_break, false });
			}
			return true;
		}

		// The glyphs of a short string the layout adds itself (the hyphen, the ellipsis), shaped once.
		std::optional<std::pmr::vector<rnd::shaped_glyph>> shape_extra(std::u32string_view text)
		{
			std::pmr::string utf8(m_scratch);
			utf8.reserve(text.size() * 4);
			for (const char32_t cp : text) {
				append_utf8(utf8, cp);
			}
			std::pmr::vector<rnd::shaped_glyph> glyphs(m_scratch);
			glyphs.reserve(text.size() + 2);
			if (m_shaper.shape(utf8, m_shape, glyphs) != rnd::shape_status::ok) {
				return std::nullopt;
			}
			return glyphs;
		}

		static float advance_of(const std::pmr::vector<rnd::shaped_glyph>& glyphs)
		{
			float width = 0.0f;
			for (const rnd::shaped_glyph& glyph : glyphs) {
				width += glyph.advance;
			}
			return width;
		}

		bool ensure_hyphen()
		{
			if (!m_hyphen) {
				m_hyphen = shape_extra(U"-");
			}
			return m_hyphen.has_value();
		}

		bool ensure_ellipsis()
		{
			if (!m_ellipsis) {
				m_ellipsis = shape_extra(U"…");
				const auto missing = [](const rnd::shaped_glyph& glyph) { return glyph.glyph_index == 0; };
				if (m_ellipsis && (m_ellipsis->empty() || std::ranges::any_of(*m_ellipsis, missing))) {
					m_ellipsis = shape_extra(U"...");
				}
			}
			return m_ellipsis.has_value();
		}

		bool ensure_tab_stop()
		{
			if (m_tab_stop < 0.0f) {
				const auto space = shape_extra(U" ");
				if (!space) {
					return false;
				}
				m_tab_stop = k_tab_spaces * advance_of(*space);
			}
			return true;
		}

		float tab_width(float x) const
		{
			if (m_tab_stop <= 0.0f) {
				return 0.0f;
			}
			return (std::floor(x / m_tab_stop + k_epsilon) + 1.0f) * m_tab_stop - x;
		}

		bool hangs(const item& glyph) const
		{
			return glyph.tab || m_cps[glyph.cp] == U' ';
		}

		bool cluster_boundary(const std::pmr::vector<item>& items, std::size_t index) const
		{
			return items[index].cp != items[index - 1].cp && !combining_mark(m_cps[items[index].cp]);
		}

		bool cut_allowed(const std::pmr::vector<item>& items, std::size_t index) const
		{
			return cluster_boundary(items, index) && !no_break(m_cps[items[index].cp])
				&& !no_break(m_cps[items[index - 1].cp]);
		}

		bool lay_out_paragraph(std::uint32_t first, std::uint32_t last)
		{
			std::pmr::vector<item> items(m_scratch);
			items.reserve(last - first + 4u);
			std::uint32_t run_start = first;
			for (std::uint32_t c = first; c < last; ++c) {
				if (m_cps[c] != U'\t') {
					continue;
				}
				if (!shape_range(run_start, c, items) || !ensure_tab_stop()) {
					return false;
				}
				items.push_back(item{ 0, 0, 0.0f, glm::vec2{ 0.0f }, c, false, true });
				run_start = c + 1;
			}
			if (!shape_range(run_start, last, items)) {
				return false;
			}
			if (items.empty()) {
				m_lines.emplace_back(m_scratch);
				return true;
			}

			std::pmr::vector<opportunity> opportunities(m_scratch);
			opportunities.reserve(16);
			std::size_t start = 0;
			bool reshaped = false;
			int reshapes = 0;
			while (start < items.size()) {
				opportunities.clear();
				float x = 0.0f;
				float trailing = 0.0f;
				std::size_t end = items.size();
				std::optional<std::uint32_t> hyphen_source;
				for (std::size_t i = start; i < items.size(); ++i) {
					const item& glyph = items[i];
					if (i > start && cluster_boundary(items, i) && !glyph.unsafe && !hangs(glyph)
						&& !no_break(m_cps[glyph.cp])) {
						const char32_t previous = m_cps[items[i - 1].cp];
						const bool after_space = hangs(items[i - 1]);
						const bool after_dash = breaks_after(previous);
						const std::uint32_t soft = m_soft_before[glyph.cp];
						if (after_space || after_dash || soft != k_no_soft_hyphen) {
							const bool hyphenated = !after_space && !after_dash;
							opportunities.push_back(opportunity{ i, x - trailing, hyphenated, soft });
						}
					}
					const float width = glyph.tab ? tab_width(x) : glyph.advance;
					if (m_wrapping && i > start && !hangs(glyph) && x + width > m_max_width + k_epsilon) {
						const std::size_t at = choose_break(items, start, i, opportunities, hyphen_source);
						if (at != k_none) {
							end = at;
							break;
						}
					}
					trailing = hangs(glyph) ? trailing + width : 0.0f;
					x += width;
				}
				if (end < items.size() && items[end].unsafe && reshapes < k_reshapes_per_line) {
					++reshapes;
					if (!reshape_at(items, start, end, last)) {
						return false;
					}
					// The line shaped on its own can be wider (kerning with the next glyph is gone): lay it out again.
					reshaped = true;
					continue;
				}
				if (hyphen_source && !ensure_hyphen()) {
					return false;
				}
				place(items, start, end, hyphen_source);
				// After a reshape the line may have broken earlier, inside the part shaped with it: the next line's
				// glyphs are shaped again on their own.
				if (reshaped && end < items.size() && !reshape_rest(items, end, last)) {
					return false;
				}
				reshaped = false;
				reshapes = 0;
				start = end;
			}
			return true;
		}

		std::size_t choose_break(const std::pmr::vector<item>& items, std::size_t start, std::size_t overflowing,
			const std::pmr::vector<opportunity>& opportunities, std::optional<std::uint32_t>& hyphen_source)
		{
			if (m_params.wrap == rnd::text_wrap::word) {
				for (auto it = opportunities.rbegin(); it != opportunities.rend(); ++it) {
					if (it->soft && !ensure_hyphen()) {
						continue;
					}
					const float hyphen = it->soft ? advance_of(*m_hyphen) : 0.0f;
					if (it->width + hyphen <= m_max_width + k_epsilon) {
						if (it->soft) {
							hyphen_source = it->soft_source;
						}
						return it->index;
					}
				}
			}
			// No word break fits (or wrapping by character): cut before the overflowing cluster, away from no-break
			// characters if possible.
			for (std::size_t j = overflowing; j > start; --j) {
				if (cut_allowed(items, j)) {
					return j;
				}
			}
			for (std::size_t j = overflowing; j > start; --j) {
				if (cluster_boundary(items, j)) {
					return j;
				}
			}
			return k_none;
		}

		// A break before a glyph that is unsafe to break at: the line's part of its run (between tabs) and the rest
		// of the run are shaped again on their own; the glyph after the break is then safe. Lines before `start` are
		// placed already, so their glyphs keep their indices.
		bool reshape_at(std::pmr::vector<item>& items, std::size_t start, std::size_t at, std::uint32_t paragraph_last)
		{
			std::size_t run_first = at;
			while (run_first > start && !items[run_first - 1].tab) {
				--run_first;
			}
			std::size_t run_last = at;
			while (run_last < items.size() && !items[run_last].tab) {
				++run_last;
			}
			const std::uint32_t first_cp = run_first == start ? items[start].cp : items[run_first - 1].cp + 1;
			const std::uint32_t last_cp = run_last == items.size() ? paragraph_last : items[run_last].cp;
			const std::uint32_t break_cp = items[at].cp;

			std::pmr::vector<item> reshaped(m_scratch);
			reshaped.reserve(items.size() + 4);
			reshaped.insert(reshaped.end(), items.begin(), items.begin() + static_cast<std::ptrdiff_t>(run_first));
			if (!shape_range(first_cp, break_cp, reshaped)) {
				return false;
			}
			const std::size_t after_break = reshaped.size();
			if (!shape_range(break_cp, last_cp, reshaped)) {
				return false;
			}
			if (after_break < reshaped.size()) {
				reshaped[after_break].unsafe = false;
			}
			reshaped.insert(reshaped.end(), items.begin() + static_cast<std::ptrdiff_t>(run_last), items.end());
			items = std::move(reshaped);
			return true;
		}

		bool reshape_rest(std::pmr::vector<item>& items, std::size_t from, std::uint32_t paragraph_last)
		{
			if (items[from].tab) {
				return true;
			}
			std::size_t run_last = from;
			while (run_last < items.size() && !items[run_last].tab) {
				++run_last;
			}
			const std::uint32_t last_cp = run_last == items.size() ? paragraph_last : items[run_last].cp;
			std::pmr::vector<item> rest(m_scratch);
			rest.reserve(items.size() - from + 4);
			if (!shape_range(items[from].cp, last_cp, rest)) {
				return false;
			}
			if (!rest.empty()) {
				rest.front().unsafe = false;
			}
			rest.insert(rest.end(), items.begin() + static_cast<std::ptrdiff_t>(run_last), items.end());
			items.erase(items.begin() + static_cast<std::ptrdiff_t>(from), items.end());
			items.insert(items.end(), rest.begin(), rest.end());
			return true;
		}

		void place(const std::pmr::vector<item>& items, std::size_t start, std::size_t end,
			std::optional<std::uint32_t> hyphen_source)
		{
			line& out = m_lines.emplace_back(m_scratch);
			out.glyphs.reserve(end - start + (hyphen_source ? m_hyphen->size() : 0u));
			float x = 0.0f;
			for (std::size_t i = start; i < end; ++i) {
				const item& glyph = items[i];
				const float width = glyph.tab ? tab_width(x) : glyph.advance;
				const bool first_of_cluster = i == start || cluster_boundary(items, i);
				out.glyphs.push_back(placed{ glyph.font_index, glyph.glyph_index, x, width, glyph.offset,
					m_source[glyph.cp], hangs(glyph), first_of_cluster, false });
				x += width;
			}
			out.width = visible_width(out);
			if (hyphen_source) {
				append_extra(out, *m_hyphen, *hyphen_source, true);
			}
		}

		static float visible_width(const line& of)
		{
			float width = 0.0f;
			for (const placed& glyph : of.glyphs) {
				if (!glyph.blank) {
					width = std::max(width, glyph.x + glyph.advance);
				}
			}
			return width;
		}

		static void append_extra(line& to, const std::pmr::vector<rnd::shaped_glyph>& glyphs, std::uint32_t source,
			bool hyphen)
		{
			float x = to.width;
			bool first = true;
			for (const rnd::shaped_glyph& glyph : glyphs) {
				to.glyphs.push_back(placed{ glyph.font_index, glyph.glyph_index, x, glyph.advance, glyph.offset, source,
					false, first, hyphen });
				x += glyph.advance;
				first = false;
			}
			to.width = x;
		}

		float line_height() const
		{
			return (m_metrics.ascent + m_metrics.descent + m_metrics.line_gap) * m_params.line_spacing;
		}

		std::size_t lines_that_fit() const
		{
			std::size_t limit = m_params.max_lines;
			if (m_max_height > 0.0f) {
				const float first = m_metrics.ascent + m_metrics.descent;
				const float step = line_height();
				std::size_t fit = 1;
				if (step > 0.0f && m_max_height > first) {
					// Clamped before the cast: a huge box would not fit in a size_t.
					const float more = std::floor((m_max_height - first) / step + k_epsilon);
					fit += static_cast<std::size_t>(std::min(more, static_cast<float>(m_lines.size()) + 1.0f));
				}
				limit = limit == 0 ? fit : std::min(limit, fit);
			}
			return limit;
		}

		static std::optional<std::uint32_t> first_drawn(std::span<const line> lines)
		{
			for (const line& each : lines) {
				for (const placed& glyph : each.glyphs) {
					if (!glyph.blank) {
						return glyph.source;
					}
				}
			}
			return std::nullopt;
		}

		bool limit_lines(bool& truncated)
		{
			const std::size_t limit = lines_that_fit();
			const bool over = limit != 0 && m_lines.size() > limit;
			bool ellipsized_last = false;
			if (over && m_params.overflow != rnd::text_overflow::visible) {
				// Lines past the limit that draw nothing (a trailing \n) are dropped without truncating anything.
				const std::optional<std::uint32_t> dropped = first_drawn(std::span{ m_lines }.subspan(limit));
				m_lines.erase(m_lines.begin() + static_cast<std::ptrdiff_t>(limit), m_lines.end());
				if (dropped) {
					truncated = true;
					if (m_params.overflow == rnd::text_overflow::ellipsis) {
						if (!ensure_ellipsis()) {
							return false;
						}
						ellipsize(m_lines.back(), *dropped);
						ellipsized_last = true;
					}
				}
			}
			if (m_params.overflow == rnd::text_overflow::ellipsis && !m_wrapping && m_max_width > 0.0f) {
				for (line& each : m_lines) {
					if (each.width > m_max_width + k_epsilon && !(ellipsized_last && &each == &m_lines.back())) {
						if (!ensure_ellipsis()) {
							return false;
						}
						ellipsize(each, std::nullopt);
						truncated = true;
					}
				}
			}
			return true;
		}

		// Ends the line with the ellipsis: the hyphen of a soft break and the spaces before the ellipsis go, then whole
		// clusters from the end until it fits the box. The ellipsis's cluster is the byte of the first character it
		// stands for: the first one dropped from the line, else `dropped` (the first of the dropped lines).
		void ellipsize(line& of, std::optional<std::uint32_t> dropped)
		{
			auto& glyphs = of.glyphs;
			std::uint32_t source = dropped.value_or(static_cast<std::uint32_t>(m_params.text.size()));
			while (!glyphs.empty() && glyphs.back().hyphen) {
				glyphs.pop_back();
			}
			const float ellipsis = advance_of(*m_ellipsis);
			for (;;) {
				while (!glyphs.empty() && glyphs.back().blank) {
					source = glyphs.back().source;
					glyphs.pop_back();
				}
				of.width = visible_width(of);
				if (glyphs.empty() || m_max_width <= 0.0f || of.width + ellipsis <= m_max_width + k_epsilon) {
					break;
				}
				while (!glyphs.empty()) {
					const placed removed = glyphs.back();
					glyphs.pop_back();
					source = removed.source;
					if (removed.cluster_start) {
						break;
					}
				}
			}
			append_extra(of, *m_ellipsis, source, false);
		}

		void emit(rnd::glyph_run& result) const
		{
			const float size = m_params.size;
			const float step = line_height();
			const std::size_t count = m_lines.size();
			const float content_height = count == 0 ? 0.0f
				: static_cast<float>(count - 1) * step + m_metrics.ascent + m_metrics.descent;
			float widest = 0.0f;
			std::size_t glyphs = 0;
			for (const line& each : m_lines) {
				widest = std::max(widest, each.width);
				glyphs += each.glyphs.size();
			}
			const float area_width = m_max_width > 0.0f ? m_max_width : widest;
			float top = 0.0f;
			if (m_max_height > 0.0f) {
				const float spare = m_max_height - content_height;
				top = m_params.align_v == rnd::text_align_v::middle ? spare * 0.5f
					: m_params.align_v == rnd::text_align_v::bottom ? spare : 0.0f;
			}
			result.quads.reserve(glyphs);
			for (std::size_t index = 0; index < count; ++index) {
				const line& each = m_lines[index];
				const float spare = area_width - each.width;
				const float left = m_params.align_h == rnd::text_align_h::center ? spare * 0.5f
					: m_params.align_h == rnd::text_align_h::right ? spare : 0.0f;
				const float baseline = top + m_metrics.ascent + static_cast<float>(index) * step;
				for (const placed& glyph : each.glyphs) {
					if (glyph.blank) {
						continue;
					}
					const rnd::glyph_box box = m_shaper.box(m_shape, glyph.font_index, glyph.glyph_index);
					if (box.extent.x <= 0.0f || box.extent.y <= 0.0f) {
						continue;
					}
					const glm::vec2 corner{ left + glyph.x + glyph.offset.x + box.bearing.x,
						baseline - (box.bearing.y + glyph.offset.y) };
					result.quads.push_back(rnd::glyph_quad{ glyph.font_index, glyph.glyph_index, corner * size,
						box.extent * size, glyph.source, static_cast<std::uint32_t>(index) });
				}
			}
			result.bounds = glm::vec2{ widest, content_height } * size;
			result.lines = static_cast<std::uint32_t>(count);
		}

		const rnd::text_layout_params& m_params;
		const rnd::text_shaper_interface& m_shaper;
		std::pmr::memory_resource* m_scratch;
		rnd::shape_params m_shape;
		rnd::font_line_metrics m_metrics;
		// The box in em, 0 for no limit.
		float m_max_width = 0.0f;
		float m_max_height = 0.0f;
		bool m_wrapping = false;
		float m_tab_stop = -1.0f;
		// The text after decoding, without dropped characters and soft hyphens; m_source[i] is the byte in the
		// caller's text of m_cps[i], m_soft_before[i] that of a soft hyphen right before it.
		std::pmr::vector<char32_t> m_cps;
		std::pmr::vector<std::uint32_t> m_source;
		std::pmr::vector<std::uint32_t> m_soft_before;
		std::pmr::vector<rnd::shaped_glyph> m_glyphs;
		std::pmr::string m_utf8;
		std::pmr::vector<std::uint32_t> m_cp_of_byte;
		std::optional<std::pmr::vector<rnd::shaped_glyph>> m_hyphen;
		std::optional<std::pmr::vector<rnd::shaped_glyph>> m_ellipsis;
		std::pmr::vector<line> m_lines;
	};
}

rnd::glyph_run rnd::layout_text(const text_layout_params& params, const text_shaper_interface& shaper,
	std::pmr::memory_resource* scratch)
{
	return layouter{ params, shaper, scratch }.run();
}
