#version 330 core
layout(location = 0) in vec2 aPos;   // unit quad 0..1
layout(location = 1) in vec2 aUV;
uniform vec4 uRect;                  // x, y, w, h in NDC
out vec2 vUV;
void main() {
    vUV = vec2(aUV.x, 1.0 - aUV.y);
    vec2 p = uRect.xy + aPos * uRect.zw;
    gl_Position = vec4(p, 0.0, 1.0);
}
