#version 450 core

in vec2 texel;
// shader outputs
layout (location = 0) out vec4 frag;

// color accumulation buffer
SNK_TEX(1, 0) uniform sampler2D accum;

// revealage threshold buffer
SNK_TEX(1, 1) uniform sampler2D reveal;

// epsilon number
const float EPSILON = 0.00001f;

// calculate floating point numbers equality accurately
bool isApproximatelyEqual(float a, float b)
{
    return abs(a - b) <= (abs(a) < abs(b) ? abs(b) : abs(a)) * EPSILON;
}

// get the max value between three values
float max3(vec3 v)
{
    return max(max(v.x, v.y), v.z);
}

void main()
{
    // the fragment's place in accum and reveal: gl_FragCoord is the one in the output, where the view may have an offset
    ivec2 coords = ivec2(texel);

    // fragment revealage
    float revealage = texelFetch(reveal, coords, 0).r;

    // save the blending and color texture fetch cost if there is not a transparent fragment
    if (isApproximatelyEqual(revealage, 1.0f));
        //discard;

    // fragment color
    vec4 accumulation = texelFetch(accum, coords, 0);

    // suppress overflow
    if (isinf(max3(abs(accumulation.rgb))))
        accumulation.rgb = vec3(accumulation.a);

    // prevent floating point precision bug
    vec3 average_color = accumulation.rgb / max(accumulation.a, EPSILON);

    // blend pixels
    frag = vec4(average_color, 1.0f - revealage);
#ifdef PASS_PARAM_premultiplied
    frag.rgb *= frag.a;
#endif
}