#pragma once

// SNK_FONT_RASTERIZER_API marks what the font rasterizer library (snk_font_rasterizer_freetype, the one owner of FreeType) exports.
// Empty for a static build; SNK_FONT_RASTERIZER_SHARED is defined for every consumer of the shared library and
// SNK_FONT_RASTERIZER_BUILD only while compiling it (export side). Same shape as SNK_API and SNK_MODEL_IMPORT_API.
#if defined(SNK_FONT_RASTERIZER_SHARED)
	#if defined(_WIN32)
		#if defined(SNK_FONT_RASTERIZER_BUILD)
			#define SNK_FONT_RASTERIZER_API __declspec(dllexport)
		#else
			#define SNK_FONT_RASTERIZER_API __declspec(dllimport)
		#endif
	#else
		#define SNK_FONT_RASTERIZER_API __attribute__((visibility("default")))
	#endif
#else
	#define SNK_FONT_RASTERIZER_API
#endif
