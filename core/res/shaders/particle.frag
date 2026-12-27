#version 450 core
#include "snk_common.glsl"
#include "per_draw_lib.glsl"

#ifdef PARTICLE_TEXTURE
SNK_TEX(2, 0) uniform sampler2D image;
#endif

in vec2 vUv;
in vec4 vColor;

// The particle's colour, premultiplied: of a round dot with a soft edge, or of the emitter's picture (straight alpha).
vec4 particleColor()
{
#ifdef PARTICLE_TEXTURE
    vec4 texel = texture(image, samplerUv(0, vUv));
    return vColor * vec4(texel.rgb * texel.a, texel.a);
#else
    return vColor * (1.0 - smoothstep(0.7, 1.0, length(vUv * 2.0 - 1.0)));
#endif
}

#if defined(UI_PASS) || defined(OPAQUE) || defined(ADDITIVE_PASS)

out vec4 fragColor;

void main()
{
    fragColor = particleColor();
}

#else

layout (location = 0) out vec4 fragColor;
layout (location = 1) out float fragWeight;

// The outputs of the weighted 3D transparency (mix_opaque_trans_scene.frag), for a premultiplied colour.
void main()
{
    vec4 color = particleColor();
    float weight = clamp(pow(min(1.0, color.a * 10.0) + 0.01, 3.0) * 1e8 *
                         pow(1.0 - gl_FragCoord.z * 0.9, 3.0), 1e-2, 3e3);
    fragColor = color * weight;
    fragWeight = color.a;
}

#endif
