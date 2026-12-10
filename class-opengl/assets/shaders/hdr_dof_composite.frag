#version 330 core

// Depth-of-field gather for the true-3D channel, composited additively into
// the main HDR scene. The 3D channel renders into its own RGBA16F target with
// a sampleable GL_DEPTH_COMPONENT24 attachment; this pass reads both and never
// touches the 2D canvas, so HUD/text stay pixel-sharp.
//
// 12 fixed golden-angle taps plus the centre. The radius is capped in
// framebuffer pixels; the far background (window depth 1) linearizes to the
// far clip plane, its circle of confusion saturates, and the gather only sees
// black aux colour, so empty space costs nothing visually.

in vec2 v_TexCoords;

uniform sampler2D uSceneTexture; // unit 0: true-3D HDR colour
uniform sampler2D uDepthTexture; // unit 1: window-space depth
uniform vec2 uResolution;
uniform float uNear;
uniform float uFar;
uniform float uFocusDistance;
uniform float uCocStrength;
uniform float uMaxBlurPixels;
out vec4 FragColor;

float LinearizeDepth(float windowDepth)
{
    float z = windowDepth * 2.0 - 1.0;
    return 2.0 * uNear * uFar / (uFar + uNear - z * (uFar - uNear));
}

float CircleOfConfusion(float viewDepth)
{
    float defocus = abs(viewDepth - uFocusDistance) / max(viewDepth, 0.0001);
    return clamp(defocus * uCocStrength, 0.0, 1.0) * uMaxBlurPixels;
}

void main()
{
    float centerDepth = LinearizeDepth(texture(uDepthTexture, v_TexCoords).r);
    float radius = CircleOfConfusion(centerDepth);
    vec4 centerSample = texture(uSceneTexture, v_TexCoords);
    vec3 center = centerSample.rgb;

    // At the focus plane the gather radius is effectively zero; skip the taps
    // entirely so in-focus content is bit-for-bit the source texel.
    if (radius < 0.5)
    {
        FragColor = vec4(center, 1.0);
        return;
    }

    vec3 sum = center;
    float weight = 1.0;

    const int kTaps = 12;
    const float kGoldenAngle = 2.39996323;
    for (int i = 0; i < kTaps; ++i)
    {
        float angle = float(i) * kGoldenAngle;
        float tapRadius = radius * sqrt((float(i) + 0.5) / float(kTaps));
        vec2 offset = vec2(cos(angle), sin(angle)) * tapRadius / uResolution;
        vec2 uv = clamp(v_TexCoords + offset, vec2(0.0), vec2(1.0));

        float sampleDepth = LinearizeDepth(texture(uDepthTexture, uv).r);
        // A surface much nearer than the centre must not bleed onto it: that
        // is what would otherwise turn a crisp foreground silhouette into a
        // ghost inside an out-of-focus background.
        float sampleWeight = sampleDepth < centerDepth - 0.35 ? 0.0 : 1.0;
        vec4 tap = texture(uSceneTexture, uv);
        sum += tap.rgb * sampleWeight;
        weight += sampleWeight;
    }

    FragColor = vec4(sum / max(weight, 1.0), 1.0);
}
