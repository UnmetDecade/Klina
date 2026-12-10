#version 330 core

// Textured additive point sprite from the particle atlas. The atlas packs
// three 512 px cells side by side; vLocal.x carries the cell index as a plain
// float, so one point batch samples every sprite. Alpha is the mask and the
// vertex colour tints the (white) sprite, keeping the hologram theme in charge
// of colour while the texture supplies the flare and glow shapes.

in vec4 vColor;
in vec2 vLocal;
in float vViewDepth;

uniform sampler2D uAtlas;        // particle atlas, unit 0
uniform sampler2D uDepthTexture; // true-3D depth, unit 1
uniform int uSoftParticles;
uniform vec2 uResolution;
uniform float uNear;
uniform float uFar;
uniform float uFadeDistance;


out vec4 outColor;

// Mirrors detail/Dof.h: window depth -> view distance, then a linear ramp
// between the particle and the scene surface.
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
    const float kCells = 3.0;
    float cell = floor(vLocal.x + 0.5);
    vec2 uv = gl_PointCoord;
    // The texture loader flips rows for the top-left UI origin; flip back so
    // the sprite is not upside down inside the point.
    uv.y = 1.0 - uv.y;
    uv.x = (uv.x + clamp(cell, 0.0, kCells - 1.0)) / kCells;

    vec4 sprite = texture(uAtlas, uv);
    float alpha = sprite.a * vColor.a * ParticleVisibility();
    if (alpha <= 0.002)
    {
        discard;
    }
    outColor = vec4(vColor.rgb, alpha);
}
