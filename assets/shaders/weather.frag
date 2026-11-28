#version 330 core
in vec3 vWorld;
in vec3 vNormal;
in vec2 vUV;

uniform sampler2D uData;
uniform int uLayer;             // 0 temperature, 1 humidity, 2 pressure
uniform float uTempMin;
uniform float uTempMax;
uniform float uHumidityMin;
uniform float uHumidityMax;
uniform float uPressureMin;
uniform float uPressureMax;
uniform float uOpacity;
uniform float uContourStep;
uniform float uContourAlpha;
uniform vec3 uSunDir;
uniform float uTime;

out vec4 fragColor;

vec3 temp_color(float t) {
    // Absolute scale: -30 C at 0, +50 C at 1, so Tibet stays deep blue and the
    // Sahara stays blood red no matter what the field's own range is.
    vec3 c0 = vec3(0.063, 0.071, 0.227);  // -30  near-black indigo
    vec3 c1 = vec3(0.106, 0.180, 0.467);  // -15
    vec3 c2 = vec3(0.118, 0.373, 0.659);  //   0
    vec3 c3 = vec3(0.180, 0.608, 0.769);  //   8
    vec3 c4 = vec3(0.247, 0.749, 0.561);  //  16
    vec3 c5 = vec3(0.561, 0.824, 0.294);  //  22
    vec3 c6 = vec3(0.910, 0.839, 0.247);  //  28
    vec3 c7 = vec3(0.949, 0.635, 0.153);  //  33
    vec3 c8 = vec3(0.894, 0.349, 0.110);  //  38
    vec3 c9 = vec3(0.753, 0.114, 0.094);  //  44
    vec3 ca = vec3(0.494, 0.039, 0.063);  //  50  blood
    t = clamp(t, 0.0, 1.0);
    if (t < 0.19) return mix(c0, c1, t / 0.19);
    if (t < 0.375) return mix(c1, c2, (t - 0.19) / 0.185);
    if (t < 0.475) return mix(c2, c3, (t - 0.375) / 0.10);
    if (t < 0.575) return mix(c3, c4, (t - 0.475) / 0.10);
    if (t < 0.65) return mix(c4, c5, (t - 0.575) / 0.075);
    if (t < 0.725) return mix(c5, c6, (t - 0.65) / 0.075);
    if (t < 0.7875) return mix(c6, c7, (t - 0.725) / 0.0625);
    if (t < 0.85) return mix(c7, c8, (t - 0.7875) / 0.0625);
    if (t < 0.925) return mix(c8, c9, (t - 0.85) / 0.075);
    return mix(c9, ca, (t - 0.925) / 0.075);
}

vec3 rain_color(float t) {
    t = clamp(t, 0.0, 1.0);
    return mix(mix(vec3(0.32, 0.12, 0.42), vec3(0.05, 0.48, 0.86), smoothstep(0.0, 0.55, t)),
               vec3(0.50, 1.0, 0.85), smoothstep(0.55, 1.0, t));
}

vec3 pressure_color(float t) {
    t = clamp(t, 0.0, 1.0);
    return mix(mix(vec3(0.42, 0.10, 0.58), vec3(0.08, 0.54, 0.72), smoothstep(0.0, 0.5, t)),
               vec3(0.80, 0.74, 0.46), smoothstep(0.5, 1.0, t));
}

void main() {
    vec4 data = texture(uData, vUV);
    float raw = uLayer == 0 ? data.r : (uLayer == 1 ? data.g : data.b);
    // Cells the model did not fill stay transparent instead of painting a
    // black hole in the field.
    if (raw <= 0.001) discard;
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
    if (uLayer == 0) {
        color = temp_color(norm);
    } else if (uLayer == 1) {
        color = rain_color(norm);
    } else {
        color = pressure_color(norm);
        // Isobars.  At planetary scale they whisper; close to the ground they
        // become a real meteorological overlay.
        float d = abs(fract((value - lo) / uContourStep + 0.5) - 0.5) * uContourStep;
        float line = 1.0 - smoothstep(0.10, 0.34, d);
        color = mix(color, vec3(0.92, 0.97, 1.0), line * 0.62);
        alpha += line * uContourAlpha;
    }

    // A touch more saturation and contrast so the field reads at TV distance.
    float luma = dot(color, vec3(0.299, 0.587, 0.114));
    color = mix(vec3(luma), color, 1.18);
    color = clamp((color - 0.5) * 1.06 + 0.5, 0.0, 1.0);

    // A fine grain keeps the large smooth fields from banding on a TV.
    float grain = fract(sin(dot(vUV * 1483.0 + uTime * 0.01, vec2(12.9898, 78.233))) * 43758.5453);
    color += (grain - 0.5) * 0.012;

    // Dim the layer slightly on the night side but keep it legible.
    float ndl = dot(normalize(vNormal), normalize(uSunDir));
    float night = 1.0 - smoothstep(-0.15, 0.25, ndl);
    color *= 1.0 - night * 0.08;
    alpha *= 1.0 - night * 0.05;

    fragColor = vec4(color, alpha);
}
