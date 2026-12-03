#version 330 core

// Soft radial glow, the GPU equivalent of a canvas createRadialGradient fill.
// vLocal is -1..1 across the quad so the falloff is independent of its size.

in vec4 vColor;
in vec2 vLocal;
in float vViewDepth;

uniform sampler2D uDepthTexture; // true-3D depth, bound on unit 1
uniform int uSoftParticles;
uniform vec2 uResolution;
uniform float uNear;
uniform float uFar;
uniform float uFadeDistance;

out vec4 outColor;

// Mirrors detail/Dof.h. A plain HUD glow keeps view depth 0 and is unaffected.
float ParticleVisibility()
{
    if (uSoftParticles == 0 || vViewDepth <= 0.0)
    {
        return 1.0;
    }
    float windowDepth = texture(uDepthTexture,
                                gl_FragCoord.xy / uResolution).r;
    float z = windowDepth * 2.0 - 1.0;
    float sceneDepth = (2.0 * uNear * uFar)
                     / (uFar + uNear - z * (uFar - uNear));
    return clamp((sceneDepth - vViewDepth) / uFadeDistance, 0.0, 1.0);
}

void main()
{
    float r = length(vLocal);
    if (r > 1.0)
    {
        discard;
    }

    // Linear ramp, like the canvas radial gradient this replaces.
    float falloff = max(0.0, 1.0 - r);
    outColor = vec4(vColor.rgb,
                    vColor.a * falloff * ParticleVisibility());
}
