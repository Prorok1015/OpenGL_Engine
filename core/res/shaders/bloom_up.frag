#version 450 core

// One step up of the bloom (#2045): the smaller copy, blurred once more, over a larger one. `share`: how much of the larger one it
// replaces, the more the wider the glow. The last step has a `strength` instead and is added to the scene.
in vec2 texel;
flat in vec4 inputRect;
layout (location = 0) out vec4 frag;

SNK_TEX(1, 0) uniform sampler2D source;
SNK_UBO(1, 0) uniform PassParams { vec4 pass_params[16]; };

vec3 lightAt(vec2 offset)
{
    vec2 at = clamp(texel + offset, inputRect.xy + 0.5, inputRect.xy + inputRect.zw - 0.5);
    return texture(source, at / vec2(textureSize(source, 0))).rgb;
}

void main()
{
    vec3 light = lightAt(vec2(0.0)) * 4.0;
    light += (lightAt(vec2(-1.0, 0.0)) + lightAt(vec2(1.0, 0.0)) + lightAt(vec2(0.0, -1.0)) + lightAt(vec2(0.0, 1.0))) * 2.0;
    light += lightAt(vec2(-1.0, -1.0)) + lightAt(vec2(1.0, -1.0)) + lightAt(vec2(-1.0, 1.0)) + lightAt(vec2(1.0, 1.0));
    light /= 16.0;
#ifdef PASS_PARAM_strength
    frag = vec4(light * pass_params[PASS_PARAM_strength].x, 0.0);
#else
    frag = vec4(light, pass_params[PASS_PARAM_share].x);
#endif
}
