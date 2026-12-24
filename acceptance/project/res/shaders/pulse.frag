#version 450 core

#include "pipline_struct_lib.glsl"
#include "phong_model_lib.frag"

in PiplineStruct PS;

out vec4 fragColor;

void main()
{
    vec4 lit = calculatePhongModel(normalize(PS.Normal), getMaterialColor(PS.UV), getMaterialSpecular(PS.UV), PS.FragPos);
    float brightness = 0.7 + 0.3 * sin(time * 3.0);
    fragColor = vec4(lit.rgb * brightness, lit.a);
}
