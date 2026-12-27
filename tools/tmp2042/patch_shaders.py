#!/usr/bin/env python3
"""Temporary (#2042): the engine's shaders with light computed in linear colour. Prototype for pictures only.

patch_shaders.py MODE, from the repository root; MODE: clamp | neutral | aces.
Colours are decoded in the shader and the picture is encoded where a material writes it, so transparency still blends
in display space, unlike the real thing.
"""
import pathlib
import sys

shaders = pathlib.Path('core/res/shaders')
tonemaps = {
    'clamp': 'return c;',
    # Khronos PBR Neutral without its Fresnel offset: colours up to 0.8 stay as they are.
    'neutral': '''float peak = max(c.r, max(c.g, c.b));
    if (peak <= 0.8) return c;
    float d = 0.2;
    float squeezed = 1.0 - d * d / (peak + d - 0.8);
    c *= squeezed / peak;
    float white = 1.0 - 1.0 / (0.15 * (peak - squeezed) + 1.0);
    return mix(c, vec3(squeezed), white);''',
    # Narkowicz's fit.
    'aces': 'return clamp((c * (2.51 * c + 0.03)) / (c * (2.43 * c + 0.59) + 0.14), 0.0, 1.0);',
}
library = '''
vec3 protoDecode(vec3 c)
{
    c = max(c, vec3(0.0));
    return mix(pow((c + 0.055) / 1.055, vec3(2.4)), c / 12.92, lessThanEqual(c, vec3(0.04045)));
}
vec4 protoDecode(vec4 c) { return vec4(protoDecode(c.rgb), c.a); }
vec3 protoTonemap(vec3 c)
{
    %s
}
vec3 protoEncode(vec3 c)
{
    c = clamp(protoTonemap(max(c, vec3(0.0))), 0.0, 1.0);
    return mix(1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, c * 12.92, lessThanEqual(c, vec3(0.0031308)));
}
''' % tonemaps[sys.argv[1]]


def edit(name, pairs):
    path = shaders / name
    text = path.read_text()
    for old, new in pairs:
        if text.count(old) != 1:
            sys.exit(f'{name}: {text.count(old)} of {old!r}')
        text = text.replace(old, new)
    path.write_text(text)


edit('phong_model_lib.frag', [
    ('#include "per_draw_lib.glsl"\n', '#include "per_draw_lib.glsl"\n' + library),
    ('vec4 color = texture(diffuseTxm, samplerUv(0, uv));', 'vec4 color = protoDecode(texture(diffuseTxm, samplerUv(0, uv)));'),
    ('color *= param_albedo();', 'color *= protoDecode(param_albedo());'),
    ('return color * drawTint();', 'return color * protoDecode(drawTint());'),
    ('return matDiffuse() * drawTint();', 'return protoDecode(matDiffuse()) * protoDecode(drawTint());'),
    ('return texture(specularTxm, samplerUv(1, uv));', 'return protoDecode(texture(specularTxm, samplerUv(1, uv)));'),
    ('vec4 ambientColor  = light.ambient  *', 'vec4 ambientColor  = protoDecode(light.ambient)  *'),
    ('vec4 diffuseColor  = light.diffuse  *', 'vec4 diffuseColor  = protoDecode(light.diffuse)  *'),
    ('vec4 specularColor = light.specular *', 'vec4 specularColor = protoDecode(light.specular) *'),
    ('vec3(dirlights[i].ambient * materialColor)', 'vec3(protoDecode(dirlights[i].ambient) * materialColor)'),
    ('return pow(result + vec4(objectEmissive.rgb, 0), gamma);', 'return vec4(protoEncode(result.rgb + protoDecode(objectEmissive.rgb)), result.a);'),
])
edit('unlit.frag', [
    ('vec4 result = getMaterialColor(PS.UV) + vec4(matEmissive().rgb, 0.0);',
     'vec4 result = getMaterialColor(PS.UV);\n    result.rgb = protoEncode(result.rgb + protoDecode(matEmissive().rgb));'),
])
edit('sky.frag', [
    ('out vec4 fragColor;\n', 'out vec4 fragColor;\n' + library),
    ('fragColor = texture(diffuse, TexCoords);', 'fragColor = texture(diffuse, TexCoords);\n    fragColor.rgb = protoEncode(protoDecode(fragColor.rgb));'),
])
