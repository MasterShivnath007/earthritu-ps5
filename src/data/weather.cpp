#include "data/weather.hpp"

#include <algorithm>
#include <cmath>

#include "gfx/math.hpp"

namespace nimbus {

void WeatherGrid::reset() {
    // Clear in place: the grid is ~1.8 MB, and building a temporary on the
    // stack overflows the console's main thread stack.
    for (auto &row : temperature) row.fill(0.0f);
    for (auto &row : humidity) row.fill(0.0f);
    for (auto &row : pressure) row.fill(0.0f);
    for (auto &row : cloud) row.fill(0.0f);
    for (auto &row : wind_u) row.fill(0.0f);
    for (auto &row : wind_v) row.fill(0.0f);
    for (auto &row : precipitation) row.fill(0.0f);
    chunk_ready = {};
    chunks_ready = 0;
    valid = false;
    updated_unix = 0;
    temp_min = 40;
    temp_max = -40;
    humidity_min = 100;
    humidity_max = 0;
    pressure_min = 1100;
    pressure_max = 800;
    lat0 = -86.25;
    lon0 = -176.25;
    dlat = 7.5;
    dlon = 7.5;
}

void WeatherGrid::mark_chunk(int chunk) {
    if (chunk < 0 || chunk >= kChunks) return;
    if (!chunk_ready[chunk]) {
        chunk_ready[chunk] = true;
        ++chunks_ready;
    }
}

void WeatherGrid::finalize() {
    temp_min = 100;
    temp_max = -100;
    humidity_min = 100;
    humidity_max = 0;
    pressure_min = 1100;
    pressure_max = 800;
    bool any = false;
    for (int row = 0; row < kRows; ++row) {
        for (int col = 0; col < kCols; ++col) {
            if (!std::isfinite(temperature[row][col])) continue;
            any = true;
            temp_min = std::min(temp_min, temperature[row][col]);
            temp_max = std::max(temp_max, temperature[row][col]);
            humidity_min = std::min(humidity_min, humidity[row][col]);
            humidity_max = std::max(humidity_max, humidity[row][col]);
            pressure_min = std::min(pressure_min, pressure[row][col]);
            pressure_max = std::max(pressure_max, pressure[row][col]);
        }
    }
    if (!any) {
        temp_min = -20;
        temp_max = 35;
        humidity_min = 10;
        humidity_max = 100;
        pressure_min = 980;
        pressure_max = 1035;
    }
    valid = complete();
}

float WeatherGrid::sample(double lat, double lon,
                          const std::array<std::array<float, kCols>, kRows> &field) const {
    lat = clamp(lat, -89.9, 89.9);
    lon = wrap_longitude(lon);
    const double fy = (lat - (lat0 - dlat * 0.5)) / dlat - 0.5;
    // Column index from the wrapped offset, not from an absolute longitude:
    // lon0 may sit outside -180..180 (a region crossing the antimeridian is
    // stored unwrapped), and wrapping first picked the wrong column.
    const double delta = wrap_longitude(lon - lon0);
    const double fx = delta / dlon;
    const int y0 = static_cast<int>(std::floor(fy));
    const int x0 = static_cast<int>(std::floor(fx));
    const float ty = static_cast<float>(fy - y0);
    const float tx = static_cast<float>(fx - x0);
    auto get = [&](int y, int x) {
        y = std::clamp(y, 0, kRows - 1);
        // Wrap in longitude even when the region does not span the whole
        // planet: a region that crosses the antimeridian is stored unwrapped
        // (for example 125..235), so the eastern half lives at negative
        // longitudes and a plain clamp would smear one column across it.
        x = ((x % kCols) + kCols) % kCols;
        return field[y][x];
    };
    // Catmull-Rom, not bilinear.  Bilinear interpolation is only C0: its
    // gradient jumps at every cell boundary, which is what made the isobars
    // polygonal "wavy" lines with creases in the shading - and the fallback
    // field is built on 15-degree cells, so those boundaries were 15 degrees
    // apart and plain to see.  Catmull-Rom is C1, so the field has a continuous
    // slope and the contours curve.
    auto cr = [](float p0, float p1, float p2, float p3, float t) {
        const float t2 = t * t;
        const float t3 = t2 * t;
        return 0.5f * (2.0f * p1 + (-p0 + p2) * t +
                       (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t2 +
                       (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t3);
    };
    float rows[4];
    float lo = 1e30f, hi = -1e30f;
    for (int k = -1; k <= 2; ++k) {
        const float v0 = get(y0 + k, x0 - 1);
        const float v1 = get(y0 + k, x0);
        const float v2 = get(y0 + k, x0 + 1);
        const float v3 = get(y0 + k, x0 + 2);
        rows[k + 1] = cr(v0, v1, v2, v3, tx);
        for (float v : {v0, v1, v2, v3}) {
            lo = std::min(lo, v);
            hi = std::max(hi, v);
        }
    }
    const float value = cr(rows[0], rows[1], rows[2], rows[3], ty);
    // Catmull-Rom can overshoot on a sharp step; keep it inside the
    // neighbourhood so a cell corner cannot invent a phantom high or low.
    return std::clamp(value, lo, hi);
}

// A 1-degree synoptic field carries a little cell-scale noise, and drawn at
// city zoom that noise is what makes an isobar wander in little steps.  Three
// passes of a separable 1-2-1 kernel remove it without touching the systems.
void WeatherGrid::smooth_pressure() {
    auto metric = [&]() {
        double sum = 0.0;
        int n = 0;
        for (int r = 1; r < kRows - 1; ++r) {
            for (int c = 0; c < kCols; ++c) {
                const float a = pressure[r][c - 1 < 0 ? kCols - 1 : c - 1];
                const float b = pressure[r][c];
                const float d = pressure[r][c + 1 == kCols ? 0 : c + 1];
                sum += std::fabs(a - 2.0f * b + d);
                ++n;
            }
        }
        return n ? sum / n : 0.0;
    };
    const double before = metric();
    // Heap, not stack: 180 x 360 x 4 bytes is 259 KB and this runs on the
    // thread that drains the network when new data arrives.  A stack smaller
    // than that overflows here, which is why the app died the moment the
    // temperature refresh landed.
    static std::vector<float> tmp(static_cast<size_t>(kRows) * kCols);
    for (int pass = 0; pass < 3; ++pass) {
        for (int r = 0; r < kRows; ++r) {
            for (int c = 0; c < kCols; ++c) {
                const int cl = c == 0 ? kCols - 1 : c - 1;
                const int cr = c + 1 == kCols ? 0 : c + 1;
                tmp[static_cast<size_t>(r) * kCols + c] =
                    0.25f * pressure[r][cl] + 0.5f * pressure[r][c] +
                    0.25f * pressure[r][cr];
            }
        }
        for (int r = 0; r < kRows; ++r) {
            const int ru = r == 0 ? 0 : r - 1;
            const int rd = r + 1 == kRows ? kRows - 1 : r + 1;
            for (int c = 0; c < kCols; ++c) {
                pressure[r][c] = 0.25f * tmp[static_cast<size_t>(ru) * kCols + c] +
                                 0.5f * tmp[static_cast<size_t>(r) * kCols + c] +
                                 0.25f * tmp[static_cast<size_t>(rd) * kCols + c];
            }
        }
    }
    const double after = metric();
    if (std::getenv("NIMBUS_PERF")) {
        std::fprintf(stderr, "[pressure] smoothing: cell-scale energy %.3f -> %.3f\n",
                     before, after);
    }
}

void WeatherGrid::expand_lattice(const WeatherLattice &lattice) {
    // Bilinear between the lattice cell centres.  The lattice and the grid
    // describe the same area (the whole planet), so a cell maps directly onto
    // a fractional lattice coordinate.
    auto expand = [](const std::array<std::array<float, WeatherLattice::kCols>,
                                      WeatherLattice::kRows> &source,
                     std::array<std::array<float, kCols>, kRows> &target) {
        const double fx = static_cast<double>(WeatherLattice::kCols) / kCols;
        const double fy = static_cast<double>(WeatherLattice::kRows) / kRows;
        for (int row = 0; row < kRows; ++row) {
            const double v = (row + 0.5) * fy - 0.5;
            int r0 = static_cast<int>(std::floor(v));
            const double ty = v - r0;
            r0 = std::clamp(r0, 0, WeatherLattice::kRows - 1);
            const int r1 = std::min(WeatherLattice::kRows - 1, r0 + 1);
            for (int col = 0; col < kCols; ++col) {
                const double u = (col + 0.5) * fx - 0.5;
                int c0 = static_cast<int>(std::floor(u));
                const double tx = u - c0;
                c0 = std::clamp(c0, 0, WeatherLattice::kCols - 1);
                const int c1 = std::min(WeatherLattice::kCols - 1, c0 + 1);
                const float a = source[r0][c0];
                const float b = source[r0][c1];
                const float c = source[r1][c0];
                const float d = source[r1][c1];
                target[row][col] = static_cast<float>((a * (1.0 - tx) + b * tx) * (1.0 - ty) +
                                                      (c * (1.0 - tx) + d * tx) * ty);
            }
        }
    };
    expand(lattice.temperature, temperature);
    expand(lattice.humidity, humidity);
    expand(lattice.pressure, pressure);
    // Sanity guard: a source that reports surface pressure instead of sea level
    // (Tibet reads ~650 hPa) would draw a 704 hPa "low" over the plateau and
    // leave the rest of the map out of range.  Anything outside the physical
    // MSLP band is replaced by the standard atmosphere.
    for (auto &row : pressure) {
        for (float &v : row) {
            if (!(v > 870.0f && v < 1085.0f)) v = 1013.0f;
        }
    }
    expand(lattice.cloud, cloud);
    expand(lattice.wind_u, wind_u);
    expand(lattice.wind_v, wind_v);
    expand(lattice.precipitation, precipitation);
}

void WeatherGrid::build_cloud_texture(std::vector<uint8_t> &rgba, int width, int height) const {
    rgba.resize(static_cast<size_t>(width) * height * 4);
    for (int y = 0; y < height; ++y) {
        const double lat = 90.0 - (y + 0.5) / height * 180.0;
        for (int x = 0; x < width; ++x) {
            const double lon = -180.0 + (x + 0.5) / width * 360.0;
            const size_t index = (static_cast<size_t>(y) * width + x) * 4;
            if (!covers(lat, lon)) {
                rgba[index + 0] = rgba[index + 1] = rgba[index + 2] = rgba[index + 3] = 0;
                continue;
            }
            const double amount = clamp(sample(lat, lon, cloud) / 100.0, 0.0, 1.0);
            const uint8_t v = static_cast<uint8_t>(amount * 255.0);
            rgba[index + 0] = v;
            rgba[index + 1] = v;
            rgba[index + 2] = v;
            rgba[index + 3] = 255;
        }
    }
}

void WeatherGrid::build_texture(std::vector<uint8_t> &rgba, int width, int height) const {
    rgba.resize(static_cast<size_t>(width) * height * 4);
    for (int y = 0; y < height; ++y) {
        const double lat = 90.0 - (y + 0.5) / height * 180.0;
        for (int x = 0; x < width; ++x) {
            const double lon = -180.0 + (x + 0.5) / width * 360.0;
            const size_t index = (static_cast<size_t>(y) * width + x) * 4;
            // Outside the sample region (the top and bottom half-cell, and the
            // seam) the field is held at its nearest valid row rather than
            // written as zero: a zero texel was discarded by the shader, which
            // left bands and caps with no colour at all.
            const double clat = clamp(lat, lat0, lat0 + dlat * (kRows - 1));
            const double clon = wraps_longitude() ? lon : clamp(lon, lon0, lon0 + dlon * (kCols - 1));
            const float t = sample(clat, clon, temperature);
            // Stored over 40 mm/h, the top of the legend, so the heavy end of
            // the scale is not clipped at 20 and the colours stay on the bar.
            const float rain = sample(clat, clon, precipitation);
            const float p = sample(clat, clon, pressure);
            const float wu = sample(clat, clon, wind_u);
            const float wv = sample(clat, clon, wind_v);
            const float speed = std::sqrt(wu * wu + wv * wv);
            rgba[index + 0] = static_cast<uint8_t>(clamp((t - kTempLo) / (kTempHi - kTempLo), 0.0, 1.0) * 255);
            rgba[index + 1] = static_cast<uint8_t>(clamp(rain / 40.0, 0.0, 1.0) * 255);
            rgba[index + 2] = static_cast<uint8_t>(clamp((p - kPressureLo) / (kPressureHi - kPressureLo), 0.0, 1.0) * 255);
            // Alpha carries the wind speed: the temperature, rain and pressure
            // layers leave it alone, the wind layer reads it.
            rgba[index + 3] = static_cast<uint8_t>(clamp(speed / 33.0, 0.0, 1.0) * 255);
        }
    }
}

bool WeatherGrid::wind_at(double lat, double lon, float &east, float &north) const {
    if (!valid || !covers(lat, lon)) return false;
    east = sample(lat, lon, wind_u);
    north = sample(lat, lon, wind_v);
    return true;
}

std::string weather_condition(int code) {
    switch (code) {
        case 0: return "Clear sky";
        case 1: return "Mainly clear";
        case 2: return "Partly cloudy";
        case 3: return "Overcast";
        case 45: return "Fog";
        case 48: return "Rime fog";
        case 51: return "Light drizzle";
        case 53: return "Drizzle";
        case 55: return "Heavy drizzle";
        case 56: case 57: return "Freezing drizzle";
        case 61: return "Light rain";
        case 63: return "Rain";
        case 65: return "Heavy rain";
        case 66: case 67: return "Freezing rain";
        case 71: return "Light snow";
        case 73: return "Snow";
        case 75: return "Heavy snow";
        case 77: return "Snow grains";
        case 80: return "Rain showers";
        case 81: return "Rain showers";
        case 82: return "Violent showers";
        case 85: case 86: return "Snow showers";
        case 95: return "Thunderstorm";
        case 96: case 99: return "Thunderstorm with hail";
        default: return "—";
    }
}

std::string weather_icon(int code, bool is_day) {
    if (code == 0) return is_day ? "sun" : "moon";
    if (code <= 2) return is_day ? "cloud-sun" : "cloud-moon";
    if (code == 3) return "cloud";
    if (code == 45 || code == 48) return "cloud";
    if (code >= 51 && code <= 67) return "cloud-rain";
    if (code >= 71 && code <= 77) return "snowflake";
    if (code >= 80 && code <= 82) return "cloud-rain";
    if (code >= 85 && code <= 86) return "snowflake";
    if (code >= 95) return "cloud-lightning";
    return "cloud";
}

}  // namespace nimbus
