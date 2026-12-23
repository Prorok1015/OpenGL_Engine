#version 450 core

#include "snk_common.glsl"
#include "per_draw_lib.glsl"

// The mode is TEXT_CUTOUT of the cutout's shader desc, not the engine's ALPHA_TEST: the material compiler adds that one
// to every material with an alpha_cutoff above 0, which is the default.

// The distance field of the glyph atlas: 0.5 is the outline (EPIC-68 section 4.6). Each draw of a text brings its page.
SNK_TEX(2, 0) uniform sampler2D atlas;

in vec2 vUv;
in vec4 vColor;

float coverage()
{
    float d = texture(atlas, samplerUv(0, vUv)).r;
    // Half a screen pixel on each side of the outline, at any slant and scale.
    float w = max(0.5 * fwidth(d), 1e-4);
    return smoothstep(0.5 - w, 0.5 + w, d);
}

#if defined(UI_PASS)

out vec4 fragColor;

// The UI pipeline blends ONE, ONE_MINUS_SRC_ALPHA: one premultiplied output without the weight of the 3D transparency.
void main()
{
#ifdef TEXT_CUTOUT
    if (coverage() < 0.5) {
        discard;
    }
    fragColor = vec4(vColor.rgb, 1.0);
#else
    fragColor = vColor * coverage();
#endif
}

#elif defined(DEPTH_ONLY)

void main()
{
    if (coverage() < 0.5) {
        discard;
    }
}

#elif defined(TEXT_CUTOUT)

out vec4 fragColor;

// A cutout's vertex colour is whole under a full alpha, not premultiplied.
void main()
{
    if (coverage() < 0.5) {
        discard;
    }
    fragColor = vec4(vColor.rgb, 1.0);
}

#elif defined(OPAQUE)

out vec4 fragColor;

// Premultiplied, as the vertex colour is.
void main()
{
    fragColor = vColor * coverage();
}

#else

layout (location = 0) out vec4 fragColor;
layout (location = 1) out float fragWeight;

void main()
{
    vec4 color = vColor * coverage();
    float weight = clamp(pow(min(1.0, color.a * 10.0) + 0.01, 3.0) * 1e8 *
                         pow(1.0 - gl_FragCoord.z * 0.9, 3.0), 1e-2, 3e3);
    fragColor = color * weight;
    fragWeight = color.a;
}

#endif
