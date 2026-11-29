#version 330 core
// Streaks are drawn in CSS pixels on a 1080-tall canvas: the viewport uniform
// is the CSS size, not the framebuffer size.
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aNormal;
layout(location = 2) in vec4 aColor;

uniform vec2 uViewport;
uniform float uWidthAdd;   // widened for the glow pass
uniform float uAlphaScale;

out vec4 vColor;

void main() {
    vec2 p = aPos + aNormal * uWidthAdd;
    gl_Position = vec4(p.x / uViewport.x * 2.0 - 1.0, 1.0 - p.y / uViewport.y * 2.0, 0.0, 1.0);
    vColor = vec4(aColor.rgb, aColor.a * uAlphaScale);
}
