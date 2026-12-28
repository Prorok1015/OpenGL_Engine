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

out vec4 fragColor;

void main()
{    
    vec3 norm = getNormalVector();
#ifdef USE_NORMAL_MAP
    vec3 surfaceNorm = PS.TBN[2];
#else
    vec3 surfaceNorm = PS.Normal;
#endif
    vec4 result = calculatePhongModel(norm, surfaceNorm, getMaterialColor(PS.UV), getMaterialSpecular(PS.UV), PS.FragPos);
#ifdef ALPHA_TEST
    if (result.a < matAlphaCutoff()) {
        discard;
    }
#endif
    if (linearView > 0.5) {
        // The view lies over those below it by its alpha: what is opaque hides them.
        result.a = 1.0;
    }
    fragColor = result;
}