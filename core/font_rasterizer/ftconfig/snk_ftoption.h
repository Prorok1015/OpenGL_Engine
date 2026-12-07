#pragma once
// FreeType's own options (the ftoption.h of its build, FT_DISABLE_* applied) plus what this project needs of them (EPIC-68):
// pair kerning from the GPOS table of a TrueType font (FreeType 2.13.3 and later; off by default there, "rudimentary"), and
// no zlib, since no font is gzip-packed; no TrueType bytecode interpreter (the SDF is made unhinted, and an untrusted font's
// programs never run); no FREETYPE_PROPERTIES (FT_Init_FreeType on a worker would getenv while another thread may setenv).
// A wrapper, not a copy of ftoption.h: FreeType's file stays what FreeType ships.
#include <freetype/config/ftoption.h>

#ifndef TT_CONFIG_OPTION_GPOS_KERNING
#define TT_CONFIG_OPTION_GPOS_KERNING
#endif
#ifdef FT_CONFIG_OPTION_USE_ZLIB
#undef FT_CONFIG_OPTION_USE_ZLIB
#endif
#ifdef FT_CONFIG_OPTION_SYSTEM_ZLIB
#undef FT_CONFIG_OPTION_SYSTEM_ZLIB
#endif
// ftoption.h derives TT_USE_BYTECODE_INTERPRETER and TT_SUPPORT_SUBPIXEL_HINTING_MINIMAL from these two at its end, so
// those go too.
#ifdef TT_CONFIG_OPTION_BYTECODE_INTERPRETER
#undef TT_CONFIG_OPTION_BYTECODE_INTERPRETER
#endif
#ifdef TT_CONFIG_OPTION_SUBPIXEL_HINTING
#undef TT_CONFIG_OPTION_SUBPIXEL_HINTING
#endif
#ifdef TT_USE_BYTECODE_INTERPRETER
#undef TT_USE_BYTECODE_INTERPRETER
#endif
#ifdef TT_SUPPORT_SUBPIXEL_HINTING_MINIMAL
#undef TT_SUPPORT_SUBPIXEL_HINTING_MINIMAL
#endif
#ifdef FT_CONFIG_OPTION_ENVIRONMENT_PROPERTIES
#undef FT_CONFIG_OPTION_ENVIRONMENT_PROPERTIES
#endif
