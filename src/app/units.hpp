// Unit conversions and display formatting for the screensaver panel.
//
// Everything here is pure: no GL, no platform calls, no globals.  The app's
// five unit choices (C/F, 12/24 h, and the four wind units) all run through
// this one file so the panel, the tests and any future surface agree.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

#include "app/timeutil.hpp"

namespace nimbus {

enum class WindUnit { Kmh = 0, Mph = 1, Mps = 2, Knots = 3 };

inline double wind_value(double meters_per_second, WindUnit unit) {
    switch (unit) {
        case WindUnit::Kmh: return meters_per_second * 3.6;
        case WindUnit::Mph: return meters_per_second * 2.2369362920544;
        case WindUnit::Mps: return meters_per_second;
        case WindUnit::Knots: return meters_per_second * 1.9438444924406;
    }
    return meters_per_second;
}

inline const char *wind_suffix(WindUnit unit) {
    switch (unit) {
        case WindUnit::Kmh: return "km/h";
        case WindUnit::Mph: return "mph";
        case WindUnit::Mps: return "m/s";
        case WindUnit::Knots: return "kt";
    }
    return "m/s";
}

inline WindUnit wind_unit_for(bool kilometres_per_hour) {
    return kilometres_per_hour ? WindUnit::Kmh : WindUnit::Mph;
}

// Accepts the env override used by the screenshot tests so all four units can
// be verified without adding a fifth setting to the application.
inline WindUnit wind_unit_from_name(const char *name, WindUnit fallback) {
    if (!name) return fallback;
    const std::string value(name);
    if (value == "kmh" || value == "km/h") return WindUnit::Kmh;
    if (value == "mph") return WindUnit::Mph;
    if (value == "mps" || value == "m/s") return WindUnit::Mps;
    if (value == "kt" || value == "knots") return WindUnit::Knots;
    return fallback;
}

inline std::string wind_string(double meters_per_second, WindUnit unit) {
    char buffer[40];
    std::snprintf(buffer, sizeof(buffer), "%.0f %s", wind_value(meters_per_second, unit),
                  wind_suffix(unit));
    return buffer;
}

inline std::string wind_number(double meters_per_second, WindUnit unit) {
    char buffer[24];
    std::snprintf(buffer, sizeof(buffer), "%.0f", wind_value(meters_per_second, unit));
    return buffer;
}

// Celsius in, display unit out.  `with_unit` appends °C / °F.
inline std::string temperature_string(double celsius, bool celsius_unit, bool with_unit = true) {
    char buffer[32];
    const double value = celsius_unit ? celsius : celsius * 9.0 / 5.0 + 32.0;
    std::snprintf(buffer, sizeof(buffer), "%.0f%s", value, with_unit ? (celsius_unit ? "°C" : "°F") : "");
    return buffer;
}

// "NE" for a meteorological bearing (the direction the wind comes from).
inline std::string compass_point(double degrees_from) {
    static const char *const kPoints[] = {"N",  "NNE", "NE", "ENE", "E",  "ESE", "SE", "SSE",
                                          "S",  "SSW", "SW", "WSW", "W",  "WNW", "NW", "NNW"};
    double value = std::fmod(degrees_from, 360.0);
    if (value < 0) value += 360.0;
    const int index = static_cast<int>((value + 11.25) / 22.5) % 16;
    return kPoints[index];
}

// The arrow points where the wind is going: a meteorological "from" bearing
// plus 180 degrees, in screen space (0 = up/north, clockwise).
inline double wind_arrow_radians(double degrees_from) {
    double towards = std::fmod(degrees_from + 180.0, 360.0);
    if (towards < 0) towards += 360.0;
    return towards * 3.14159265358979323846 / 180.0;
}

inline const char *month_name(unsigned month) {
    static const char *const kMonths[] = {"January",   "February", "March",    "April",
                                          "May",       "June",     "July",     "August",
                                          "September", "October",  "November", "December"};
    return (month >= 1 && month <= 12) ? kMonths[month - 1] : "";
}

inline const char *month_short(unsigned month) {
    static const char *const kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                          "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    return (month >= 1 && month <= 12) ? kMonths[month - 1] : "";
}

// 1970-01-01 was a Thursday.
inline const char *weekday_name(int64_t unix_seconds) {
    static const char *const kDays[] = {"Thursday",  "Friday", "Saturday", "Sunday",
                                        "Monday",    "Tuesday", "Wednesday"};
    int64_t days = unix_seconds / 86400;
    if (unix_seconds % 86400 < 0) --days;
    int index = static_cast<int>(((days % 7) + 7) % 7);
    return kDays[index];
}

inline const char *weekday_short(int64_t unix_seconds) {
    static const char *const kDays[] = {"Thu", "Fri", "Sat", "Sun", "Mon", "Tue", "Wed"};
    int64_t days = unix_seconds / 86400;
    if (unix_seconds % 86400 < 0) --days;
    int index = static_cast<int>(((days % 7) + 7) % 7);
    return kDays[index];
}

// Local wall-clock time at a fixed UTC offset: "15:05", or "3:05 PM".
inline std::string clock_string(double unix_seconds, int utc_offset_seconds, bool clock_24h,
                                bool with_seconds = false) {
    const int64_t local = static_cast<int64_t>(std::floor(unix_seconds)) + utc_offset_seconds;
    int64_t day = local / 86400;
    int64_t seconds = local % 86400;
    if (seconds < 0) {
        seconds += 86400;
        --day;
    }
    (void)day;
    int hour = static_cast<int>(seconds / 3600);
    const int minute = static_cast<int>((seconds % 3600) / 60);
    const int second = static_cast<int>(seconds % 60);
    char buffer[32];
    if (clock_24h) {
        if (with_seconds)
            std::snprintf(buffer, sizeof(buffer), "%02d:%02d:%02d", hour, minute, second);
        else
            std::snprintf(buffer, sizeof(buffer), "%02d:%02d", hour, minute);
    } else {
        const char *suffix = hour >= 12 ? "PM" : "AM";
        int display = hour % 12;
        if (display == 0) display = 12;
        if (with_seconds)
            std::snprintf(buffer, sizeof(buffer), "%d:%02d:%02d %s", display, minute, second, suffix);
        else
            std::snprintf(buffer, sizeof(buffer), "%d:%02d %s", display, minute, suffix);
    }
    return buffer;
}

// Every whole minute since the epoch, local to the panel's location.  Used to
// decide when the clock strings need rebuilding.
inline int64_t local_minute_index(double unix_seconds, int utc_offset_seconds) {
    const int64_t local = static_cast<int64_t>(std::floor(unix_seconds)) + utc_offset_seconds;
    return local / 60;
}

// "Monday, 1 December" in the location's local calendar.
inline std::string date_string(double unix_seconds, int utc_offset_seconds) {
    const int64_t local = static_cast<int64_t>(std::floor(unix_seconds)) + utc_offset_seconds;
    const UtcTime t = utc_from_unix(local);
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%s, %u %s", weekday_name(local), t.day, month_name(t.month));
    return buffer;
}

}  // namespace nimbus
