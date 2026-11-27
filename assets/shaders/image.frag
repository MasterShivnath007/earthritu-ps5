#version 330 core
in vec2 vUV;
uniform sampler2D uTex;
uniform float uAlpha;
uniform float uRadius;   // 0 = square corners, otherwise fraction of half-size
out vec4 fragColor;
void main() {
    vec4 s = texture(uTex, vUV);
    float alpha = s.a * uAlpha;
    if (uRadius > 0.001) {
        vec2 p = vUV * 2.0 - 1.0;
        vec2 q = abs(p) - (1.0 - uRadius);
        float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - uRadius;
        alpha *= 1.0 - smoothstep(-0.02, 0.02, d);
    }
    fragColor = vec4(s.rgb, alpha);
}
