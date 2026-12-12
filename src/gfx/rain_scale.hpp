#pragma once

#include <array>
#include <cmath>
#include <cstdint>

#include "gfx/math.hpp"


namespace nimbus {

// One source of truth for the rainfall screen: the colour bar, the mapping from
// mm/h to a position on that bar, and the opacity curve.  The shader samples the
// very same table, so the legend and the map cannot disagree.
struct RainScale {
    // Legend stops: position along the bar (0 = 0.1 mm/h, 1 = top of the scale).
    static constexpr int kStops = 19;
    struct Stop {
        float at;
        uint32_t rgb;
    };
    static constexpr Stop kRain[kStops] = {
        {0.00f, 0x85C6F9}, {0.26f, 0x85C6F9}, {0.30f, 0x76BAF8}, {0.35f, 0x61A4F4},
        {0.39f, 0x5589EB}, {0.43f, 0x4D69DD}, {0.48f, 0x855ABD}, {0.52f, 0xAF5BA5},
        {0.57f, 0xCE5C93}, {0.61f, 0xEA5B7F}, {0.65f, 0xF66570}, {0.70f, 0xF77A66},
        {0.74f, 0xF8935A}, {0.78f, 0xF8AC4F}, {0.83f, 0xF8C544}, {0.87f, 0xF9DF39},
        {0.91f, 0xFAF033}, {0.96f, 0xFAF932}, {1.00f, 0xFAF83B},
    };
    static constexpr int kSnow = 6;
    static constexpr uint32_t kSnowColours[kSnow] = {0xC2F8F7, 0xAEF1F7, 0x97E7F2,
                                                     0x7ED6E6, 0x69C8DD, 0x54BBD4};

    // mm/h at the four legend ticks, and where each tick sits on the bar.
    // These are the only figures to touch when tuning against a screenshot.
    static constexpr float kTicks[4] = {0.1f, 5.0f, 12.0f, 35.0f};
    static constexpr float kTickAt[4] = {0.00f, 0.52f, 0.78f, 1.00f};

    // Opacity: rain fades in above the dry threshold and tops out below the
    // cloud cap so borders and names stay readable.
    static constexpr float kRainAlphaDry = 0.35f;
    static constexpr float kRainAlphaWet = 0.72f;
    static constexpr float kRainDryRate = 0.1f;
    static constexpr float kRainFullRate = 12.0f;

    static constexpr int kLutSize = 256;

    // Rate -> position on the bar, monotonic piecewise-linear through the ticks.
    static float fraction(float rate) {
        if (!(rate > kTicks[0])) return 0.0f;
        for (int i = 1; i < 4; ++i) {
            if (rate <= kTicks[i]) {
                const float t = (rate - kTicks[i - 1]) / (kTicks[i] - kTicks[i - 1]);
                return kTickAt[i - 1] + t * (kTickAt[i] - kTickAt[i - 1]);
            }
        }
        // Above the top tick the colour stays at the end of the bar.
        const float over = std::log(rate / kTicks[3]) * 0.04f;
        return std::min(1.0f, kTickAt[3] + over);
    }

    static void rgb_of(uint32_t hex, float &r, float &g, float &b) {
        r = static_cast<float>((hex >> 16) & 0xFF) / 255.0f;
        g = static_cast<float>((hex >> 8) & 0xFF) / 255.0f;
        b = static_cast<float>(hex & 0xFF) / 255.0f;
    }

    // Colour at a position on the rain bar (linear interpolation between stops).
    static void colour_at(float at, float &r, float &g, float &b) {
        at = at < 0.0f ? 0.0f : (at > 1.0f ? 1.0f : at);
        for (int i = 1; i < kStops; ++i) {
            if (at <= kRain[i].at) {
                const float span = kRain[i].at - kRain[i - 1].at;
                const float t = span > 0 ? (at - kRain[i - 1].at) / span : 0.0f;
                float r0, g0, b0, r1, g1, b1;
                rgb_of(kRain[i - 1].rgb, r0, g0, b0);
                rgb_of(kRain[i].rgb, r1, g1, b1);
                r = r0 + (r1 - r0) * t;
                g = g0 + (g1 - g0) * t;
                b = b0 + (b1 - b0) * t;
                return;
            }
        }
        rgb_of(kRain[kStops - 1].rgb, r, g, b);
    }

    static void snow_at(float t, float &r, float &g, float &b) {
        t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
        const float pos = t * (kSnow - 1);
        const int i = std::min(kSnow - 2, static_cast<int>(pos));
        const float f = pos - i;
        float r0, g0, b0, r1, g1, b1;
        rgb_of(kSnowColours[i], r0, g0, b0);
        rgb_of(kSnowColours[i + 1], r1, g1, b1);
        r = r0 + (r1 - r0) * f;
        g = g0 + (g1 - g0) * f;
        b = b0 + (b1 - b0) * f;
    }

    struct Rgb {
        float r, g, b;
    };

    static Rgb rain_rgb(float rate) {
        Rgb c{};
        colour_at(fraction(rate), c.r, c.g, c.b);
        return c;
    }

    static Rgb snow_rgb(float rate) {
        Rgb c{};
        snow_at(fraction(rate), c.r, c.g, c.b);
        return c;
    }

    static float rain_alpha(float rate) {
        const float t = nimbus::clampf((rate - kRainDryRate) / (kRainFullRate - kRainDryRate), 0.0f, 1.0f);
        const float s = t * t * (3.0f - 2.0f * t);   // smoothstep
        return kRainAlphaDry + (kRainAlphaWet - kRainAlphaDry) * s;
    }

    // 256 x 1 RGBA table, uploaded once and sampled by the shader.
    static void build_lut(std::array<uint8_t, kLutSize * 4> &out) {
        for (int i = 0; i < kLutSize; ++i) {
            const float at = static_cast<float>(i) / (kLutSize - 1);
            float r, g, b;
            colour_at(at, r, g, b);
            out[i * 4 + 0] = static_cast<uint8_t>(nimbus::clampf(r, 0.0f, 1.0f) * 255.0f + 0.5f);
            out[i * 4 + 1] = static_cast<uint8_t>(nimbus::clampf(g, 0.0f, 1.0f) * 255.0f + 0.5f);
            out[i * 4 + 2] = static_cast<uint8_t>(nimbus::clampf(b, 0.0f, 1.0f) * 255.0f + 0.5f);
            out[i * 4 + 3] = 255;
        }
    }

    static void build_snow_lut(std::array<uint8_t, kLutSize * 4> &out) {
        for (int i = 0; i < kLutSize; ++i) {
            const float at = static_cast<float>(i) / (kLutSize - 1);
            float r, g, b;
            snow_at(at, r, g, b);
            out[i * 4 + 0] = static_cast<uint8_t>(nimbus::clampf(r, 0.0f, 1.0f) * 255.0f + 0.5f);
            out[i * 4 + 1] = static_cast<uint8_t>(nimbus::clampf(g, 0.0f, 1.0f) * 255.0f + 0.5f);
            out[i * 4 + 2] = static_cast<uint8_t>(nimbus::clampf(b, 0.0f, 1.0f) * 255.0f + 0.5f);
            out[i * 4 + 3] = 255;
        }
    }
};


// Pressure: one ramp for the map and the legend, 970-1045 hPa.
struct PressureScale {
    // Colour ramp taken from the zoom.earth pressure legend: deep violet in the
    // deepest lows, near-white at 1013, deep red in the strongest highs.
    static constexpr int kStops = 15;   // 13 stops listed + two clamps below
    struct Stop {
        float hpa;
        uint32_t rgb;
    };
    static constexpr Stop kData[kStops] = {
        {955.0f, 0x32268A}, {969.0f, 0x2A3B91}, {980.0f, 0x3A62A0}, {990.0f, 0x4485A3},
        {1000.0f, 0x5AA6B4}, {1006.0f, 0x8CCDD0}, {1010.0f, 0xB8E0E0}, {1013.0f, 0xF2E9E2},
        {1016.0f, 0xFBE0CF}, {1020.0f, 0xF2B79C}, {1024.0f, 0xE8917A}, {1028.0f, 0xDF7C69},
        {1032.0f, 0xD8514D}, {1038.0f, 0xD33E3E}, {1045.0f, 0xB32D33}};
    static constexpr int kLutSize = 256;
    static constexpr float kLow = 940.0f;
    static constexpr float kSpan = 120.0f;   // 940..1060

    static float fraction(float hpa) {
        const float t = (hpa - kLow) / kSpan;
        return t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
    }

    static void colour_at(float at, float &r, float &g, float &b) {
        at = at < 0.0f ? 0.0f : (at > 1.0f ? 1.0f : at);
        const float hpa = kLow + at * kSpan;
        for (int i = 1; i < kStops; ++i) {
            if (hpa <= kData[i].hpa) {
                const float span = kData[i].hpa - kData[i - 1].hpa;
                const float t = span > 0 ? (hpa - kData[i - 1].hpa) / span : 0.0f;
                float r0, g0, b0, r1, g1, b1;
                RainScale::rgb_of(kData[i - 1].rgb, r0, g0, b0);
                RainScale::rgb_of(kData[i].rgb, r1, g1, b1);
                r = r0 + (r1 - r0) * t;
                g = g0 + (g1 - g0) * t;
                b = b0 + (b1 - b0) * t;
                return;
            }
        }
        RainScale::rgb_of(kData[kStops - 1].rgb, r, g, b);
    }

    static void build_lut(std::array<uint8_t, kLutSize * 4> &out) {
        for (int i = 0; i < kLutSize; ++i) {
            float r, g, b;
            colour_at(static_cast<float>(i) / (kLutSize - 1), r, g, b);
            out[i * 4 + 0] = static_cast<uint8_t>(r * 255.0f + 0.5f);
            out[i * 4 + 1] = static_cast<uint8_t>(g * 255.0f + 0.5f);
            out[i * 4 + 2] = static_cast<uint8_t>(b * 255.0f + 0.5f);
            out[i * 4 + 3] = 255;
        }
    }
};

// Temperature: the zoom.earth bar, -30 to +50 C.  The old ramp was squeezed into
// -5..40, so everything from 0 to -50 C read as the same colour.
struct TemperatureScale {
    static constexpr int kStops = 14;
    struct Stop {
        float c;
        uint32_t rgb;
    };
    // The zoom.earth bar: deep violet cold, teal through the temperate band,
    // then a long hot run that has its own step every few degrees so a 25 C
    // basin, a 35 C plain and a 45 C desert read as three different colours.
    static constexpr Stop kData[kStops] = {
        {-30.0f, 0x4B2E83}, {-20.0f, 0x3D4FB8}, {-10.0f, 0x2E7FC2}, {0.0f, 0x35A5B8},
        {10.0f, 0x4FB286},  {15.0f, 0x79C24A},  {20.0f, 0xC6D94A},  {24.0f, 0xE8C33C},
        {28.0f, 0xF59A23},  {32.0f, 0xEE6A1F},  {36.0f, 0xE83A1F},  {40.0f, 0xD81F2A},
        {45.0f, 0xB80F3A},  {50.0f, 0x7A0E3F}};
    static constexpr int kLutSize = 256;
    static constexpr float kLow = -30.0f;
    static constexpr float kSpan = 80.0f;

    static float fraction(float celsius) {
        const float t = (celsius - kLow) / kSpan;
        return t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
    }

    static void colour_at(float at, float &r, float &g, float &b) {
        at = at < 0.0f ? 0.0f : (at > 1.0f ? 1.0f : at);
        const float c = kLow + at * kSpan;
        for (int i = 1; i < kStops; ++i) {
            if (c <= kData[i].c) {
                const float span = kData[i].c - kData[i - 1].c;
                const float t = span > 0 ? (c - kData[i - 1].c) / span : 0.0f;
                float r0, g0, b0, r1, g1, b1;
                RainScale::rgb_of(kData[i - 1].rgb, r0, g0, b0);
                RainScale::rgb_of(kData[i].rgb, r1, g1, b1);
                r = r0 + (r1 - r0) * t;
                g = g0 + (g1 - g0) * t;
                b = b0 + (b1 - b0) * t;
                return;
            }
        }
        RainScale::rgb_of(kData[kStops - 1].rgb, r, g, b);
    }

    static void build_lut(std::array<uint8_t, kLutSize * 4> &out) {
        for (int i = 0; i < kLutSize; ++i) {
            float r, g, b;
            colour_at(static_cast<float>(i) / (kLutSize - 1), r, g, b);
            out[i * 4 + 0] = static_cast<uint8_t>(r * 255.0f + 0.5f);
            out[i * 4 + 1] = static_cast<uint8_t>(g * 255.0f + 0.5f);
            out[i * 4 + 2] = static_cast<uint8_t>(b * 255.0f + 0.5f);
            out[i * 4 + 3] = 255;
        }
    }
};

}  // namespace nimbus
