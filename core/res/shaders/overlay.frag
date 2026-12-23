#version 450 core

in vec2 uv;
layout (location = 0) out vec4 frag;

// Its colour is premultiplied by its alpha.
SNK_TEX(1, 0) uniform sampler2D overlay;

void main()
{
    frag = texture(overlay, uv);
}
