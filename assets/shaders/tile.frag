#version 330 core
in vec2 vUV;
in vec3 vWorld;
in vec3 vNormal;

uniform sampler2D uTile;
uniform sampler2D uOverlay;
uniform sampler2D uNightTex;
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
uniform float uTileGain;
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
    vec3 tex = srgb_to_linear(sampled);
    float luma = dot(tex, vec3(0.2126, 0.7152, 0.0722));
    tex = mix(vec3(luma), tex, uSaturation);
    tex *= uBrightness * uTileGain;

    // Flat, consistent imagery: no sun-angle shading and no view-angle rim.
    // The tile layer is a map, not a lit sphere; any screen-wide gradient reads
    // as inconsistent tiles.  Night still gets its cool dimming, which is a
    // property of the scene rather than of the tile.
    vec3 color = tex;
    color = mix(color, color * vec3(0.34, 0.43, 0.62), uNightMix * uNightStrength);
    color += vec3(0.026, 0.048, 0.085) * uNightMix * 0.30;

    // The bundled night map is far too coarse to sit on top of z8 imagery:
    // magnified, its city lights are white blocks.  The night side keeps the
    // cool dimming above and nothing else.

    fragColor = vec4(color, uAlpha);
}
