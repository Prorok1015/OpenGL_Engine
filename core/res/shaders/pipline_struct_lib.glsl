struct PiplineStruct
{
    vec2 UV;
    vec3 FragPos;
    vec4 Color;
#ifdef USE_NORMAL_MAP
    mat3 TBN;
#else
    vec3 Normal;
#endif
};

// The direction of `normal` on a mesh that `worldMesh` places: a scale that differs by axis tilts a surface and its normal
// in opposite ways, so the normal goes by the inverse transpose. These are its cofactors, which exist for a scale of 0
// too (the inverse does not); a mirror turns their sign. A zero vector where the mesh is flattened along the normal's own
// plane: the interpolation then takes the direction from the other vertices.
vec3 snk_worldNormal(mat4 worldMesh, vec3 normal)
{
    vec3 x = vec3(worldMesh[0]);
    vec3 y = vec3(worldMesh[1]);
    vec3 z = vec3(worldMesh[2]);
    vec3 direction = mat3(cross(y, z), cross(z, x), cross(x, y)) * normal;
    if (dot(x, cross(y, z)) < 0.0) {
        direction = -direction;
    }
    float size = length(direction);
    return size > 0.0 ? direction / size : vec3(0.0);
}
