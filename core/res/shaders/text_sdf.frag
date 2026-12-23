#version 450 core

#include "snk_common.glsl"
#include "per_draw_lib.glsl"

// The mode is TEXT_CUTOUT of the cutout's shader desc, not the engine's ALPHA_TEST: the material compiler adds that one
// to every material with an alpha_cutoff above 0, which is the default.

// The distance field of the glyph atlas: 0.5 is the outline (EPIC-68 section 4.6). Each draw of a text brings its page.
SNK_TEX(2, 0) uniform sampler2D atlas;

in vec2 vUv;
in vec4 vColor;

#include "text_effects_lib.glsl"

// rnd::sdf_spread_px. Not objSlice.z: a text without effects has a zero there.
const float TEXT_SPREAD_PX = 6.0;
const float TEXT_FIELD_PER_TEXEL = 0.5 / TEXT_SPREAD_PX;

// Half a screen pixel across the edge, in the units of the field; `texel` is the place on the page. The size comes from
// the page: the field changes by nothing between two pixels on both sides of a thin stroke, which then lost its edges.
// The field gives only the direction, for a slanted plane has pixels longer one way than the other.
float lettersHalfPixel(float d, vec2 texel)
{
    vec2 across = dFdx(texel);
    vec2 down = dFdy(texel);
    vec2 slope = vec2(dFdx(d), dFdy(d));
    float steepness = length(slope);
    float area = abs(across.x * down.y - across.y * down.x);
    float texels = sqrt(area);
    if (area > 0.0 && steepness > 0.25 * TEXT_FIELD_PER_TEXEL * texels) {
        vec2 onPage = vec2(down.y * slope.x - across.y * slope.y, across.x * slope.y - down.x * slope.x);
        texels = area * steepness / length(onPage);
    }
    // Past half of the range a place without a letter would be covered in part.
    return clamp(0.5 * texels * TEXT_FIELD_PER_TEXEL, 1e-4, 0.5);
}

float lettersCoverage()
{
    vec2 uv = samplerUv(0, vUv);
    float d = texture(atlas, uv).r;
    float w = lettersHalfPixel(d, uv * vec2(textureSize(atlas, 0)));
    return smoothstep(0.5 - w, 0.5 + w, d);
}

// The coverage of one layer.
float coverage(int layer)
{
    if (layer == TEXT_LETTERS) {
        return lettersCoverage();
    }
    vec2 uv = samplerUv(0, vUv);
    float w = textHalfPixel(uv * vec2(textureSize(atlas, 0)));
    if (layer == TEXT_SHADOW) {
        return shadowCoverage(texture(atlas, uv - textShadowOffset()).r, w);
    }
    float d = texture(atlas, uv).r;
    return layer == TEXT_GLOW ? glowCoverage(d) : outlineCoverage(d, w);
}

// Premultiplied, as the vertex colour is.
vec4 textColor()
{
    int layer = textLayer();
    if (layer == TEXT_LETTERS) {
        return vColor * lettersCoverage();
    }
    if (layer != TEXT_ALL) {
        return textLayerColor(layer) * coverage(layer);
    }
    vec4 color = textLayerColor(TEXT_SHADOW) * coverage(TEXT_SHADOW);
    color = textOver(textLayerColor(TEXT_GLOW) * coverage(TEXT_GLOW), color);
    color = textOver(textLayerColor(TEXT_OUTLINE) * coverage(TEXT_OUTLINE), color);
    return textOver(vColor * lettersCoverage(), color);
}

// A cutout's colours are whole under a full alpha, not premultiplied.
vec4 cutoutColor()
{
    int layer = textLayer();
    if (coverage(layer) < 0.5) {
        discard;
    }
    return vec4(layer == TEXT_LETTERS ? vColor.rgb : textLayerColor(layer).rgb, 1.0);
}

#if defined(UI_PASS)

out vec4 fragColor;

// The UI pipeline blends ONE, ONE_MINUS_SRC_ALPHA: one premultiplied output without the weight of the 3D transparency.
void main()
{
#ifdef TEXT_CUTOUT
    fragColor = cutoutColor();
#else
    fragColor = textColor();
#endif
}

#elif defined(DEPTH_ONLY)

void main()
{
    if (coverage(textLayer()) < 0.5) {
        discard;
    }
}

#elif defined(TEXT_CUTOUT)

out vec4 fragColor;

void main()
{
    fragColor = cutoutColor();
}

#elif defined(OPAQUE)

out vec4 fragColor;

void main()
{
    fragColor = textColor();
}

#else

layout (location = 0) out vec4 fragColor;
layout (location = 1) out float fragWeight;

void main()
{
    vec4 color = textColor();
    float weight = clamp(pow(min(1.0, color.a * 10.0) + 0.01, 3.0) * 1e8 *
                         pow(1.0 - gl_FragCoord.z * 0.9, 3.0), 1e-2, 3e3);
    fragColor = color * weight;
    fragWeight = color.a;
}

#endif
