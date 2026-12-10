#version 330 core

// Screen-space ribbon. vEdge runs -1..1 across the width; the slight darkening
// at the borders keeps thin technical lines from looking like solid bars.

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

// Mirrors detail/Dof.h. Zero view depth marks a HUD stroke, which never
// samples the 3D depth texture.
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
    float alpha = vColor.a * (1.0 - abs(vEdge) * 0.35)
                * ParticleVisibility();
    outColor = vec4(vColor.rgb, alpha);
}
