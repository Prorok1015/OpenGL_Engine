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

// The material's values, or the object's own where its ObjectData sets them (#1473): the mask is tested before
// objParams is read, so an object that sets none reads what it read before.
vec4 matDiffuse()
{
    if ((paramMask & 1u) != 0u) {
        return objParams[0];
    }
    return albedo;
}

vec4 matEmissive()
{
    if ((paramMask & 2u) != 0u) {
        return objParams[1];
    }
    return emissive;
}

float matShininess()
{
    if ((paramMask & 4u) != 0u) {
        return objParams[2].x;
    }
    return shininess;
}

float matAlphaCutoff()
{
    if ((paramMask & 8u) != 0u) {
        return objParams[3].x;
    }
    return alpha_cutoff;
}
#ifdef USE_SPECULAR_MAP
SNK_TEX(2, 1) uniform sampler2D specularTxm;
#endif

vec4 getMaterialColor(vec2 uv)
{
#ifdef USE_TXM_AS_DIFFUSE
    // A map is the color; an albedo the object sets tints it.
    vec4 color = texture(diffuseTxm, samplerUv(0, uv));
    if ((paramMask & 1u) != 0u) {
        color *= objParams[0];
    }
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

vec4 calcPointLight(PointLight light, vec3 normal, vec4 materialColor, vec4 materialSpecular, vec3 viewDir, vec3 fragPos)
{
    vec3 lightDir = normalize(light.position.xyz - fragPos);
    // diffuse shading
    float diff = max(dot(normal, lightDir), 0.0);

    // specular shading
    vec3 reflectDir = reflect(-lightDir, normal);
    float spec = pow(max(dot(viewDir, reflectDir), 0.0), matShininess());

    // attenuation
    float dist = length(light.position.xyz - fragPos);
    float attenuation = 1.0 / (light.constant + light.linear * dist + light.quadratic * (dist * dist));   
    
    // combine results
    vec4 ambient  = light.ambient  * materialColor;
    vec4 diffuse  = light.diffuse  * diff * materialColor;
    vec4 specular = light.specular * spec * materialSpecular;
    ambient  *= attenuation;
    diffuse  *= attenuation;
    specular *= attenuation;
    return (ambient + diffuse + specular);
}

#ifdef LIGHTS_ENABLED
SNK_UBO(0, 2) uniform Shadows
{
    mat4 shadowMatrix;
    // x: the side of the map in texels, y: the depth bias, z: the index of the light, w: 1 while there is a map.
    vec4 shadowValues;
};
SNK_TEX(0, 0) uniform sampler2DShadow shadowMap;

// How much of the casting light reaches fragPos, 0 to 1.
float shadowVisibility(vec3 fragPos)
{
    vec3 at = (shadowMatrix * vec4(fragPos, 1.0)).xyz * 0.5 + 0.5;
    // Before any branch: derivatives are only defined where every pixel of the quad takes them.
    vec3 dx = dFdx(at);
    vec3 dy = dFdy(at);
    if (shadowValues.w == 0.0 || any(greaterThan(abs(at - 0.5), vec3(0.5)))) {
        return 1.0;
    }

    // How the depth of the surface's own plane changes across the map. Each texel is compared with the plane at its
    // own centre, so a surface does not shade itself and the bias can stay under the thickness of a card on a table.
    float det = dx.x * dy.y - dx.y * dy.x;
    vec2 slope = vec2(0.0);
    if (abs(det) > 1e-20) {
        slope = clamp(vec2(dx.z * dy.y - dy.z * dx.y, dx.x * dy.z - dy.x * dx.z) / det, vec2(-4.0), vec2(4.0));
    }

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
            float depth = at.z + dot(slope, centre - at.xy) - shadowValues.y;
            lit += wx * wy * texture(shadowMap, vec3(centre, depth));
        }
    }
    return lit / 9.0;
}
#endif

vec4 calculatePhongModel(vec3 norm, vec4 materialColor, vec4 materialSpecular, vec3 fragPos)
{
    vec4 result = vec4(0);
#ifdef LIGHTS_ENABLED
    vec3 viewDir = normalize(cameraPosition - fragPos);

    // phase 1: Directional lighting
    float visibility = shadowVisibility(fragPos);
    for(int i = 0; i < min(dirLightCount, MAX_LIGHT_COUNT); i++) {
        vec4 lit = calcDirectionalLight(dirlights[i], norm, materialColor, materialSpecular, viewDir);
        if (i == int(shadowValues.z)) {
            // The colour alone: alpha decides what is cut out, a shadow must not.
            vec3 ambient = vec3(dirlights[i].ambient * materialColor);
            lit.rgb = ambient + (lit.rgb - ambient) * visibility;
        }
        result += lit;
    }

    // phase 2: Point lights
    for(int i = 0; i < min(pointLightCount, MAX_LIGHT_COUNT); i++)
        result += calcPointLight(pointLights[i], norm, materialColor, materialSpecular, viewDir, fragPos);

    // phase 3: Spot light
    //result += CalcSpotLight(spotLight, norm, FragPos, viewDir);
#else
    result = materialColor;
#endif
    
    vec4 objectEmissive = matEmissive();

    //vec4 gamma = vec4(1/2.2);
    vec4 gamma = vec4(1);
    return pow(result + vec4(objectEmissive.rgb, 0), gamma);
}