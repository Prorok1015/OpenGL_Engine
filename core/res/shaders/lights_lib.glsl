// What reaches a point from the lights of snk_common.glsl, whatever the surface makes of it: include after it.

// The light of a point or a spot light at fragPos; lightDir: the way to it.
vec3 snk_incomingLight(PointLight light, vec3 fragPos, out vec3 lightDir)
{
    vec3 toLight = light.position - fragPos;
    float squared = dot(toLight, toLight);
    lightDir = toLight / sqrt(max(squared, 1e-8));

    // Falls with the square of the distance, and smoothly to nothing at the range. A surface nearer than 10 cm gets no more
    // than one at 10 cm.
    float reach = squared / (light.range * light.range);
    float window = clamp(1.0 - reach * reach, 0.0, 1.0);
    float cone = clamp(dot(light.direction, -lightDir) * light.coneScale + light.coneOffset, 0.0, 1.0);
    return light.color * (window * window * cone * cone / max(squared, 0.01));
}

#ifdef LIGHTS_ENABLED
// The light of the sky on a matte surface whose normal is `direction`, a unit vector.
vec3 snk_incomingSky(vec3 direction)
{
    // A mesh without normals has NaN here, and NaN times no light is NaN.
    if (!(dot(direction, direction) > 0.0)) {
        return vec3(0.0);
    }
    vec3 share = direction * direction;
    return share.x * snk_skyLight[direction.x < 0.0 ? 1 : 0].rgb
        + share.y * snk_skyLight[direction.y < 0.0 ? 3 : 2].rgb
        + share.z * snk_skyLight[direction.z < 0.0 ? 5 : 4].rgb;
}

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
