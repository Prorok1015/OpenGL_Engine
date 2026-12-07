#pragma once
// FreeType's own options (the ftoption.h of its build, FT_DISABLE_* applied) plus what this project needs of them (EPIC-68):
// no zlib, since no font is gzip-packed; no Mac font containers (.dfont, MacBinary: their resource-fork parser is code nobody
// asked for); and no GPOS kerning (FreeType 2.13.3 and later; off by default there, "rudimentary"): its code follows the offsets
// of the file without a bounds check, so the kerning of a font is read by fnt::read_kerning, which checks every one. A wrapper,
// not a copy of ftoption.h: FreeType's file stays what FreeType ships.
#include <freetype/config/ftoption.h>

#ifdef TT_CONFIG_OPTION_GPOS_KERNING
#undef TT_CONFIG_OPTION_GPOS_KERNING
#endif
#ifdef FT_CONFIG_OPTION_MAC_FONTS
#undef FT_CONFIG_OPTION_MAC_FONTS
#endif
#ifdef FT_CONFIG_OPTION_USE_ZLIB
#undef FT_CONFIG_OPTION_USE_ZLIB
#endif
#ifdef FT_CONFIG_OPTION_SYSTEM_ZLIB
#undef FT_CONFIG_OPTION_SYSTEM_ZLIB
#endif
