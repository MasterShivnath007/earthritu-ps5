#version 330 core
in vec2 vPanelPx;
uniform sampler2D uGlass;     // blurred live scene, 1/6 resolution
uniform vec2 uResolution;
uniform vec4 uRect;           // panel rect, pixels
uniform float uRadius;
uniform float uAlpha;
uniform float uSat;
uniform float uPad;
out vec4 fragColor;

float sd_round(vec2 p, vec2 half_size, float r) {
    vec2 q = abs(p) - half_size + vec2(r);
    return length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;
}

void main() {
    if (uAlpha <= 0.002) discard;
    vec2 size = uRect.zw;
    float d = sd_round(vPanelPx - size * 0.5, size * 0.5, uRadius);
    float inside = 1.0 - smoothstep(-1.2, 0.4, d);

    // Soft drop shadow in the pad band outside the panel.
    float shadow = 0.0;
    if (d > -1.0) {
        shadow = exp(-max(d, 0.0) / (uPad * 0.42)) * 0.42;
    }

    // Sample the (already blurred) scene behind the glass card.
    vec2 uv = (uRect.xy + vPanelPx) / uResolution;
    uv.y = 1.0 - uv.y;
    vec3 base = texture(uGlass, uv).rgb;
    float luma = dot(base, vec3(0.299, 0.587, 0.114));

    // +20% saturation, then an adaptive dark tint: bright cloud needs a
    // heavier tint than ocean or night for the same text contrast.
    vec3 tuned = mix(vec3(luma), base, uSat);
    float tint_alpha = mix(0.20, 0.50, smoothstep(0.10, 0.60, luma));
    vec3 tinted = mix(tuned, vec3(0.012, 0.026, 0.050), tint_alpha);

    // 1 px inner rim at 18% white.
    float rim = smoothstep(-2.4, -0.7, d) - smoothstep(-0.9, 0.0, d);

    vec3 color = tinted + vec3(0.18) * rim;
    float alpha = (inside + shadow * (1.0 - inside)) * uAlpha;
    fragColor = vec4(color, clamp(alpha, 0.0, 1.0));
}
