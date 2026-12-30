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
    vec3 normal = normalize(snkNormal(texture(normalTxm, samplerUv(2, PS.UV))));
    return normalize(PS.TBN * normal);
#else
    return normalize(PS.Normal);
#endif
}

void main()
{    
    vec3 norm = getNormalVector();
    vec4 result = calculatePhongModel(norm, getMaterialColor(PS.UV), getMaterialSpecular(PS.UV), PS.FragPos);
#if defined(ALPHA_SPLIT)
    // The material's alpha, as in mix_opaque_trans_scene.frag (#2071).
    result.a = getMaterialColor(PS.UV).a;
    if (result.a < 1.0) {
        discard;
    }
#elif defined(ALPHA_TEST)
    if (result.a < matAlphaCutoff()) {
        discard;
    }
#endif
}