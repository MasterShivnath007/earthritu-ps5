#version 330 core
in vec2 vUV;
uniform sampler2D uTex;
uniform float uAlpha;
uniform float uRadius;   // 0 = square corners, otherwise fraction of half-size
uniform vec4 uBorderColor;
uniform float uBorderWidth;
out vec4 fragColor;
void main() {
    vec4 s = texture(uTex, vUV);
    float corner = 1.0;
    float border = 0.0;
    if (uRadius > 0.001) {
        vec2 p = vUV * 2.0 - 1.0;
        vec2 q = abs(p) - (1.0 - uRadius);
        float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - uRadius;
        corner = 1.0 - smoothstep(-0.02, 0.02, d);
        if (uBorderWidth > 0.0 && d > -uBorderWidth) border = 1.0;
    }
    vec3 rgb = s.rgb;
    float alpha = s.a * uAlpha * corner;
    if (border > 0.5 && uBorderColor.a > 0.0) {
        rgb = uBorderColor.rgb;
        alpha = uBorderColor.a * uAlpha * corner;
    }
    fragColor = vec4(rgb, alpha);
}
