#version 450 core

#include "pipline_struct_lib.glsl"
#include "phong_model_lib.frag"

in PiplineStruct PS;

#ifdef USE_NORMAL_MAP
SNK_TEX(2, 2) uniform sampler2D normalTxm;
#endif

vec3 getNormalVector()
{
#ifdef USE_NORMAL_MAP
    vec3 normal = texture(normalTxm, samplerUv(2, PS.UV)).rgb;
    normal = normalize(normal * 2.0 - 1.0); // from [0, 1] to [-1, 1]
    return normalize(PS.TBN * normal);
#else
    return normalize(PS.Normal);
#endif
}
#ifdef OPAQUE
out vec4 fragColor;
#else
layout (location = 0) out vec4 fragColor;
layout (location = 1) out float fragWeight;
#endif

void main()
{    
    vec3 norm = getNormalVector();
#ifdef USE_NORMAL_MAP
    vec3 surfaceNorm = PS.TBN[2];
#else
    vec3 surfaceNorm = PS.Normal;
#endif
    vec4 result = calculatePhongModel(norm, surfaceNorm, getMaterialColor(PS.UV), getMaterialSpecular(PS.UV), PS.FragPos);
    // Light changes the colour alone: the material's alpha says what is seen through, as in z_prepass.frag (#2071).
    result.a = getMaterialColor(PS.UV).a;
    if (result.a < 1.0) {
#ifndef OPAQUE
        // Bright light times the weight below leaves the range of accum (RGBA16F), and the surface would turn white.
        vec4 color = vec4(min(result.rgb, vec3(16.0)), result.a);
        // weight function
        float weight = clamp(pow(min(1.0, color.a * 10.0) + 0.01, 3.0) * 1e8 * 
                             pow(1.0 - gl_FragCoord.z * 0.9, 3.0), 1e-2, 3e3);

        // store pixel color accumulation
        fragColor = vec4(color.rgb * color.a, color.a) * weight;

        // store pixel revealage threshold
        fragWeight = color.a;
#else
       discard;
#endif
    } else {
#ifndef OPAQUE
        discard;
#else
        fragColor = result;
#endif
    }
}