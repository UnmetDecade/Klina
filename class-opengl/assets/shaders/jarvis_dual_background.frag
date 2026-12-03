#version 330 core

// 18_jarvis_dual background: the same layered canvas haze as 17_golden_core but
// shifted to the cold side of the JARVIS palette (deep navy with an ice-blue
// bloom behind the sphere). The golden core supplies the warm half of the
// palette on its own.

in vec2 v_TexCoords;

out vec4 FragColor;

uniform vec2 uResolution;
uniform vec2 uCenter;
uniform float uHazeRadius;
// KHSE pure wireframe requests a black field: the scene itself is the only
// light source, so the layered navy haze is not drawn.
uniform float uBlackout;

vec3 ToLinear(vec3 c)
{
    return pow(c, vec3(2.2));
}

void main()
{
    if (uBlackout > 0.5)
    {
        FragColor = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }

    vec2 p = vec2(v_TexCoords.x, 1.0 - v_TexCoords.y) * uResolution;

    vec3 base = ToLinear(vec3(1.0, 4.0, 12.0) / 255.0);

    float t = clamp(length(p - uCenter) / uHazeRadius, 0.0, 1.0);

    vec3 c0 = vec3(10.0, 28.0, 62.0) / 255.0;
    vec3 c1 = vec3(7.0, 18.0, 42.0) / 255.0;
    vec3 c2 = vec3(0.0, 2.0, 8.0) / 255.0;
    float a0 = 0.52;
    float a1 = 0.30;
    float a2 = 0.0;

    vec3 hazeColor;
    float hazeAlpha;
    if (t < 0.42)
    {
        float k = t / 0.42;
        hazeColor = mix(c0, c1, k);
        hazeAlpha = mix(a0, a1, k);
    }
    else
    {
        float k = (t - 0.42) / 0.58;
        hazeColor = mix(c1, c2, k);
        hazeAlpha = mix(a1, a2, k);
    }

    vec3 color = mix(base, ToLinear(hazeColor), hazeAlpha);
    FragColor = vec4(color, 1.0);
}
