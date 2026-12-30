#version 450 core
layout (location = 0) in vec3 aPos;

#include "snk_common.glsl"
#include "per_draw_lib.glsl"

// vAt: x 0..1 along the quad, y -0.5..0.5 across it. vLocal: from the segment's start, x along it, y up, in UI units.
out vec2 vAt;
out vec2 vLocal;
flat out vec2 vPad;
flat out vec4 vCuts;
flat out float vLength;

// objSlice: the quad's size, how far it reaches past the segment, the margin of that; objSliceUv.x: the segment's length;
// objUvRect: the normals of the cuts at its two ends, zero for an end with no cut.
void main()
{
    vAt = vec2(aPos.x, -aPos.y - 0.5);
    vLocal = aPos.xy * objSlice.xy + vec2(-objSlice.z, objSlice.z);
    vPad = objSlice.w / objSlice.xy;
    vCuts = objUvRect;
    vLength = objSliceUv.x;
    gl_Position = projection * view * world * vec4(aPos.x, aPos.y, 0.0, 1.0);
}
