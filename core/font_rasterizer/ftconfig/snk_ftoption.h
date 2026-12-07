#pragma once
// FreeType's own options (the ftoption.h of its build, FT_DISABLE_* applied) plus what this project needs of them (EPIC-68):
// pair kerning from the GPOS table of a TrueType font (FreeType 2.13.3 and later; off by default there, "rudimentary"), and
// no zlib, since no font is gzip-packed. A wrapper, not a copy of ftoption.h: FreeType's file stays what FreeType ships.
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
