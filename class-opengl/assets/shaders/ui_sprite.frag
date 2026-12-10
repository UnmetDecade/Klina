#version 330 core

// Round additive point sprite. The canvas original draws hard circles; a small
// soft edge keeps the particles from looking aliased once bloom is applied.

in vec4 vColor;
in float vViewDepth;

uniform sampler2D uDepthTexture; // true-3D depth, bound on unit 1
uniform int uSoftParticles;      // 0 for a frame without 3D content
uniform vec2 uResolution;
uniform float uNear;
uniform float uFar;
uniform float uFadeDistance;


out vec4 outColor;

// Mirrors detail/Dof.h: window depth -> view distance, then a linear ramp
// between the particle and the scene surface. Vertices without a particle
// depth (HUD strokes) always stay fully visible.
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
    vec2 uv = gl_PointCoord * 2.0 - 1.0;
    float r = length(uv);
    if (r > 1.0)
    {
        discard;
    }

    float alpha = vColor.a * smoothstep(1.0, 0.85, r)
                * ParticleVisibility();
    outColor = vec4(vColor.rgb, alpha);
}
