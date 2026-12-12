#version 330 core
in vec3 vWorld;
in vec3 vNormal;
in vec2 vUV;

uniform sampler2D uData;
uniform sampler2D uOceanMask;
uniform int uLayer;             // 0 temperature, 1 rain, 2 pressure, 3 wind speed
uniform float uMoving;          // 1 while the camera is moving: cheap taps only
uniform float uTempMin;
uniform float uTempMax;
uniform float uHumidityMin;
uniform float uHumidityMax;
uniform float uPressureMin;
uniform float uPressureMax;
uniform float uOpacity;
uniform float uScrim;       // 1 = dark shade pass under the wind streaks
uniform float uScrimAlpha;
uniform sampler2D uCloudTex;
uniform vec2 uCloudSize;  // source pixels, for the bicubic footprint
uniform float uCloudLayer;
uniform float uCloudMaxAlpha;   // cap: borders and names must stay readable
uniform sampler2D uRainLut;     // 256 x 1, the legend bar
uniform sampler2D uSnowLut;
uniform vec4 uRainTicks;        // mm/h at the legend ticks
uniform vec4 uRainFracs;        // where those ticks sit on the bar
uniform float uRainDryRate;
uniform float uRainFullRate;
uniform float uRainAlphaDry;
uniform float uRainAlphaWet;
uniform float uRainMaxRate;     // top of the stored range
uniform vec2 uDataSize;
uniform sampler2D uRainTex;
uniform vec2 uRainSize;
uniform float uRainLayer;
uniform float uRainLogK;
uniform sampler2D uTempTex;
uniform vec2 uTempSize;
uniform float uTempLayer;
uniform float uGisCloud;
uniform float uGisRain;
uniform float uContourStep;
uniform float uContourAlpha;
uniform sampler2D uPressureLut;
uniform sampler2D uTempLut;   // -30..50 C, the reference bar
uniform sampler2D uDemTex;    // 0.2 deg elevation, metres
uniform sampler2D uDemCoarse;  // 0.6 deg model-scale mean, metres
uniform sampler2D uPressureTex;
uniform vec2 uPressureSize;
uniform float uPressureLayer;
// Inline isobar labels, zoom.earth style: up to 48 rotated rects in scene
// pixels (gl_FragCoord space, origin bottom-left).  The isobar line is
// interrupted inside each rect, so the value reads as part of the line:
// -------- 1016 -------- rather than a box sitting next to it.
uniform int uIsobarLabelCount;
// Bounding box of every label rect.  Almost every fragment is outside it, and
// skipping the 48-iteration loop there is the difference between the pressure
// layer costing milliseconds and costing the frame: at 4800x2700 the loop alone
// was ~6 billion ALU ops per frame whenever a filter was on.
uniform vec4 uIsobarLabelBounds;   // min x, min y, max x, max y
uniform vec4 uIsobarLabelRect[48];   // cx, cy, half-width, half-height (scene px)
uniform vec2 uIsobarLabelRot[48];    // cos(angle), sin(angle) of the text run
uniform float uPressureDebug;   // 1 = paint the field magenta, for coverage tests
uniform vec3 uSunDir;
uniform float uTime;

out vec4 fragColor;

// One stop every two degrees from -30 C to +50 C: the ramp has its own
// shade for every couple of degrees, so a hot region shows its structure
// instead of one flat band of red.
const vec3 kTempStops[41] = vec3[41](
    vec3(0.106, 0.106, 0.290),
    vec3(0.114, 0.125, 0.345),
    vec3(0.122, 0.149, 0.404),
    vec3(0.129, 0.176, 0.463),
    vec3(0.137, 0.208, 0.522),
    vec3(0.145, 0.239, 0.573),
    vec3(0.149, 0.275, 0.624),
    vec3(0.153, 0.318, 0.671),
    vec3(0.153, 0.365, 0.710),
    vec3(0.153, 0.416, 0.745),
    vec3(0.153, 0.471, 0.776),
    vec3(0.149, 0.525, 0.800),
    vec3(0.145, 0.584, 0.816),
    vec3(0.157, 0.639, 0.820),
    vec3(0.169, 0.694, 0.808),
    vec3(0.188, 0.745, 0.780),
    vec3(0.220, 0.792, 0.737),
    vec3(0.259, 0.835, 0.682),
    vec3(0.302, 0.871, 0.620),
    vec3(0.353, 0.898, 0.553),
    vec3(0.416, 0.918, 0.482),
    vec3(0.486, 0.933, 0.412),
    vec3(0.569, 0.941, 0.341),
    vec3(0.659, 0.941, 0.278),
    vec3(0.753, 0.933, 0.220),
    vec3(0.847, 0.918, 0.176),
    vec3(0.937, 0.886, 0.165),
    vec3(0.969, 0.824, 0.153),
    vec3(0.969, 0.745, 0.133),
    vec3(0.965, 0.659, 0.118),
    vec3(0.957, 0.569, 0.102),
    vec3(0.949, 0.478, 0.086),
    vec3(0.937, 0.384, 0.075),
    vec3(0.914, 0.290, 0.067),
    vec3(0.878, 0.200, 0.063),
    vec3(0.827, 0.114, 0.063),
    vec3(0.753, 0.055, 0.071),
    vec3(0.659, 0.024, 0.078),
    vec3(0.541, 0.016, 0.071),
    vec3(0.416, 0.008, 0.063),
    vec3(0.290, 0.000, 0.035));

vec3 temp_color(float t) {
    t = clamp(t, 0.0, 1.0) * 40.0;
    int i = int(floor(t));
    int j = min(i + 1, 40);
    return mix(kTempStops[i], kTempStops[j], t - float(i));
}

vec3 wind_color(float t) {
    // 0-120 km/h, the scale on the wind legend.
    vec3 c0 = vec3(0.29, 0.23, 0.56);
    vec3 c1 = vec3(0.25, 0.42, 0.78);
    vec3 c2 = vec3(0.27, 0.72, 0.63);
    vec3 c3 = vec3(0.85, 0.85, 0.29);
    vec3 c4 = vec3(0.95, 0.63, 0.24);
    vec3 c5 = vec3(0.88, 0.29, 0.29);
    vec3 c6 = vec3(0.72, 0.22, 0.55);
    t = clamp(t, 0.0, 1.0);
    if (t < 1.0 / 6.0) return mix(c0, c1, t * 6.0);
    if (t < 2.0 / 6.0) return mix(c1, c2, (t - 1.0 / 6.0) * 6.0);
    if (t < 3.0 / 6.0) return mix(c2, c3, (t - 2.0 / 6.0) * 6.0);
    if (t < 4.0 / 6.0) return mix(c3, c4, (t - 3.0 / 6.0) * 6.0);
    if (t < 5.0 / 6.0) return mix(c4, c5, (t - 4.0 / 6.0) * 6.0);
    return mix(c5, c6, (t - 5.0 / 6.0) * 6.0);
}

vec3 rain_color(float rate) {
    // mm/h, the zoom.earth ramp.  Chained smoothsteps, no arrays: portable on
    // every driver and smooth by construction.
    vec3 c = vec3(0.522, 0.776, 0.976);                                   // 0.1
    c = mix(c, vec3(0.408, 0.675, 0.957), smoothstep(0.1, 0.5, rate));    // 0.5
    c = mix(c, vec3(0.302, 0.420, 0.875), smoothstep(0.5, 1.5, rate));    // 1.5
    c = mix(c, vec3(0.537, 0.353, 0.729), smoothstep(1.5, 3.0, rate));    // 3
    c = mix(c, vec3(0.718, 0.357, 0.631), smoothstep(3.0, 5.0, rate));    // 5
    c = mix(c, vec3(0.859, 0.353, 0.525), smoothstep(5.0, 8.0, rate));    // 8
    c = mix(c, vec3(0.925, 0.447, 0.384), smoothstep(8.0, 12.0, rate));   // 12
    c = mix(c, vec3(0.973, 0.706, 0.298), smoothstep(12.0, 20.0, rate));  // 20
    c = mix(c, vec3(0.977, 0.929, 0.200), smoothstep(20.0, 35.0, rate));  // 35+
    return c;
}

vec3 snow_color(float rate) {
    vec3 c = vec3(0.847, 0.976, 0.980);                                  // 0.1
    c = mix(c, vec3(0.635, 0.867, 0.875), smoothstep(0.1, 0.5, rate));   // 0.5
    c = mix(c, vec3(0.478, 0.816, 0.875), smoothstep(0.5, 1.5, rate));   // 1.5
    c = mix(c, vec3(0.310, 0.714, 0.824), smoothstep(1.5, 4.0, rate));   // 4+
    return c;
}

vec3 pressure_color(float t) {
    t = clamp(t, 0.0, 1.0);
    return mix(mix(vec3(0.42, 0.10, 0.58), vec3(0.08, 0.54, 0.72), smoothstep(0.0, 0.5, t)),
               vec3(0.80, 0.74, 0.46), smoothstep(0.5, 1.0, t));
}

// Cloud from the NASA enhanced infrared product: the surface is neutral grey,
// cloud tops are brighter and tinted.  Colour is the key - grey stays clear.
float gibs_cloud(vec4 c) {
    float mx = max(max(c.r, c.g), c.b);
    float mn = min(min(c.r, c.g), c.b);
    float sat = mx > 0.001 ? (mx - mn) / mx : 0.0;
    float lum = dot(c.rgb, vec3(0.299, 0.587, 0.114));
    return clamp(clamp((sat - 0.18) / 0.15, 0.0, 1.0) +
                 clamp((lum - 0.72) / 0.20, 0.0, 1.0) * 0.9, 0.0, 1.0);
}

// Catmull-Rom bicubic fetch of the rain channel.  Magnification then has a
// continuous derivative, so a 1 degree field stops looking like squares.
float rain_bicubic(vec2 uv, vec2 size) {
    vec2 texel = 1.0 / size;
    vec2 pos = uv * size - 0.5;
    vec2 f = fract(pos);
    vec2 base = pos - f;
    vec4 wx = vec4((-f.x * f.x * f.x + 2.0 * f.x * f.x - f.x) * 0.5,
                   (3.0 * f.x * f.x * f.x - 5.0 * f.x * f.x + 2.0) * 0.5,
                   (-3.0 * f.x * f.x * f.x + 4.0 * f.x * f.x + f.x) * 0.5,
                   (f.x * f.x * f.x - f.x * f.x) * 0.5);
    vec4 wy = vec4((-f.y * f.y * f.y + 2.0 * f.y * f.y - f.y) * 0.5,
                   (3.0 * f.y * f.y * f.y - 5.0 * f.y * f.y + 2.0) * 0.5,
                   (-3.0 * f.y * f.y * f.y + 4.0 * f.y * f.y + f.y) * 0.5,
                   (f.y * f.y * f.y - f.y * f.y) * 0.5);
    float acc = 0.0;
    for (int j = 0; j < 4; ++j) {
        float ty = (base.y + float(j) - 0.5) * texel.y;
        vec4 tap = vec4(texture(uData, vec2((base.x - 0.5) * texel.x, ty)).g,
                        texture(uData, vec2((base.x + 0.5) * texel.x, ty)).g,
                        texture(uData, vec2((base.x + 1.5) * texel.x, ty)).g,
                        texture(uData, vec2((base.x + 2.5) * texel.x, ty)).g);
        acc += dot(tap, wx) * wy[j];
    }
    return acc;
}

float pressure_bicubic(vec2 uv, vec2 size) {
    vec2 texel = 1.0 / size;
    vec2 pos = uv * size - 0.5;
    vec2 f = fract(pos);
    vec2 base = pos - f;
    vec4 wx = vec4((-f.x * f.x * f.x + 2.0 * f.x * f.x - f.x) * 0.5,
                   (3.0 * f.x * f.x * f.x - 5.0 * f.x * f.x + 2.0) * 0.5,
                   (-3.0 * f.x * f.x * f.x + 4.0 * f.x * f.x + f.x) * 0.5,
                   (f.x * f.x * f.x - f.x * f.x) * 0.5);
    vec4 wy = vec4((-f.y * f.y * f.y + 2.0 * f.y * f.y - f.y) * 0.5,
                   (3.0 * f.y * f.y * f.y - 5.0 * f.y * f.y + 2.0) * 0.5,
                   (-3.0 * f.y * f.y * f.y + 4.0 * f.y * f.y + f.y) * 0.5,
                   (f.y * f.y * f.y - f.y * f.y) * 0.5);
    float acc = 0.0;
    for (int j = 0; j < 4; ++j) {
        float ty = (base.y + float(j) - 0.5) * texel.y;
        vec4 tap = vec4(texture(uPressureTex, vec2((base.x - 0.5) * texel.x, ty)).r,
                        texture(uPressureTex, vec2((base.x + 0.5) * texel.x, ty)).r,
                        texture(uPressureTex, vec2((base.x + 1.5) * texel.x, ty)).r,
                        texture(uPressureTex, vec2((base.x + 2.5) * texel.x, ty)).r);
        acc += dot(tap, wx) * wy[j];
    }
    return acc;
}

float temp_hi_bicubic(vec2 uv, vec2 size) {
    vec2 texel = 1.0 / size;
    vec2 pos = uv * size - 0.5;
    vec2 f = fract(pos);
    vec2 base = pos - f;
    vec4 wx = vec4((-f.x * f.x * f.x + 2.0 * f.x * f.x - f.x) * 0.5,
                   (3.0 * f.x * f.x * f.x - 5.0 * f.x * f.x + 2.0) * 0.5,
                   (-3.0 * f.x * f.x * f.x + 4.0 * f.x * f.x + f.x) * 0.5,
                   (f.x * f.x * f.x - f.x * f.x) * 0.5);
    vec4 wy = vec4((-f.y * f.y * f.y + 2.0 * f.y * f.y - f.y) * 0.5,
                   (3.0 * f.y * f.y * f.y - 5.0 * f.y * f.y + 2.0) * 0.5,
                   (-3.0 * f.y * f.y * f.y + 4.0 * f.y * f.y + f.y) * 0.5,
                   (f.y * f.y * f.y - f.y * f.y) * 0.5);
    float acc = 0.0;
    for (int j = 0; j < 4; ++j) {
        float ty = (base.y + float(j) - 0.5) * texel.y;
        vec4 tap = vec4(texture(uTempTex, vec2((base.x - 0.5) * texel.x, ty)).r,
                        texture(uTempTex, vec2((base.x + 0.5) * texel.x, ty)).r,
                        texture(uTempTex, vec2((base.x + 1.5) * texel.x, ty)).r,
                        texture(uTempTex, vec2((base.x + 2.5) * texel.x, ty)).r);
        acc += dot(tap, wx) * wy[j];
    }
    return acc;
}

// ---------------------------------------------------------------------------
// Coast rendering, one config block.  The coast is not a vector layer here:
// it comes from the land/ocean mask, so the stroke always lines up with the
// shore and is sized in screen pixels - constant at every zoom.
uniform float uCoastFade;              // faint at world view, full up close
uniform sampler2D uCoastSdf;           // sqrt-encoded distance to the shore
uniform vec2 uCoastSdfSize;
uniform float uCoastCellDeg;

// Coast: config block.  The stroke reads one distance field, sized in screen
// pixels, so it stays exact at every zoom.
const float kCoastStrokePx = 0.7;      // half-width of the line, screen px
const vec3  kCoastStrokeCol = vec3(0.165, 0.129, 0.094);   // #2A2118
const float kCoastStrokeAlpha = 0.80;
float g_coast_cells = 0.0;             // written by coast_fx, kept for tests

vec3 coast_fx(vec3 color, float strength) {
    if (textureSize(uCoastSdf, 0).x < 2) return color;
    // sqrt encoding: 0.5 = shore, +-1 = +-64 cells, positive on land.
    float r = texture(uCoastSdf, vUV).r;
    float sgn = r >= 0.5 ? 1.0 : -1.0;
    float s = (abs(r - 0.5) * 2.0);
    float cells = sgn * 64.0 * s * s;
    g_coast_cells = cells;
    float d_uv = cells * uCoastCellDeg / 360.0;
    float uv_per_px = max(length(fwidth(vUV)), 1e-7);
    float d_px = d_uv / uv_per_px;

    // No shadow.  A 9 px, 32 % darkening band on the land side of every shore
    // was drawn over the weather field, so a 27 C coastal cell rendered as a
    // darker olive than the same 27 C 20 km inland: false colour along every
    // coastline, on every continent.  The stroke below is the whole effect now.

    // Stroke: 1.4 px wide at half depth, antialiased by the distance itself.
    float line = 1.0 - smoothstep(kCoastStrokePx - 0.3, kCoastStrokePx + 0.3, abs(d_px));
    return mix(color, kCoastStrokeCol, line * kCoastStrokeAlpha * uCoastFade * strength);
}

float rain_tex_bicubic(vec2 uv, vec2 size) {
    vec2 texel = 1.0 / size;
    vec2 pos = uv * size - 0.5;
    vec2 f = fract(pos);
    vec2 base = pos - f;
    vec4 wx = vec4((-f.x * f.x * f.x + 2.0 * f.x * f.x - f.x) * 0.5,
                   (3.0 * f.x * f.x * f.x - 5.0 * f.x * f.x + 2.0) * 0.5,
                   (-3.0 * f.x * f.x * f.x + 4.0 * f.x * f.x + f.x) * 0.5,
                   (f.x * f.x * f.x - f.x * f.x) * 0.5);
    vec4 wy = vec4((-f.y * f.y * f.y + 2.0 * f.y * f.y - f.y) * 0.5,
                   (3.0 * f.y * f.y * f.y - 5.0 * f.y * f.y + 2.0) * 0.5,
                   (-3.0 * f.y * f.y * f.y + 4.0 * f.y * f.y + f.y) * 0.5,
                   (f.y * f.y * f.y - f.y * f.y) * 0.5);
    float acc = 0.0;
    for (int j = 0; j < 4; ++j) {
        float ty = (base.y + float(j) - 0.5) * texel.y;
        vec4 tap = vec4(texture(uRainTex, vec2((base.x - 0.5) * texel.x, ty)).r,
                        texture(uRainTex, vec2((base.x + 0.5) * texel.x, ty)).r,
                        texture(uRainTex, vec2((base.x + 1.5) * texel.x, ty)).r,
                        texture(uRainTex, vec2((base.x + 2.5) * texel.x, ty)).r);
        acc += dot(tap, wx) * wy[j];
    }
    return acc;
}

// mm/h -> position on the legend bar.  The ticks and their positions are the
// same numbers the legend is drawn from, so the two can never drift apart.
float rain_fraction(float rate) {
    if (rate <= uRainTicks.x) return uRainFracs.x;
    float at = uRainFracs.w;
    for (int i = 1; i < 4; ++i) {
        float lo = i == 1 ? uRainTicks.x : (i == 2 ? uRainTicks.y : uRainTicks.z);
        float hi = i == 1 ? uRainTicks.y : (i == 2 ? uRainTicks.z : uRainTicks.w);
        float flo = i == 1 ? uRainFracs.x : (i == 2 ? uRainFracs.y : uRainFracs.z);
        float fhi = i == 1 ? uRainFracs.y : (i == 2 ? uRainFracs.z : uRainFracs.w);
        if (rate <= hi) {
            return mix(flo, fhi, (rate - lo) / max(0.0001, hi - lo));
        }
    }
    return at;
}

void main() {
    vec4 data = texture(uData, vUV);
    float raw = uLayer == 0 ? data.r : (uLayer == 1 ? data.g : (uLayer == 2 ? data.b : data.a));
    if (uLayer == 1) {
        // Bicubic only where it is needed: the rain rate, at the zoom levels
        // where the field is magnified.
        raw = clamp(rain_bicubic(vUV, uDataSize), 0.0, 1.0);
    }
    // Pressure at the model's own 0.25 degrees: the coarse grid stepped at
    // every cell and its contour was not the contour the labels were fitted
    // to.  Sampled bicubically, exactly as the label pass models it.
    if (uLayer == 2 && uPressureLayer > 0.5) {
        // Catmull-Rom, exactly as the label pass models it.  A single bilinear
        // tap at 0.25 degrees makes the iso-line run along cell edges; at city
        // zoom that draws a staircase, not a contour.
        raw = clamp(pressure_bicubic(vUV, uPressureSize), 0.0, 1.0);
    }
    // Temperature at the model's own 0.25 degrees.  The fine frame is a single
    // R8 channel of (C + 90) / 150; decoding it here rather than below keeps
    // the discard guard honest, because that guard tests the coarse channel,
    // which is zero of 255 in exactly the state where only the fine field
    // exists.  uTempLayer is set by earth.cpp only once a fine frame has been
    // uploaded, so a zeroed texture can never be sampled as -90 C.
    float temp_hi = 0.0;
    if (uLayer == 0 && uTempLayer > 0.5) {
        // While the camera moves the 16-tap Catmull-Rom is not worth its cost:
        // one LINEAR tap of the same R8 field decodes to the same temperature
        // and the pattern is sliding under the camera anyway.  Settled, the
        // bicubic stands.
        float hi = uMoving > 0.5 ? texture(uTempTex, vUV).r
                                 : temp_hi_bicubic(vUV, uTempSize);
        temp_hi = mix(-90.0, 60.0, clamp(hi, 0.0, 1.0));
    }
    // Cells the model did not fill stay transparent instead of painting a
    // black hole in the field.
    // A calm wind cell is a real zero, not missing data: keep it opaque.
    if (uRainLayer > 0.5) {
        // Rate field from the worker: decode the log encoding, interpolate the
        // rate bicubically, then colour it.  The legend and the map share the
        // table, so they cannot disagree.
        float v = clamp(rain_tex_bicubic(vUV, uRainSize), 0.0, 1.0);
        float rate = exp(v * uRainLogK) - 1.0;
        float at = rain_fraction(rate);
        vec3 rain_rgb = texture(uRainLut, vec2(at, 0.5)).rgb;
        vec3 snow_rgb = texture(uSnowLut, vec2(at, 0.5)).rgb;
        float temp_c = mix(-60.0, 60.0, texture(uData, vUV).r);
        float snow = 1.0 - smoothstep(-0.5, 0.5, temp_c);   // heuristic: 2 m temperature
        float t = clamp((rate - uRainDryRate) / max(0.0001, uRainFullRate - uRainDryRate),
                        0.0, 1.0);
        float a = mix(uRainAlphaDry, uRainAlphaWet, t * t * (3.0 - 2.0 * t));
        a *= smoothstep(0.0, 0.6, rate);
        if (a < 0.01) discard;
        fragColor = vec4(coast_fx(mix(rain_rgb, snow_rgb, snow), 1.0), a);
        return;
    }
    if (uCloudLayer > 0.5) {
        // One global cloud-amount field, magnified with a Catmull-Rom bicubic so
        // that close zoom shows a smooth gradient instead of square texels.
        vec2 texel = 1.0 / uCloudSize;
        vec2 pos = vUV * uCloudSize - 0.5;
        vec2 f = fract(pos);
        vec2 base = pos - f;

        vec4 wx = vec4((-f.x * f.x * f.x + 2.0 * f.x * f.x - f.x) * 0.5,
                       (3.0 * f.x * f.x * f.x - 5.0 * f.x * f.x + 2.0) * 0.5,
                       (-3.0 * f.x * f.x * f.x + 4.0 * f.x * f.x + f.x) * 0.5,
                       (f.x * f.x * f.x - f.x * f.x) * 0.5);
        vec4 wy = vec4((-f.y * f.y * f.y + 2.0 * f.y * f.y - f.y) * 0.5,
                       (3.0 * f.y * f.y * f.y - 5.0 * f.y * f.y + 2.0) * 0.5,
                       (-3.0 * f.y * f.y * f.y + 4.0 * f.y * f.y + f.y) * 0.5,
                       (f.y * f.y * f.y - f.y * f.y) * 0.5);

        // Bilinear instead of the 16-tap Catmull-Rom: the cloud field is a
        // smooth veil, and this pass runs under every filter.
        float amount = clamp(texture(uCloudTex, vUV).r, 0.0, 1.0);
        // Soft but clean edges: clear sky stays clear, thin cloud is a veil,
        // overcast is a bright sheet the map still reads through.
        float veil = textureLod(uCloudTex, vUV, 4.0).r * 0.03;
        float a = min(uCloudMaxAlpha, smoothstep(0.30, 0.95, amount) * uCloudMaxAlpha + veil);
        if (a < 0.02) discard;
        vec3 c = mix(vec3(0.949, 0.957, 0.973), vec3(0.788, 0.804, 0.847),
                     smoothstep(0.35, 0.95, amount));
        fragColor = vec4(c, a);
        return;
    }
    if (uScrim > 0.5) {
        fragColor = vec4(0.016, 0.035, 0.063, uScrimAlpha);
        return;
    }
    // The pressure layer paints every pixel of the sphere: a missing sample must
    // read as the neutral pressure, not as a hole.
    if (uLayer == 2) raw = max(raw, 0.001);
    if (raw <= 0.001 && uLayer != 3 && !(uLayer == 0 && uTempLayer > 0.5)) discard;
    // Decode the stored normalised channel back to real units, then map it
    // across the current field's range.  The legend and the colours therefore
    // describe the same values, and pressure contours can use true hPa.
    float value = uLayer == 0 ? mix(-60.0, 60.0, raw)
                              : (uLayer == 1 ? raw * 20.0 : mix(880.0, 1060.0, raw));
    float lo = uLayer == 0 ? uTempMin : (uLayer == 1 ? 0.0 : uPressureMin);
    float hi = uLayer == 0 ? uTempMax : (uLayer == 1 ? 20.0 : uPressureMax);
    float norm = clamp((value - lo) / max(0.0001, hi - lo), 0.0, 1.0);

    vec3 color;
    float alpha = uOpacity;
    if (uLayer == 3) {
        // The wind ramp is authored in sRGB; the field is composited in linear
        // space, where the same numbers read much lighter.
        color = pow(wind_color(data.a), vec3(2.2));
    } else if (uLayer == 0) {
        // With a fine frame bound the temperature comes from it outright; the
        // coarse 1 degree decode above is only the fallback.
        if (uTempLayer > 0.5) value = temp_hi;
        // The same terrain downscaling the fine path uses, applied here as well:
        // the coarse 1 degree field draws whenever the 0.25 degree frame has not
        // arrived, and without this the map went smooth again in exactly that
        // state - which is what the console was showing.
        float e_fine = texture(uDemTex, vUV).r;
        e_fine = e_fine * e_fine * 9000.0;                 // sqrt-encoded metres
        float e_coarse = texture(uDemCoarse, vUV).r;
        e_coarse = e_coarse * e_coarse * 9000.0;
        // 8.0 K/km sits between the standard 6.5 K/km lapse rate and the dry
        // adiabatic 9.8 K/km.  The 0.6 degree reference is sharper than the old
        // 1.0 degree mean, so this keeps the ridge-to-valley amplitude of the
        // previous map while making the gradient itself visible at close zoom.
        if (e_fine > 5.0) value += clamp(-8.0 * (e_fine - e_coarse) / 1000.0, -8.0, 8.0);
        float tt = clamp((value - uTempMin) / max(0.0001, uTempMax - uTempMin), 0.0, 1.0);
        color = texture(uTempLut, vec2(tt, 0.5)).rgb;
    } else if (uLayer == 1) {
        // Interpolate the rate first, then colour it: never interpolate colours.
        float rate = clamp(raw, 0.0, 1.0) * uRainMaxRate;
        float at = rain_fraction(rate);
        float temp_c = mix(-60.0, 60.0, data.r);
        // Phase: a 1 K blend around freezing rather than a hard line.  This is a
        // heuristic - the model's 2 m temperature stands in for the wet bulb.
        float snow = 1.0 - smoothstep(-0.5, 0.5, temp_c);
        vec3 rain_rgb = texture(uRainLut, vec2(at, 0.5)).rgb;
        vec3 snow_rgb = texture(uSnowLut, vec2(at, 0.5)).rgb;
        color = mix(rain_rgb, snow_rgb, snow);
        float t = clamp((rate - uRainDryRate) / max(0.0001, uRainFullRate - uRainDryRate),
                        0.0, 1.0);
        alpha = mix(uRainAlphaDry, uRainAlphaWet, t * t * (3.0 - 2.0 * t));
        // Feather the dry edge so cells fade out instead of ending on a step.
        // Dry edge as it was before the refactor: drizzle below ~1 mm/h is
        // dropped so the cells read instead of a wash of pale blue.
        alpha *= smoothstep(0.6, 1.6, rate);
    } else if (uLayer == 2) {
        // One ramp for map and legend: 970..1045 hPa through a 256-entry table.
        float pt = clamp((value - 940.0) / 120.0, 0.0, 1.0);
        color = texture(uPressureLut, vec2(pt, 0.5)).rgb * 0.62;   // field held down so lines and streaks read
        // Isobars.  At planetary scale they whisper; close to the ground they
        // become a real meteorological overlay.
        // Only on the model's own 0.25 degree field: the coarse 1 degree grid
        // steps at every cell and its contour is not the line the labels are
        // fitted to.  That fallback drew the staircase the console showed
        // after every data refresh, so it draws the field colour only.
        if (uPressureLayer > 0.5) {
        // Isobars: constant screen width, antialiased by distance to the line,
        // with a dark under-stroke so white survives the pale 1015 hPa band.
        float step_hpa = max(uContourStep, 0.5);
        float d = abs(fract((value - lo) / step_hpa + 0.5) - 0.5) * step_hpa;
        // Width in screen pixels, not in hPa.  d / fwidth(value) is the distance
        // to the line in pixels, so the stroke stays the same weight where the
        // field is steep and where it is flat; a width taken straight from
        // fwidth went fat wherever the quantised field stepped and vanished in
        // the flat cells, which read as a bold patch here and a gap there.
        // True perpendicular distance to the line in screen pixels: d is in
        // hPa, |grad screen value| is hPa per pixel, so the ratio is pixels.
        // fwidth() takes the larger of the two partials, which stretched the
        // stroke by up to sqrt(2) on a diagonal contour and left it soft.
        vec2 gv = vec2(dFdx(value), dFdy(value));
        float gm = length(gv);
        float dpx = (gm > 1e-5) ? d / gm : 99.0;
        // ~2 scene px of solid white with a 1.3 px feather.  At 1.4 px the peak
        // only reached full white when a pixel centre happened to land on the
        // contour, so the same line read bright in one place and washed out in
        // another - the "bolder in some places" the contour had.
        float line = 1.0 - smoothstep(0.85, 2.15, dpx);
        // Break the line where a label sits.  The rects arrive already
        // converted to this framebuffer's pixel space with y flipped, and the
        // rotation is the text run's angle, so one rotated-rect test per
        // label is all the cost there is - at most 8 iterations.
        if (uIsobarLabelCount > 0 &&
            gl_FragCoord.x > uIsobarLabelBounds.x && gl_FragCoord.x < uIsobarLabelBounds.z &&
            gl_FragCoord.y > uIsobarLabelBounds.y && gl_FragCoord.y < uIsobarLabelBounds.w) {
            vec2 lp = gl_FragCoord.xy;
            for (int li = 0; li < 48; ++li) {
                if (li >= uIsobarLabelCount) break;
                vec2 dl = lp - uIsobarLabelRect[li].xy;
                float ru = dl.x * uIsobarLabelRot[li].x - dl.y * uIsobarLabelRot[li].y;
                float rv = -dl.x * uIsobarLabelRot[li].y - dl.y * uIsobarLabelRot[li].x;
                if (abs(ru) < uIsobarLabelRect[li].z && abs(rv) < uIsobarLabelRect[li].w) {
                    line = 0.0;
                    break;
                }
            }
        }
        // No dark halo: it printed a grey band along every isobar over the
        // pale terrain map, which read as dirt around the lines.
        color = mix(color, vec3(1.0), line * uContourAlpha);
        alpha += line * uContourAlpha;
        }
    }

    // A touch more saturation and contrast so the temperature field reads at
    // TV distance.  The wind ramp is already dark and saturated: stretching it
    // toward mid grey only washed it out.
    float luma = dot(color, vec3(0.299, 0.587, 0.114));
    color = mix(vec3(luma), color, uLayer == 3 ? 1.0 : 1.18);
    color = clamp((color - 0.5) * (uLayer == 3 ? 1.0 : 1.06) + 0.5, 0.0, 1.0);

    color = coast_fx(color, 1.0);

    // A fine grain keeps the large smooth fields from banding on a TV.
    float grain = fract(sin(dot(vUV * 1483.0 + uTime * 0.01, vec2(12.9898, 78.233))) * 43758.5453);
    color += (grain - 0.5) * 0.012;

    // Dim the layer slightly on the night side but keep it legible.
    float ndl = dot(normalize(vNormal), normalize(uSunDir));
    float night = 1.0 - smoothstep(-0.15, 0.25, ndl);
    color *= 1.0 - night * 0.08;
    alpha *= 1.0 - night * 0.05;

    if (uLayer == 2 && uPressureDebug > 0.5) {
        fragColor = vec4(1.0, 0.0, 1.0, 1.0);   // coverage test: magenta = painted
        return;
    }
    fragColor = vec4(color, alpha);
}
