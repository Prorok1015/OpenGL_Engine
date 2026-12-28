#version 450 core

// One step down of the bloom (#2045): a copy of the input half as large, blurred. The step that has a threshold keeps only the
// light above it.
in vec2 texel;
flat in vec4 inputRect;
layout (location = 0) out vec4 frag;

SNK_TEX(1, 0) uniform sampler2D source;
#ifdef PASS_PARAM_threshold
SNK_UBO(1, 0) uniform PassParams { vec4 pass_params[16]; };
#endif

vec3 lightAt(vec2 offset)
{
    // Past the rectangle lies the picture of another view.
    vec2 at = clamp(texel + offset, inputRect.xy + 0.5, inputRect.xy + inputRect.zw - 0.5);
    vec3 color = texture(source, at / vec2(textureSize(source, 0))).rgb;
#ifdef PASS_PARAM_threshold
    // One broken pixel of someone's shader would spread over half the picture. clamp() of no number is undefined.
    color = mix(color, vec3(0.0), bvec3(isnan(color.r) || isinf(color.r), isnan(color.g) || isinf(color.g), isnan(color.b) || isinf(color.b)));
#endif
    return clamp(color, 0.0, 65504.0);
}

// rgb: the light of a box above the threshold, a: its weight. One very bright pixel weighs little, or it would flicker as it moves.
vec4 kept(vec3 color, float weight)
{
#ifdef PASS_PARAM_threshold
    float peak = max(color.r, max(color.g, color.b));
    float above = max(peak - pass_params[PASS_PARAM_threshold].x, 0.0);
    // Rises from nothing smoothly: a surface that gets a little brighter does not light up at once.
    color *= above * above / ((above + pass_params[PASS_PARAM_softness].x) * max(peak, 1e-4) + 1e-6);
    weight /= 1.0 + max(color.r, max(color.g, color.b));
#endif
    return vec4(color * weight, weight);
}

void main()
{
    vec3 inner = lightAt(vec2(-1.0, -1.0)) + lightAt(vec2(1.0, -1.0)) + lightAt(vec2(-1.0, 1.0)) + lightAt(vec2(1.0, 1.0));
    vec3 middle = lightAt(vec2(0.0));
    vec3 left = lightAt(vec2(-2.0, 0.0));
    vec3 right = lightAt(vec2(2.0, 0.0));
    vec3 below = lightAt(vec2(0.0, -2.0));
    vec3 above = lightAt(vec2(0.0, 2.0));

    vec4 sum = kept(inner * 0.25, 0.5);
    sum += kept((lightAt(vec2(-2.0, -2.0)) + left + below + middle) * 0.25, 0.125);
    sum += kept((lightAt(vec2(2.0, -2.0)) + right + below + middle) * 0.25, 0.125);
    sum += kept((lightAt(vec2(-2.0, 2.0)) + left + above + middle) * 0.25, 0.125);
    sum += kept((lightAt(vec2(2.0, 2.0)) + right + above + middle) * 0.25, 0.125);
    frag = vec4(sum.rgb / sum.a, 1.0);
}
