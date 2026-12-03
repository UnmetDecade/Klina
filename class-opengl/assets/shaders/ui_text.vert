#version 330 core

// Screen-space text quads from the offline-baked atlas. Positions arrive in
// framebuffer pixels with a top-left origin, matching the rest of the HUD.

layout(location = 0) in vec2 aPosition;
layout(location = 1) in vec2 aUV;
layout(location = 2) in vec4 aColor;

uniform vec2 uResolution;

out vec2 vUV;
out vec4 vColor;

void main()
{
    vec2 ndc = vec2(aPosition.x / uResolution.x * 2.0 - 1.0,
                    1.0 - aPosition.y / uResolution.y * 2.0);
    gl_Position = vec4(ndc, 0.0, 1.0);
    vUV = aUV;
    vColor = aColor;
}
