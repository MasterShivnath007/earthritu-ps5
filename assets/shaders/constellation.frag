#version 330 core
uniform float uAlpha;
out vec4 fragColor;
void main() {
    fragColor = vec4(vec3(0.52, 0.62, 0.92) * uAlpha, 1.0);
}
