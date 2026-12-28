#version 450 core
#include "snk_common.glsl"
#include "per_draw_lib.glsl"
#include "ui_lib.glsl"

SNK_TEX(2, 0) uniform sampler2D image;

in vec2 vUv;

#if defined(UI_PASS) || defined(OPAQUE)

out vec4 fragColor;

void main()
{
    fragColor = uiColor(texture(image, samplerUv(0, vUv)));
}

#else

layout (location = 0) out vec4 fragColor;
layout (location = 1) out float fragWeight;

// The outputs of the weighted 3D transparency (mix_opaque_trans_scene.frag), for a premultiplied colour.
void main()
{
    vec4 color = uiColor(texture(image, samplerUv(0, vUv)));
    fragColor = color * snkOitWeight(color, gl_FragCoord.z);
    fragWeight = color.a;
}

#endif
