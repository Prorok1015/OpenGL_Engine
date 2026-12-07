#pragma once

#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/model_codec/res_tag.h>
#include <snk/render/text/rnd_codepoint_range.h>
#include <snk/common/snk_api.h>
#include <boost/describe.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rnd
{
	class font_desc;
}

namespace desc
{
	template<>
	inline constexpr auto field_attrs<rnd::font_desc> = attrs(
		f("source").filter("ttf,otf").tooltip("The .ttf file (or an .otf with TrueType outlines); a resource, read through the resource system"),
		f("face_index").write_if_not_default().tooltip("Which face of a font collection; 0 for a single font"),
		f("charset").write_if_not_default().tooltip("Unicode ranges rasterized ahead and kerned, as \"U+0020-007E\" or \"U+2019\"; absent: Latin, Cyrillic and common signs"),
		f("fallback").write_if_not_default().tooltip("Other font.desc files: a glyph this font has not is taken from the next"),
		f("line_height").write_if_not_default().tooltip("Multiplier of the font's own line spacing"));
}

namespace rnd
{
	// A font file as a resource (EPIC-68 section 4.1, #1652): `*.font.desc`. What it names is loaded by the font adapter of
	// snk::font_rasterizer_freetype into a font_resource; without that library the file is read and edited but not loaded.
	class SNK_API font_desc : public desc::schema_desc<font_desc, desc::schema_kind::desc>
	{
	public:
		static constexpr std::string_view __type = "font_desc";
		using base_type = desc::desc_base;

		font_desc();
		~font_desc() = default;
		font_desc(const font_desc&) = default;
		font_desc(font_desc&&) = default;
		font_desc& operator=(const font_desc&) = default;
		font_desc& operator=(font_desc&&) = default;

		// The schema read, then the charset entries that read well are written back in their canonical form (U+ and upper case).
		void deserialize(desc::desc_system& desc_system, const json::object& data) override;

		res::tag source{};
		int face_index = 0;
		std::vector<std::string> charset;
		std::vector<res::tag> fallback;
		float line_height = 1.f;

		BOOST_DESCRIBE_CLASS(font_desc, (), (source, face_index, charset, fallback, line_height), (), ())
	};

	// The upper bounds of two fields. FreeType reads the bits of a face index above the lowest 16 as a named instance of a variable
	// font; a line height above 16 lines is a mistake, not a style.
	inline constexpr int k_max_font_face_index = 0xFFFF;
	inline constexpr float k_max_font_line_height = 16.f;

	// What is wrong with a desc: where (a JSON pointer) and why.
	struct font_desc_problem
	{
		std::string json_path;
		std::string message;
	};

	// The charset a font.desc has without one: Basic Latin, Latin-1, Cyrillic, common signs and what the layout itself uses.
	SNK_API std::vector<std::string> default_font_charset();

	// The ranges of `entries` ("U+XXXX" or "U+XXXX-YYYY", hex in any case), sorted, overlaps merged. A problem for an empty list, an
	// entry that is not one of the two forms, a range that is backwards, past U+10FFFF or touches the surrogates U+D800-DFFF, and
	// a charset of more than k_max_charset_codepoints codepoints.
	SNK_API std::optional<font_desc_problem> parse_font_charset(std::span<const std::string> entries, std::vector<codepoint_range>& ranges);

	// Everything the adapter checks of a desc read from `self`: source, face_index (0 to k_max_font_face_index), line_height (above 0,
	// at most k_max_font_line_height), charset, fallback (not empty, not the font itself). `ranges` gets the charset when it is good. Nothing when the desc is fine.
	SNK_API std::optional<font_desc_problem> check_font_desc(const font_desc& font, const res::tag& self, std::vector<codepoint_range>& ranges);
}
