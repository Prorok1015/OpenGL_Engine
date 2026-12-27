// The outline, the glow and the shadow of a text (#1660): include after snk_common.glsl. rnd::effect_params and
// rnd::effect_slice (rnd_text_effects.h) put their parameters into the object's block, in the units of the distance
// field, whose value 0.5 is the edge of a letter. paramMask does not name them: a draw without effects has zeros there.

// rnd::text_layer.
const int TEXT_LETTERS = 0;
const int TEXT_OUTLINE = 1;
const int TEXT_GLOW = 2;
const int TEXT_SHADOW = 3;
const int TEXT_ALL = 4;

int textLayer()
{
    return int(objParams[3].w + 0.5);
}

vec4 textLayerColor(int layer)
{
    return viewColorPremultiplied(objParams[layer - TEXT_OUTLINE]);
}

vec2 textShadowOffset()
{
    return objSlice.xy;
}

// Half a screen pixel in the units of the field; `texel` is the place on the page.
float textHalfPixel(vec2 texel)
{
    float texels = max(length(dFdx(texel)), length(dFdy(texel)));
    return max(0.5 * texels * objSlice.z, 1e-4);
}

// The edge keeps half a pixel to where the field ends, or the square of the glyph's cell would show.
float outlineEdge(float w)
{
    return max(0.5 - objParams[3].x, w);
}

float outlineCoverage(float d, float w)
{
    float edge = outlineEdge(w);
    return objParams[3].x > 0.0 ? smoothstep(edge - w, edge + w, d) : 0.0;
}

// Falls to nothing from the outer edge of the outline.
float glowCoverage(float d)
{
    float radius = objParams[3].y;
    if (radius <= 0.0) {
        return 0.0;
    }
    float outer = 0.5 - objParams[3].x - radius;
    float strength = clamp((d - outer) / radius, 0.0, 1.0);
    return strength * strength;
}

// The shadow of the letters with their outline.
float shadowCoverage(float d, float w)
{
    float edge = outlineEdge(w);
    float blur = objParams[3].z + w;
    return smoothstep(max(edge - blur, 0.0), edge + blur, d);
}

vec4 textOver(vec4 top, vec4 below)
{
    return top + below * (1.0 - top.a);
}
