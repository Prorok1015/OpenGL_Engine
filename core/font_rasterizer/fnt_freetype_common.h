#pragma once

#include <ft2build.h>
#include FT_FREETYPE_H

#include <cstddef>
#include <limits>
#include <span>
#include <string>

// Internal to the font rasterizer library: what fnt_probe.cpp and fnt_sdf.cpp share. Not installed.
namespace fnt::detail
{
	struct library_guard
	{
		FT_Library library = nullptr;
		~library_guard()
		{
			if (library) FT_Done_FreeType(library);
		}
	};

	struct face_guard
	{
		FT_Face face = nullptr;
		~face_guard()
		{
			if (face) FT_Done_Face(face);
		}
	};

	// Bytes FT_New_Memory_Face may be given: some, and no more than an FT_Long counts.
	inline bool memory_face_bytes_ok(std::span<const std::byte> bytes)
	{
		return !bytes.empty() && bytes.size() <= static_cast<std::size_t>(std::numeric_limits<FT_Long>::max());
	}

	// FT_Error_String is null unless FreeType is built with FT_CONFIG_OPTION_ERROR_STRINGS (off in snk_ftoption.h).
	inline std::string error_text(FT_Error error)
	{
		if (const char* text = FT_Error_String(error)) {
			return std::string(text) + " (FreeType error " + std::to_string(error) + ")";
		}
		return "FreeType error " + std::to_string(error);
	}
}
