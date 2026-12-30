// Declarations every shader of the engine shares.
// The engine's shader preprocessor expands SNK_UBO, SNK_SSBO and SNK_TEX (arguments: set, slot) with the binding table
// of the render backend and injects MAX_LIGHT_COUNT (from rnd::lights_params) and the stage define
// SNK_VERTEX_SHADER, SNK_FRAGMENT_SHADER or SNK_GEOMETRY_SHADER. The C++ side of the blocks is in rnd_shader_manager.h
// (global_params, lights_params) and rnd_bindings.h (object_data).
#ifndef MAX_LIGHT_COUNT
#error MAX_LIGHT_COUNT is defined by the engine shader preprocessor
#endif

// Set 0: frame and view.
SNK_UBO(0, 0) uniform Matrices
{
    mat4 projection;
    mat4 view;
    // Seconds of the camera's world (Pause stops it, Step and the time scale move it; Play starts at 0), wrapped to
    // 0 every 1024*pi s (~53.6 min): sin/cos(k * time) of an integer k stay smooth, anything else jumps there.
    float time;
    // 1 in a view of a linear pipeline: the colours a shader gets from the engine are linear (#2042). Else 0.
    float linearView;
    vec3 cameraPosition;
};

struct DirectionalLight
{
    // vec3 have size 16 as vec4. you should remember it.
    vec4 direction;
    vec4 diffuse;
    vec4 ambient;
    vec4 specular;
};

// A point or a spot light (rnd::lights_params::point_light).
struct PointLight {
    vec3 position;
    float range;
    vec3 color;
    float coneOffset;
    vec3 direction;
    float coneScale;
};

#ifdef LIGHTS_ENABLED
// Array lengths are fixed so the std140 offsets never depend on shader variants.
SNK_UBO(0, 1) uniform GlobalLights
{
    DirectionalLight dirlights[MAX_LIGHT_COUNT];
    PointLight       pointLights[MAX_LIGHT_COUNT];
    int              dirLightCount;
    int              pointLightCount;
    // Read it with snk_incomingSky of lights_lib.glsl.
    // Its w of the first: how strongly the sky is mirrored (snk_mirroredSky of pbr_lib.glsl).
    vec4             snk_skyLight[6];
};
#endif

// A colour of the engine's data in the numbers the view computes in: decoded from sRGB in a linear view, else as it is.
vec3 viewColor(vec3 color)
{
    if (linearView < 0.5) {
        return color;
    }
    color = max(color, vec3(0.0));
    return mix(pow((color + 0.055) / 1.055, vec3(2.4)), color / 12.92, lessThanEqual(color, vec3(0.04045)));
}

// The same of a colour that is times its alpha. More colour than its alpha allows is light added over the picture: divided by a
// small alpha it would grow without end.
vec4 viewColorPremultiplied(vec4 color)
{
    if (linearView < 0.5 || color.a <= 0.0) {
        return color;
    }
    vec3 whole = min(color.rgb / color.a, max(color.rgb, vec3(1.0)));
    return vec4(viewColor(whole) * color.a, color.a);
}

// The vector of a texel of a normal map. A packed game may hold the map in two channels (BC5, #2103): blue reads as 0 then, and
// z is what the other two leave of a length of 1. A sampler that is read with this says "type": "normal" in the shader's desc.
vec3 snkNormal(vec4 texel)
{
    vec3 normal = texel.rgb * 2.0 - 1.0;
    if (texel.b <= 0.0) {
        normal.z = sqrt(max(1.0 - dot(normal.xy, normal.xy), 0.0));
    }
    return normal;
}

// The weight of a fragment of the order-independent transparency; `premultiplied` is its colour times its alpha, `depth` its
// gl_FragCoord.z. The sum is in RGBA16F: a bright fragment weighs less, so about twenty of them over a pixel still fit.
float snkOitWeight(vec4 premultiplied, float depth)
{
    float weight = clamp(pow(min(1.0, premultiplied.a * 10.0) + 0.01, 3.0) * 1e8 * pow(1.0 - depth * 0.9, 3.0), 1e-2, 3e3);
    float brightest = max(premultiplied.r, max(premultiplied.g, premultiplied.b));
    return min(weight, 3e3 / max(brightest, 1.0));
}

// Set 3: the object being drawn. The draw's element of the ring is picked by a dynamic offset. The block is
// rnd::object_data (rnd_bindings.h): objParams holds the material parameters the object sets for itself, laid out as
// the material's own block, a bit of paramMask for each. Read them with param_<name>() of snk_material_params.glsl.
// objUvRect (offset.xy, scale.xy), objTint, objSlice and objSliceUv are rnd::per_draw_params of the draw.
#if defined(SNK_VERTEX_SHADER) || defined(SNK_FRAGMENT_SHADER)
SNK_UBO(3, 0) uniform ObjectData
{
    mat4 world;
    uint boneOffset;
    uint paramMask;
    uint boneCount;
    vec4 objParams[7];
    vec4 objUvRect;
    vec4 objTint;
    vec4 objSlice;
    vec4 objSliceUv;
};
#endif
