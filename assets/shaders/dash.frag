#version 330 core
in vec4 vColor;
in float vDist;
in float vFacing;
uniform float uAlpha;
uniform float uPeriod;   // degrees per dash + gap, scaled with altitude
out vec4 fragColor;
void main() {
    float face = smoothstep(-0.03, 0.05, vFacing);
    if (face <= 0.0) discard;
    if (fract(vDist / uPeriod) > 0.45) discard;
    fragColor = vec4(vColor.rgb, vColor.a * uAlpha * face);
}
