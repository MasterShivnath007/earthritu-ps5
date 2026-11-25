#version 330 core
uniform float uAlpha;
out vec4 fragColor;
void main() {
    fragColor = vec4(vec3(0.62, 0.74, 1.0) * uAlpha, 1.0);
}
