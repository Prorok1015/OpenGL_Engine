#version 450 core

#include "pipline_struct_lib.glsl"
#include "pbr_lib.glsl"

in PiplineStruct PS;

#if defined(DEPTH_ONLY)

void main()
{
#if defined(ALPHA_SPLIT)
    if (pbrBaseColor(PS.UV).a < 1.0) {
        discard;
    }
#elif defined(ALPHA_TEST)
    if (pbrBaseColor(PS.UV).a < param_alpha_cutoff()) {
        discard;
    }
#endif
}

#else

#if defined(ALPHA_SPLIT) && !defined(OPAQUE)
#define PBR_TRANSPARENT
layout (location = 0) out vec4 fragColor;
layout (location = 1) out float fragWeight;
#else
out vec4 fragColor;
#endif

vec3 surfaceNormal()
{
#ifdef USE_NORMAL_MAP
    return PS.TBN[2];
#else
    return PS.Normal;
#endif
}

vec3 shadingNormal()
{
#ifdef USE_NORMAL_MAP
    vec3 normal = texture(normalTxm, samplerUv(2, PS.UV)).rgb * 2.0 - 1.0;
    normal.xy *= param_normal_scale();
    return normalize(PS.TBN * normal);
#else
    return normalize(PS.Normal);
#endif
}

void main()
{
    vec4 base = pbrBaseColor(PS.UV);
    PbrSurface surface = pbrSurface(base.rgb, shadingNormal(), PS.UV);
    vec3 color = pbrShade(surface, surfaceNormal(), PS.FragPos) + pbrEmissive(PS.UV);
    // After every map and fwidth above: past a discard the derivatives of its neighbours are undefined.
#if defined(PBR_TRANSPARENT)
    if (base.a >= 1.0) {
        discard;
    }
#elif defined(ALPHA_SPLIT)
    if (base.a < 1.0) {
        discard;
    }
#elif defined(ALPHA_TEST)
    if (base.a < param_alpha_cutoff()) {
        discard;
    }
#endif
#if defined(PBR_TRANSPARENT)
    vec4 covered = vec4(color * base.a, base.a);
    fragColor = covered * snkOitWeight(covered, gl_FragCoord.z);
    fragWeight = base.a;
#else
    fragColor = vec4(color, 1.0);
#endif
}

#endif
