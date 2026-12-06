# Third-party notices

The engine, the editor and the SDK use the libraries below. This file is shipped with the editor package and the SDK.
The licence texts of the other libraries (ImGui, EnTT, Boost, glm, assimp, spdlog, GLFW, ...) are added by issue #1390;
FreeType is listed here first, because its licence asks for an acknowledgement in the documentation of a package.

## FreeType

Portions of this software are copyright © 1996-2024 The FreeType Project (www.freetype.org). All rights reserved.

FreeType is used under the FreeType License (FTL), one of its two licences (the other is the GNU GPL v2, which is not used). The text is
`lib3dparty/freetype/docs/FTL.TXT` in the source tree and `licenses/FTL.TXT` in a package.
It is built without zlib, bzip2, libpng, HarfBuzz and Brotli, and with the TrueType driver and the SDF renderers only (`core/font_rasterizer/ftconfig/snk_ftmodule.h`): the BDF and PCF code, which has its own MIT licence, is not linked.

## Noto Sans (the font of the editor and the default font of the text)

Copyright 2022 The Noto Project Authors (https://github.com/notofonts/latin-greek-cyrillic).

The Noto Sans files in `core/res/fonts` (Regular, Bold, Mono) are licensed under the SIL Open Font License, Version 1.1.
The text is `core/res/fonts/OFL.txt` in the source tree and `licenses/OFL.txt` in a package (a copy also ships next to the fonts in `res_core/fonts`).
The fonts are used unmodified and are not sold on their own.
