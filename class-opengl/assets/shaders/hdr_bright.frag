#version 330 core

in vec2 v_TexCoords;
out vec4 FragColor;

uniform sampler2D u_ScreenTexture;
uniform float u_Threshold = 1.0;

void main()
{
    vec3 color = texture(u_ScreenTexture, v_TexCoords).rgb;

    // Soft knee. The old pass was a hard cut: every pixel either contributed
    // its full colour to the blur or nothing. A surface brighter than the
    // threshold therefore had all of itself added back on top of itself by
    // the composite — the sun came out at twice its own brightness and
    // clipped to a flat white disc with a jagged edge along the cut. Ramping
    // the weight in over half an octave keeps the glow proportional to how
    // far past the threshold a pixel is, which leaves the disc's own shading
    // intact.
    float brightness = dot(color, vec3(0.2126, 0.7152, 0.0722));
    float weight = smoothstep(u_Threshold, u_Threshold * 1.5, brightness);

    FragColor = vec4(color * weight, 1.0);
}
