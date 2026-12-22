#version 450 core
layout (location = 0) in vec3 aPos;

#include "snk_common.glsl"
#include "per_draw_lib.glsl"
#include "ui_lib.glsl"

out vec2 vUv;

void main()
{
    vec2 cell = nineSliceCell(aPos);
    vec2 place = nineSlice(cell, objSlice);
    vec2 uv = nineSlice(cell, objSliceUv);
    // A picture's top row is at v = 1.
    vUv = samplerUv(0, vec2(uv.x, 1.0 - uv.y));
    gl_Position = projection * view * world * vec4(place.x, -place.y, 0.0, 1.0);
}
