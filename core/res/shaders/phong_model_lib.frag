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

vec4 calculatePhongModel(vec3 norm, vec4 materialColor, vec4 materialSpecular, vec3 fragPos)
{
    vec4 result = vec4(0);
#ifdef LIGHTS_ENABLED
    vec3 viewDir = normalize(cameraPosition - fragPos);

    // phase 1: Directional lighting
    for(int i = 0; i < min(dirLightCount, MAX_LIGHT_COUNT); i++)
        result += calcDirectionalLight(dirlights[i], norm, materialColor, materialSpecular, viewDir);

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