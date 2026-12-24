#version 450 core

in vec2 vUv;
in vec4 vColor;
layout (location = 0) out vec4 frag;

// The distance field of the glyph atlas: 0.5 is the edge of a letter.
SNK_TEX(1, 0) uniform sampler2D atlas;

// 0.5 / rnd::sdf_spread_px.
const float FIELD_PER_TEXEL = 0.5 / 6.0;

void main()
{
    // A label is square to the screen, so one number says how many texels a pixel is.
    float pixel = length(dFdx(vUv) * vec2(textureSize(atlas, 0))) * FIELD_PER_TEXEL;
    float d = texture(atlas, vUv).r;
    float letter = smoothstep(0.5 - 0.5 * pixel, 0.5 + 0.5 * pixel, d);
    // A dark edge of a pixel: the label is read on any background.
    float edge = smoothstep(0.5 - 1.5 * pixel, 0.5 - 0.5 * pixel, d);
    frag = vec4(vColor.rgb * letter, max(letter, edge)) * vColor.a;
}
