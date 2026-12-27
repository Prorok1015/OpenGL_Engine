#version 450 core

#include "pipline_struct_lib.glsl"
#include "phong_model_lib.frag"

in PiplineStruct PS;

out vec4 fragColor;

void main()
{
    vec4 result = getMaterialColor(PS.UV) + vec4(matEmissive().rgb, 0.0);
#ifdef ALPHA_TEST
    if (result.a < matAlphaCutoff()) {
        discard;
    }
#endif
    fragColor = result;
}
