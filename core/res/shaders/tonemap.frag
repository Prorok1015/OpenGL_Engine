#version 450 core

// The last step of a linear pipeline (EPIC-86 section 7): the light of `scene` squeezed into what a screen shows, in sRGB.
// Its params: exposure, curve (0 none, 1 neutral, 2 aces), write_depth for a view of the window, which has a depth of its own.
in vec2 texel;
layout (location = 0) out vec4 frag;

SNK_UBO(1, 0) uniform PassParams { vec4 pass_params[16]; };
SNK_TEX(1, 0) uniform sampler2D scene;
#ifdef PASS_PARAM_write_depth
SNK_TEX(1, 1) uniform sampler2D sceneDepth;
#endif

// Khronos PBR Neutral without its Fresnel offset: a colour up to 0.8 stays as it is.
vec3 neutral(vec3 color)
{
    const float start = 0.8;
    float peak = max(color.r, max(color.g, color.b));
    if (peak <= start) return color;
    float range = 1.0 - start;
    float squeezed = 1.0 - range * range / (peak + range - start);
    float white = 1.0 - 1.0 / (0.15 * (peak - squeezed) + 1.0);
    return mix(color * (squeezed / peak), vec3(squeezed), white);
}

// Narkowicz's fit.
vec3 aces(vec3 color)
{
    return color * (2.51 * color + 0.03) / (color * (2.43 * color + 0.59) + 0.14);
}

vec3 encode(vec3 color)
{
    return mix(1.055 * pow(color, vec3(1.0 / 2.4)) - 0.055, color * 12.92, lessThanEqual(color, vec3(0.0031308)));
}

// A colour of light as the screen shows it: exposed, squeezed by the curve, in sRGB.
vec3 shown(vec3 light)
{
    // Bounded: a curve makes black of an infinity.
    vec3 color = min(max(light, vec3(0.0)) * pass_params[PASS_PARAM_exposure].x, vec3(1e4));
    float curve = pass_params[PASS_PARAM_curve].x;
    if (curve > 1.5) color = aces(color);
    else if (curve > 0.5) color = neutral(color);
    return encode(clamp(color, 0.0, 1.0));
}

void main()
{
    ivec2 at = ivec2(texel);
    vec4 lit = texelFetch(scene, at, 0);
    float alpha = clamp(lit.a, 0.0, 1.0);
#ifdef LINEAR_OUTPUT
    // A monitor in a linear scene shows it: the view of that scene has the curve.
    frag = vec4(min(max(lit.rgb, vec3(0.0)), vec3(1e4)), alpha);
#else
    // The scene holds colours times their alpha, the curves are of the colour itself. More light than the alpha allows was added
    // over the picture (sparks in thin smoke): divided by that alpha it would be lost, so it is shown by itself. An opaque
    // pixel has none of it, nor has glass no brighter than white.
    // Bounded first: of an infinity the split below makes no number at all.
    vec3 light = min(max(lit.rgb, vec3(0.0)), vec3(65504.0));
    vec3 added = max(light - alpha, vec3(0.0)) * (1.0 - alpha);
    vec3 own = light - added;
    vec3 color = alpha > 0.0 ? shown(own / alpha) * alpha : vec3(0.0);
    frag = vec4(color + shown(added), alpha);
#endif
#ifdef PASS_PARAM_write_depth
    gl_FragDepth = texelFetch(sceneDepth, at, 0).r;
#endif
}
