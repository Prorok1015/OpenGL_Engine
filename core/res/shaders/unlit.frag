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
    if (linearView > 0.5) {
        // The view lies over those below it by its alpha: what is opaque hides them.
        result.a = 1.0;
    }
    fragColor = result;
}
