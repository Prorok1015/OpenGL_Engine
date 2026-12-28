#version 450 core
// The vertex of the frame's vertex stream (rnd::stream_vertex): the places of a particle's corners in the world.
layout (location = 0) in vec3 aPos;
layout (location = 1) in vec2 aUv;
layout (location = 2) in vec4 aColor;

#include "snk_common.glsl"

out vec2 vUv;
out vec4 vColor;

void main()
{
    vUv = aUv;
    // Decoded before the soft edge of the dot takes its share, so a linear view keeps the edge.
    vColor = viewColorPremultiplied(aColor);
    // The emitter's glow: more light than white, which only a linear view has room for.
    if (linearView > 0.5) vColor.rgb *= objTint.rgb;
    gl_Position = projection * view * world * vec4(aPos, 1.0);
}
