#version 330 core
in vec2 vUV;
in vec2 vGlobalUV;
in vec3 vWorld;
in vec3 vNormal;

uniform sampler2D uTile;
uniform sampler2D uOverlay;
uniform sampler2D uNightTex;
uniform sampler2D uOceanMask;
uniform float uLandShadow;
uniform vec3 uSunDir;
uniform vec3 uCamPos;
uniform float uNightMix;
uniform float uNightStrength;
uniform float uNightLights;
uniform float uOverlayMix;
uniform float uOverlayMode;
uniform float uSaturation;
uniform float uBrightness;
uniform float uAlpha;
uniform float uFlatMap;   // 1 = terrain: draw with a fixed two-tone palette
uniform vec3 uDeepColor;
uniform float uPoleMode;

out vec4 fragColor;

vec3 srgb_to_linear(vec3 c) { return pow(max(c, vec3(0.0)), vec3(2.2)); }

void main() {
    if (uOverlayMode > 0.5) {
        vec4 over = texture(uOverlay, vUV);
        float alpha = over.a * uOverlayMix;
        if (alpha < 0.01) discard;
        fragColor = vec4(srgb_to_linear(over.rgb), alpha * uAlpha);
        return;
    }

    // Height bands for the corrections below.  uClose is 1 at and below 120 km
    // and 0 above 300 km: at 50 km a tile is a few km of ground, so a global
    // deep-water reference and a coastline shadow drawn from a 30 km mask no
    // longer describe the scene - they repainted the real shelf, sediment and
    // beach in a flat tone.  Close zoom shows the original pixels.
    float cam_h = length(uCamPos) - 6371000.0;
    float uClose = 1.0 - smoothstep(120000.0, 300000.0, cam_h);

    vec3 sampled;
    if (uPoleMode != 0.0) {
        // The cap has no imagery of its own: average a small band of the top
        // tile so the polar area is a smooth colour instead of radial streaks.
        vec3 a = texture(uTile, vec2(0.18, 0.10)).rgb;
        vec3 b = texture(uTile, vec2(0.82, 0.10)).rgb;
        vec3 c = texture(uTile, vec2(0.50, 0.34)).rgb;
        sampled = (a + b + c) / 3.0;
    } else {
        sampled = texture(uTile, vUV).rgb;
    }
    // Terrain tiles come from different Esri source mosaics: the same ocean
    // can be teal in one tile and cyan in the next.  Classify the pixel and
    // normalise water to one reference colour and land to one grey, per tile.
    // Applied in sRGB before linearisation so the correction is exact.
    bool water = sampled.b > sampled.r + 0.06 && sampled.g > sampled.r + 0.04;
    if (uFlatMap > 0.5) {
        // Terrain: every tile is recoloured to the same land and water tones.
        // Esri's coarse terrain tiles are different renderings (one smooth,
        // one with bathymetry), so matching their means is not enough; a fixed
        // palette makes the tone identical by construction.  The sampled luma
        // is kept as a gentle relief so the terrain still reads.
        float relief = clamp(dot(sampled, vec3(0.299, 0.587, 0.114)), 0.0, 1.0);
        vec3 base = water ? vec3(0.58, 0.82, 0.81) : vec3(0.86, 0.86, 0.85);
        sampled = clamp(base * (0.82 + 0.30 * (0.35 + 0.65 * relief)), 0.0, 1.0);
    } else {
        // Imagery: correct only the deep-water mean of each tile, smoothly
        // faded out as the water brightens.  Open ocean then matches across
        // tiles and zooms while coastal sediment, reefs and shallows keep
        // their original pixels.
        if (water) {
            // Only the deep sea is replaced by the reference tone, faded out
            // as the water brightens.  Coastal sediment, shelves and reefs are
            // brighter and keep their own pixels.
            float depth = smoothstep(0.42, 0.26, sampled.r);
            // Only a faint tint: the satellite pixels keep their own water
            // colour and variation instead of being replaced by a flat tone.
            // Gone below 120 km (uClose): the shelf there is the subject.
            sampled = mix(sampled, uDeepColor, depth * 0.22 * (1.0 - uClose));
        }
    }
    vec3 tex = srgb_to_linear(sampled);
    float luma = dot(tex, vec3(0.2126, 0.7152, 0.0722));
    tex = mix(vec3(luma), tex, uSaturation);
    tex *= uBrightness;

    // Flat, consistent imagery: no sun-angle shading, no view-angle rim and no
    // day/night dimming.  The map reads the same tone everywhere.
    vec3 color = tex;

    // The bundled night map is far too coarse to sit on top of z8 imagery:
    // magnified, its city lights are white blocks.  The night side keeps the
    // cool dimming above and nothing else.

    // Continents sit above the sea: a soft shadow falls on the water that
    // borders land.  The mask is the same ocean map the globe uses, sampled a
    // couple of texels out in six directions so the edge is soft, not a line.
    if (uLandShadow > 0.5) {
        // The mask texel is tens of km on the ground, so the same offsets that
        // read as a soft shore from orbit paint a 62 % dark band over the real
        // beach and shelf at 50 km.  Halve the ring and scale the strength with
        // camera height: ~0.1 below 50 km, full above 1000 km.  cam_h above.
        float shore_scale = mix(0.10, 1.0, smoothstep(50000.0, 1000000.0, cam_h));
        vec2 texel = vec2(1.0 / 2048.0, 1.0 / 1024.0);
        float land_here = 1.0 - texture(uOceanMask, vGlobalUV).r;
        float near_land = 0.0;
        near_land += 1.0 - texture(uOceanMask, vGlobalUV + vec2(1.2, 0.0) * texel).r;
        near_land += 1.0 - texture(uOceanMask, vGlobalUV - vec2(1.2, 0.0) * texel).r;
        near_land += 1.0 - texture(uOceanMask, vGlobalUV + vec2(0.0, 1.2) * texel).r;
        near_land += 1.0 - texture(uOceanMask, vGlobalUV - vec2(0.0, 1.2) * texel).r;
        near_land += 1.0 - texture(uOceanMask, vGlobalUV + vec2(0.65, 0.65) * texel).r;
        near_land += 1.0 - texture(uOceanMask, vGlobalUV - vec2(0.65, 0.65) * texel).r;
        near_land /= 6.0;
        // A second, wider ring gives the falloff a soft tail instead of a band.
        float far_land = 0.0;
        far_land += 1.0 - texture(uOceanMask, vGlobalUV + vec2(2.4, 0.0) * texel).r;
        far_land += 1.0 - texture(uOceanMask, vGlobalUV - vec2(2.4, 0.0) * texel).r;
        far_land += 1.0 - texture(uOceanMask, vGlobalUV + vec2(0.0, 2.4) * texel).r;
        far_land += 1.0 - texture(uOceanMask, vGlobalUV - vec2(0.0, 2.4) * texel).r;
        far_land /= 4.0;
        float sea = 1.0 - land_here;
        float shore = sea * (0.55 * smoothstep(0.06, 0.55, near_land) +
                             0.22 * smoothstep(0.06, 0.55, far_land));
        color *= 1.0 - 0.62 * shore * shore_scale * (1.0 - uClose);
    }

    fragColor = vec4(color, uAlpha);
}
