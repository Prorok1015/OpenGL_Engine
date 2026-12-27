// A nine-slice and the colour of a UI element: include after snk_common.glsl and per_draw_lib.glsl.

// The mesh is res://shapes/nine_slice.geom.desc: 4 x 4 vertices over the unit square, x 0..1 and y 0..-1.
vec2 nineSliceCell(vec3 meshPosition)
{
    return round(vec2(meshPosition.x, -meshPosition.y) * 3.0);
}

float nineSliceLine(float cell, float low, float high)
{
    return cell < 0.5 ? 0.0 : (cell < 1.5 ? low : (cell < 2.5 ? 1.0 - high : 1.0));
}

// The lines of a cell from the top left corner, 0..1; `borders` is {left, top, right, bottom}.
vec2 nineSlice(vec2 cell, vec4 borders)
{
    return vec2(nineSliceLine(cell.x, borders.x, borders.z), nineSliceLine(cell.y, borders.y, borders.w));
}

// `texel` with the draw's tint, premultiplied. Where PREMULTIPLIED_TEXTURE is defined the texel is so already (a camera's target).
vec4 uiColor(vec4 texel)
{
#ifdef PREMULTIPLIED_TEXTURE
    // Read as it is (ui_image_premultiplied.shader.desc): the texture unit would decode the colour times its alpha.
    texel = viewColorPremultiplied(texel);
#else
    texel.rgb *= texel.a;
#endif
    vec4 tint = drawTint();
    return texel * vec4(tint.rgb * tint.a, tint.a);
}
