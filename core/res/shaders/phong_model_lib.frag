#include "snk_common.glsl"

// Set 2: the material. The block MaterialParams is written by the engine from the "parameters" of the program's
// .shader.desc (#1461), the phong block when it declares none; the maps are texture slots of rnd_bindings.h;
// a map the material lacks is a placeholder, only the defines say it is used.
#include "snk_material_params.glsl"
#include "per_draw_lib.glsl"
#include "lights_lib.glsl"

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
    vec3 lightDir;
    vec3 incoming = snk_incomingLight(light, fragPos, lightDir);

    float diff = max(dot(normal, lightDir), 0.0);
    float spec = diff > 0.0 ? pow(max(dot(viewDir, reflect(-lightDir, normal)), 0.0), matShininess()) : 0.0;
    return vec4(incoming * (diff * materialColor.rgb + spec * materialSpecular.rgb), 0.0);
}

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
    result.rgb += snk_incomingSky(norm) * materialColor.rgb;
    // The alpha test reads the sum of the directional lights (#2072): without one it gets what a face turned to a white sun has.
    if (dirLightCount == 0) {
        result.a = 2.0 * materialColor.a;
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