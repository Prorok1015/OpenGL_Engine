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
        vec4 color = vec4(result.rgb * result.a, result.a);

        // store pixel color accumulation
        fragColor = color * snkOitWeight(color, gl_FragCoord.z);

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