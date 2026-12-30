# Third-party notices

The editor package and the SDK carry the code, fonts and files below. The licence text of each is in `licenses/<id>/` of a package
(installed from the source tree by `cmake/ThirdPartyNotices.cmake`; the table is `cmake/third_party_notices.txt`); where a library keeps
its licence only in a header, the text is word for word in its section here. `tools/ci/check_third_party_notices.py` fails when a
submodule or a folder of `lib3dparty/` has no section, and a configure with the submodules fails when a text file is missing.
Not shipped: Boost.Test, googletest, the tests and docs of assimp, the Boost natvis files (`lib3dparty/natvis`) and the sample
assets (`projects/sandbox/res/samples`).


## EnTT

<!-- license:entt -->
- Used for: entity-component-system library; linked into snk_engine; its headers are in the SDK.
- Licence: MIT.
- Source: `lib3dparty/entt`.
- Text: `licenses/entt/LICENSE` in a package.

## GLM (OpenGL Mathematics)

<!-- license:glm -->
- Used for: math library; its headers are in the SDK.
- Licence: MIT (copying.txt offers The Happy Bunny License, a modified MIT with a military-use restriction, as the alternative; this project uses GLM under MIT).
- Source: `lib3dparty/glm`.
- Text: `licenses/glm/copying.txt` in a package.

## Dear ImGui

<!-- license:imgui -->
- Used for: the editor user interface; linked into snk_engine.
- Licence: MIT.
- Source: `lib3dparty/imgui`.
- Text: `licenses/imgui/LICENSE.txt` in a package.

## stb headers of Dear ImGui (imstb_*.h)

<!-- license:imgui-stb -->
- Used for: text editing, rectangle packing and TrueType rasterising of Dear ImGui; `imstb_rectpack.h`, `imstb_textedit.h` and `imstb_truetype.h` carry the same licence text, shown once.
- Licence: MIT or public domain (your choice).
- Source: `lib3dparty/imgui/imstb_truetype.h`.
- Text: in `lib3dparty/imgui/imstb_truetype.h`, and here word for word:

```text
This software is available under 2 licenses -- choose whichever you prefer.
------------------------------------------------------------------------------
ALTERNATIVE A - MIT License
Copyright (c) 2017 Sean Barrett
Permission is hereby granted, free of charge, to any person obtaining a copy of
this software and associated documentation files (the "Software"), to deal in
the Software without restriction, including without limitation the rights to
use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
of the Software, and to permit persons to whom the Software is furnished to do
so, subject to the following conditions:
The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.
THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
------------------------------------------------------------------------------
ALTERNATIVE B - Public Domain (www.unlicense.org)
This is free and unencumbered software released into the public domain.
Anyone is free to copy, modify, publish, use, compile, sell, or distribute this
software, either in source code form or as a compiled binary, for any purpose,
commercial or non-commercial, and by any means.
In jurisdictions that recognize copyright laws, the author or authors of this
software dedicate any and all copyright interest in the software to the public
domain. We make this dedication for the benefit of the public at large and to
the detriment of our heirs and successors. We intend this dedication to be an
overt act of relinquishment in perpetuity of all present and future rights to
this software under copyright law.
THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN
ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION
WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
------------------------------------------------------------------------------
*/
```

## ImGuiColorTextEdit

<!-- license:imguicolortextedit -->
- Used for: the text and diff editor of the editor.
- Licence: MIT.
- Source: `lib3dparty/ImGuiColorTextEdit`.
- Text: `licenses/imguicolortextedit/LICENSE` in a package.

## dtl (Diff Template Library)

<!-- license:dtl -->
- Used for: bundled in ImGuiColorTextEdit (`dtl.h`); the text diff of the editor.
- Licence: BSD-3-Clause.
- Source: `lib3dparty/ImGuiColorTextEdit/dtl.h`.
- Text: in `lib3dparty/ImGuiColorTextEdit/dtl.h`, and here word for word:

```text
dtl -- Diff Template Library

In short, Diff Template Library is distributed under so called "BSD license",

Copyright (c) 2015 Tatsuhiko Kubo <cubicdaiya@gmail.com>
All rights reserved.

Redistribution and use in source and binary forms, with or without modification,
are permitted provided that the following conditions are met:

Redistributions of source code must retain the above copyright notice,
this list of conditions and the following disclaimer.

Redistributions in binary form must reproduce the above copyright notice,
this list of conditions and the following disclaimer in the documentation
and/or other materials provided with the distribution.

Neither the name of the authors nor the names of its contributors
may be used to endorse or promote products derived from this software
without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
"AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED
TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

## spdlog

<!-- license:spdlog -->
- Used for: logging; header-only, the standard library formats (fmt is not used).
- Licence: MIT.
- Source: `lib3dparty/spdlog`.
- Text: `licenses/spdlog/LICENSE` in a package.

## yaml-cpp

<!-- license:yaml-cpp -->
- Used for: reading YAML files (the engine and the editor).
- Licence: MIT.
- Source: `lib3dparty/yaml`.
- Text: `licenses/yaml-cpp/LICENSE` in a package.

## GLFW

<!-- license:glfw -->
- Used for: windows and input; linked into snk_engine.
- Licence: zlib/libpng.
- Source: `lib3dparty/glfw`.
- Text: `licenses/glfw/LICENSE.md` in a package.

## glad

<!-- license:glad -->
- Used for: OpenGL loader (`lib3dparty/glad`, generated by glad 0.1.34 for OpenGL 4.6 core).
- Licence: shipped as generated, without a licence file of its own (the owner's decision, #1705); glad 0.1.x puts what it
  generates under the public domain, WTFPL or CC0, at the user's choice (the README of the generator). The Khronos header it
  includes has its own licence, below.
- Source: `lib3dparty/glad`.
- Text: the generated source (`glad.c`, `glad/glad.h`) carries no licence text of its own, only the note of the generator.
  The Khronos header it includes is below.

## Khronos KHR/khrplatform.h

<!-- license:khronos-khrplatform -->
- Used for: part of glad: the platform header of the OpenGL headers.
- Licence: Khronos licence (MIT-style).
- Source: `lib3dparty/glad/KHR/khrplatform.h`.
- Text: in `lib3dparty/glad/KHR/khrplatform.h`, and here word for word:

```text
Copyright (c) 2008-2018 The Khronos Group Inc.

Permission is hereby granted, free of charge, to any person obtaining a
copy of this software and/or associated documentation files (the
"Materials"), to deal in the Materials without restriction, including
without limitation the rights to use, copy, modify, merge, publish,
distribute, sublicense, and/or sell copies of the Materials, and to
permit persons to whom the Materials are furnished to do so, subject to
the following conditions:

The above copyright notice and this permission notice shall be included
in all copies or substantial portions of the Materials.

THE MATERIALS ARE PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
MATERIALS OR THE USE OR OTHER DEALINGS IN THE MATERIALS.
```

## stb_image and stb_image_write

<!-- license:stb-image -->
- Used for: image loading and writing in the engine (`lib3dparty/stb_image`, v2.26).
- Licence: MIT or public domain (your choice).
- Source: `lib3dparty/stb_image/stb_image.h`.
- Text: in `lib3dparty/stb_image/stb_image.h`, and here word for word:

```text
This software is available under 2 licenses -- choose whichever you prefer.
------------------------------------------------------------------------------
ALTERNATIVE A - MIT License
Copyright (c) 2017 Sean Barrett
Permission is hereby granted, free of charge, to any person obtaining a copy of
this software and associated documentation files (the "Software"), to deal in
the Software without restriction, including without limitation the rights to
use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
of the Software, and to permit persons to whom the Software is furnished to do
so, subject to the following conditions:
The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.
THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
------------------------------------------------------------------------------
ALTERNATIVE B - Public Domain (www.unlicense.org)
This is free and unencumbered software released into the public domain.
Anyone is free to copy, modify, publish, use, compile, sell, or distribute this
software, either in source code form or as a compiled binary, for any purpose,
commercial or non-commercial, and by any means.
In jurisdictions that recognize copyright laws, the author or authors of this
software dedicate any and all copyright interest in the software to the public
domain. We make this dedication for the benefit of the public at large and to
the detriment of our heirs and successors. We intend this dedication to be an
overt act of relinquishment in perpetuity of all present and future rights to
this software under copyright law.
THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN
ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION
WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
------------------------------------------------------------------------------
*/
```

## Boost

<!-- license:boost -->
- Used for: json, asio, program_options, container, system, date_time, regex, context, coroutine, describe, mp11 and what they need; the headers are in the SDK. Boost.Test is used by the unit tests only and is not shipped.
- Licence: BSL-1.0.
- Source: `boost`.
- Text: `licenses/boost/LICENSE_1_0.txt` in a package.

## FreeType

<!-- license:freetype -->
- Used for: reading fonts and the SDF glyphs of the text (EPIC-68); the TrueType driver and the SDF renderers only.
- Licence: FTL (the FreeType License).
- Source: `lib3dparty/freetype`.
- Text: `licenses/freetype/FTL.TXT` in a package.

Portions of this software are copyright © 1996-2024 The FreeType Project (www.freetype.org). All rights reserved.

FreeType is used under the FreeType License (FTL), one of its two licences (the other is the GNU GPL v2, which is not used).
It is built without zlib, bzip2, libpng, HarfBuzz and Brotli, and with the TrueType driver and the SDF renderers only
(`core/font_rasterizer/ftconfig/snk_ftmodule.h`): the BDF and PCF code, which has its own MIT licence, is not linked.

## miniaudio

<!-- license:miniaudio -->
- Used for: the sound device and the mixer (EPIC-75); linked into snk_engine, without its file decoders.
- Licence: MIT-0 (MIT No Attribution; the public domain dedication is the alternative it offers).
- Source: `lib3dparty/miniaudio`.
- Text: `licenses/miniaudio/LICENSE` in a package.

## libogg

<!-- license:libogg -->
- Used for: the container of .ogg sound files (EPIC-75); linked into snk_engine.
- Licence: BSD-3-Clause.
- Source: `lib3dparty/ogg`, tag v1.3.6.
- Text: `licenses/libogg/COPYING` in a package.

## libvorbis

<!-- license:libvorbis -->
- Used for: decoding .ogg sound files (EPIC-75); linked into snk_engine, without `vorbisenc` and `vorbisfile`.
- Licence: BSD-3-Clause.
- Source: `lib3dparty/vorbis`, commit `a629068dc7fe8196cb21e351ebff8bf9fc215212`.
- Text: `licenses/libvorbis/COPYING` in a package.

It is a commit after 1.3.7, the last release, and not a tag: 1.3.7 crashes on a crafted file (an array on the stack whose size the
file sets), and this commit has the fix. It goes back to a tag when a release holds that commit (#1981).

## zstd

<!-- license:zstd -->
- Used for: compressing the resource pack of a packaged game (#2103); linked into snk_engine, without its programs and old formats; a
  packaged game has the decompression only.
- Licence: BSD-3-Clause (zstd offers GPL-2.0 as the alternative; this project uses it under the BSD licence).
- Source: `lib3dparty/zstd`, tag `v1.5.7`.
- Text: `licenses/zstd/LICENSE` in a package of the engine; below for a packaged game, which has only this file.

```text
BSD License

For Zstandard software

Copyright (c) Meta Platforms, Inc. and affiliates. All rights reserved.

Redistribution and use in source and binary forms, with or without modification,
are permitted provided that the following conditions are met:

 * Redistributions of source code must retain the above copyright notice, this
   list of conditions and the following disclaimer.

 * Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.

 * Neither the name Facebook, nor Meta, nor the names of its contributors may
   be used to endorse or promote products derived from this software without
   specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR
ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

## bc7enc and rgbcx (Richard Geldreich)

<!-- license:bc7enc -->
- Used for: compressing the textures of a packaged game to BC7 and BC5 (#2103); linked into the editor, never into a game.
- Licence: MIT or public domain (this project uses it under MIT). The part of the licence file about LodePNG is for a file that is not here.
- Source: `lib3dparty/bc7enc`, copied from https://github.com/richgel999/bc7enc_rdo, commit `b9438627eef73a1157e84201b6fa6eb2ffd6d9f0`.
- Text: `licenses/bc7enc/LICENSE` in a package.

## Noto Sans (Regular, Bold, Mono)

<!-- license:noto-sans -->
- Used for: the font of the editor and the default font of the text; used unmodified, not sold on its own.
- Licence: SIL OFL 1.1.
- Source: `core/res/fonts/OFL.txt`.
- Text: `licenses/noto-sans/OFL.txt` in a package.

Copyright 2022 The Noto Project Authors (https://github.com/notofonts/latin-greek-cyrillic). The Noto Sans files in `core/res/fonts` are licensed under the SIL Open Font License, Version 1.1. A copy also ships next to the fonts in `res_core/fonts`.

## Lucide icons font

<!-- license:lucide -->
- Used for: the icons of the editor (`core/res/fonts/lucide-icons.ttf`).
- Licence: ISC (and MIT for the part from Feather).
- Source: `core/res/fonts/lucide-LICENSE.txt`.
- Text: `licenses/lucide/lucide-LICENSE.txt` in a package.

## Sky of the engine (`core/res/skybox`)

<!-- license:skybox -->
- Used for: the six faces of the default sky cube map (`back`, `bottom`, `front`, `left`, `right`, `top` `.jpg`, #1705).
- Licence: CC0 1.0 (public domain); no licence text is needed.
- Source: "Kloofendal 48d Partly Cloudy (Pure Sky)" by Greg Zaal (original) and Jarod Guest (sky edits), Poly Haven,
  https://polyhaven.com/a/kloofendal_48d_partly_cloudy_puresky (licence: https://polyhaven.com/license). Made from its tonemapped
  8K JPG, cut into six 2048x2048 faces of the OpenGL cube map layout.
- Text: none.

## Open Asset Import Library (assimp)

<!-- license:assimp -->
- Used for: importing glTF/glb, OBJ and FBX (all formats in the release builds); in snk_model_import_assimp and snk_model_decoder.
- Licence: BSD-3-Clause.
- Source: `lib3dparty/assimp`.
- Text: `licenses/assimp/LICENSE` in a package.

## zlib (bundled in assimp)

<!-- license:assimp-zlib -->
- Used for: compression for assimp; ASSIMP_BUILD_ZLIB is on.
- Licence: zlib.
- Source: `lib3dparty/assimp/contrib/zlib`.
- Text: `licenses/assimp-zlib/LICENSE` in a package.

## poly2tri (bundled in assimp)

<!-- license:assimp-poly2tri -->
- Used for: polygon triangulation.
- Licence: BSD-3-Clause.
- Source: `lib3dparty/assimp/contrib/poly2tri`.
- Text: `licenses/assimp-poly2tri/LICENSE` in a package.

## Clipper (bundled in assimp)

<!-- license:assimp-clipper -->
- Used for: polygon clipping.
- Licence: BSL-1.0.
- Source: `lib3dparty/assimp/contrib/clipper`.
- Text: `licenses/assimp-clipper/License.txt` in a package.

## pugixml (bundled in assimp)

<!-- license:assimp-pugixml -->
- Used for: XML reading.
- Licence: MIT.
- Source: `lib3dparty/assimp/contrib/pugixml`.
- Text: `licenses/assimp-pugixml/readme.txt` in a package.

## UTF8-CPP (bundled in assimp)

<!-- license:assimp-utf8cpp -->
- Used for: UTF-8 handling.
- Licence: BSL-1.0.
- Source: `lib3dparty/assimp/contrib/utf8cpp`.
- Text: `licenses/assimp-utf8cpp/LICENSE` in a package.

## RapidJSON (bundled in assimp)

<!-- license:assimp-rapidjson -->
- Used for: JSON reading for glTF.
- Licence: MIT (and the licences of its parts, see the text).
- Source: `lib3dparty/assimp/contrib/rapidjson`.
- Text: `licenses/assimp-rapidjson/license.txt` in a package.

## OpenDDL Parser (bundled in assimp)

<!-- license:assimp-openddlparser -->
- Used for: OpenGEX; builds of all formats only.
- Licence: MIT.
- Source: `lib3dparty/assimp/contrib/openddlparser`.
- Text: `licenses/assimp-openddlparser/LICENSE` in a package.

## minizip unzip (bundled in assimp)

<!-- license:assimp-unzip -->
- Used for: ZIP reading; the text is in unzip.h.
- Licence: zlib-style.
- Source: `lib3dparty/assimp/contrib/unzip/unzip.h`.
- Text: in `lib3dparty/assimp/contrib/unzip/unzip.h`, and here word for word:

```text
       Copyright (C) 1998-2010 Gilles Vollant (minizip) ( http://www.winimage.com/zLibDll/minizip.html )

       Modifications of Unzip for Zip64
       Copyright (C) 2007-2008 Even Rouault

       Modifications for Zip64 support on both zip and unzip
       Copyright (C) 2009-2010 Mathias Svensson ( http://result42.com )

       For more info read MiniZip_info.txt

       ---------------------------------------------------------------------------------

      Condition of use and distribution are the same than zlib :

This software is provided 'as-is', without any express or implied
warranty.  In no event will the authors be held liable for any damages
arising from the use of this software.

Permission is granted to anyone to use this software for any purpose,
including commercial applications, and to alter it and redistribute it
freely, subject to the following restrictions:

1. The origin of this software must not be misrepresented; you must not
   claim that you wrote the original software. If you use this software
   in a product, an acknowledgment in the product documentation would be
   appreciated but is not required.
2. Altered source versions must be plainly marked as such, and must not be
   misrepresented as being the original software.
3. This notice may not be removed or altered from any source distribution.
```

## Open3DGC (bundled in assimp)

<!-- license:assimp-open3dgc -->
- Used for: compressed glTF meshes; builds of all formats only.
- Licence: MIT.
- Source: `lib3dparty/assimp/contrib/Open3DGC/o3dgcCommon.h`.
- Text: in `lib3dparty/assimp/contrib/Open3DGC/o3dgcCommon.h`, and here word for word:

```text
Copyright (c) 2013 Khaled Mammou - Advanced Micro Devices, Inc.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
```

## miniz (bundled in assimp, kuba--/zip)

<!-- license:assimp-miniz -->
- Used for: ZIP writing for the 3MF exporter; builds of all formats only.
- Licence: Unlicense (public domain).
- Source: `lib3dparty/assimp/contrib/zip/src/miniz.h`.
- Text: in `lib3dparty/assimp/contrib/zip/src/miniz.h`, and here word for word:

```text
This is free and unencumbered software released into the public domain.

Anyone is free to copy, modify, publish, use, compile, sell, or
distribute this software, either in source code form or as a compiled
binary, for any purpose, commercial or non-commercial, and by any
means.

In jurisdictions that recognize copyright laws, the author or authors
of this software dedicate any and all copyright interest in the
software to the public domain. We make this dedication for the benefit
of the public at large and to the detriment of our heirs and
successors. We intend this dedication to be an overt act of
relinquishment in perpetuity of all present and future rights to this
software under copyright law.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
IN NO EVENT SHALL THE AUTHORS BE LIABLE FOR ANY CLAIM, DAMAGES OR
OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
OTHER DEALINGS IN THE SOFTWARE.

For more information, please refer to <http://unlicense.org/>
```

## stb_image (bundled in assimp)

<!-- license:assimp-stb -->
- Used for: image decoding for embedded textures.
- Licence: MIT or public domain (your choice).
- Source: `lib3dparty/assimp/contrib/stb/stb_image.h`.
- Text: in `lib3dparty/assimp/contrib/stb/stb_image.h`, and here word for word:

```text
This software is available under 2 licenses -- choose whichever you prefer.
------------------------------------------------------------------------------
ALTERNATIVE A - MIT License
Copyright (c) 2017 Sean Barrett
Permission is hereby granted, free of charge, to any person obtaining a copy of
this software and associated documentation files (the "Software"), to deal in
the Software without restriction, including without limitation the rights to
use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
of the Software, and to permit persons to whom the Software is furnished to do
so, subject to the following conditions:
The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.
THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
------------------------------------------------------------------------------
ALTERNATIVE B - Public Domain (www.unlicense.org)
This is free and unencumbered software released into the public domain.
Anyone is free to copy, modify, publish, use, compile, sell, or distribute this
software, either in source code form or as a compiled binary, for any purpose,
commercial or non-commercial, and by any means.
In jurisdictions that recognize copyright laws, the author or authors of this
software dedicate any and all copyright interest in the software to the public
domain. We make this dedication for the benefit of the public at large and to
the detriment of our heirs and successors. We intend this dedication to be an
overt act of relinquishment in perpetuity of all present and future rights to
this software under copyright law.
THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN
ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION
WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
------------------------------------------------------------------------------
*/
```
