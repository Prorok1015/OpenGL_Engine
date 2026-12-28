#version 450 core
layout (location = 0) in vec3 aPos;
// The corner of the view in accum and reveal, in texels.
layout (location = 2) in vec2 aTexel;
layout (location = 1) in vec3 aInputSize;

out vec2 texel;
// The rectangle of the view in the first input, in texels: its first one and its size. What a filter reads past it is of another view.
flat out vec4 inputRect;

void main()
{
    gl_Position = vec4(aPos.xy, 0, 1);
    texel = aTexel;
    // The same at every corner.
    inputRect = vec4(aTexel - (aPos.xy * 0.5 + 0.5) * aInputSize.xy, aInputSize.xy);
}