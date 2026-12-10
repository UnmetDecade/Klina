#version 330 core

// The atlas stores coverage in alpha only; color comes from the vertex so the
// text follows the theme and the HDR bloom. Additive blending matches the rest
// of the HUD (src * srcAlpha + dst).

in vec2 vUV;
in vec4 vColor;

uniform sampler2D uAtlas;


out vec4 outColor;

void main()
{
    float coverage = texture(uAtlas, vUV).a;
    if (coverage <= 0.001)
    {
        discard;
    }
    outColor = vec4(vColor.rgb, vColor.a * coverage);
}
