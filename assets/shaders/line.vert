#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec4 aColor;
uniform mat4 uViewProj;
uniform float uRadius;
uniform vec3 uCamPos;
uniform vec2 uNdcOffset;
uniform vec3 uLineColor;
uniform float uColorMix;
out vec4 vColor;
out vec4 vBase;
out float vFacing;
void main() {
    vColor = vec4(mix(aColor.rgb, uLineColor, uColorMix), aColor.a);
    vBase = aColor;
    vec3 world = aPos * uRadius;
    // Ground layers are drawn without a depth test so they stay visible over
    // orbital distances; the far hemisphere is removed here instead.
    vFacing = dot(normalize(aPos), normalize(uCamPos - world));
    gl_Position = uViewProj * vec4(world, 1.0);
    // Core profiles only guarantee one-pixel lines; a few offset passes give
    // the border a readable weight on a 4K panel.
    gl_Position.xy += uNdcOffset * gl_Position.w;
}
