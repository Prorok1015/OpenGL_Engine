#pragma once

#include <snk/model_codec/res_tag.h>
#include <snk/render/text/rnd_font_metrics.h>
#include <snk/render/text/rnd_font_resource.h>
#include <snk/resource/adapters/res_adapter_interface.hpp>
#include <snk/resource/resources/res_resource_binary.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

// Fonts made by hand for the shaper and text services tests (#1654): a metrics table as the FreeType adapter would
// build it, without a font file.
namespace test_fonts
{
	inline constexpr std::uint16_t k_notdef_advance = 500;

	struct glyph_spec
	{
		char32_t codepoint = 0;
		std::uint16_t advance = 0;
		// A glyph that draws nothing (a space, a combining mark without a box) has zero.
		std::uint16_t width = 400;
		std::uint16_t height = 700;
		std::int16_t bearing_x = 50;
		std::int16_t bearing_y = 700;
	};

	struct kerning_spec
	{
		char32_t left = 0;
		char32_t right = 0;
		std::int16_t value = 0;
	};

	struct font_spec
	{
		std::uint16_t units_per_em = 1000;
		std::int16_t ascent = 800;
		std::int16_t descent = -200;
		std::int16_t line_gap = 0;
		// Glyph index = position in this list + 1; glyph 0 is .notdef.
		std::vector<glyph_spec> glyphs;
		std::vector<kerning_spec> kerning;
		std::vector<res::tag> fallback;
		std::uint32_t face_index = 0;
	};

	inline std::uint32_t glyph_index_of(const font_spec& spec, char32_t codepoint)
	{
		for (std::size_t index = 0; index < spec.glyphs.size(); ++index) {
			if (spec.glyphs[index].codepoint == codepoint) {
				return static_cast<std::uint32_t>(index + 1);
			}
		}
		return 0;
	}

	inline std::shared_ptr<const rnd::font_metrics_table> metrics_of(const font_spec& spec)
	{
		auto table = std::make_shared<rnd::font_metrics_table>();
		table->units_per_em = spec.units_per_em;
		table->ascent = spec.ascent;
		table->descent = spec.descent;
		table->line_gap = spec.line_gap;
		table->glyphs.push_back(rnd::glyph_metrics{ k_notdef_advance, 0, 700, 400, 700 });
		for (const glyph_spec& glyph : spec.glyphs) {
			table->glyphs.push_back(rnd::glyph_metrics{ glyph.advance, glyph.bearing_x, glyph.bearing_y, glyph.width,
				glyph.height });
			table->cmap.push_back(rnd::cmap_entry{ glyph.codepoint, glyph_index_of(spec, glyph.codepoint) });
		}
		std::ranges::sort(table->cmap, {}, &rnd::cmap_entry::codepoint);
		for (const kerning_spec& pair : spec.kerning) {
			table->kerning.push_back(rnd::kerning_pair{ glyph_index_of(spec, pair.left),
				glyph_index_of(spec, pair.right), pair.value });
		}
		std::ranges::sort(table->kerning, {},
			[](const rnd::kerning_pair& pair) { return std::pair{ pair.left, pair.right }; });
		return table;
	}

	inline std::shared_ptr<const rnd::font_resource> make_font(const res::tag& tag, const font_spec& spec,
		std::uint64_t generation = 1)
	{
		return std::make_shared<rnd::font_resource>(tag,
			std::make_shared<const res::binary_resource>(tag, std::vector<std::byte>{}), metrics_of(spec),
			spec.fallback, 1.0f, generation, res::tag{}, spec.face_index);
	}

	// Every letter of the Latin and Russian alphabets (and U+0451, U+0401) at `letter`, a space at `space`.
	inline font_spec alphabet_font(std::uint16_t letter, std::uint16_t space)
	{
		font_spec spec;
		spec.glyphs.push_back(glyph_spec{ U' ', space, 0, 0, 0, 0 });
		const auto add_range = [&](char32_t first, char32_t last) {
			for (char32_t codepoint = first; codepoint <= last; ++codepoint) {
				spec.glyphs.push_back(glyph_spec{ codepoint, letter });
			}
		};
		add_range(U'A', U'Z');
		add_range(U'a', U'z');
		add_range(0x0410, 0x044F);
		add_range(0x0401, 0x0401);
		add_range(0x0451, 0x0451);
		spec.glyphs.push_back(glyph_spec{ U',', letter });
		return spec;
	}

	inline std::atomic<std::uint64_t> g_generation{ 0 };

	// A font as a ".tfont" text file, for tests that load fonts through a resource system: lines "glyph <codepoint>
	// <advance>", "fallback <tag>" and "face <index>"; 1000 units per em, ascent 800, descent -200. Each load has a
	// new generation.
	struct tfont_adapter : core::res::adapter_interface
	{
		static inline auto INFO = res::adapter_info::make<rnd::font_resource>({ "tfont" });

		std::shared_ptr<res::resource_entry> deserialize(const res::tag& tag,
			const std::vector<std::byte>& raw) const override
		{
			std::istringstream lines(std::string(reinterpret_cast<const char*>(raw.data()), raw.size()));
			test_fonts::font_spec spec;
			std::string kind;
			while (lines >> kind) {
				if (kind == "glyph") {
					std::uint32_t codepoint = 0;
					std::uint16_t advance = 0;
					lines >> codepoint >> advance;
					spec.glyphs.push_back({ static_cast<char32_t>(codepoint), advance });
				} else if (kind == "fallback") {
					std::string target;
					lines >> target;
					spec.fallback.emplace_back(target);
				} else if (kind == "face") {
					lines >> spec.face_index;
				}
			}
			return std::const_pointer_cast<rnd::font_resource>(test_fonts::make_font(tag, spec, ++g_generation));
		}

		std::vector<std::byte> serialize(const res::tag&, const std::shared_ptr<res::resource_entry>&) const override
		{
			return {};
		}
	};

	// The same text read from a ".font.desc" tag, where the engine's default font lives.
	struct tfont_desc_adapter : tfont_adapter
	{
		static inline auto INFO = res::adapter_info::make<rnd::font_resource>({ "desc" });
	};
}
