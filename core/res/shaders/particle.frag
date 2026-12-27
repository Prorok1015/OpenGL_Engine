#version 450 core

in vec2 vUv;
in vec4 vColor;

// A round dot with a soft edge; the colour is premultiplied.
vec4 dotColor()
{
    return vColor * (1.0 - smoothstep(0.7, 1.0, length(vUv * 2.0 - 1.0)));
}

#if defined(UI_PASS) || defined(OPAQUE)

out vec4 fragColor;

void main()
{
    fragColor = dotColor();
}

#else

layout (location = 0) out vec4 fragColor;
layout (location = 1) out float fragWeight;

// The outputs of the weighted 3D transparency (mix_opaque_trans_scene.frag), for a premultiplied colour.
void main()
{
    vec4 color = dotColor();
    float weight = clamp(pow(min(1.0, color.a * 10.0) + 0.01, 3.0) * 1e8 *
                         pow(1.0 - gl_FragCoord.z * 0.9, 3.0), 1e-2, 3e3);
    fragColor = color * weight;
    fragWeight = color.a;
}

#endif
