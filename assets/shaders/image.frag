#version 330 core
in vec2 vUV;
uniform sampler2D uTex;
uniform float uAlpha;
out vec4 fragColor;
void main() {
    vec4 s = texture(uTex, vUV);
    fragColor = vec4(s.rgb, s.a * uAlpha);
}
