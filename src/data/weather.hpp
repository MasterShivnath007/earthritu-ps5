#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "gfx/math.hpp"

namespace nimbus {

// A coarse global lattice: what the point-based sources (Open-Meteo, MET
// Norway) can afford to fetch.  Expanded into the full WeatherGrid.
struct WeatherLattice {
    static constexpr int kCols = 24;
    static constexpr int kRows = 12;
    std::array<std::array<float, kCols>, kRows> temperature{};
    std::array<std::array<float, kCols>, kRows> humidity{};
    std::array<std::array<float, kCols>, kRows> pressure{};
    std::array<std::array<float, kCols>, kRows> cloud{};
    std::array<std::array<float, kCols>, kRows> wind_u{};
    std::array<std::array<float, kCols>, kRows> wind_v{};
    std::array<std::array<float, kCols>, kRows> precipitation{};
    std::array<bool, 2> chunk_ready{};
    int chunks_ready = 0;
    bool valid = false;
    void reset() { *this = WeatherLattice{}; }
    void mark_chunk(int chunk) {
        if (chunk >= 0 && chunk < 2 && !chunk_ready[static_cast<size_t>(chunk)]) {
            chunk_ready[static_cast<size_t>(chunk)] = true;
            ++chunks_ready;
        }
    }
    bool complete() const { return chunks_ready >= 2; }
};

struct WeatherGrid {
    // One degree, whole planet: the field always covers the Earth, so the
    // layer never ends in a rectangle and panning never needs a new request.
    // GFS fills every cell; the point-based sources fill a coarse lattice that
    // is expanded into this grid.
    static constexpr int kCols = 360;
    static constexpr int kRows = 180;
    static constexpr int kChunks = 2;
    // Lattice used by the point-based sources (Open-Meteo, MET Norway).
    static constexpr int kLatticeCols = 24;
    static constexpr int kLatticeRows = 12;

    std::array<std::array<float, kCols>, kRows> temperature{};
    std::array<std::array<float, kCols>, kRows> humidity{};
    std::array<std::array<float, kCols>, kRows> pressure{};
    std::array<std::array<float, kCols>, kRows> cloud{};
    std::array<std::array<float, kCols>, kRows> wind_u{};
    std::array<std::array<float, kCols>, kRows> wind_v{};
    std::array<std::array<float, kCols>, kRows> precipitation{};
    std::array<bool, kChunks> chunk_ready{};
    int chunks_ready = 0;
    bool valid = false;
    double updated_unix = 0;
    float temp_min = 40, temp_max = -40;
    float humidity_min = 100, humidity_max = 0;
    float pressure_min = 1100, pressure_max = 800;

    // The region these samples describe: cell (row, col) sits at
    // (lat0 + row * dlat, lon0 + col * dlon).  The grid follows the view, so a
    // city screen is described by city-sized cells instead of 15-degree ones.
    double lat0 = -86.25, lon0 = -176.25, dlat = 7.5, dlon = 7.5;
    bool wraps_longitude() const { return dlon * kCols >= 359.0; }
    void begin_region(double new_lat0, double new_lon0, double new_dlat, double new_dlon) {
        lat0 = new_lat0;
        lon0 = new_lon0;
        dlat = new_dlat;
        dlon = new_dlon;
        chunk_ready = {};
        chunks_ready = 0;
    }
    bool covers(double lat, double lon) const {
        if (lat < lat0 - dlat * 0.5 || lat > lat0 + dlat * (kRows - 0.5)) return false;
        if (wraps_longitude()) return true;
        const double delta = wrap_longitude(lon - lon0);
        const double high = dlon * (kCols - 0.5);
        // A grid that spans almost the whole planet (but not the full 360) is
        // stored unwrapped; a sample just west of lon0 wraps to a large
        // negative delta even though it is inside the field.
        if (delta >= -dlon * 0.5 && delta <= high) return true;
        return delta + 360.0 <= high;
    }

    static constexpr float kTempLo = -60.0f;
    static constexpr float kTempHi = 60.0f;
    static constexpr float kHumidityLo = 0.0f;
    static constexpr float kHumidityHi = 100.0f;
    static constexpr float kPressureLo = 880.0f;
    static constexpr float kPressureHi = 1060.0f;

    void reset();
    void mark_chunk(int chunk);
    // Bilinear expansion of a coarse lattice over the same area.
    void expand_lattice(const struct WeatherLattice &lattice);
    bool complete() const { return chunks_ready >= kChunks; }
    void finalize();
    void build_texture(std::vector<uint8_t> &rgba, int width = 720, int height = 360) const;
    void build_cloud_texture(std::vector<uint8_t> &rgba, int width = 720, int height = 360) const;
    bool wind_at(double lat, double lon, float &east, float &north) const;
    float sample(double lat, double lon, const std::array<std::array<float, kCols>, kRows> &field) const;
    void smooth_pressure();
};

struct WeatherPoint {
    bool valid = false;
    std::string name;
    double latitude = 0;
    double longitude = 0;
    double updated_unix = 0;
    double temperature = 0;
    double apparent = 0;
    double humidity = 0;
    double pressure = 0;
    double wind_speed = 0;
    double wind_direction = 0;
    double wind_gust = 0;
    double precipitation = 0;
    double cloud_cover = 0;
    int weather_code = 0;
    int is_day = 1;
    int utc_offset_seconds = 0;
    std::string timezone;
    double sunrise_unix = 0;
    double sunset_unix = 0;
    bool has_sunrise = false;
    bool has_sunset = false;
    std::array<double, 24> hourly_temp{};
    std::array<int, 24> hourly_code{};
    std::array<double, 24> hourly_precip{};
    std::array<double, 24> hourly_wind{};
    std::array<double, 24> hourly_time{};   // ISO local minus the UTC offset
    int hourly_count = 0;
    // When the provider produced this observation (UTC unix).  The panel's
    // "Updated" line and its stale state come from this, not from the moment
    // the payload happened to arrive (a cache hit can be hours old).
    double observed_unix = 0;
    // Four days: today plus the next three.  The screensaver shows three rows,
    // the fourth keeps the midnight rollover fed.
    std::array<double, 4> daily_time{};     // local midnight, unix seconds
    std::array<double, 4> daily_high{};
    std::array<double, 4> daily_low{};
    std::array<int, 4> daily_code{};
    std::array<double, 4> daily_precip{};
    int daily_count = 0;
    bool daily_high_low = false;            // true when the provider sent H/L
};

std::string weather_condition(int code);
std::string weather_icon(int code, bool is_day);

}  // namespace nimbus
