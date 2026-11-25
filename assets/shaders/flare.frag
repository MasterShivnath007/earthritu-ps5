#version 330 core
in vec2 vUV;
uniform vec2 uSun;       // screen position, 0..1, y up
uniform float uAspect;
uniform float uIntensity;
out vec4 fragColor;

const float kPi = 3.14159265359;

void main() {
    vec2 p = vec2(vUV.x * uAspect, vUV.y);
    vec2 s = vec2(uSun.x * uAspect, uSun.y);
    vec2 d = p - s;
    float r = length(d);
    vec3 col = vec3(0.0);

    // The source: a tight white core inside a warmer halo.
    float core = exp(-r * 190.0) * 2.6 + exp(-r * 48.0) * 0.45 + exp(-r * 13.0) * 0.06;
    col += vec3(1.0, 0.97, 0.92) * core;

    // Six star rays, plus the long anamorphic streaks that read as a lens.
    float a = atan(d.y, d.x);
    float rays = 0.0;
    for (int i = 0; i < 6; ++i) {
        float ang = float(i) * (kPi / 3.0) + 0.32;
        float w = abs(mod(a - ang + kPi, 2.0 * kPi) - kPi);
        rays += exp(-pow(w / 0.010, 2.0)) * exp(-r * 7.5);
    }
    rays += exp(-pow(abs(d.y) / 0.0016, 2.0)) * exp(-abs(d.x) * 3.4) * 0.85;
    rays += exp(-pow(abs(d.x) / 0.0020, 2.0)) * exp(-abs(d.y) * 4.2) * 0.45;
    col += vec3(1.0, 0.94, 0.82) * rays * 0.60;

    // Faint diffraction rings.
    float halo = exp(-pow((r - 0.030) / 0.006, 2.0)) * 0.20 +
                 exp(-pow((r - 0.068) / 0.012, 2.0)) * 0.06;
    col += vec3(1.0, 0.86, 0.70) * halo;

    // Aperture ghosts: a chain of soft, tinted blobs strung along the line
    // through the optical centre, the way a real multi-element lens throws
    // them.  They are the part of the flare that reads at a glance.
    vec2 c = vec2(0.5 * uAspect, 0.5);
    vec2 axis = s - c;
    for (int i = 0; i < 10; ++i) {
        float t = 0.42 + float(i) * 0.28;
        float rad = 0.018 + 0.0135 * float(i);
        vec2 gp = s - axis * t * 1.45;
        float gl = length(p - gp);
        float disc = smoothstep(rad, rad * 0.12, gl);
        float ring = exp(-pow((gl - rad) / (rad * 0.24), 2.0));
        vec3 tint = vec3(0.36, 0.56, 1.0);
        int k = i % 4;
        if (k == 1) tint = vec3(1.0, 0.42, 0.72);
        else if (k == 2) tint = vec3(0.40, 1.0, 0.78);
        else if (k == 3) tint = vec3(1.0, 0.78, 0.42);
        // A warmer, brighter rim: the chromatic edge of the ghost.
        col += tint * disc * 0.30 + mix(tint, vec3(1.0), 0.45) * ring * 0.42;
    }

    // Very soft wash, so the flare tints the frame instead of floating in it.
    col += vec3(0.55, 0.66, 0.85) * exp(-r * 2.4) * 0.020;

    fragColor = vec4(col * uIntensity, 1.0);
}
