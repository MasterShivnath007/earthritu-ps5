#version 330 core
layout(location = 0) in vec2 aUV;

uniform mat4 uViewProj;
uniform float uRadius;
uniform float uLon0;
uniform float uLon1;
uniform float uMerc0;
uniform float uMerc1;
// Sub-rectangle of the bound texture: a missing tile falls back to its
// ancestor, which covers this tile's corner of a coarser image.
uniform vec2 uUVOrigin;
uniform vec2 uUVScale;

out vec2 vUV;
out vec3 vWorld;
out vec3 vNormal;

void main() {
    // Overlap neighbours by a fraction of a pixel: two quads that meet exactly
    // can leave a hairline crack where the globe shows through, which reads as
    // a dark seam over bright terrain.
    float u = mix(-0.0012, 1.0012, aUV.x);
    float v = mix(-0.0012, 1.0012, aUV.y);
    float lon = radians(mix(uLon0, uLon1, u));
    float merc = mix(uMerc0, uMerc1, v);
    float lat = atan(sinh(merc));
    vec3 unit = vec3(cos(lat) * cos(lon), cos(lat) * sin(lon), sin(lat));
    vWorld = unit * uRadius;
    vNormal = unit;
    vUV = uUVOrigin + aUV * uUVScale;
    gl_Position = uViewProj * vec4(vWorld, 1.0);
}
