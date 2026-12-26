#pragma once
#include "edt_asset_import.h"
#include <snk/model_codec/res_asset_id.h>
#include <snk/model_codec/res_tag.h>
#include <boost/json/object.hpp>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The import of a font file into the project (#1652, US-68-C, EPIC-68 section 4.8) over edt_asset_import.h: importer "font", a
// `<name>.font.desc` beside the file. Built only with FreeType (SNK_HAS_FREETYPE): the font is proved to load by the code that will load it.
namespace edt
{
	inline constexpr std::string_view k_font_importer = "font";
	inline constexpr std::int64_t k_font_settings_version = 1;
	inline constexpr std::string_view k_font_default_folder = "fonts";
	inline constexpr std::string_view k_font_desc_suffix = ".font.desc";

	using font_import_request = asset_import_request;
	using font_import_plan = asset_import_plan;
	using font_import_written = asset_import_written;
	using font_import_options = asset_import_options;
	using font_import_form = asset_import_form;

	class font_importer final : public asset_importer
	{
	public:
		font_importer(job_service& jobs, font_import_options options);

		// Empty when `bytes` are a TrueType font (a `.ttf`, or a `.otf` with TrueType outlines) that the font library reads: the table of
		// its metrics is built over the default character set, the way the font adapter builds it. Else why not. `warnings` (when given)
		// takes what is wrong but does not refuse the font: a kerning table left out, no glyph of the default character set.
		static std::string font_problem(std::span<const std::byte> bytes, std::vector<std::string>* warnings = nullptr);

		// write_imported_files of a font.
		static font_import_written write_files(const std::filesystem::path& top, const font_import_plan& plan,
			std::span<const std::byte> bytes, const std::function<bool(std::string_view)>& fail_step = {});

		// The `.font.desc` a font file is imported with: the source as a {guid, path} reference, every other field at its default.
		static boost::json::object font_desc_json(const res::tag& font, const res::asset_id& guid);
		// What the `.resource` of the font holds as `settings`.
		static boost::json::object font_settings_json();

		static constexpr std::string_view k_extensions[] = { ".ttf", ".otf" };
	};
}
