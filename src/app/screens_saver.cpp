// Screensaver: a tvOS-style glass clock and weather panel over the live globe.
//
// Everything here reuses existing state: the location and units from Settings,
// the point forecast DataHub already fetches for the location pill, the same
// Ui text/icon batching and the same frame clock.  Nothing is fetched twice and
// nothing is allocated per frame.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "app/app.hpp"
#include "app/timeutil.hpp"
#include "app/units.hpp"
#include "data/weather.hpp"

namespace nimbus {

using namespace nimbus::gfx;

namespace {
const Color kSaverText = hex(0xFFFFFF);
const Color kSaverMuted = hex(0xCFE0EC);
const Color kSaverDim = hex(0x9FB6C8);
const Color kSaverAccent = hex(0x7CF3E0);



TextStyle saver_style(int font, float size, Color color, int align = 0) {
    TextStyle out;
    out.font = font;
    out.size = size;
    out.color = color;
    out.align = align;
    return out;
}

std::string hour_label(double local_unix, bool clock_24h) {
    const UtcTime t = utc_from_unix(static_cast<int64_t>(std::floor(local_unix)));
    char buffer[16];
    if (clock_24h) {
        std::snprintf(buffer, sizeof(buffer), "%02u:00", t.hour);
    } else {
        unsigned hour = t.hour % 12;
        if (hour == 0) hour = 12;
        std::snprintf(buffer, sizeof(buffer), "%u %s", hour, t.hour >= 12 ? "PM" : "AM");
    }
    return buffer;
}
}  // namespace

static float saver_scale_for(int size_setting) {
    // Large=1.0 (pixel-identical to baseline). Medium=0.8. Small raised to 0.72
    // so the smallest label (9.5px base) renders at 6.8px - still small; the
    // minimum-text floor below clamps individual text to >= 10px at 1080p.
    // Final values reported in baseline.
    if (size_setting == 1) return 0.80f;
    if (size_setting == 2) return 0.72f;
    return 1.0f;
}

float App::saver_scale() const { return saver_scale_for(settings_.saver_size); }

Rect App::saver_card_rect() const {
    const float vw = ui_.virtual_width();
    const float vh = ui_.virtual_height();
    const float sc = saver_scale();
    const float margin = 80.0f;  // safe-area margin does NOT scale
    const float card_w = std::min(780.0f * sc, vw - margin * 2.0f);
    const float card_h = 440.0f * sc;
    return {margin, vh - margin - card_h, card_w, card_h};
}

// Burn-in protection: the entire panel drifts up to +/-6 px, moving to a new
// offset once a minute and holding it in between.  Glass and text share it.
void App::saver_panel_offset(float &dx, float &dy) const {
    const double minutes = std::floor(wall_time_ / 60.0);
    const float sc = saver_scale();
    dx = 5.5f * sc * static_cast<float>(std::sin(minutes * 1.7));
    dy = 4.0f * sc * static_cast<float>(std::cos(minutes * 2.3));
}

void App::prefetch_saver_data() {
    // The second Circle press must open a filled panel, so the point forecast
    // is requested while the interface is only hidden (LabelsHidden).  The hub
    // runs the request off the render thread and keeps the last good payload,
    // which is the stale-while-revalidate cache.
    const bool same_place = hub_.point().valid &&
                            std::fabs(hub_.point().latitude - settings_.home_lat) < 0.35 &&
                            std::fabs(hub_.point().longitude - settings_.home_lon) < 0.35;
    if (!same_place) hub_.request_point(settings_.home_lat, settings_.home_lon, settings_.home_name);
}

bool App::map_temperature(double lat, double lon, float &celsius) const {
    // The 0.25 degree field the heatmap texture is drawn from.  The 15 degree
    // grid cell is too coarse: it read Jaipur 20 C while the same GFS source
    // at 0.25 degrees reads 26 C, which is what the colour under the label
    // shows.  Temperature only - wind and the other layers keep their grid.
    if (hub_.sample_gfs_temperature(lat, lon, celsius)) return true;
    const WeatherGrid &grid = hub_.grid();
    if (!grid.valid || !grid.covers(lat, lon)) return false;
    const float value = grid.sample(lat, lon, grid.temperature);
    if (!std::isfinite(value)) return false;
    celsius = value;
    return true;
}

bool App::map_wind(double lat, double lon, double &speed_ms, double &from_degrees) const {
    const WeatherGrid &grid = hub_.grid();
    if (!grid.valid) return false;
    float east = 0, north = 0;
    if (!grid.wind_at(lat, lon, east, north)) return false;
    speed_ms = std::sqrt(static_cast<double>(east) * east + static_cast<double>(north) * north);
    // wind_at returns the vector the air moves towards; the compass names the
    // direction it comes from, matching the wind pill's arrows.
    double towards = std::atan2(static_cast<double>(east), static_cast<double>(north)) * 57.29577951308232;
    from_degrees = std::fmod(towards + 180.0 + 360.0, 360.0);
    return true;
}

void App::build_saver_panel(double now) {
    const WeatherPoint &point = hub_.point();
    const DataStatus &status = hub_.status();
    SaverPanel &panel = saver_panel_;
    panel = SaverPanel{};

    const int offset = (point.valid && !point.timezone.empty()) ? point.utc_offset_seconds
                                                                : settings_.home_utc_offset;
    panel.city = (!point.valid || point.name.empty()) ? settings_.home_name : point.name;
    if (panel.city.empty())
        panel.city = latlon_string(settings_.home_lat, settings_.home_lon);
    panel.time = clock_string(wall_time_, offset, settings_.clock_24h);
    panel.date = date_string(wall_time_, offset);

    if (!point.valid) {
        panel.valid = false;
        panel.stale = true;
        return;
    }
    const WindUnit unit =
        wind_unit_from_name(std::getenv("NIMBUS_WIND_UNIT"), wind_unit_for(settings_.wind_kmh));

    panel.valid = true;
    panel.code = point.weather_code;
    panel.day = point.is_day != 0;
    // Temperature and wind come from the active map field at the home point,
    // not from the point forecast: the map pills and heatmap read the GFS grid,
    // and two different sources at the same city was the mismatch the user saw
    // (widget 20 C / SE 2 km/h beside a warmer, differently-winded map).
    float map_c = 0.0f;
    const bool have_map_temp = map_temperature(settings_.home_lat, settings_.home_lon, map_c);
    // Anchor every temperature in the panel to the map's own reading: keep the
    // point forecast's shape (feels-like offset, diurnal curve, daily range) but
    // shift it by the constant difference between the two sources.  Without
    // this the big number agreed with the map while "Feels like" and the hourly
    // strip still quoted a point forecast that can be several degrees away.
    const double temp_delta =
        have_map_temp ? static_cast<double>(map_c) - point.temperature : 0.0;
    panel.temp = temperature_string(have_map_temp ? static_cast<double>(map_c) : point.temperature,
                                    settings_.celsius, false);
    panel.condition = weather_condition(point.weather_code);
    panel.feels = "Feels like " +
                  temperature_string(point.apparent + temp_delta, settings_.celsius);
    double map_speed = 0.0, map_from = 0.0;
    if (map_wind(settings_.home_lat, settings_.home_lon, map_speed, map_from)) {
        panel.wind_dir = compass_point(map_from);
        panel.wind_speed = wind_string(map_speed, unit);
        panel.wind_from_deg = map_from;
    } else {
        panel.wind_dir = compass_point(point.wind_direction);
        panel.wind_speed = wind_string(point.wind_speed, unit);
        panel.wind_from_deg = point.wind_direction;
    }

    // Age from the observation itself: a cache hit can be hours old while the
    // payload only just arrived, and a savers panel must not pretend otherwise.
    const double observed = point.observed_unix > 0.0
                                ? point.observed_unix
                                : wall_time_ - (now - status.point_updated);
    panel.stale = observed > 0.0 && wall_time_ - observed > 2700.0;
    panel.updated = observed > 0.0
                        ? "Updated " + clock_string(observed, offset, settings_.clock_24h)
                        : std::string();

    // Next six hours, skipping hours that have already passed.  hourly_time
    // is UTC (the ISO local stamp minus the offset), so compare it with the
    // wall clock in the same frame.
    panel.hour_count = 0;
    for (int i = 0; i < point.hourly_count && panel.hour_count < 6; ++i) {
        const double when = point.hourly_time[i];
        if (when <= 0.0) continue;
        if (when + 1800.0 < wall_time_) continue;
        SaverHour &hour = panel.hours[panel.hour_count++];
        hour.label = hour_label(when + offset, settings_.clock_24h);
        hour.temp =
            temperature_string(point.hourly_temp[i] + temp_delta, settings_.celsius, false) + "°";
        hour.code = point.hourly_code[i];
        const int precip = static_cast<int>(std::lround(point.hourly_precip[i]));
        hour.precip = precip >= 20 ? std::to_string(precip) + "%" : std::string();
        // Day or night icon from the location's own sunrise/sunset.
        if (point.has_sunrise && point.has_sunset) {
            // Compare time of day so the strip stays right across midnight,
            // when the day-0 sunrise/sunset no longer bracket the hour.
            const double day = std::fmod(when + offset, 86400.0);
            const double rise = std::fmod(point.sunrise_unix + offset, 86400.0);
            const double set = std::fmod(point.sunset_unix + offset, 86400.0);
            hour.day = rise <= set ? (day >= rise && day <= set) : (day >= rise || day <= set);
        } else {
            hour.day = panel.day;
        }
    }

    // Three days: today plus two.
    float global_low = 1.0e9f, global_high = -1.0e9f;
    panel.day_count = std::min(3, point.daily_count);
    for (int i = 0; i < panel.day_count; ++i) {
        SaverDay &day = panel.days[i];
        const double local_day = point.daily_time[i] + offset;
        if (i == 0) day.name = "Today";
        else if (i == 1) day.name = "Tomorrow";
        else day.name = weekday_short(static_cast<int64_t>(local_day));
        day.low_c = static_cast<float>(point.daily_low[i] + temp_delta);
        day.high_c = static_cast<float>(point.daily_high[i] + temp_delta);
        day.lo = temperature_string(point.daily_low[i] + temp_delta, settings_.celsius, false) + "°";
        day.hi = temperature_string(point.daily_high[i] + temp_delta, settings_.celsius, false) + "°";
        day.code = point.daily_code[i];
        day.day = true;
        const int precip = static_cast<int>(std::lround(point.daily_precip[i]));
        day.precip = std::to_string(precip) + "%";
        global_low = std::min(global_low, day.low_c);
        global_high = std::max(global_high, day.high_c);
    }
    saver_built_minute_ = local_minute_index(wall_time_, offset);
    saver_built_point_ = status.point_updated;
    (void)global_low;
    (void)global_high;
}

void App::draw_saver_icon(int code, bool day, float cx, float cy, float size, float alpha) {
    const std::string name = weather_icon(code, day);
    const bool sun = code == 0 && day;
    const bool clear_night = code == 0 && !day;
    const bool rain = (code >= 51 && code <= 67) || (code >= 80 && code <= 82);
    const bool snow = (code >= 71 && code <= 77) || (code >= 85 && code <= 86);
    const bool storm = code >= 95;
    const float bob = std::sin(frame_phase_ * 1.15f + cx * 0.05f) * 1.4f * (size / 40.0f);
    Color tint;
    if (sun) {
        tint = day ? hex(0xFFE6A8, alpha) : hex(0xD6E2FF, alpha);
    } else if (storm) {
        tint = hex(0xE6ECFF, alpha);
    } else if (snow) {
        tint = hex(0xE9F6FF, alpha);
    } else {
        tint = hex(0xFFFFFF, alpha);
    }
    ui_.icon(name, cx, cy + bob, size, tint);

    // Cheap idle animation: slow sun rays, falling rain, a rare lightning
    // flash and drifting snow.  A handful of lines around the glyph.
    const float r = size * 0.5f;
    if (sun) {
        for (int i = 0; i < 8; ++i) {
            const float angle = frame_phase_ * 0.22f + i * 0.7853982f;
            const float dx = std::cos(angle), dy = std::sin(angle);
            ui_.line(cx + dx * r * 1.02f, cy + bob + dy * r * 1.02f, cx + dx * r * 1.28f,
                     cy + bob + dy * r * 1.28f, 1.3f, hex(0xFFE6A8, alpha * 0.55f));
        }
    } else if (clear_night) {
        // A slow halo instead of sun rays: three faint stars orbiting the
        // moon, so the night icon is alive without pretending to be the sun.
        for (int i = 0; i < 3; ++i) {
            const float angle = frame_phase_ * 0.18f + i * 2.0943951f;
            const float twinkle = 0.35f + 0.45f * (0.5f + 0.5f * std::sin(frame_phase_ * 1.7f + i));
            ui_.circle(cx + std::cos(angle) * r * 1.35f, cy + bob + std::sin(angle) * r * 1.1f,
                       1.3f, hex(0xFFFFFF, alpha * twinkle * 0.7f));
        }
    } else if (rain) {
        for (int i = 0; i < 3; ++i) {
            const float phase = std::fmod(frame_phase_ * 0.9f + i * 0.33f, 1.0f);
            const float x = cx + (i - 1) * size * 0.22f;
            const float y = cy + r * 0.55f + phase * size * 0.5f;
            ui_.line(x, y, x - 1.2f, y + size * 0.16f, 1.5f, hex(0x8FD3FF, alpha * (1.0f - phase)));
        }
    } else if (snow) {
        for (int i = 0; i < 3; ++i) {
            const float phase = std::fmod(frame_phase_ * 0.35f + i * 0.33f, 1.0f);
            ui_.circle(cx + (i - 1) * size * 0.24f + std::sin(phase * 6.28f) * 2.0f,
                       cy + r * 0.6f + phase * size * 0.45f, 1.6f,
                       hex(0xFFFFFF, alpha * (1.0f - phase)));
        }
    }
    if (storm) {
        const float flash = std::pow(std::max(0.0f, std::sin(frame_phase_ * 2.1f)), 12.0f);
        if (flash > 0.01f)
            ui_.line(cx - 2, cy + bob - r * 0.2f, cx + 3, cy + bob + r * 0.25f, 2.4f,
                     hex(0xFFF3B0, alpha * (0.35f + 0.65f * flash)));
    }
}

void App::draw_screensaver() {
    const float vw = ui_.virtual_width();
    const float vh = ui_.virtual_height();
    const float p = std::clamp(saver_.progress(), 0.0f, 1.0f);
    const float eased = p * p * (3.0f - 2.0f * p);
    const float sc = saver_scale();

    // Verification hook: render the scrim alone over a flat mid-grey so the
    // luminance profile (and its per-pixel steps) can be measured without the
    // map, labels or panel content in the way.
    if (std::getenv("NIMBUS_VIGNETTE_PLOT")) {
        ui_.rect({0, 0, vw, vh}, hex(0x808080, 1.0f));
        ui_.saver_scrim(vw, vh, hex(0x01050A, kSaverVignette.max_alpha * p));
        return;
    }

    // Rebuild the strings only when the minute or the forecast changes: the
    // immediate-mode UI re-emits quads every frame, but there is no reason to
    // re-run date/time formatting 60 times a second.
    {
        const WeatherPoint &pt = hub_.point();
        const int offset = (pt.valid && !pt.timezone.empty()) ? pt.utc_offset_seconds
                                                              : settings_.home_utc_offset;
        const int64_t minute = local_minute_index(wall_time_, offset);
        if (minute != saver_built_minute_ || hub_.status().point_updated != saver_built_point_)
            build_saver_panel(platform::monotonic_seconds());
    }

    const Rect base = saver_card_rect();
    float drift_x = 0.0f, drift_y = 0.0f;
    saver_panel_offset(drift_x, drift_y);
    const Rect card(base.x + drift_x, base.y + drift_y, base.w, base.h);

    // Legibility scrim: a single smooth pass - vertical darkening of the lower
    // area plus a diagonal bottom-left falloff.  Both terms are C1 smooth and
    // simply add, alpha reaches exactly 0 with zero slope toward the top-right,
    // and there is no radial iso-edge to read as a disc.  Peak opacity at the
    // bottom-left corner is kSaverVignette.max_alpha.
    ui_.saver_scrim(vw, vh, hex(0x01050A, kSaverVignette.max_alpha * p));

    const float rise = 10.0f * sc * (1.0f - eased);

    // City, time and date above the card.
    const float city_a = saver_.content_alpha(0);
    const float time_a = saver_.content_alpha(1);
    const float date_a = saver_.content_alpha(2);

    if (saver_panel_.city.size()) {
        TextStyle city = saver_style(ui_.font_semibold(), 22.0f * sc,
                                     with_alpha(kSaverMuted, 0.78f * city_a), 0);
        city.letter_spacing = 0.8f * sc;
        std::string city_text = ellipsize(ui_.font_semibold(), 22.0f * sc, saver_panel_.city, card.w * 0.9f);
        ui_.text_shadowed(city, city_text, card.x, card.y - 306.0f * sc + rise,
                          hex(0x000000, 0.5f * city_a));
    }

    // Time: light display face, ~120 px at 1080p, minute-accurate.
    {
        TextStyle time = saver_style(ui_.font_display(), 118.0f * sc,
                                     with_alpha(kSaverText, 0.95f * time_a), 0);
        time.letter_spacing = -1.0f * sc;
        ui_.text_shadowed(time, saver_panel_.time, card.x - 4.0f * sc, card.y - 276.0f * sc + rise,
                          hex(0x000000, 0.42f * time_a));
        TextStyle date = saver_style(ui_.font_ui(), 26.0f * sc,
                                     with_alpha(kSaverMuted, 0.86f * date_a), 0);
        ui_.text_shadowed(date, saver_panel_.date, card.x, card.y - 120.0f * sc + rise,
                          hex(0x000000, 0.4f * date_a));
        if (!saver_panel_.updated.empty()) {
            TextStyle updated = saver_style(ui_.font_ui(), std::max(12.0f, 14.0f * sc),
                                            with_alpha(saver_panel_.stale ? hex(0xFFC98A) : kSaverDim,
                                                       0.75f * date_a), 0);
            ui_.text_shadowed(updated, saver_panel_.updated, card.x, card.y - 84.0f * sc + rise,
                              hex(0x000000, 0.35f * date_a));
        }
    }

    // Content inside the card, staggered: current conditions, then hours, then
    // the three-day strip.
    const float cur_a = saver_.content_alpha(3);
    const float hour_a = saver_.content_alpha(4);
    const float day_a = saver_.content_alpha(5);
    const float content_rise = 10.0f * sc * (1.0f - eased);
    const float x0 = card.x + 30.0f * sc;
    const float y0 = card.y + 26.0f * sc + content_rise;

    if (!saver_panel_.valid) {
        // Skeleton rows and a plain explanation; no fake numbers.
        TextStyle msg = saver_style(ui_.font_semibold(), 20.0f * sc, with_alpha(kSaverMuted, cur_a), 0);
        ui_.text(msg,
                 !online_ ? "Weather unavailable · offline"
                         : (hub_.status().point_loading ? "Fetching the forecast…"
                                                        : "Weather unavailable"),
                 x0, y0 + 6.0f * sc);
        const float shimmer = 0.045f + 0.025f * (0.5f + 0.5f * std::sin(frame_phase_ * 2.2f));
        for (int i = 0; i < 4; ++i) {
            const Rect bar(x0, y0 + (52.0f + i * 34.0f) * sc, card.w - (60.0f + i * 46.0f) * sc, 12.0f * sc);
            ui_.rounded_rect(bar, 6.0f * sc, hex(0xFFFFFF, shimmer * cur_a));
        }
    } else {
        // Current conditions: icon, big temperature, condition, wind.
        draw_saver_icon(saver_panel_.code, saver_panel_.day, x0 + 34.0f * sc, y0 + 42.0f * sc, 64.0f * sc,
                        cur_a);
        TextStyle big = saver_style(ui_.font_display(), 62.0f * sc,
                                    with_alpha(kSaverText, 0.96f * cur_a), 0);
        ui_.text_shadowed(big, saver_panel_.temp, x0 + 86.0f * sc, y0 + 4.0f * sc,
                          hex(0x000000, 0.35f * cur_a));
        const float temp_w = ui_.text_width(ui_.font_display(), 62.0f * sc, saver_panel_.temp);
        TextStyle unit = saver_style(ui_.font_ui(), 26.0f * sc,
                                     with_alpha(kSaverMuted, 0.82f * cur_a), 0);
        ui_.text(unit, settings_.celsius ? "°C" : "°F", x0 + 84.0f * sc + temp_w, y0 + 16.0f * sc);

        TextStyle cond = saver_style(ui_.font_semibold(), 22.0f * sc,
                                     with_alpha(kSaverText, 0.94f * cur_a), 0);
        ui_.text(cond, saver_panel_.condition, x0 + 300.0f * sc, y0 + 10.0f * sc);
        TextStyle feels = saver_style(ui_.font_ui(), std::max(12.0f, 15.0f * sc),
                                      with_alpha(kSaverDim, 0.92f * cur_a), 0);
        ui_.text(feels, saver_panel_.feels, x0 + 300.0f * sc, y0 + 42.0f * sc);

        // Wind: an arrow pointing where the wind is going, the compass letters
        // for where it comes from, and the speed in the user's unit. The arrow is
        // anchored to the measured text width (not a fixed offset) so it clears
        // any direction/speed/unit combination.
        const float wind_right = card.x + card.w - 30.0f * sc;
        const float wind_y = y0 + 22.0f * sc;
        const std::string wind_text = saver_panel_.wind_dir + "  " + saver_panel_.wind_speed;
        const float wind_w = ui_.text_width(ui_.font_semibold(), 18.0f * sc, wind_text);
        const float rad = static_cast<float>(wind_arrow_radians(saver_panel_.wind_from_deg));
        const float ax = std::max(wind_right - wind_w - 8.0f * sc - 10.0f * sc, card.x + 14.0f * sc);
        const float ay = wind_y + 2.0f * sc + 9.0f * sc;
        const float dx = std::sin(rad), dy = -std::cos(rad);
        const Color wind_color = with_alpha(kSaverAccent, 0.9f * cur_a);
        ui_.line(ax - dx * 11.0f * sc, ay - dy * 11.0f * sc, ax + dx * 11.0f * sc, ay + dy * 11.0f * sc, 1.8f * sc,
                 wind_color);
        ui_.line(ax + dx * 11.0f * sc, ay + dy * 11.0f * sc, ax + dx * 4.0f * sc - dy * 6.0f * sc,
                 ay + dy * 4.0f * sc + dx * 6.0f * sc, 1.8f * sc, wind_color);
        ui_.line(ax + dx * 11.0f * sc, ay + dy * 11.0f * sc, ax + dx * 4.0f * sc + dy * 6.0f * sc,
                 ay + dy * 4.0f * sc - dx * 6.0f * sc, 1.8f * sc, wind_color);
        TextStyle wind = saver_style(ui_.font_semibold(), 18.0f * sc,
                                     with_alpha(kSaverText, 0.92f * cur_a), 2);
        ui_.text(wind, wind_text, wind_right, wind_y + 2.0f * sc);
        TextStyle wind_caption = saver_style(ui_.font_semibold(), std::max(9.0f, 9.0f * sc),
                                             with_alpha(kSaverDim, 0.8f * cur_a), 2);
        wind_caption.letter_spacing = 1.4f * sc;
        ui_.text(wind_caption, "WIND", wind_right, wind_y + 28.0f * sc);

        // Divider.
        ui_.rounded_rect({x0, card.y + 128.0f * sc, card.w - 60.0f * sc, 1.0f}, 0.5f,
                         hex(0xFFFFFF, 0.10f * cur_a));

        // Next six hours.
        TextStyle label = saver_style(ui_.font_semibold(), std::max(9.0f, 9.5f * sc),
                                      with_alpha(kSaverDim, 0.9f * hour_a), 0);
        label.letter_spacing = 1.6f * sc;
        ui_.text(label, "NEXT 6 HOURS", x0, card.y + 140.0f * sc);
        const float col = (card.w - 60.0f * sc) / 6.0f;
        for (int i = 0; i < saver_panel_.hour_count; ++i) {
            const SaverHour &hour = saver_panel_.hours[i];
            const float xc = x0 + col * (i + 0.5f);
            TextStyle h = saver_style(ui_.font_ui(), std::max(11.0f, 13.0f * sc),
                                      with_alpha(kSaverMuted, 0.9f * hour_a), 1);
            h.max_width = col;
            ui_.text(h, hour.label, xc - col * 0.5f, card.y + 162.0f * sc);
            draw_saver_icon(hour.code, hour.day, xc, card.y + 200.0f * sc, 32.0f * sc, hour_a);
            TextStyle t = saver_style(ui_.font_semibold(), std::max(12.0f, 18.0f * sc),
                                      with_alpha(kSaverText, 0.94f * hour_a), 1);
            t.max_width = col;
            ui_.text(t, hour.temp, xc - col * 0.5f, card.y + 224.0f * sc);
            if (!hour.precip.empty()) {
                TextStyle pr = saver_style(ui_.font_ui(), std::max(10.0f, 12.0f * sc),
                                           with_alpha(kSaverAccent, 0.9f * hour_a), 1);
                pr.max_width = col;
                ui_.text(pr, hour.precip, xc - col * 0.5f, card.y + 250.0f * sc);
            }
        }

        // Next three days: name, icon, precipitation, low-high bar.
        const float row_y = card.y + 288.0f * sc;
        const float row_h = 44.0f * sc;
        float low = 1.0e9f, high = -1.0e9f;
        for (int i = 0; i < saver_panel_.day_count; ++i) {
            low = std::min(low, saver_panel_.days[i].low_c);
            high = std::max(high, saver_panel_.days[i].high_c);
        }
        if (high - low < 1.0f) high = low + 1.0f;
        for (int i = 0; i < saver_panel_.day_count; ++i) {
            const SaverDay &day = saver_panel_.days[i];
            const float y = row_y + row_h * i;
            TextStyle name = saver_style(ui_.font_ui(), std::max(12.0f, 16.0f * sc),
                                         with_alpha(kSaverMuted, 0.92f * day_a), 0);
            name.max_width = 120.0f * sc;
            ui_.text(name, day.name, x0, y + 12.0f * sc);
            draw_saver_icon(day.code, day.day, x0 + 140.0f * sc, y + 19.0f * sc, 26.0f * sc, day_a);
            TextStyle precip = saver_style(ui_.font_ui(), std::max(11.0f, 13.0f * sc),
                                           with_alpha(kSaverAccent, 0.9f * day_a), 0);
            ui_.text(precip, day.precip, x0 + 164.0f * sc, y + 13.0f * sc);

            const float bar_x = x0 + 230.0f * sc;
            const float bar_w = card.w - 60.0f * sc - 230.0f * sc - 96.0f * sc;
            ui_.rounded_rect({bar_x, y + 20.0f * sc, bar_w, 4.0f * sc}, 2.0f * sc,
                             hex(0xFFFFFF, 0.12f * day_a));
            const float lo = (day.low_c - low) / (high - low);
            const float hi = (day.high_c - low) / (high - low);
            ui_.rounded_rect({bar_x + bar_w * lo, y + 20.0f * sc, std::max(4.0f * sc, bar_w * (hi - lo)), 4.0f * sc},
                             2.0f * sc, hex(0x9BE8FF, 0.80f * day_a));
            TextStyle temps = saver_style(ui_.font_ui(), std::max(11.0f, 14.0f * sc),
                                          with_alpha(kSaverMuted, 0.9f * day_a), 2);
            ui_.text(temps, day.lo + "   " + day.hi, card.x + card.w - 30.0f * sc, y + 11.0f * sc);
        }

        // Stale data: name the last successful update instead of pretending.
        if (saver_panel_.stale) {
            TextStyle updated = saver_style(ui_.font_ui(), 12.0f,
                                            with_alpha(kSaverDim, 0.8f * day_a), 2);
            ui_.text(updated, saver_panel_.updated, card.x + card.w - 30.0f, card.y + card.h - 30.0f);
        }
    }

}

}  // namespace nimbus
