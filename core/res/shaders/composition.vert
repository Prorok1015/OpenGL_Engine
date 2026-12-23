#version 450 core
layout (location = 0) in vec3 aPos;
// The corner of the view in accum and reveal, in texels.
layout (location = 2) in vec2 aTexel;

out vec2 texel;

void main()
{
    gl_Position = vec4(aPos.xy, 0, 1);
    texel = aTexel;
}