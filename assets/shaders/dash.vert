#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec4 aColor;
layout(location = 2) in float aDist;   // cumulative degrees along the line
uniform mat4 uViewProj;
uniform float uRadius;
uniform vec3 uCamPos;
uniform vec3 uLineColor;
uniform float uColorMix;
uniform vec2 uNdcOffset;
out vec4 vColor;
out float vDist;
out float vFacing;
void main() {
    vColor = vec4(mix(aColor.rgb, uLineColor, uColorMix), aColor.a);
    vDist = aDist;
    vec3 world = aPos * uRadius;
    vFacing = dot(normalize(aPos), normalize(uCamPos - world));
    gl_Position = uViewProj * vec4(world, 1.0);
    gl_Position.xy += uNdcOffset * gl_Position.w;
}
