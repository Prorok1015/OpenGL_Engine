// What a draw and its material say of the textures: include after snk_common.glsl. A texture of set 2 is read at
// samplerUv(slot, uv), so that it may be a region of an atlas; a region does not repeat, a uv outside 0..1 leaves it.

// One rect a texture slot, {offset.xy, scale.xy}: rnd::material_uv (rnd_bindings.h).
SNK_UBO(2, 1) uniform MaterialUv
{
    vec4 samplerUvRects[3];
};

// The rect of slot 0 comes with the object: a draw may take another texture there (rnd::per_draw_params), and the engine
// writes the material's own rect when it does not. samplerUvRects[0] is always the whole texture.
vec2 samplerUv(int slot, vec2 uv)
{
    vec4 rect = slot == 0 ? objUvRect : samplerUvRects[slot];
    return rect.xy + uv * rect.zw;
}

vec4 drawTint()
{
    return vec4(viewColor(objTint.rgb), objTint.a);
}
