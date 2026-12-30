#version 450 core
layout (location = 0) in vec3 aPos;

#include "snk_common.glsl"
#include "per_draw_lib.glsl"

// x: 0..1 along the quad, y: -0.5..0.5 across it.
out vec2 vAt;
flat out vec2 vPad;

void main()
{
    vAt = vec2(aPos.x, -aPos.y - 0.5);
    vPad = objSlice.xy;
    gl_Position = projection * view * world * vec4(aPos.x, aPos.y, 0.0, 1.0);
}
