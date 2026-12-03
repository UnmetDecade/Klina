#version 330 core

// Soft horizontal profile for the ribbons that stand in for canvas
// shadowBlur: a Gaussian across the width, no hard edge.

in vec4 vColor;
in float vEdge;
in float vViewDepth;

uniform sampler2D uDepthTexture; // true-3D depth, bound on unit 1
uniform int uSoftParticles;
uniform vec2 uResolution;
uniform float uNear;
uniform float uFar;
uniform float uFadeDistance;

out vec4 outColor;

// Mirrors detail/Dof.h. A shadow ribbon carries the same depth as its crisp
// stroke, so both fade together against 3D content.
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
    float falloff = exp(-3.5 * vEdge * vEdge);
    outColor = vec4(vColor.rgb,
                    vColor.a * falloff * ParticleVisibility());
}
