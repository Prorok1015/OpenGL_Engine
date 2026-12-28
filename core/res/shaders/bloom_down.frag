#version 450 core

// One step down of the bloom (#2045): a smaller copy of the input, blurred: half as large, and in the step that has a
// threshold as large as its target is. That one keeps only the light above the threshold.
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

// The input around `at`, blurred for one pixel twice as large as `reach`.
vec4 blurred(vec2 at, vec2 reach)
{
    vec3 inner = lightAt(at + vec2(-1.0, -1.0) * reach) + lightAt(at + vec2(1.0, -1.0) * reach)
        + lightAt(at + vec2(-1.0, 1.0) * reach) + lightAt(at + reach);
    vec3 middle = lightAt(at);
    vec3 left = lightAt(at + vec2(-2.0, 0.0) * reach);
    vec3 right = lightAt(at + vec2(2.0, 0.0) * reach);
    vec3 below = lightAt(at + vec2(0.0, -2.0) * reach);
    vec3 above = lightAt(at + vec2(0.0, 2.0) * reach);

    vec4 sum = kept(inner * 0.25, 0.5);
    sum += kept((lightAt(at + vec2(-2.0, -2.0) * reach) + left + below + middle) * 0.25, 0.125);
    sum += kept((lightAt(at + vec2(2.0, -2.0) * reach) + right + below + middle) * 0.25, 0.125);
    sum += kept((lightAt(at + vec2(-2.0, 2.0) * reach) + left + above + middle) * 0.25, 0.125);
    sum += kept((lightAt(at + vec2(2.0, 2.0) * reach) + right + above + middle) * 0.25, 0.125);
    return vec4(sum.rgb / sum.a, 1.0);
}

void main()
{
#ifdef PASS_PARAM_threshold
    // The first copy has the same rows in any window. Of a picture more than twice as large each pixel is the mean of several
    // blurred parts: samples farther apart would miss small sparks, and they would flicker as they move.
    vec2 texelsPerPixel = round(vec2(abs(dFdx(texel.x)), abs(dFdy(texel.y))) * 64.0) / 64.0;
    ivec2 parts = max(ivec2(ceil(texelsPerPixel * 0.5)), ivec2(1));
    vec2 part = texelsPerPixel / vec2(parts);
    vec4 sum = vec4(0.0);
    for (int y = 0; y < parts.y; ++y) {
        for (int x = 0; x < parts.x; ++x) {
            sum += blurred((vec2(x, y) + 0.5) * part - texelsPerPixel * 0.5, part * 0.5);
        }
    }
    frag = sum / float(parts.x * parts.y);
#else
    frag = blurred(vec2(0.0), vec2(1.0));
#endif
}
