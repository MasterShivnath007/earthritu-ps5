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
// 1 = north polar cap, -1 = south.  Mercator has no data beyond 85.05 deg, so
// the top row of tiles is stretched over the cap; that keeps the ice the same
// colour and sharpness as the imagery around it instead of a dark disc.
uniform float uPoleMode;

out vec2 vUV;
out vec2 vGlobalUV;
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
    if (uPoleMode > 0.5) lat = mix(radians(90.0), radians(85.0511), v);
    else if (uPoleMode < -0.5) lat = mix(radians(-85.0511), radians(-90.0), v);
    vec3 unit = vec3(cos(lat) * cos(lon), cos(lat) * sin(lon), sin(lat));
    vWorld = unit * uRadius;
    vNormal = unit;
    vGlobalUV = vec2(lon / 6.283185307 + 0.5, 0.5 - lat / 3.141592653);
    vUV = uUVOrigin + aUV * uUVScale;
    if (uPoleMode > 0.5) vUV.y = 0.002;
    else if (uPoleMode < -0.5) vUV.y = 0.998;
    gl_Position = uViewProj * vec4(vWorld, 1.0);
}
