#version 450 core
#include "snk_common.glsl"
#include "per_draw_lib.glsl"

in vec2 vAt;
// The margin of the quad around the line, as a part of each side: room for the edge to fade in.
flat in vec2 vPad;

// How much of the pixel the line covers: a ramp one pixel wide at each edge.
float coverage()
{
    vec2 inside = vec2(min(vAt.x, 1.0 - vAt.x) - vPad.x, 0.5 - vPad.y - abs(vAt.y));
    vec2 pixels = inside / max(fwidth(vAt), vec2(1e-6));
    return clamp(min(pixels.x, pixels.y) + 0.5, 0.0, 1.0);
}

vec4 lineColor()
{
    vec4 tint = drawTint();
    return vec4(tint.rgb * tint.a, tint.a) * coverage();
}

#if defined(UI_PASS) || defined(OPAQUE)

out vec4 fragColor;

void main()
{
    fragColor = lineColor();
}

#else

layout (location = 0) out vec4 fragColor;
layout (location = 1) out float fragWeight;

void main()
{
    vec4 color = lineColor();
    fragColor = color * snkOitWeight(color, gl_FragCoord.z);
    fragWeight = color.a;
}

#endif
