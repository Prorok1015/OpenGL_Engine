#include "snk_common.glsl"
#include "snk_material_params.glsl"
#include "per_draw_lib.glsl"
#include "lights_lib.glsl"

// The metal/rough material of glTF 2.0 (#2044). Its numbers are the parameters of pbr.shader.desc; a map multiplies its number.
// The light of the engine is without the 1/pi of a matte surface: a white one facing a light of 1 is 1, as in the phong model.

#ifdef USE_BASE_COLOR_MAP
SNK_TEX(2, 0) uniform sampler2D baseColorTxm;
#endif
#ifdef USE_NORMAL_MAP
SNK_TEX(2, 2) uniform sampler2D normalTxm;
#endif
#ifdef USE_METALLIC_ROUGHNESS_MAP
SNK_TEX(2, 3) uniform sampler2D metallicRoughnessTxm;
#endif
#ifdef USE_EMISSIVE_MAP
SNK_TEX(2, 4) uniform sampler2D emissiveTxm;
#endif
#ifdef USE_OCCLUSION_MAP
SNK_TEX(2, 5) uniform sampler2D occlusionTxm;
#endif

// The mirror of the view's sky (rnd_sky_mirror.h). Bound only while the sky reflects: read it through snk_mirroredSky.
SNK_TEX(1, 0) uniform samplerCube snk_skyMirror;

struct PbrSurface
{
    vec3 normal;
    vec3 diffuse;
    // The share of light a surface seen straight on reflects.
    vec3 reflectance;
    float perceptualRoughness;
    float occlusion;
};

vec4 pbrBaseColor(vec2 uv)
{
    vec4 color = param_albedo() * drawTint();
#ifdef USE_BASE_COLOR_MAP
    color *= texture(baseColorTxm, samplerUv(0, uv));
#endif
    return color;
}

vec3 pbrEmissive(vec2 uv)
{
    vec3 color = param_emissive().rgb * param_emissive_strength();
#ifdef USE_EMISSIVE_MAP
    color *= texture(emissiveTxm, samplerUv(4, uv)).rgb;
#endif
    return color;
}

PbrSurface pbrSurface(vec3 baseColor, vec3 normal, vec2 uv)
{
    float metal = param_metallic();
    float rough = param_roughness();
#ifdef USE_METALLIC_ROUGHNESS_MAP
    vec4 texel = texture(metallicRoughnessTxm, samplerUv(3, uv));
    rough *= texel.g;
    metal *= texel.b;
#endif
    metal = clamp(metal, 0.0, 1.0);

    PbrSurface surface;
    surface.normal = normal;
    surface.diffuse = baseColor * (1.0 - metal);
    surface.reflectance = mix(vec3(0.04), baseColor, metal);
    // Smoother than this the highlight of a light without a size is less than a pixel, and flickers.
    surface.perceptualRoughness = clamp(rough, 0.045, 1.0);
    surface.occlusion = 1.0;
#ifdef USE_OCCLUSION_MAP
    surface.occlusion = mix(1.0, texture(occlusionTxm, samplerUv(5, uv)).r, param_occlusion_strength());
#endif
    return surface;
}

// What the surface sends to viewDir of a light of the colour `light` coming from lightDir: GGX with the visibility of Smith
// and the Fresnel term of Schlick.
vec3 pbrDirect(PbrSurface surface, vec3 viewDir, vec3 lightDir, vec3 light)
{
    float toLight = dot(surface.normal, lightDir);
    if (!(toLight > 0.0)) {
        return vec3(0.0);
    }
    float toView = max(dot(surface.normal, viewDir), 1e-4);
    vec3 between = lightDir + viewDir;
    vec3 halfway = between / sqrt(max(dot(between, between), 1e-8));
    float toHalfway = max(dot(surface.normal, halfway), 0.0);

    float alpha = surface.perceptualRoughness * surface.perceptualRoughness;
    float alpha2 = alpha * alpha;
    float spread = toHalfway * toHalfway * (alpha2 - 1.0) + 1.0;
    float visible = 0.5 / (toLight * sqrt(toView * toView * (1.0 - alpha2) + alpha2) + toView * sqrt(toLight * toLight * (1.0 - alpha2) + alpha2));
    vec3 fresnel = surface.reflectance + (1.0 - surface.reflectance) * pow(1.0 - clamp(dot(viewDir, halfway), 0.0, 1.0), 5.0);
    vec3 reflected = fresnel * (visible * alpha2 / (spread * spread));
    return light * toLight * ((1.0 - fresnel) * surface.diffuse + reflected);
}

// What it sends of the light from everywhere: `around` is that on its normal, `mirrored` that from where it mirrors the eye.
// The share it reflects is Karis' fit of the integral of the above ("Physically Based Shading on Mobile"): without it a metal
// would be black away from the highlights.
vec3 pbrAmbient(PbrSurface surface, vec3 viewDir, vec3 around, vec3 mirrored)
{
    // Not max(): a mesh without normals has NaN here, which the bloom would spread.
    float toView = dot(surface.normal, viewDir);
    if (!(toView > 0.0)) {
        toView = 0.0;
    }
    vec4 r = surface.perceptualRoughness * vec4(-1.0, -0.0275, -0.572, 0.022) + vec4(1.0, 0.0425, 1.04, -0.04);
    float grazing = min(r.x * r.x, exp2(-9.28 * toView)) * r.x + r.y;
    vec2 scaleBias = vec2(-1.04, 1.04) * grazing + r.zw;
    vec3 reflected = clamp(surface.reflectance * scaleBias.x + scaleBias.y, 0.0, 1.0);
    return surface.occlusion * (around * (1.0 - reflected) * surface.diffuse + mirrored * reflected);
}

// What a surface of this roughness sees of the sky in `direction`, a unit vector. Without a mirror it is the blurred light of
// snk_incomingSky, which the mirror takes the place of as its strength grows to 1.
vec3 snk_mirroredSky(vec3 direction, float perceptualRoughness)
{
    vec3 blurred = snk_incomingSky(direction);
    float strength = snk_skyLight[0].w;
    // A mesh without normals has NaN for a direction.
    if (!(strength > 0.0) || !(dot(direction, direction) > 0.0)) {
        return blurred;
    }
    // Undoes sky_mirror::roughness_of. The sky is drawn from the opposite of the way one looks (sky.vert).
    float level = 5.0 * sqrt(max(perceptualRoughness - 0.045, 0.0) / 0.955);
    vec3 sharp = textureLod(snk_skyMirror, -direction, level).rgb;
    return mix(blurred, sharp * max(strength, 1.0), min(strength, 1.0));
}

// surfaceNorm: the normal of the mesh, on which the shadow is laid.
vec3 pbrShade(PbrSurface surface, vec3 surfaceNorm, vec3 fragPos)
{
    vec3 viewDir = normalize(cameraPosition - fragPos);
    vec3 result = vec3(0.0);
    vec3 ambient = vec3(0.0);
    float visibility = shadowVisibility(fragPos, surfaceNorm);
    for (int i = 0; i < min(dirLightCount, MAX_LIGHT_COUNT); i++) {
        float reaches = i == int(shadowValues.z) ? visibility : 1.0;
        ambient += dirlights[i].ambient.rgb;
        result += pbrDirect(surface, viewDir, normalize(-dirlights[i].direction.xyz), dirlights[i].diffuse.rgb * reaches);
    }
    for (int i = 0; i < min(pointLightCount, MAX_LIGHT_COUNT); i++) {
        vec3 lightDir;
        vec3 incoming = snk_incomingLight(pointLights[i], fragPos, lightDir);
        result += pbrDirect(surface, viewDir, lightDir, incoming);
    }
    // The rougher, the wider what it mirrors, around the normal in the end.
    vec3 mirrorDir = mix(reflect(-viewDir, surface.normal), surface.normal, surface.perceptualRoughness * surface.perceptualRoughness);
    mirrorDir /= sqrt(max(dot(mirrorDir, mirrorDir), 1e-8));
    result += pbrAmbient(surface, viewDir, ambient + snk_incomingSky(surface.normal), ambient + snk_mirroredSky(mirrorDir, surface.perceptualRoughness));
    return result;
}
