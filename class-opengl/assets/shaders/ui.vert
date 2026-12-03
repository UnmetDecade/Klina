#version 330 core

// Shared vertex shader for the golden core's screen-space geometry. Positions
// arrive in framebuffer pixels with a top-left origin, exactly like the 2D
// canvas the original HTML draws into; this shader only maps them to NDC.

layout(location = 0) in vec2 aPosition; // pixels, origin at the top-left
layout(location = 1) in vec4 aColor;
layout(location = 2) in float aSize;    // point diameter in pixels
layout(location = 3) in float aEdge;    // -1..1 across a line, -1..1 glow axis
layout(location = 4) in vec2 aLocal;    // -1..1 quad coords for glow sprites
layout(location = 5) in float aViewDepth; // >0 for depth-aware particles

uniform vec2 uResolution;

out vec4 vColor;
out float vEdge;
out vec2 vLocal;
out float vViewDepth;

void main()
{
    vec2 ndc = vec2(aPosition.x / uResolution.x * 2.0 - 1.0,
                    1.0 - aPosition.y / uResolution.y * 2.0);

    gl_Position = vec4(ndc, 0.0, 1.0);
    gl_PointSize = aSize;

    vColor = aColor;
    vEdge = aEdge;
    vLocal = aLocal;
    vViewDepth = aViewDepth;
}
