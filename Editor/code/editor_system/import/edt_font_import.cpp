#include "edt_font_import.h"

#if SNK_HAS_FREETYPE

#include "edt_import_support.h"
#include "edt_model_import_limits.h"
#include <snk/font_rasterizer/fnt_font_metrics.h>
#include <snk/render/text/rnd_font_desc.h>
#include <algorithm>
#include <format>
#include <memory>
#include <optional>
#include <utility>

namespace json = boost::json;
namespace fs = std::filesystem;

static_assert(edt::k_asset_import_limit == fnt::k_max_font_file_bytes, "the import takes the files the font adapter loads, no more and no fewer");

namespace
{
	using edt::import_support::size_text;

	// The first bytes of the file tell what it is, before anything reads the rest: a TrueType font (00 01 00 00, or "true"), a CFF font ("OTTO")
	// or a collection ("ttcf") the font library does not take.
	std::string container_problem(std::span<const std::byte> bytes)
	{
		const auto tag_is = [&bytes](const char (&tag)[5]) {
			return bytes.size() >= 4 && std::equal(bytes.begin(), bytes.begin() + 4, tag, [](std::byte a, char b) { return static_cast<char>(a) == b; });
		};
		if (tag_is("OTTO")) {
			return "the font has CFF outlines, which are not supported (the font library has the TrueType driver only)";
		}
		if (tag_is("ttcf")) {
			return "a font collection (.ttc) is not supported: import one font file";
		}
		const bool true_type = bytes.size() >= 12 && ((bytes[0] == std::byte{ 0 } && bytes[1] == std::byte{ 1 } && bytes[2] == std::byte{ 0 } && bytes[3] == std::byte{ 0 }) || tag_is("true"));
		return true_type ? std::string{} : std::string{ "the file is not a TrueType font" };
	}

	constexpr edt::asset_import_kind k_font_kind{
		.name = "font",
		.importer = edt::k_font_importer,
		.extensions = edt::font_importer::k_extensions,
		.extensions_text = "(.ttf or .otf)",
		.default_folder = edt::k_font_default_folder,
		.desc_suffix = edt::k_font_desc_suffix,
		.check_text = "Reading the font's tables",
		.head_problem = container_problem,
		.file_problem = [](const std::shared_ptr<const std::vector<std::byte>>& bytes, const std::function<bool()>&, std::vector<std::string>* warnings) {
			return edt::font_importer::font_problem(*bytes, warnings);
		},
		.settings = edt::font_importer::font_settings_json,
		.desc = [](const res::tag& font, const res::asset_id& guid, const json::object&) {
			return edt::font_importer::font_desc_json(font, guid);
		},
		.fields_text = [](const json::object&) { return std::string{ "its default settings" }; },
	};
}

edt::font_importer::font_importer(job_service& jobs, font_import_options options)
	: asset_importer(jobs, k_font_kind, std::move(options))
{
}

json::object edt::font_importer::font_desc_json(const res::tag& font, const res::asset_id& guid)
{
	return json::object{ { "__type", std::string(rnd::font_desc::__type) }, { "__version", std::int64_t{ 1 } },
		{ "source", json::object{ { "guid", res::to_text(guid) }, { "path", std::string(font.view()) } } } };
}

json::object edt::font_importer::font_settings_json()
{
	return json::object{ { "version", k_font_settings_version }, { "face_index", std::int64_t{ 0 } } };
}

std::string edt::font_importer::font_problem(std::span<const std::byte> bytes, std::vector<std::string>* warnings)
{
	if (bytes.empty()) return "the font file is empty";
	if (bytes.size() > fnt::k_max_font_file_bytes) {
		return std::format("the font file of {} exceeds {} (the most a font may have)", size_text(bytes.size()), limit_text(fnt::k_max_font_file_bytes));
	}
	if (std::string why = container_problem(bytes); !why.empty()) return why;
	std::vector<rnd::codepoint_range> ranges;
	const std::vector<std::string> charset = rnd::default_font_charset();
	if (const auto problem = rnd::parse_font_charset(charset, ranges)) {
		return "the default character set is not valid: " + problem->message;
	}
	const std::optional<rnd::font_metrics_table> table = fnt::build_font_metrics(bytes, 0, ranges);
	if (!table) {
		return "the font cannot be read: it is no scalable TrueType font the font library opens, has no Unicode charmap, or is damaged";
	}
	if (table->glyphs.empty() || table->cmap.empty()) {
		return "the font has no glyphs";
	}
	if (warnings) {
		if (table->kerning_left_out) {
			warnings->push_back("a kerning table of the font is damaged or asks for more work than a real font does: its kerning is left out");
		}
		const bool any = std::ranges::any_of(ranges, [&table](const rnd::codepoint_range& range) {
			for (char32_t codepoint = range.first; codepoint <= range.last; ++codepoint) {
				if (table->glyph_of(codepoint) != 0) return true;
			}
			return false;
		});
		if (!any) warnings->push_back("the font has no glyph of the default character set (Latin, Cyrillic and common signs)");
	}
	return {};
}

edt::font_import_written edt::font_importer::write_files(const fs::path& top, const font_import_plan& plan,
	std::span<const std::byte> bytes, const std::function<bool(std::string_view)>& fail_step)
{
	return write_imported_files(k_font_kind, top, plan, bytes, fail_step);
}

#endif
