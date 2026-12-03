#version 330 core

// Final pass for 18_jarvis_dual. Same bloom / vignette / grain chain as the
// golden version, plus a light split-tone grade that pushes shadows toward ice
// blue and highlights toward warm white, which keeps the two-color scheme
// separated instead of muddy.

in vec2 v_TexCoords;

out vec4 FragColor;

uniform sampler2D u_ScreenTexture;
uniform sampler2D u_BloomTexture;

uniform int u_UseHDR = 0;
uniform int u_UseBloom = 0;
uniform float u_BloomStrength = 1.0;

uniform vec2 uResolution;
uniform vec2 uCenter;
uniform float uVignetteInner;
uniform float uVignetteOuter;

void main()
{
    // Lens-like chromatic aberration, strongest toward the frame corners.
    vec2 uv = v_TexCoords;
    vec2 toCenter = uv - vec2(0.5);
    float aberration = dot(toCenter, toCenter) * 0.004;

    vec3 color;
    color.r = texture(u_ScreenTexture, uv + toCenter * aberration).r;
    color.g = texture(u_ScreenTexture, uv).g;
    color.b = texture(u_ScreenTexture, uv - toCenter * aberration).b;

    if (u_UseHDR != 0)
    {
        if (u_UseBloom != 0)
        {
            color += texture(u_BloomTexture, v_TexCoords).rgb * u_BloomStrength;
        }

        color = pow(clamp(color, 0.0, 1.0), vec3(1.0 / 2.2));
    }

    // Split tone: cool shadows, warm highlights.
    float luma = dot(color, vec3(0.299, 0.587, 0.114));
    vec3 cool = color * vec3(0.88, 0.96, 1.16);
    vec3 warm = color * vec3(1.07, 1.01, 0.93);
    color = mix(cool, warm, smoothstep(0.05, 0.85, luma));

    // Fine sensor grain keeps the large flat glows from banding.
    float grain = fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233)))
                        * 43758.5453);
    color += (grain - 0.5) * 0.022;

    vec2 p = vec2(v_TexCoords.x, 1.0 - v_TexCoords.y) * uResolution;
    float d = length(p - uCenter);
    float t = clamp((d - uVignetteInner)
                    / max(1.0, uVignetteOuter - uVignetteInner), 0.0, 1.0);

    float alpha;
    if (t < 0.65)
    {
        alpha = mix(0.0, 0.08, t / 0.65);
    }
    else
    {
        alpha = mix(0.08, 0.62, (t - 0.65) / 0.35);
    }

    color *= (1.0 - alpha);
    FragColor = vec4(color, 1.0);
}
