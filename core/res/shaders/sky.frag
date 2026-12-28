#version 450 core
#include "snk_common.glsl"

in vec3 TexCoords;
  
SNK_TEX(1, 0) uniform samplerCube diffuse;

out vec4 fragColor;

void main()
{    
    fragColor = texture(diffuse, TexCoords);
    if (linearView > 0.5) {
        fragColor.a = 1.0;
    }
}