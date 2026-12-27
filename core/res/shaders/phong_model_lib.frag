#include "snk_common.glsl"

// Set 2: the material. The block MaterialParams is written by the engine from the "parameters" of the program's
// .shader.desc (#1461), the phong block when it declares none; the maps are the three texture slots of rnd_bindings.h;
// a map the material lacks is a placeholder, only the defines say it is used.
#include "snk_material_params.glsl"
#include "per_draw_lib.glsl"

// A block of the material's own may lack what the phong model reads: the z prepass builds this file with any
// material's block. The values of phong_params' defaults stand in.
#ifndef SNK_PARAM_albedo
const vec4 albedo = vec4(1.0);
#endif
#ifndef SNK_PARAM_emissive
const vec4 emissive = vec4(0.0);
#endif
#ifndef SNK_PARAM_shininess
const float shininess = 32.0;
#endif
#ifndef SNK_PARAM_alpha_cutoff
const float alpha_cutoff = 1.0;
#endif

#ifdef USE_TXM_AS_DIFFUSE
SNK_TEX(2, 0) uniform sampler2D diffuseTxm;
#endif

// The material's values, or the object's own where it sets them (#1473). param_<name>() is written by the engine for
// each member of the block; a name the block lacks is its constant above.
vec4 matDiffuse()
{
#ifdef SNK_PARAM_albedo
    return param_albedo();
#else
    return albedo;
#endif
}

vec4 matEmissive()
{
#ifdef SNK_PARAM_emissive
    return param_emissive();
#else
    return emissive;
#endif
}

float matShininess()
{
#ifdef SNK_PARAM_shininess
    return param_shininess();
#else
    return shininess;
#endif
}

float matAlphaCutoff()
{
#ifdef SNK_PARAM_alpha_cutoff
    return param_alpha_cutoff();
#else
    return alpha_cutoff;
#endif
}
#ifdef USE_SPECULAR_MAP
SNK_TEX(2, 1) uniform sampler2D specularTxm;
#endif

vec4 getMaterialColor(vec2 uv)
{
#ifdef USE_TXM_AS_DIFFUSE
    // A map is the color; an albedo the object sets tints it.
    vec4 color = texture(diffuseTxm, samplerUv(0, uv));
#ifdef SNK_PARAM_albedo
    if (own_param_albedo()) {
        color *= param_albedo();
    }
#endif
    return color * drawTint();
#else
    return matDiffuse() * drawTint();
#endif
}

vec4 getMaterialSpecular(vec2 uv)
{
#ifdef USE_SPECULAR_MAP
    return texture(specularTxm, samplerUv(1, uv));
#else
    return vec4(0);
#endif
}

vec4 calcDirectionalLight(DirectionalLight light, vec3 norm, vec4 materialColor, vec4 materialSpecular, vec3 viewDir)
{
    vec3 lightDir = normalize(-vec3(light.direction));
    vec3 reflectDir = reflect(-lightDir, norm);  
    float diff = max(dot(norm, lightDir), 0.0);

    float spec = pow(max(dot(viewDir, reflectDir), 0.0), matShininess());

    vec4 ambientColor  = light.ambient  * materialColor;
    vec4 diffuseColor  = light.diffuse  * diff * materialColor;  
    vec4 specularColor = light.specular * spec * materialSpecular;
    
    return ambientColor + diffuseColor + specularColor;
}

// The colour alone, alpha 0.
vec4 calcPointLight(PointLight light, vec3 normal, vec4 materialColor, vec4 materialSpecular, vec3 viewDir, vec3 fragPos)
{
    vec3 toLight = light.position - fragPos;
    float squared = dot(toLight, toLight);
    vec3 lightDir = toLight / sqrt(max(squared, 1e-8));

    // Falls with the square of the distance, and smoothly to nothing at the range. A surface nearer than 10 cm gets no more
    // than one at 10 cm.
    float reach = squared / (light.range * light.range);
    float window = clamp(1.0 - reach * reach, 0.0, 1.0);
    float cone = clamp(dot(light.direction, -lightDir) * light.coneScale + light.coneOffset, 0.0, 1.0);
    vec3 incoming = light.color * (window * window * cone * cone / max(squared, 0.01));

    float diff = max(dot(normal, lightDir), 0.0);
    float spec = diff > 0.0 ? pow(max(dot(viewDir, reflect(-lightDir, normal)), 0.0), matShininess()) : 0.0;
    return vec4(incoming * (diff * materialColor.rgb + spec * materialSpecular.rgb), 0.0);
}

#ifdef LIGHTS_ENABLED
SNK_UBO(0, 2) uniform Shadows
{
    // From the world relative to the camera to the clip space of the light: orthographic.
    mat4 shadowMatrix;
    // x: the side of the map in texels, y: the depth bias, z: the index of the light, w: 1 while there is a map.
    vec4 shadowValues;
};
SNK_TEX(0, 0) uniform sampler2DShadow shadowMap;

// How much of the casting light reaches fragPos, 0 to 1. surfaceNorm is the normal of the mesh, not of a normal map.
float shadowVisibility(vec3 fragPos, vec3 surfaceNorm)
{
    // Before any branch: derivatives are only defined where every pixel of the quad takes them. 0 on a flat face.
    float bend = length(fwidth(surfaceNorm));
    if (shadowValues.w == 0.0) {
        return 1.0;
    }

    // The rows of the matrix: the axes of the light in the world, each scaled; the third points away from the light.
    mat3 axes = transpose(mat3(shadowMatrix));
    vec3 scale2 = vec3(dot(axes[0], axes[0]), dot(axes[1], axes[1]), dot(axes[2], axes[2]));
    vec3 toLight = -axes[2] / sqrt(scale2.z);
    vec3 normal = dot(surfaceNorm, surfaceNorm) > 0.25 ? normalize(surfaceNorm) : toLight;
    if (dot(normal, toLight) < 0.0) {
        normal = -normal;
    }
    float cosine = dot(normal, toLight);

    // The point looked up is lifted off the surface by a part of a texel. On a flat face only against the rounding of the
    // raster, so that a card lying on a table keeps its shadow; where the normal turns, a smooth mesh, more: its normal is
    // not that of its triangle, and that shows the more the flatter the light falls.
    float texelWorld = 2.0 / (sqrt(scale2.x) * shadowValues.x);
    float smoothMesh = smoothstep(1e-6, 4e-6, bend);
    float lift = texelWorld * mix(0.02, 0.15 + 0.25 * sqrt(max(1.0 - cosine * cosine, 0.0)), smoothMesh);
    vec3 at = (shadowMatrix * vec4(fragPos - cameraPosition + normal * lift, 1.0)).xyz * 0.5 + 0.5;
    if (any(greaterThan(abs(at - 0.5), vec3(0.5)))) {
        return 1.0;
    }

    // How the depth of the surface's own plane changes across the map, from its normal in the light's clip space. Each
    // texel is compared with the plane at its own centre, so a surface does not shade itself however flat the light
    // falls. Not from derivatives of fragPos: far from the origin they are noise.
    vec3 plane = vec3(dot(axes[0], normal), dot(axes[1], normal), dot(axes[2], normal)) / scale2;
    plane.z = min(plane.z, -0.02 / sqrt(scale2.z));
    vec2 slope = -plane.xy / plane.z;

    float side = shadowValues.x;
    vec2 texel = at.xy * side - 0.5;
    vec2 first = floor(texel);
    vec2 part = texel - first;
    // Texel centres only: the hardware compare gives that texel alone, the weights here make the 3x3 filter.
    float lit = 0.0;
    for (int y = -1; y <= 2; ++y) {
        float wy = y == -1 ? 1.0 - part.y : y == 2 ? part.y : 1.0;
        for (int x = -1; x <= 2; ++x) {
            float wx = x == -1 ? 1.0 - part.x : x == 2 ? part.x : 1.0;
            vec2 centre = (first + vec2(x, y) + 0.5) / side;
            // A texel nothing was drawn into holds 1: the plane past the far end must still pass it.
            float depth = min(at.z + dot(slope, centre - at.xy) - shadowValues.y, 1.0);
            lit += wx * wy * texture(shadowMap, vec3(centre, depth));
        }
    }
    return lit / 9.0;
}
#endif

// surfaceNorm: the normal of the mesh where norm is that of a normal map; shadows are laid on the mesh.
vec4 calculatePhongModel(vec3 norm, vec3 surfaceNorm, vec4 materialColor, vec4 materialSpecular, vec3 fragPos)
{
    vec4 result = vec4(0);
#ifdef LIGHTS_ENABLED
    vec3 viewDir = normalize(cameraPosition - fragPos);

    // phase 1: Directional lighting
    float visibility = shadowVisibility(fragPos, surfaceNorm);
    for(int i = 0; i < min(dirLightCount, MAX_LIGHT_COUNT); i++) {
        vec4 lit = calcDirectionalLight(dirlights[i], norm, materialColor, materialSpecular, viewDir);
        if (i == int(shadowValues.z)) {
            // The colour alone: alpha decides what is cut out, a shadow must not.
            vec3 ambient = vec3(dirlights[i].ambient * materialColor);
            lit.rgb = ambient + (lit.rgb - ambient) * visibility;
        }
        result += lit;
    }

    // phase 2: Point and spot lights
    for(int i = 0; i < min(pointLightCount, MAX_LIGHT_COUNT); i++)
        result += calcPointLight(pointLights[i], norm, materialColor, materialSpecular, viewDir, fragPos);
    // The alpha test reads the sum of the directional lights: a world without one would be cut out whole. Not asked of the point
    // lights: those are the ones in view, and things must not vanish as the last leaves it.
    if (dirLightCount == 0) {
        result.a = materialColor.a;
    }
#else
    result = materialColor;
#endif
    
    vec4 objectEmissive = matEmissive();

    //vec4 gamma = vec4(1/2.2);
    vec4 gamma = vec4(1);
    return pow(result + vec4(objectEmissive.rgb, 0), gamma);
}

vec4 calculatePhongModel(vec3 norm, vec4 materialColor, vec4 materialSpecular, vec3 fragPos)
{
    return calculatePhongModel(norm, norm, materialColor, materialSpecular, fragPos);
}