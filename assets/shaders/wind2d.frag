#version 330 core
in vec4 vColor;
out vec4 fragColor;

void main() {
    // Premultiplied so the glow adds without clipping the bright head.
    fragColor = vec4(vColor.rgb * vColor.a, vColor.a);
}
