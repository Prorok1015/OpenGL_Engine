#version 450 core
// The vertex of the frame's vertex stream (rnd::stream_vertex).
layout (location = 0) in vec3 aPos;
layout (location = 1) in vec2 aUv;
layout (location = 2) in vec4 aColor;

#include "snk_common.glsl"

out vec2 vUv;
out vec4 vColor;

void main()
{
    vUv = aUv;
    vColor = viewColorPremultiplied(aColor);
    gl_Position = projection * view * world * vec4(aPos, 1.0);
}
