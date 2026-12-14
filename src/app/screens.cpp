#include "app/app.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <unordered_set>
#include <utility>

#include "app/astro.hpp"
#include "diag/trace.hpp"
#include "gfx/math.hpp"
#include "gfx/rain_scale.hpp"

namespace nimbus {

using namespace nimbus::gfx;

namespace {
const Color kBg = hex(0x05080E);
const Color kPanel = hex(0x0D1B26, 0.94f);
const Color kPanelStrong = hex(0x0E1D29, 0.97f);
const Color kBorder = hex(0x2C4052, 0.55f);
const Color kText = hex(0xFFFFFF);
const Color kMuted = hex(0xB4C9D8);
const Color kDim = hex(0x7C93A5);
const Color kAccent = hex(0x5EEAD4);
const Color kBlue = hex(0x60A5FA);
const Color kWarm = hex(0xFFB86B);
const Color kDanger = hex(0xF87171);

TextStyle style(int font, float size, Color color, int align = 0) {
    TextStyle out;
    out.font = font;
    out.size = size;
    out.color = color;
    out.align = align;
    return out;
}

Color temperature_gradient(float t) {
    t = clampf(t, 0.0f, 1.0f);
    if (t < 0.2f) return mix(hex(0x1B3B9E), hex(0x22B8E6), t / 0.2f);
    if (t < 0.4f) return mix(hex(0x22B8E6), hex(0x41E0A3), (t - 0.2f) / 0.2f);
    if (t < 0.6f) return mix(hex(0x41E0A3), hex(0xF2E36A), (t - 0.4f) / 0.2f);
    if (t < 0.8f) return mix(hex(0xF2E36A), hex(0xFB8A4A), (t - 0.6f) / 0.2f);
    return mix(hex(0xFB8A4A), hex(0xE84A5F), (t - 0.8f) / 0.2f);
}

Color humidity_gradient(float t) {
    t = clampf(t, 0.0f, 1.0f);
    return mix(mix(hex(0x4B1D6B), hex(0x0F84DC), smoothstep(0.0f, 0.55f, t)),
               hex(0x7CFFD1), smoothstep(0.55f, 1.0f, t));
}

Color pressure_gradient(float t) {
    t = clampf(t, 0.0f, 1.0f);
    return mix(mix(hex(0x5B1B86), hex(0x158FB8), smoothstep(0.0f, 0.5f, t)),
               hex(0xE8E09E), smoothstep(0.5f, 1.0f, t));
}

}  // namespace

gfx::Color temperature_colour(float celsius) {
    // One table for map, legend and city chips: the zoom.earth bar over
    // -30..+50 C.
    float r = 0, g = 0, b = 0;
    TemperatureScale::colour_at(TemperatureScale::fraction(celsius), r, g, b);
    return gfx::Color{r, g, b, 1.0f};
}

gfx::Color wind_colour(float kmh) {
    // 0-120 km/h, matching the wind legend and the shader's wind ramp.
    const float stops_t[7] = {0.0f, 20.0f, 40.0f, 60.0f, 80.0f, 100.0f, 120.0f};
    const gfx::Color stops_c[7] = {gfx::hex(0x4A3B8F), gfx::hex(0x406BC7),
                                   gfx::hex(0x45B8A0), gfx::hex(0xD9D94A),
                                   gfx::hex(0xF2A03C), gfx::hex(0xE04A4A),
                                   gfx::hex(0xB8388C)};
    if (kmh <= stops_t[0]) return stops_c[0];
    for (int i = 1; i < 7; ++i) {
        if (kmh <= stops_t[i]) {
            const float t = (kmh - stops_t[i - 1]) / (stops_t[i] - stops_t[i - 1]);
            return mix(stops_c[i - 1], stops_c[i], t);
        }
    }
    return stops_c[6];
}

std::string temperature_text(float celsius, bool use_celsius) {
    char buffer[16];
    if (use_celsius) std::snprintf(buffer, sizeof(buffer), "%.0f°", celsius);
    else std::snprintf(buffer, sizeof(buffer), "%.0f°", celsius * 9.0f / 5.0f + 32.0f);
    return buffer;
}

void App::draw_brand(float x, float y, float scale) {
    const Color mark = hex(0x6EE7D8);
    ui_.ring(x + 14 * scale, y + 14 * scale, 11 * scale, 1.6f * scale, mark);
    ui_.circle(x + 14 * scale, y + 14 * scale, 4.2f * scale, mark);
    ui_.line(x + 3 * scale, y + 20 * scale, x + 26 * scale, y + 7 * scale, 1.1f * scale,
             with_alpha(mark, 0.8f));
    ui_.circle(x + 27 * scale, y + 5 * scale, 2.1f * scale, hex(0xE9FFFC));
    // The wordmark itself is a texture drawn after the UI batch (it has a blue
    // gradient that glyphs cannot reproduce); only the tagline stays text.
    TextStyle sub = style(ui_.font_medium(), 10.5f * scale, kAccent);
    sub.letter_spacing = 1.1f * scale;
    ui_.text(sub, "SEE THE EARTH. FEEL ITS RHYTHM.", x + 37 * scale, y + 44 * scale);
}

void App::draw_top_bar() {
    const float w = ui_.virtual_width();
    ui_.gradient_rect({0, 0, w, 190}, hex(0x02050A, 0.86f), hex(0x02050A, 0.0f));
    draw_brand(48, 30, 1.0f);

    const float right = w - 48;
    TextStyle clock = style(ui_.font_display_bold(), 30, kText, 2);
    clock.max_width = 430;
    ui_.text(clock, current_clock(), right - 430, 16);
    TextStyle home = style(ui_.font_medium(), 12, kMuted, 2);
    home.max_width = 430;
    ui_.text(home, settings_.home_name + " · " + settings_.home_country, right - 430, 56);
    char feed[96];
    // Name the layer the freshness refers to, so "updated 7m ago" answers the
    // question "updated for what?".
    const bool rain_observed = settings_.weather_layer == 1 && settings_.rain_source == 0;
    const char *applied = settings_.weather_layer == 0   ? "Temperature"
                          : settings_.weather_layer == 1 ? "Rain"
                          : settings_.weather_layer == 2 ? "Pressure"
                                                         : nullptr;
    const auto &status = hub_.status();
    // The age is that of the source actually on screen.
    const double stamp = rain_observed ? status.gis_updated : status.weather_updated;
    if (stamp > 0) {
        const double minutes = (platform::monotonic_seconds() - stamp) / 60.0;
        if (applied) {
            if (minutes < 1.0)
                std::snprintf(feed, sizeof(feed), "%s · Just updated", applied);
            else
                std::snprintf(feed, sizeof(feed), "%s · Updated %.0fm ago", applied,
                              std::min(999.0, minutes));
        } else if (minutes < 1.0) {
            std::snprintf(feed, sizeof(feed), "Just updated");
        } else {
            std::snprintf(feed, sizeof(feed), "Updated %.0fm ago",
                          std::min(999.0, minutes));
        }
    } else {
        std::snprintf(feed, sizeof(feed), "%sDATA · SYNCING", applied ? "" : "");
    }
    // Same right edge and the same 430 px column as the clock and the home
    // line above, so all three share one margin.
    // Its own column: the line is longer than the clock's, and a narrow box
    // wraps the last glyph onto a second line and clips it.
    TextStyle feed_style = style(ui_.font_ui(), 14.0f, kAccent, 2);
    feed_style.max_width = 620;
    ui_.text(feed_style, feed, right - 620, 84);
}

void App::draw_screen_title(const std::string &eyebrow, const std::string &title,
                            const std::string &subtitle, float x, float y) {
    TextStyle over = style(ui_.font_semibold(), 9.5f, kAccent);
    over.letter_spacing = 2.6f;
    ui_.text(over, eyebrow, x, y);
    TextStyle heading = style(ui_.font_display_bold(), 25, kText);
    ui_.text(heading, title, x, y + 20);
    TextStyle sub = style(ui_.font_ui(), 11.5f, kMuted);
    ui_.text(sub, subtitle, x, y + 54);
}

void App::draw_map_style_pill() {
    const float h = ui_.virtual_height();
    // Search lens, directly under the wordmark and aligned with the rail.
    {
        const bool map_locked = settings_.weather_layer >= 0 &&
                                settings_.weather_layer <= 2;   // pressure pins the map too
        const int search_focus = map_locked ? 4 : 5;
        const bool lens_focus = filter_nav_ && filter_focus_ == search_focus;
        const Rect lens(44.0f, 136.0f, 58.0f, 58.0f);
        ui_.circle(lens.x + 29, lens.y + 29, 29, hex(0x04101A, 0.50f));
        ui_.ring(lens.x + 29, lens.y + 29, 28, lens_focus ? 2.0f : 1.0f,
                 lens_focus ? with_alpha(kAccent, 0.95f) : hex(0xFFFFFF, 0.12f));
        ui_.icon("search", lens.x + 29, lens.y + 29, 22, hex(0xEAFBFF));
        add_hit(lens, [this] {
            ambient_ = false;
            hud_visible_ = true;
            modal_ = ModalLocation;
            location_keyboard_ = false;
            location_query_.clear();
            location_results_.clear();
        });
    }

    // Map switch: hidden while a filter owns the terrain map (temperature,
    // rain, pressure).  The pressure filter was still showing it.
    if (settings_.weather_layer < 0 || settings_.weather_layer > 2) {
        const Rect layer(44.0f, h - 280.0f, 120.0f, 120.0f);
        const bool focused_map = filter_nav_ && filter_focus_ == 4;
        const char *other = settings_.basemap == 1 ? "Satellite" : "Terrain";
        ui_.text_shadowed(style(ui_.font_semibold(), 11.0f,
                                focused_map ? hex(0xEAFFFB) : hex(0xDCE9F2, 0.92f), 0),
                          other, layer.x + 1, layer.y + layer.h + 10, hex(0x000000, 0.55f));
        add_hit(layer, [this] {
            settings_.basemap = (settings_.basemap + 1) % 2;
            settings_dirty_ = true;
            apply_settings();
            toast(basemap_name(settings_.basemap));
        });
    }
}

gfx::Color rain_colour(float rate) {
    // Same table the shader samples: the legend cannot drift from the map.
    const RainScale::Rgb c = RainScale::rain_rgb(rate);
    return gfx::Color{c.r, c.g, c.b, 1.0f};
}

void App::draw_rain_legend() {
    if (settings_.weather_layer != 1 || !hub_.grid().valid) return;
    // Same furniture as the temperature and wind scales: eyebrow, bar, ticks.
    const float h = ui_.virtual_height();
    const float bar_w = 300.0f;
    const float x = 44.0f;
    const float y = h - 100.0f;
    ui_.rounded_rect({x - 10, y - 26, bar_w + 20, 58}, 10, hex(0x02050A, 0.55f));
    ui_.text(style(ui_.font_semibold(), 9.5f, hex(0xBFE8F2, 0.85f), 0), "mm/h", x, y - 22);
    // The bar is the legend itself: every segment takes its colour from the
    // same stops, and every tick sits at the position its rate maps to.
    const int segments = 64;
    const float seg_w = bar_w / segments;
    for (int i = 0; i < segments; ++i) {
        const float at0 = static_cast<float>(i) / segments;
        const float at1 = static_cast<float>(i + 1) / segments;
        float r0, g0, b0, r1, g1, b1;
        RainScale::colour_at(at0, r0, g0, b0);
        RainScale::colour_at(at1, r1, g1, b1);
        ui_.gradient_rect({x + i * seg_w, y, seg_w + 0.5f, 7},
                          gfx::Color{r0, g0, b0, 1.0f}, gfx::Color{r1, g1, b1, 1.0f});
    }
    const float ticks[5] = {0.0f, 1.0f, 5.0f, 12.0f, 35.0f};
    for (float v : ticks) {
        const float px = x + RainScale::fraction(v) * bar_w;
        char buf[8];
        std::snprintf(buf, sizeof(buf), "%.0f", v);
        const float tw = ui_.text_width(ui_.font_ui(), 8.5f, buf);
        ui_.text(style(ui_.font_ui(), 8.5f, hex(0xFFFFFF, 0.65f), 0), buf, px - tw * 0.5f,
                 y + 12);
    }
}

void App::draw_weather_card(const Rect &rect) {
    ui_.panel(rect, 22, kPanel, kBorder);
    const WeatherPoint &point = hub_.point();
    const float x = rect.x + 22;
    const float y = rect.y + 18;

    ui_.icon("map-pin", x + 7, y + 12, 15, kAccent);
    TextStyle city = style(ui_.font_semibold(), 22, kText);
    const std::string name = point.valid ? point.name : settings_.home_name;
    ui_.text(city, ellipsize(ui_.font_semibold(), 22, name, 270), x + 20, y + 1);
    TextStyle country = style(ui_.font_ui(), 10.5f, kMuted);
    std::string country_text = settings_.home_country;
    if (point.valid) {
        double distance = 0;
        const City *pc = hub_.places().nearest(point.latitude, point.longitude, 1.2, &distance);
        country_text = pc ? pc->country : "Open ocean";
        if (point.name == "Selected location") {
            const std::string coords = latlon_string(point.latitude, point.longitude);
            country_text = coords + "  ·  " + country_text;
        }
    }
    ui_.text(country, country_text, x + 20, y + 27);

    const bool at_home = great_circle_degrees(camera_.lat, camera_.lon, settings_.home_lat,
                                               settings_.home_lon) < 0.6;
    const Rect badge(rect.x + rect.w - 106, y + 2, 84, 24);
    ui_.rounded_rect(badge, 12, hex(at_home ? 0x123B3C : 0x1B2B3A, 0.9f));
    TextStyle badge_text = style(ui_.font_semibold(), 8.5f, at_home ? kAccent : kMuted, 1);
    badge_text.letter_spacing = 1.4f;
    badge_text.max_width = badge.w;
    ui_.text(badge_text, at_home ? "HOME" : "FOCUS", badge.x, badge.y + 8);

    if (!point.valid) {
        ui_.spinner(rect.x + rect.w - 34, y + 92, 9, frame_phase_ * 2.5f, kAccent);
        TextStyle loading = style(ui_.font_ui(), 12, kMuted);
        ui_.text(loading, hub_.status().point_loading ? "Connecting to Open-Meteo…" : "Weather unavailable",
                 x, y + 68);
        for (int i = 0; i < 3; ++i) {
            const Rect bar(x, y + 100.0f + i * 24, rect.w - 44 - i * 50, 8);
            ui_.rounded_rect(bar, 4, hex(0xFFFFFF, 0.055f));
        }
        return;
    }

    const std::string condition = weather_condition(point.weather_code);
    ui_.icon(weather_icon(point.weather_code, point.is_day != 0), rect.x + rect.w - 70,
             rect.y + 88, 56, point.is_day ? hex(0xFFE0A3) : hex(0xBFD4FF));
    TextStyle temp = style(ui_.font_display_bold(), 74, kText);
    ui_.text(temp, temperature(point.temperature, false), x - 2, y + 46);
    const float temp_width = ui_.text_width(ui_.font_display_bold(), 74, temperature(point.temperature, false));
    TextStyle unit = style(ui_.font_display(), 22, kMuted);
    ui_.text(unit, settings_.celsius ? "C" : "F", x + temp_width + 2, y + 62);
    TextStyle cond = style(ui_.font_semibold(), 15, kText);
    ui_.text(cond, condition, x, y + 124);
    TextStyle feels = style(ui_.font_ui(), 12, kMuted);
    ui_.text(feels, "Feels like " + temperature(point.apparent), x, y + 144);

    const float chip_y = y + 170;
    const float chip_w = (rect.w - 52) / 4;
    const char *chip_labels[] = {"WIND", "HUMIDITY", "PRESSURE", "CLOUD"};
    const std::string chip_values[] = {
        wind_speed(point.wind_speed), std::to_string(static_cast<int>(point.humidity)) + "%",
        pressure_string(point.pressure), std::to_string(static_cast<int>(point.cloud_cover)) + "%"};
    for (int i = 0; i < 4; ++i) {
        const Rect chip(x + i * (chip_w + 4), chip_y, chip_w, 50);
        ui_.rounded_rect(chip, 10, hex(0xFFFFFF, 0.045f));
        TextStyle label = style(ui_.font_semibold(), 8, kDim);
        label.letter_spacing = 1.0f;
        ui_.text(label, chip_labels[i], chip.x + 10, chip.y + 8);
        TextStyle value = style(ui_.font_semibold(), 11.5f, kText);
        ui_.text(value, ellipsize(ui_.font_semibold(), 11.5f, chip_values[i], chip_w - 16),
                 chip.x + 10, chip.y + 24);
    }

    // Hourly temperature sparkline.
    const Rect spark(x, chip_y + 64, rect.w - 44, 54);
    if (point.hourly_count > 1) {
        float low = point.hourly_temp[0], high = point.hourly_temp[0];
        for (int i = 1; i < point.hourly_count; ++i) {
            low = std::min(low, static_cast<float>(point.hourly_temp[i]));
            high = std::max(high, static_cast<float>(point.hourly_temp[i]));
        }
        if (high - low < 1) high = low + 1;
        float previous_x = spark.x;
        float previous_y = spark.bottom() - (point.hourly_temp[0] - low) / (high - low) * spark.h;
        for (int i = 1; i < point.hourly_count; ++i) {
            const float px = spark.x + spark.w * i / (point.hourly_count - 1);
            const float py = spark.bottom() - (point.hourly_temp[i] - low) / (high - low) * spark.h;
            const Color c0 = mix(kBlue, kWarm, (point.hourly_temp[i - 1] - low) / (high - low));
            const Color c1 = mix(kBlue, kWarm, (point.hourly_temp[i] - low) / (high - low));
            ui_.triangle(previous_x, previous_y, px, py, previous_x, spark.bottom(), with_alpha(c0, 0.055f));
            ui_.triangle(previous_x, spark.bottom(), px, py, px, spark.bottom(), with_alpha(c1, 0.055f));
            ui_.line(previous_x, previous_y, px, py, 1.8f, mix(c0, c1, 0.5f));
            ui_.circle(px, py, 1.7f, with_alpha(c1, 0.9f));
            previous_x = px;
            previous_y = py;
        }
        TextStyle range = style(ui_.font_ui(), 9, kDim, 2);
        range.max_width = 90;
        ui_.text(range, temperature(high) + " / " + temperature(low), spark.x + spark.w, spark.y - 3);
        TextStyle hour = style(ui_.font_ui(), 8.5f, kDim);
        ui_.text(hour, "NEXT 12 HOURS", spark.x, spark.y - 3);
    } else {
        TextStyle hour = style(ui_.font_ui(), 9, kDim);
        ui_.text(hour, "HOURLY FORECAST UNAVAILABLE", spark.x, spark.y);
    }

    // Sunrise and sunset.
    const float sun_y = rect.y + rect.h - 28;
    if (point.has_sunrise) {
        ui_.icon("sun", x + 6, sun_y + 6, 12, kWarm);
        TextStyle sunrise = style(ui_.font_medium(), 10, kMuted);
        ui_.text(sunrise, "Rise " + format_local(point.sunrise_unix, point.utc_offset_seconds,
                                                  settings_.clock_24h),
                 x + 16, sun_y);
    }
    if (point.has_sunset) {
        ui_.icon("moon", x + 142, sun_y + 6, 12, kBlue);
        TextStyle sunset = style(ui_.font_medium(), 10, kMuted);
        ui_.text(sunset, "Set " + format_local(point.sunset_unix, point.utc_offset_seconds,
                                               settings_.clock_24h),
                 x + 152, sun_y);
    }
    TextStyle updated = style(ui_.font_ui(), 9, kDim, 2);
    updated.max_width = 210;
    const double age = std::max(0.0, platform::monotonic_seconds() - hub_.status().point_updated);
    char age_text[32];
    if (age < 60) std::snprintf(age_text, sizeof(age_text), "UPDATED %ds AGO", static_cast<int>(age));
    else std::snprintf(age_text, sizeof(age_text), "UPDATED %dm AGO", static_cast<int>(age / 60));
    ui_.text(updated, age_text, rect.x + rect.w - 22 - 180, sun_y);

    if (point.weather_code >= 95) {
        ui_.rounded_rect({rect.x + rect.w - 196, y + 30, 84, 22}, 11, hex(0x3A161B, 0.9f));
        TextStyle alert = style(ui_.font_semibold(), 8, kDanger, 1);
        ui_.text(alert, "STORM", rect.x + rect.w - 196, y + 37);
    }
}

void App::draw_layer_rail() {
    const float h = ui_.virtual_height();
    const float size = 52.0f;
    const float gap = 10.0f;
    const float x = 44.0f;
    const float group_h = size * 3 + gap * 2;
    const float panel_w = filter_nav_ ? 220.0f : size + 20.0f;
    float y = h * 0.5f - (group_h + 26.0f + size + 20.0f) * 0.5f;

    struct LayerButton {
        const char *icon;
        const char *label;
        int slot;
    };
    const LayerButton filters[] = {
        {"thermometer", "Temperature", 0},
        {"droplets", "Rainfall", 1},
        {"gauge", "Pressure", 2},
    };

    ui_.rounded_rect({x - 10, y - 10, panel_w, group_h + 20}, 14, hex(0x02050A, 0.50f));
    for (const auto &button : filters) {
        const bool active = settings_.weather_layer == button.slot;
        const bool focused = filter_nav_ && filter_focus_ == button.slot;
        const Rect rect(x, y, size, size);
        ui_.circle(x + size * 0.5f, y + size * 0.5f, size * 0.5f,
                   active ? hex(0x0E3B3A, 0.68f) : hex(0x04101A, 0.50f));
        ui_.ring(x + size * 0.5f, y + size * 0.5f, size * 0.5f - 1,
                 focused ? 2.0f : 1.0f,
                 focused ? with_alpha(kAccent, 0.95f)
                         : (active ? with_alpha(kAccent, 0.8f) : hex(0xFFFFFF, 0.10f)));
        const float icon_dx = std::strcmp(button.icon, "thermometer") == 0 ? -2.0f : 0.0f;
        ui_.icon(button.icon, x + size * 0.5f + icon_dx, y + size * 0.5f + 0.5f, 22,
                 active || focused ? hex(0xEAFFFB) : hex(0x9FB6C6));
        if (filter_nav_) {
            const float line = 14.0f;
            ui_.text(style(ui_.font_semibold(), 12.0f,
                           focused ? hex(0xEAFFFB) : hex(0x9FB6C6), 0),
                     button.label, x + size + 30, y + (size - line) * 0.5f);
        }
        add_hit(rect, [this, slot = button.slot, label = button.label] {
            settings_.weather_layer = settings_.weather_layer == slot ? -1 : slot;
            settings_dirty_ = true;
            apply_settings();
            toast(settings_.weather_layer < 0 ? "Layer off" : label);
            filter_nav_ = false;
        });
        y += size + gap;
    }

    y += 16.0f;
    {
        const bool active = settings_.wind_layer;
        const bool focused = filter_nav_ && filter_focus_ == 3;
        const Rect rect(x, y, size, size);
        ui_.circle(x + size * 0.5f, y + size * 0.5f, size * 0.5f,
                   active ? hex(0x0E3B3A, 0.68f) : hex(0x04101A, 0.50f));
        ui_.ring(x + size * 0.5f, y + size * 0.5f, size * 0.5f - 1,
                 focused ? 2.0f : 1.0f,
                 focused ? with_alpha(kAccent, 0.95f)
                         : (active ? with_alpha(kAccent, 0.8f) : hex(0xFFFFFF, 0.10f)));
        ui_.icon("wind", x + size * 0.5f, y + size * 0.5f + 0.5f, 22,
                 active || focused ? hex(0xEAFFFB) : hex(0x9FB6C6));
        if (filter_nav_) {
            const float line = 14.0f;
            const float text_w = ui_.text_width(ui_.font_semibold(), 12.0f, "Wind");
            const Rect pill(x + size + 24, y + (size - 28.0f) * 0.5f, text_w + 28, 28);
            ui_.rounded_rect(pill, 14, hex(0x02050A, focused ? 0.66f : 0.44f));
            ui_.text(style(ui_.font_semibold(), 12.0f,
                           focused ? hex(0xEAFFFB) : hex(0x9FB6C6), 0),
                     "Wind", Rect{pill.x + 14, pill.y, text_w + 20, pill.h});
        }
        add_hit(rect, [this] {
            settings_.wind_layer = !settings_.wind_layer;
            settings_dirty_ = true;
            apply_settings();
            toast(settings_.wind_layer ? "Wind on" : "Wind off");
            filter_nav_ = false;
        });
    }
}

gfx::Color App::ink(float alpha) const {
    return settings_.basemap == 1 ? gfx::hex(0x101820, alpha) : gfx::hex(0xF6FBFF, alpha);
}

gfx::Color App::paper(float alpha) const {
    return settings_.basemap == 1 ? gfx::hex(0xFFFFFF, alpha) : gfx::hex(0x04101A, alpha);
}

void App::draw_scale_bar() {
    const float w = ui_.virtual_width();
    const float h = ui_.virtual_height();
    const double mpp = std::max(0.05, camera_.meters_per_pixel());
    const double raw = mpp * 130.0;
    const double pow10 = std::pow(10.0, std::floor(std::log10(std::max(1e-6, raw))));
    const double norm = raw / pow10;
    const double nice = norm < 1.5 ? 1.0 : norm < 3.5 ? 2.0 : 5.0;
    const double distance = nice * pow10;
    const float px = static_cast<float>(distance / mpp);
    const float x1 = w - 48.0f;
    const float x0 = x1 - px;
    const float y = h - 86.0f;
    char zoom[64];
    const bool max_zoom = camera_.height <= camera_.min_height * 1.02;
    if (max_zoom)
        std::snprintf(zoom, sizeof(zoom), "MAX ZOOM · %.0f KM", camera_.min_height / 1000.0);
    else
        std::snprintf(zoom, sizeof(zoom), "ZOOM %.0f KM", camera_.height / 1000.0);
    char label[32];
    if (distance >= 1000.0)
        std::snprintf(label, sizeof(label), "%.0f km", distance / 1000.0);
    else
        std::snprintf(label, sizeof(label), "%.0f m", distance);
    const float zoom_w = ui_.text_width(ui_.font_semibold(), 9.0f, zoom);
    const float tw = ui_.text_width(ui_.font_ui(), 9.5f, label);
    const float panel_w = std::max(px, std::max(zoom_w, tw)) + 24.0f;
    const float panel_x = x0 + (px - panel_w) * 0.5f;
    ui_.rounded_rect({panel_x, y - 40, panel_w, 56}, 8, hex(0x02050A, 0.60f));
    const Color ink = hex(0xFFFFFF, 0.80f);
    ui_.line(x0, y, x1, y, 1.4f, ink);
    ui_.line(x0, y - 4, x0, y + 4, 1.4f, ink);
    ui_.line(x1, y - 4, x1, y + 4, 1.4f, ink);
    ui_.text(style(ui_.font_semibold(), 9.0f,
                   max_zoom ? hex(0x6EE7D8, 0.95f) : hex(0xBFD9E6, 0.85f), 0),
             zoom, x0 + (px - zoom_w) * 0.5f, y - 36);
    ui_.text(style(ui_.font_ui(), 9.5f, hex(0xFFFFFF, 0.85f), 0), label,
             x0 + (px - tw) * 0.5f, y - 19);
}

void App::update_pressure_labels(float ui_scale, float render_scale, int scene_w, int scene_h) {
    diag::ProfileScope scope("pressure_labels_prep");
    // Clear first: when the labels are hidden the line must close again.
    earth_.set_isobar_gaps(nullptr, nullptr, 0);
    pressure_screen_.clear();
    pressure_centres_screen_.clear();
    if (settings_.weather_layer != 2 || label_fade_ < 0.01f) return;
    const WeatherGrid &g = earth_.weather_grid();
    if (!g.valid) return;
    // Isobars are drawn from the 0.25 degree GFS texture when it has arrived
    // (Catmull-Rom pass), otherwise from the 720x360 grid texture (bilinear
    // fallback).  The label sampler below models whichever pass is active.
    const auto &tex = hub_.gfs_pressure_values();
    // Follow the pass the shader is actually drawing: the 0.25 degree field
    // only when the renderer took it, otherwise the 720x360 grid texture.
    const bool hi_res = earth_.pressure_hi_res() && tex.size() == 1440ull * 720ull;
    // A coarse 1 degree field has no isobars: they step at every one-degree
    // cell and the labels fitted to them read as a staircase (the "wavy"
    // contour after every data refresh).  Until the 0.25 degree field is
    // applied, draw no labels at all - the field colour still shows.
    if (!hi_res) return;
    // The weather shell sits above the surface; project anchors at that
    // radius or the label lands inland of its contour by the shell parallax.
    const double h = std::max(1.0, static_cast<double>(camera_.height));
    const float weather_radius =
        static_cast<float>(kEarthRadius) + static_cast<float>(std::clamp(h * 0.0018, 3000.0, 12000.0));
    const float vw = ui_.virtual_width();
    const float vh = ui_.virtual_height();
    // The first frames after a resize report a virtual width of 2: every label
    // is then rejected by the margins, and a gap rect scaled by scene_w/vw would
    // be a screen-sized hole.  Nothing valid can be placed before the UI knows
    // its size.
    if (vw < 64.0f || vh < 64.0f) return;

    // Catmull-Rom on the 1440x720 field - exactly the kernel the fragment
    // shader uses (`pressure_bicubic`).  Beta29 dropped the shader to one
    // bilinear tap; at 0.25 degree cells the iso-line then ran along cell
    // edges and read as a staircase at city zoom, and this sampler followed it
    // so labels sat on the staircase.  Both are cubic again.
    auto tex_sample = [&](float lat, float lon) -> float {
        if (hi_res) {
            auto texel = [&](int xx, int yy) -> float {
                xx = ((xx % 1440) + 1440) % 1440;
                yy = std::clamp(yy, 0, 719);
                return tex[static_cast<size_t>(yy) * 1440 + xx];
            };
            const float x = (lon + 180.0f) * 4.0f - 0.5f;
            const float y = (90.0f - lat) * 4.0f - 0.5f;
            const int bx = static_cast<int>(std::floor(x));
            const int by = static_cast<int>(std::floor(y));
            const float fx = x - static_cast<float>(bx);
            const float fy = y - static_cast<float>(by);
            const float wx[4] = {
                (-fx * fx * fx + 2.0f * fx * fx - fx) * 0.5f,
                (3.0f * fx * fx * fx - 5.0f * fx * fx + 2.0f) * 0.5f,
                (-3.0f * fx * fx * fx + 4.0f * fx * fx + fx) * 0.5f,
                (fx * fx * fx - fx * fx) * 0.5f};
            const float wy[4] = {
                (-fy * fy * fy + 2.0f * fy * fy - fy) * 0.5f,
                (3.0f * fy * fy * fy - 5.0f * fy * fy + 2.0f) * 0.5f,
                (-3.0f * fy * fy * fy + 4.0f * fy * fy + fy) * 0.5f,
                (fy * fy * fy - fy * fy) * 0.5f};
            float acc = 0.0f;
            for (int j = 0; j < 4; ++j) {
                float row = 0.0f;
                for (int i = 0; i < 4; ++i) row += wx[i] * texel(bx - 1 + i, by - 1 + j);
                acc += wy[j] * row;
            }
            return acc;
        }
        // Fallback pass: the shader samples uData (720x360 RGBA) bilinearly.
        constexpr int tw = 720, th = 360;
        const float x = (lon + 180.0f) / 360.0f * tw - 0.5f;
        const float y = (90.0f - lat) / 180.0f * th - 0.5f;
        const int x0 = static_cast<int>(std::floor(x));
        const int y0 = static_cast<int>(std::floor(y));
        const float fx = x - static_cast<float>(x0), fy = y - static_cast<float>(y0);
        auto texel = [&](int xx, int yy) -> float {
            xx = ((xx % tw) + tw) % tw;
            yy = std::clamp(yy, 0, th - 1);
            const float la = 90.0f - (yy + 0.5f) / th * 180.0f;
            const float lo = -180.0f + (xx + 0.5f) / tw * 360.0f;
            const float p = g.sample(la, lo, g.pressure);
            const float q = std::round(std::clamp((p - 880.0f) / 180.0f, 0.0f, 1.0f) * 255.0f);
            return 880.0f + q / 255.0f * 180.0f;
        };
        const float v00 = texel(x0, y0), v10 = texel(x0 + 1, y0);
        const float v01 = texel(x0, y0 + 1), v11 = texel(x0 + 1, y0 + 1);
        return (v00 * (1.0f - fx) + v10 * fx) * (1.0f - fy) +
               (v01 * (1.0f - fx) + v11 * fx) * fy;
    };

    // Rasterizer-faithful sampler.  The isobar a label must sit on is not the
    // field contour in geographic space: the sphere is a 256x128 mesh, and the
    // fragment shader evaluates the field at the UV *interpolated across each
    // triangle*, which displaces the drawn line by up to ~10 px between mesh
    // vertices.  This evaluates the value the way the fragment shader does at
    // the screen pixel a lat/lon projects to, so a Newton snap against it puts
    // the anchor on the line as it is actually drawn.
    static int g_mesh_fallbacks = 0;
    auto raster_value = [&](float lat, float lon) -> float {
        const Vec3 p = latlon_to_unit(lat, lon) * weather_radius;
        float px = 0, py = 0;
        if (!camera_.project(p, px, py)) return tex_sample(lat, lon);
        constexpr int kSegs = 256, kRings = 128;
        const float ring_h = 180.0f / kRings, seg_h = 360.0f / kSegs;
        float wrapped = std::fmod(lon + 180.0f, 360.0f);
        if (wrapped < 0.0f) wrapped += 360.0f;
        int r = std::clamp(static_cast<int>((90.0f - lat) / ring_h), 0, kRings - 1);
        int sg = std::clamp(static_cast<int>(wrapped / seg_h), 0, kSegs - 1);
        const float lat0 = 90.0f - ring_h * r, lat1 = lat0 - ring_h;
        const float lon0 = -180.0f + seg_h * sg, lon1 = lon0 + seg_h;
        // Corner screen positions and UVs (make_sphere triangulation:
        // A(lat0,lon0) B(lat1,lon0) C(lat1,lon1) and A C D(lat0,lon1)).
        struct Corner { float x, y, u, v; };
        Corner corner[4];
        const float cs_lats[2] = {lat0, lat1};
        const float cs_lons[2] = {lon0, lon1};
        for (int a = 0; a < 2; ++a) {
            for (int b = 0; b < 2; ++b) {
                const Vec3 q = latlon_to_unit(cs_lats[a], cs_lons[b]) * weather_radius;
                float qx = 0, qy = 0;
                if (!camera_.project(q, qx, qy)) return tex_sample(lat, lon);
                Corner &c = corner[a * 2 + b];
                c.x = qx;
                c.y = qy;
                c.u = cs_lons[b] / 360.0f + 0.5f;
                c.v = 0.5f - cs_lats[a] / 180.0f;
            }
        }
        // A=corner[0] (lat0,lon0), B=corner[2] (lat1,lon0),
        // C=corner[3] (lat1,lon1), D=corner[1] (lat0,lon1).  Pick the triangle
        // that actually contains the point (the two halves share the A-C
        // diagonal; screen y is flipped, so a sign test is fragile).
        auto bary = [&](const Corner &p0, const Corner &p1, const Corner &p2,
                        float &w0, float &w1, float &w2) {
            const float den = (p1.y - p2.y) * (p0.x - p2.x) + (p2.x - p1.x) * (p0.y - p2.y);
            if (std::fabs(den) < 1e-6f) return false;
            w0 = ((p1.y - p2.y) * (px - p2.x) + (p2.x - p1.x) * (py - p2.y)) / den;
            w1 = ((p2.y - p0.y) * (px - p2.x) + (p0.x - p2.x) * (py - p2.y)) / den;
            w2 = 1.0f - w0 - w1;
            // Strict containment: the two halves of a quad share a diagonal and
            // the GPU hands each pixel to exactly one of them.  The old 2 %
            // slack let a point just outside triangle ABC "pass" for ABC, and
            // the UV was then extrapolated from the wrong triangle - worth
            // ~0.04 hPa, which is 15 px of contour at city zoom.  That was the
            // rare label that sat a whole text height off its line.
            return w0 >= -0.0005f && w0 <= 1.0005f && w1 >= -0.0005f && w1 <= 1.0005f &&
                   w2 >= -0.0005f && w2 <= 1.0005f;
        };
        float w0 = 0.0f, w1 = 0.0f, w2 = 0.0f;
        const Corner *t0 = nullptr, *t1 = nullptr, *t2 = nullptr;
        const Corner &A = corner[0], &B = corner[2], &C = corner[3], &D = corner[1];
        if (bary(A, B, C, w0, w1, w2)) { t0 = &A; t1 = &B; t2 = &C; }
        else if (bary(A, C, D, w0, w1, w2)) { t0 = &A; t1 = &C; t2 = &D; }
        else {
            // Outside both halves.  The two triangles share the A-C diagonal, and
            // the rasteriser assigns each pixel by which SIDE of that diagonal it
            // falls on (top-left rule).  "Closest miss" - the old fallback - can
            // pick the wrong side and then extrapolate the UV from the wrong
            // triangle, which is a large error far from the quad's vertices and
            // grows toward the screen edges: exactly the label drift at 1800 km.
            ++g_mesh_fallbacks;
            const float acx = C.x - A.x, acy = C.y - A.y;
            const float cross_b = acx * (B.y - A.y) - acy * (B.x - A.x);
            const float side_p = acx * (py - A.y) - acy * (px - A.x);
            if ((cross_b >= 0.0f) == (side_p >= 0.0f)) {
                t0 = &A; t1 = &B; t2 = &C;
                bary(A, B, C, w0, w1, w2);
            } else {
                t0 = &A; t1 = &C; t2 = &D;
                bary(A, C, D, w0, w1, w2);
            }
        }
        const float u = w0 * t0->u + w1 * t1->u + w2 * t2->u;
        const float v = w0 * t0->v + w1 * t1->v + w2 * t2->v;
        return tex_sample((0.5f - v) * 180.0f, (u - 0.5f) * 360.0f);
    };

    // --- centres: a local max/min over a +-6 cell window, 3 hPa off the ring.
    struct Centre { float lat, lon, value; bool high; };
    static std::vector<Centre> cached_centres;
    static double cached_centres_stamp = -1.0;
    const double centres_stamp = g.updated_unix;
    if (centres_stamp != cached_centres_stamp) {
        cached_centres_stamp = centres_stamp;
        cached_centres.clear();
        const int radius = 6;
        for (int row = radius; row < WeatherGrid::kRows - radius; row += 2) {
            for (int col = 0; col < WeatherGrid::kCols; col += 2) {
                const float v = g.pressure[row][col];
                if (v < 800.0f || v > 1100.0f) continue;
                bool high = true, low = true;
                for (int dr = -radius; dr <= radius && (high || low); dr += 2) {
                    for (int dc = -radius; dc <= radius; dc += 2) {
                        if (dr == 0 && dc == 0) continue;
                        const int cc = (col + dc + WeatherGrid::kCols) % WeatherGrid::kCols;
                        const float o = g.pressure[row + dr][cc];
                        if (o > v) high = false;
                        if (o < v) low = false;
                    }
                }
                if (!high && !low) continue;
                const float lat = static_cast<float>(g.lat0 + g.dlat * row);
                const float lon = static_cast<float>(g.lon0 + g.dlon * col);
                bool near = false;
                for (const auto &c : cached_centres)
                    if (std::fabs(c.lat - lat) < 6.0f && std::fabs(c.lon - lon) < 6.0f) near = true;
                if (near) continue;
                cached_centres.push_back({lat, lon, v, high});
            }
        }
    }
    std::vector<std::pair<float, float>> placed;
    placed.reserve(10);
    {
        // Project cached centres, strongest first, keep the placed set for
        // the label exclusion below.
        struct ScreenCentre { float sx, sy, value; bool high; };
        static std::vector<ScreenCentre> on_screen;
        on_screen.clear();
        for (const auto &c : cached_centres) {
            const Vec3 point = latlon_to_unit(c.lat, c.lon) * weather_radius;
            float px = 0, py = 0;
            if (!camera_.visible(point) || !camera_.project(point, px, py)) continue;
            if (px < 150 || py < 130 || px > vw - 150 || py > vh - 150) continue;
            on_screen.push_back({px, py, c.value, c.high});
        }
        std::sort(on_screen.begin(), on_screen.end(),
                  [](const ScreenCentre &a, const ScreenCentre &b) {
                      return std::fabs(a.value - 1013.0f) > std::fabs(b.value - 1013.0f);
                  });
        for (const auto &c : on_screen) {
            if (pressure_centres_screen_.size() >= 10) break;
            bool too_close = false;
            for (const auto &p : placed)
                if (std::fabs(p.first - c.sx) < 190 && std::fabs(p.second - c.sy) < 150)
                    too_close = true;
            if (too_close) continue;
            placed.emplace_back(c.sx, c.sy);
            pressure_centres_screen_.push_back({c.sx, c.sy, c.value, c.high});
        }
    }

    // --- anchors: fixed in geographic space, rebuilt only when the data,
    // interval, 7-degree band or 10-degree sector changes.
    //
    // A seed is a crossing of the contour on the field the shader samples, not
    // on the 1 degree grid: those two contours differ by up to half a degree,
    // which is exactly why labels used to sit beside the line.  The seed is then
    // Newton-snapped onto the rasterizer-faithful field, and two points marched
    // +-0.4 degrees along the line give the label its angle (a chord, not the
    // noisy instantaneous gradient) and let a bend be rejected.
    const float lo = g.pressure_min;
    const float hi = g.pressure_max;
    float interval = earth_.isobar_step();
    if (!(interval > 0.01f)) interval = 4.0f;
    struct LabelPt { float lat, lon, alat, alon, blat, blon, value; };
    static std::vector<LabelPt> label_pts;
    static float cached_interval = -1.0f;
    static double cached_stamp = -1.0;
    static int cached_band = -999;
    static int cached_sector = -999;
    static int cached_generation = -1;
    static int cached_height = -1;
    static double cached_lat = 1e9, cached_lon = 1e9, cached_height_m = 0.0;
    // Anchor cache: rebuilt when the camera crosses a 7 x 10 degree cell, when
    // the zoom changes by ~40 %, when the interval changes, or when the 0.25
    // degree field replaces the coarse grid (which moves every contour).  The
    // scan window is the ground the screen actually covers, so the labels are
    // spread over the view instead of being spent on ground that is off screen.
    const int band = static_cast<int>(std::floor(camera_.lat / 7.0));
    const int sector = static_cast<int>(std::floor(wrap_longitude(camera_.lon) / 10.0));
    const int generation = hub_.gfs_pressure_generation() * 2 + (hi_res ? 1 : 0);
    const int height_key =
        static_cast<int>(std::floor(std::log2(std::max(200.0, static_cast<double>(camera_.height))) * 2.0));
    // Ground footprint of the screen: solve the perspective relation
    // tan(theta) = R sin(a) / ((R + h) - R cos(a)) for the angular offset that
    // lands on the edge of the frame, once for the vertical half-angle and once
    // for the horizontal one.  The anchor scan and the label metrics both need
    // the px -> degree scale, at every zoom.
    auto ground_half = [&](double tan_half) {
        const double R = static_cast<double>(kEarthRadius);
        const double h = std::max(1.0, static_cast<double>(camera_.height));
        double a = std::min(0.6, tan_half * h / R);
        for (int it = 0; it < 10; ++it) {
            const double num = R * std::sin(a);
            const double den = (R + h) - R * std::cos(a);
            const double f = num / den - tan_half;
            const double df = (R * std::cos(a) * den - num * R * std::sin(a)) / (den * den);
            if (std::fabs(df) < 1e-12) break;
            a = std::clamp(a - f / df, 1e-4, 1.55);
        }
        return a * 180.0 / kPi;
    };
    const float cam_lat = static_cast<float>(camera_.lat);
    const float half_v = static_cast<float>(ground_half(camera_.tan_half_fov) * 1.12);
    const float half_h = static_cast<float>(
        ground_half(camera_.tan_half_fov * static_cast<double>(vw) / std::max(1.0f, vh)) * 1.12);
    // px -> degrees at this zoom: the label's own width sets the march
    // distance, so the chord is the direction the text runs and the bend test
    // measures the contour across the label, not across a fixed number of
    // degrees that means 6 px at one zoom and 60 at another.
    const float ppv = 2.0f * half_v / std::max(1.0f, static_cast<float>(vh));
    const float pph = 2.0f * half_h / std::max(1.0f, static_cast<float>(vw));
    const double stamp = g.updated_unix;
    // Anchors are pinned to the ground, so a pan moves them across the screen
    // until the set is rebuilt.  At high zoom a 7 x 10 degree cell is many
    // screens wide, which is why labels drifted off their contours when zoomed
    // in: rebuild as soon as the camera has travelled a fraction of the view.
    // A zoom inside one height bucket still changes the on-screen scale by up
    // to 40 %, which is enough to walk a label off its contour.  Rebuild on an
    // 8 % height change as well.
    const bool zoomed = cached_height_m > 0.0 &&
                        std::fabs(camera_.height - cached_height_m) > cached_height_m * 0.08;
    const bool moved = cached_lat < 1e8 &&
                       (std::fabs(camera_.lat - cached_lat) > half_v * 0.12 ||
                        std::fabs(wrap_longitude(camera_.lon - cached_lon)) > half_h * 0.12);
    // While the view is moving, keep the anchors where they are: a rebuild
    // re-marches the field and snaps every label, and its rebuild frame is a
    // hitch in exactly the motion this is meant to smooth.  The cached_*
    // values are left stale, so the moment the view settles moved/zoomed fires
    // and the labels land back on their contours.  A first build always runs,
    // even if the app opens mid-motion, or the layer would come up bare.
    const bool motion_hold = earth_.view_moving() && !label_pts.empty();
    if (!motion_hold &&
        (std::fabs(interval - cached_interval) > 0.01f || stamp != cached_stamp ||
         band != cached_band || sector != cached_sector || generation != cached_generation ||
         height_key != cached_height || moved || zoomed)) {
        cached_lat = camera_.lat;
        cached_lon = camera_.lon;
        cached_height_m = camera_.height;
        cached_interval = interval;
        cached_stamp = stamp;
        cached_band = band;
        cached_sector = sector;
        cached_generation = generation;
        cached_height = height_key;
        label_pts.clear();
        // Pull a point back onto the value-m contour of the field on screen.
        // 0.08 x interval is 0.4 hPa at the usual 5 hPa step: under a fifth of
        // a line width on screen, so the text sits in the line's own gap.
        const float settle = 0.08f * interval;
        auto snap = [&](float &la, float &lo2, float m) -> bool {
            for (int it = 0; it < 6; ++it) {
                // Finite-difference step tied to the screen: at city zoom
                // 0.05 degrees is 20 px, which measures the gradient across an
                // elbow and sends the Newton step sideways.
                const float eps = std::clamp(2.0f * pph, 0.002f, 0.05f);
                const float v = raster_value(la, lo2);
                const float dv_lat =
                    (raster_value(la + eps, lo2) - raster_value(la - eps, lo2)) / (2.0f * eps);
                const float dv_lon =
                    (raster_value(la, lo2 + eps) - raster_value(la, lo2 - eps)) / (2.0f * eps);
                const float g2 = dv_lat * dv_lat + dv_lon * dv_lon;
                if (g2 < 1e-6f) return false;
                const float step_lat = (v - m) * dv_lat / g2;
                const float step_lon = (v - m) * dv_lon / g2;
                la = std::clamp(la - step_lat, -89.0f, 89.0f);
                lo2 = wrap_longitude(lo2 - step_lon);
                if (std::fabs(step_lat) < 0.002f && std::fabs(step_lon) < 0.002f) break;
            }
            return std::fabs(raster_value(la, lo2) - m) < settle;
        };
        const float lat_lo = std::max(-84.0f, cam_lat - half_v);
        const float lat_hi = std::min(84.0f, cam_lat + half_v);
        std::vector<LabelPt> candidates;
        int n_cross = 0, n_far = 0, n_snap = 0, n_branch = 0, n_grad = 0, n_march = 0;
        int n_bend = 0, n_straight = 0, n_clear = 0, n_sides = 0;
        for (float m = lo; m <= hi; m += interval) {
            candidates.clear();
            for (float slat = lat_lo; slat < lat_hi; slat += 1.0f) {
                for (float slon = -half_h; slon < half_h; slon += 1.0f) {
                    const float lon0 = wrap_longitude(camera_.lon + slon);
                    const float v0 = tex_sample(slat, lon0);
                    const float v_e = tex_sample(slat, wrap_longitude(lon0 + 1.0f));
                    const float v_n = tex_sample(slat + 1.0f, lon0);
                    float lat = 0.0f, lon = 0.0f;
                    bool found = false;
                    const bool east = (v0 < m && v_e >= m) || (v0 >= m && v_e < m);
                    const bool north = (v0 < m && v_n >= m) || (v0 >= m && v_n < m);
                    if (east && std::fabs(v_e - v0) > 1e-4f) {
                        lat = slat;
                        lon = lon0 + (m - v0) / (v_e - v0);
                        found = true;
                    } else if (north && std::fabs(v_n - v0) > 1e-4f) {
                        lat = slat + (m - v0) / (v_n - v0);
                        lon = lon0;
                        found = true;
                    }
                    if (!found) continue;
                    ++n_cross;
                    // Labels repeat along the same line every ~1.5 x 2.5
                    // degrees; a different line only has to clear a much
                    // smaller gap, because the screen-space spacing check
                    // handles crowding between neighbouring isobars.
                    bool far = true;
                    for (const auto &q : candidates) {
                        const bool same = std::fabs(q.value - m) < 0.01f;
                        const float dlat = std::fabs(q.lat - lat);
                        const float dlon = std::fabs(wrap_longitude(q.lon - lon));
                        // Supply is cheap, drawing is what has to be spaced:
                        // the screen-space check below is the one that keeps
                        // labels apart, so the build-time rule only has to stop
                        // two labels landing on the same spot of the same line.
                        const float lat_gap = same ? 0.4f : 0.3f;
                        const float lon_gap = same ? 0.6f : 0.5f;
                        if (dlat < lat_gap && dlon < lon_gap) {
                            far = false;
                            break;
                        }
                    }
                    if (!far) { ++n_far; continue; }
                    if (!snap(lat, lon, m)) { ++n_snap; continue; }
                    // The snap must not carry the anchor onto a different
                    // branch of the same contour.
                    if (std::fabs(lat - slat) > 1.6f || std::fabs(lon - lon0) > 1.6f) { ++n_branch; continue; }
                    // Tangent from the field, then the two marched points.
                    const float eps = std::clamp(2.0f * pph, 0.002f, 0.05f);
                    const float dv_lat =
                        (raster_value(lat + eps, lon) - raster_value(lat - eps, lon)) /
                        (2.0f * eps);
                    const float dv_lon =
                        (raster_value(lat, lon + eps) - raster_value(lat, lon - eps)) /
                        (2.0f * eps);
                    const float gl = std::sqrt(dv_lat * dv_lat + dv_lon * dv_lon);
                    // Off-contour distance in screen pixels.  A value tolerance
                    // in hPa is meaningless across zooms: 0.4 hPa is 300 px at
                    // city zoom and 4 px from orbit, which is why one label
                    // could float a whole text height off its line.
                    {
                        const float v_here = raster_value(lat, lon);
                        const float err_px =
                            std::fabs(v_here - m) / std::max(0.02f, gl) / std::max(1e-5f, ppv);
                        if (err_px > 1.2f) { ++n_snap; continue; }
                    }
                    // Only place a label where the shader can actually draw the
                    // line.  The stroke's width in pixels is d / |grad screen
                    // value|, so in a flat field the line collapses to nothing
                    // while the anchor is still mathematically on the contour -
                    // that is a number floating beside no line, which is what a
                    // row of labels over central India looked like.  Require the
                    // field to change by at least 0.012 hPa per screen pixel.
                    const float grad_per_px = gl * ppv;
                    if (gl < 0.06f || grad_per_px < 0.012f) { ++n_grad; continue; }
                    // Near the limb the surface is compressed three or four to
                    // one: the contour is a smear and no label reads there.
                    {
                        const Vec3 nrm = latlon_to_unit(lat, lon);
                        const Vec3 to_eye =
                            camera_.eye - nrm * static_cast<float>(kEarthRadius);
                        const float cos_view = nrm.dot(to_eye) / std::max(1e-4f, to_eye.length());
                        if (cos_view < 0.34f) { ++n_grad; continue; }   // > 70 deg off nadir
                    }
                    float ty = -dv_lon / gl, tx = dv_lat / gl;
                    const float cs = std::max(0.2f, static_cast<float>(std::cos(lat * kDeg)));
                    bool ok = false;
                    float ca_lat = 0, ca_lon = 0, cb_lat = 0, cb_lon = 0;
                    char tbuf[16];
                    std::snprintf(tbuf, sizeof(tbuf), "%.0f", m);
                    const float half_w =
                        ui_.text_width(ui_.font_semibold(), 14.5f, tbuf) * 0.5f + 9.0f;
                    const float reach_full = std::clamp(half_w * pph, 0.12f, 1.1f);
                    for (float reach : {reach_full, reach_full * 0.6f}) {
                        float alat = std::clamp(lat + ty * reach, -89.0f, 89.0f);
                        float alon = wrap_longitude(lon + tx * reach / cs);
                        float blat = std::clamp(lat - ty * reach, -89.0f, 89.0f);
                        float blon = wrap_longitude(lon - tx * reach / cs);
                        if (!snap(alat, alon, m) || !snap(blat, blon, m)) { ++n_snap; continue; }
                        // Newton near an elbow slides the marched point back
                        // onto the corner instead of along the arm, which made
                        // a right-angle bend look like a straight section and
                        // put the label inside the elbow.  Both points must have
                        // travelled most of the way out.
                        {
                            const float ta_lat = alat - lat;
                            const float ta_lon = wrap_longitude(alon - lon) * cs;
                            const float tb_lat = blat - lat;
                            const float tb_lon = wrap_longitude(blon - lon) * cs;
                            const float da = std::sqrt(ta_lat * ta_lat + ta_lon * ta_lon);
                            const float db = std::sqrt(tb_lat * tb_lat + tb_lon * tb_lon);
                            if (da < 0.55f * reach || db < 0.55f * reach) { ++n_bend; continue; }
                        }
                        // Both halves should head in opposite directions; a
                        // sharp bend folds them and the label would read
                        // across the line.
                        const float h1_lat = alat - lat;
                        const float h1_lon = wrap_longitude(alon - lon) * cs;
                        const float h2_lat = lat - blat;
                        const float h2_lon = wrap_longitude(lon - blon) * cs;
                        const float h1l = std::max(1e-4f, std::sqrt(h1_lat * h1_lat + h1_lon * h1_lon));
                        const float h2l = std::max(1e-4f, std::sqrt(h2_lat * h2_lat + h2_lon * h2_lon));
                        const float dot = (h1_lat * h2_lat + h1_lon * h2_lon) / (h1l * h2l);
                        if (dot < 0.90f) { ++n_bend; continue; }   // > ~26 degree bend
                        // The text is as wide as the gap: check the direction
                        // 40 % further out as well, so a corner just past the
                        // end of the gap is caught.  Without this the gap eats
                        // the corner and the value floats between two loose
                        // line ends.
                        {
                            float c_lat = 0, c_lon = 0, d_lat = 0, d_lon = 0;
                            const float far_reach = reach * 1.4f;
                            bool straight =
                                snap(c_lat = std::clamp(lat + ty * far_reach, -89.0f, 89.0f),
                                     c_lon = wrap_longitude(lon + tx * far_reach / cs), m) &&
                                snap(d_lat = std::clamp(lat - ty * far_reach, -89.0f, 89.0f),
                                     d_lon = wrap_longitude(lon - tx * far_reach / cs), m);
                            if (straight) {
                                const float f1_lat = c_lat - lat;
                                const float f1_lon = wrap_longitude(c_lon - lon) * cs;
                                const float f2_lat = lat - d_lat;
                                const float f2_lon = wrap_longitude(lon - d_lon) * cs;
                                const float f1l = std::max(1e-4f, std::sqrt(f1_lat * f1_lat + f1_lon * f1_lon));
                                const float f2l = std::max(1e-4f, std::sqrt(f2_lat * f2_lat + f2_lon * f2_lon));
                                const float fdot = (f1_lat * f2_lat + f1_lon * f2_lon) / (f1l * f2l);
                                if (fdot < 0.86f) straight = false;   // > ~30 degree bend
                            }
                            if (!straight) { ++n_straight; ++n_march; continue; }
                        }
                        ca_lat = alat;
                        ca_lon = alon;
                        cb_lat = blat;
                        cb_lon = blon;
                        ok = true;
                        break;
                    }
                    if (!ok) { ++n_march; continue; }
                    // The label's gap is a rotated rect ~26 x 15 px.  If the
                    // next contour (m +- interval) passes through that footprint
                    // the shader cuts a stub out of it, which reads as a tick
                    // mark beside the digits.  Require half an interval of clear
                    // field across the gap: perpendicular for the height, along
                    // the tangent for the width.
                    {
                        const float off_v = 20.0f * ppv + 0.04f;
                        const float off_u = 30.0f * pph + 0.04f;
                        // Tangent is (ty, tx) in (lat, lon*cos) space, so the
                        // perpendicular is (-tx, ty).
                        const float px = -tx, py = ty;
                        auto field_at = [&](float dv, float du) {
                            const float qlat =
                                std::clamp(lat + px * dv + ty * du, -89.0f, 89.0f);
                            const float qlon = wrap_longitude(
                                lon + py * dv / cs + tx * du / cs);
                            return raster_value(qlat, qlon);
                        };
                        // One side of the line must be above the value and the
                        // other below: a contour that loops back inside the gap
                        // (a tight V or a small closed cell) fails this, and that
                        // loop is what the gap then cuts a stub out of.
                        const float side_p = field_at(off_v, 0.0f) - m;
                        const float side_m = field_at(-off_v, 0.0f) - m;
                        bool clear = side_p * side_m < 0.0f &&
                                     std::fabs(side_p) > 0.02f * interval &&
                                     std::fabs(side_m) > 0.02f * interval;
                        // and no other contour inside the 20 px either side:
                        // the gap is 30 px tall, and a neighbouring isobar
                        // passing through it gets a stub cut out of it.
                        if (clear &&
                            (std::fabs(side_p) > 0.55f * interval ||
                             std::fabs(side_m) > 0.55f * interval)) {
                            clear = false;
                        }
                        if (!clear) ++n_sides;
                        // And no other contour may cross the rect itself: sample
                        // a 3 x 4 grid over the footprint, skipping the centre
                        // line (that is this contour).  A single neighbour
                        // crossing the gap gets a stub cut out of it, which reads
                        // as a broken line beside the digits.
                        // 7 x 5 over the whole gap rect, skipping only the centre
                        // row (that is this contour).  The old 3 x 4 grid left
                        // holes a neighbouring isobar could cross, and the gap
                        // then cut a stub out of it - measured as a 26 px "leak"
                        // beside the digits at 2504 km.
                        for (int k = 0; k < 35 && clear; ++k) {
                            const int iu = k % 7, iv = k / 7;   // iv 0..4
                            if (iv == 2) continue;              // centre row: the line
                            const float du = (static_cast<float>(iu) / 3.0f - 1.0f) * off_u;
                            const float dv = (static_cast<float>(iv) / 2.0f - 1.0f) * off_v;
                            if (std::fabs(field_at(dv, du) - m) > 0.42f * interval)
                                clear = false;
                        }
                        if (!clear) { ++n_clear; ++n_march; continue; }
                    }
                    candidates.push_back({lat, lon, ca_lat, ca_lon, cb_lat, cb_lon, m});
                }
            }
            // Spread this contour's labels over the whole window.  The scan
            // walks south to north, so taking the first N clustered every label
            // in the south-west corner of the view; farthest-point thinning
            // keeps the same count evenly spaced along the line.
            const size_t kPerContour = 120;
            while (candidates.size() > kPerContour && !candidates.empty()) {
                // Drop the candidate closest to its nearest neighbour until the
                // contour fits the budget.
                size_t worst = 0;
                float worst_d = 1e9f;
                for (size_t i = 0; i < candidates.size(); ++i) {
                    float best = 1e9f;
                    for (size_t j = 0; j < candidates.size(); ++j) {
                        if (i == j) continue;
                        const float dlat = candidates[i].lat - candidates[j].lat;
                        const float dlon =
                            wrap_longitude(candidates[i].lon - candidates[j].lon) * 0.6f;
                        best = std::min(best, dlat * dlat + dlon * dlon);
                    }
                    if (best < worst_d) { worst_d = best; worst = i; }
                }
                candidates.erase(candidates.begin() + static_cast<long>(worst));
            }
            for (const auto &c : candidates) label_pts.push_back(c);
            if (label_pts.size() >= 720) break;
        }
        if (std::getenv("NIMBUS_PERF")) {
            std::fprintf(stderr,
                         "[pressure] anchors rebuilt: %zu (band %d sector %d interval %.1f)\n",
                         label_pts.size(), band, sector, interval);
            std::fprintf(stderr,
                         "[pressure] scan: cross=%d far=%d snap=%d branch=%d grad=%d march=%d\n",
                         n_cross, n_far, n_snap, n_branch, n_grad, n_march);
            std::fprintf(stderr,
                         "[pressure] reject-march: bend=%d straight=%d clear=%d sides=%d\n",
                         n_bend, n_straight, n_clear, n_sides);
        }
    }

    // --- per frame: project the anchor and the two marched contour points.
    // The label sits on the anchor (on the line); the chord gives its angle.
    // Three projections per label and no field sampling at all.
    float rects[4 * 48];
    float rots[2 * 48];
    int gap_count = 0;
    int rej_off = 0, rej_edge = 0, rej_angle = 0, rej_place = 0, rej_near = 0, drawn = 0;
    static std::vector<std::pair<float, float>> label_spots;
    label_spots.clear();
    static const bool no_gaps = std::getenv("NIMBUS_NO_ISOBAR_GAPS") != nullptr;
    for (const LabelPt &pt : label_pts) {
        if (gap_count >= 48) break;
        const Vec3 pm = latlon_to_unit(pt.lat, pt.lon) * weather_radius;
        const Vec3 pa = latlon_to_unit(pt.alat, pt.alon) * weather_radius;
        const Vec3 pb = latlon_to_unit(pt.blat, pt.blon) * weather_radius;
        float sx = 0, sy = 0, ax = 0, ay = 0, bx = 0, by = 0;
        if (!camera_.visible(pm) || !camera_.project(pm, sx, sy)) { ++rej_off; continue; }
        if (!camera_.visible(pa) || !camera_.project(pa, ax, ay)) { ++rej_off; continue; }
        if (!camera_.visible(pb) || !camera_.project(pb, bx, by)) { ++rej_off; continue; }
        // Keep the digits off the frame edge, the HUD strip at the top and the
        // scale at the bottom; the sides only need room for the text itself.
        if (sx < 64 || sy < 152 || sx > vw - 64 || sy > vh - 132) { ++rej_edge; continue; }
        // In the screensaver the glass card and its clock/date block are
        // reserved: an isobar number must not print through the panel, same as
        // the city labels below.
        if (saver_.visible() && settings_.saver_show_labels) {
            const Rect card = saver_card_rect();
            const float sc = saver_scale();
            const Rect excl{card.x - 24.0f, card.y - 340.0f * sc - 24.0f,
                            card.w + 48.0f, card.h + 340.0f * sc + 48.0f};
            if (sx > excl.x && sx < excl.x + excl.w && sy > excl.y && sy < excl.y + excl.h) {
                ++rej_place;
                continue;
            }
        }
        float angle = std::atan2(by - ay, bx - ax);
        if (angle > 1.5707963f) angle -= 3.1415926f;
        if (angle < -1.5707963f) angle += 3.1415926f;
        // A label that reads bottom-to-top is unreadable on a TV; leave those
        // sections to the next anchor along the line.
        if (std::fabs(angle) > 1.22f) { ++rej_angle; continue; }   // 70 degrees
        bool near = false;
        for (const auto &p : label_spots)
            if (std::fabs(p.first - sx) < 95 && std::fabs(p.second - sy) < 48) near = true;
        for (const auto &p : placed)
            if (std::fabs(p.first - sx) < 80 && std::fabs(p.second - sy) < 55) near = true;
        // Do not print a value under a city, region, water or H/L plaque.
        bool covered = false;
        char box_text[16];
        std::snprintf(box_text, sizeof(box_text), "%.0f", pt.value);
        const float box_hw = ui_.text_width(ui_.font_semibold(), 14.5f, box_text) * 0.5f + 4.0f;
        const float box_hh = ui_.text_height(ui_.font_semibold(), 14.5f) * 0.5f + 2.0f;
        const float ex = std::fabs(std::cos(angle)) * box_hw + std::fabs(std::sin(angle)) * box_hh;
        const float ey = std::fabs(std::sin(angle)) * box_hw + std::fabs(std::cos(angle)) * box_hh;
        const Rect label_box(sx - ex, sy - ey, ex * 2.0f, ey * 2.0f);
        for (const Rect &u : place_boxes_) {
            if (!(label_box.x + label_box.w < u.x - 3 || u.x + u.w < label_box.x - 3 ||
                  label_box.y + label_box.h < u.y - 3 || u.y + u.h < label_box.y - 3)) {
                covered = true;
                break;
            }
        }
        if (covered) { ++rej_place; continue; }
        if (near) { ++rej_near; continue; }
        label_spots.emplace_back(sx, sy);

        char text[16];
        std::snprintf(text, sizeof(text), "%.0f", pt.value);
        const float tw = ui_.text_width(ui_.font_semibold(), 14.5f, text);
        const float th = ui_.text_height(ui_.font_semibold(), 14.5f);
        // 12 px of clearance each side: at 9 the digit shadow and the line's
        // 1.3 px feather met, which read as a tick beside the number when the
        // contour ran diagonally through the end of the gap.
        const float hw = tw * 0.5f + 12.0f;
        const float hh = th * 0.5f + 5.0f;
        ++drawn;
        pressure_screen_.push_back({sx, sy, angle, hw, hh, pt.value});
        if (!no_gaps && scene_w > 0 && scene_h > 0 && vw > 0 && vh > 0) {
            // Scene pixels per virtual pixel, measured from the sizes the
            // renderer is actually using.  Deriving it from ui_scale x
            // render_scale assumed those two agreed with the scene target; at
            // 4K they did not, and the gaps landed away from the digits.
            const float kx = static_cast<float>(scene_w) / static_cast<float>(vw);
            const float ky = static_cast<float>(scene_h) / static_cast<float>(vh);
            const float cx = sx * kx;
            const float cy = scene_h - sy * ky;
            rects[gap_count * 4 + 0] = cx;
            rects[gap_count * 4 + 1] = cy;
            rects[gap_count * 4 + 2] = hw * kx;
            rects[gap_count * 4 + 3] = hh * ky;
            rots[gap_count * 2 + 0] = std::cos(angle);
            rots[gap_count * 2 + 1] = std::sin(angle);
            ++gap_count;
        }
    }
    {
        // Dump on every change of source, not once: the first build happens
        // before the 0.25 degree field arrives, so a single dump said
        // values=0 and told us nothing.
        static int dumped_sig = -1;
        const int sig = (hi_res ? 1 : 0) * 1000000 + static_cast<int>(tex.size() / 1000);
        if (sig != dumped_sig && !label_pts.empty()) {
            dumped_sig = sig;
            diag::eventf("labels field: hi_res=%d values=%zu step=%.1f pmin=%.2f pmax=%.2f "
                         "fallbacks=%d", hi_res ? 1 : 0, tex.size(),
                         static_cast<double>(interval), static_cast<double>(g.pressure_min),
                         static_cast<double>(g.pressure_max), g_mesh_fallbacks);
            for (size_t i = 0; i < label_pts.size() && i < 3; ++i) {
                diag::eventf("label[%zu] lat=%.4f lon=%.4f v=%.1f chord=%.4f/%.4f",
                             i, static_cast<double>(label_pts[i].lat),
                             static_cast<double>(label_pts[i].lon),
                             static_cast<double>(label_pts[i].value),
                             static_cast<double>(label_pts[i].alat),
                             static_cast<double>(label_pts[i].blat));
            }
        }
    }
    earth_.set_isobar_gaps(rects, rots, gap_count);
    if (std::getenv("NIMBUS_PERF")) {
        static int last_labels = -1;
        if (static_cast<int>(pressure_screen_.size()) != last_labels) {
            last_labels = static_cast<int>(pressure_screen_.size());
            std::fprintf(stderr, "[pressure] inline labels=%d gaps=%d\n",
                         last_labels, gap_count);
            std::fprintf(stderr,
                         "[pressure] reject: off=%d edge=%d angle=%d place=%d near=%d "
                         "drawn=%d boxes=%zu\n",
                         rej_off, rej_edge, rej_angle, rej_place, rej_near, drawn,
                         place_boxes_.size());
        }
        for (const auto &l : pressure_screen_)
            std::fprintf(stderr, "[pressure] label sx=%.1f sy=%.1f hw=%.1f hh=%.1f ang=%.4f val=%.0f\n",
                         l.sx, l.sy, l.hw, l.hh, l.angle, l.value);
    }
}

void App::draw_pressure_overlay() {
    diag::ProfileScope scope("pressure_overlay");
    if (settings_.weather_layer != 2 || !earth_.weather_grid().valid) return;
    if (label_fade_ < 0.01f) return;
    if (pressure_screen_.empty() && pressure_centres_screen_.empty()) return;
    // Verification hook: the drawn contour alone, with no text and no gap, is
    // the reference the label placement is measured against.
    static const bool no_text = std::getenv("NIMBUS_NO_ISOBAR_TEXT") != nullptr;

    // Reserve the saver card at draw time as well: the H/L badges are placed
    // per frame and would otherwise print through the frosted glass.
    Rect saver_excl{};
    bool has_saver_excl = false;
    if (saver_.visible() && settings_.saver_show_labels) {
        const Rect card = saver_card_rect();
        const float sc = saver_scale();
        saver_excl = {card.x - 24.0f, card.y - 340.0f * sc - 24.0f,
                      card.w + 48.0f, card.h + 340.0f * sc + 48.0f};
        has_saver_excl = true;
    }
    const auto under_card = [&](float sx, float sy) {
        return has_saver_excl && sx > saver_excl.x && sx < saver_excl.x + saver_excl.w &&
               sy > saver_excl.y && sy < saver_excl.y + saver_excl.h;
    };

    // H/L badges: highest-priority marks, computed and cached per data
    // update, projected per frame in update_pressure_labels().
    for (const auto &c : pressure_centres_screen_) {
        if (under_card(c.sx, c.sy)) continue;
        const char *letter = c.high ? "H" : "L";
        char value[8];
        std::snprintf(value, sizeof(value), "%.0f", c.value);
        const float w = ui_.text_width(ui_.font_display_bold(), 26.0f, letter);
        ui_.text_shadowed(style(ui_.font_display_bold(), 26.0f,
                                hex(0xFFFFFF, 0.96f * label_fade_), 0),
                          letter, c.sx - w * 0.5f, c.sy - 42.0f,
                          hex(0x000000, 0.70f * label_fade_));
        const float vw2 = ui_.text_width(ui_.font_ui(), 13.5f, value);
        ui_.text_shadowed(style(ui_.font_ui(), 13.5f,
                                hex(0xFFFFFF, 0.95f * label_fade_), 0), value,
                          c.sx - vw2 * 0.5f, c.sy - 14.0f,
                          hex(0x000000, 0.65f * label_fade_));
    }

    // Inline isobar labels.  The line is already broken in the shader where
    // each of these sits, so the text needs no backing box: the digits read
    // as part of the contour itself, zoom.earth style.
    for (const auto &l : pressure_screen_) {
        if (no_text) break;
        char text[8];
        std::snprintf(text, sizeof(text), "%.0f", l.value);
        TextStyle shadow = style(ui_.font_semibold(), 14.5f,
                                  hex(0x000000, 0.50f * label_fade_), 0);
        TextStyle label_style = style(ui_.font_semibold(), 14.5f,
                                      hex(0xFFFFFF, 0.98f * label_fade_), 0);
        ui_.text_rotated(shadow, text, l.sx + 0.8f, l.sy + 1.0f, l.angle);
        ui_.text_rotated(label_style, text, l.sx, l.sy, l.angle);
    }
}

void App::draw_pressure_legend() {
    if (settings_.weather_layer != 2 || !hub_.grid().valid) return;
    // Same furniture and position as the temperature, rain and wind scales.
    const float h = ui_.virtual_height();
    const float bar_w = 300.0f;
    const float x = 44.0f;
    const float y = h - 100.0f;
    ui_.rounded_rect({x - 10, y - 26, bar_w + 20, 58}, 10, hex(0x02050A, 0.55f));
    ui_.text(style(ui_.font_semibold(), 9.5f, hex(0xBFE8F2, 0.85f), 0), "hPa", x, y - 22);
    const int segments = 64;
    const float seg_w = bar_w / segments;
    for (int i = 0; i < segments; ++i) {
        float r0, g0, b0, r1, g1, b1;
        PressureScale::colour_at(static_cast<float>(i) / segments, r0, g0, b0);
        PressureScale::colour_at(static_cast<float>(i + 1) / segments, r1, g1, b1);
        ui_.gradient_rect({x + i * seg_w, y, seg_w + 0.5f, 7},
                          gfx::Color{r0, g0, b0, 1.0f}, gfx::Color{r1, g1, b1, 1.0f});
    }
    const float ticks[6] = {970.0f, 985.0f, 1000.0f, 1015.0f, 1030.0f, 1045.0f};
    for (float v : ticks) {
        const float px = x + PressureScale::fraction(v) * bar_w;
        char buf[8];
        std::snprintf(buf, sizeof(buf), "%.0f", v);
        const float tw = ui_.text_width(ui_.font_ui(), 8.5f, buf);
        ui_.text(style(ui_.font_ui(), 8.5f, hex(0xFFFFFF, 0.65f), 0), buf, px - tw * 0.5f,
                 y + 12);
    }
}

void App::draw_temperature_legend() {
    diag::ProfileScope scope("temperature_legend");
    // The wind layer borrows the same bar: 0-120 km/h on the wind ramp.
    const bool wind = settings_.weather_layer < 0 && settings_.wind_layer;
    if (!wind && (settings_.weather_layer != 0 || !hub_.grid().valid)) return;
    const float lo = wind ? 0.0f : -30.0f;
    const float hi = wind ? 120.0f : 50.0f;
    const auto colour = wind ? &wind_colour : &temperature_colour;
    const float h = ui_.virtual_height();
    const float bar_w = 300.0f;
    const float x = 44.0f;
    const float y = h - 100.0f;
    ui_.rounded_rect({x - 10, y - 26, bar_w + 20, 58}, 10, hex(0x02050A, 0.55f));
    ui_.text(style(ui_.font_semibold(), 9.5f, hex(0xBFE8F2, 0.85f), 0),
             wind ? "km/h" : (settings_.celsius ? "°C" : "°F"), x, y - 22);
    const int segments = 40;
    const float seg_w = bar_w / segments;
    for (int i = 0; i < segments; ++i) {
        const float t0 = lo + ((hi - lo) * i) / segments;
        const float t1 = lo + ((hi - lo) * (i + 1)) / segments;
        ui_.gradient_rect({x + i * seg_w, y, seg_w + 0.5f, 7}, colour(t0), colour(t1));
    }
    const int step = wind ? 20 : 10;
    for (int v = static_cast<int>(lo); v <= static_cast<int>(hi); v += step) {
        const float px = x + (v - lo) / (hi - lo) * bar_w;
        const float label = wind ? static_cast<float>(v)
                                 : (settings_.celsius ? static_cast<float>(v)
                                                      : v * 9.0f / 5.0f + 32.0f);
        char buf[8];
        std::snprintf(buf, sizeof(buf), "%.0f", label);
        const float tw = ui_.text_width(ui_.font_ui(), 8.5f, buf);
        ui_.text(style(ui_.font_ui(), 8.5f, hex(0xFFFFFF, 0.65f), 0), buf, px - tw * 0.5f,
                 y + 12);
    }
}

void App::draw_city_labels() {
    diag::ProfileScope scope("city_labels");
    place_boxes_.clear();
    const bool saver_labels = saver_.visible() && settings_.saver_show_labels;
    if (!settings_.labels && !saver_labels) return;
    const float saved_label_fade = label_fade_;
    struct FadeRestore {
        float &ref;
        float value;
        ~FadeRestore() { ref = value; }
    } fade_restore{label_fade_, saved_label_fade};
    if (saver_labels) {
        // Fade labels in/out with the screensaver animation.
        const float sp = std::clamp(saver_.progress(), 0.0f, 1.0f);
        label_fade_ = std::max(label_fade_, sp);
    }
    // P4: labels are not allowed to touch the first zoom.  They fade back in
    // only after the camera has been still for ~120 ms; the label set itself
    // is unchanged and already prepared.
    if (label_fade_ < 0.01f) return;
    const float height = static_cast<float>(camera_.height);
    const float half_lat = static_cast<float>(std::max(0.35, camera_.height / 90000.0));
    const float half_lon = half_lat * 1.9f;
    std::vector<Rect> used;
    // When the screensaver is showing labels, reserve the panel + clock/date
    // area so labels never overlap the widget.  The rect is expanded by a
    // margin for a soft visual gap.
    Rect saver_excl{};
    bool has_saver_excl = false;
    if (saver_labels) {
        const Rect card = saver_card_rect();
        const float sc = saver_scale();
        // Covers clock, date, updated line and the glass card.
        saver_excl = {card.x - 24.0f, card.y - 340.0f * sc - 24.0f,
                      card.w + 48.0f, card.h + 340.0f * sc + 48.0f};
        has_saver_excl = true;
        used.push_back(saver_excl);
    }
    // Markers (capital / state-capital dots and rings) are drawn whether or not
    // their text fits, so they need their own point test against the reserved
    // area; otherwise a gold dot shows through the frosted card.
    auto point_reserved = [&](float x, float y) {
        if (!has_saver_excl) return false;
        const float pad = 10.0f;
        return x > saver_excl.x - pad && x < saver_excl.x + saver_excl.w + pad &&
               y > saver_excl.y - pad && y < saver_excl.y + saver_excl.h + pad;
    };
    auto free_space = [&](const Rect &r) {
        for (const Rect &u : used) {
            if (!(r.x + r.w < u.x || u.x + u.w < r.x || r.y + r.h < u.y || u.y + u.h < r.y))
                return false;
        }
        return true;
    };

    // Country names, the anchor of the map at every zoom.  They shrink a
    // little as the camera descends and only the larger countries survive
    // when the whole planet is in view.
    // Country names only once the camera is inside 5000 km: at orbital
    // distance they dominated the planet and said nothing.
    const float country_alpha = static_cast<float>(smoothstep(5.0e6, 3.6e6, camera_.height));
    if (country_alpha > 0.02f) {
        // Every country, not just the large ones.
        const int min_population = 0;
        // Integer sizes only: the font atlas keys glyphs by size, and a
        // continuously varying size would rasterise a new set every frame.
        const float size = std::round(
            16.0 + 8.0 * static_cast<double>(smoothstep(4.5e6, 1.2e6, camera_.height)));
        for (const Country &country : hub_.places().countries()) {
            if (country.population < min_population) continue;
            const Vec3 point = latlon_to_unit(country.label_lat, country.label_lon) *
                               static_cast<float>(kEarthRadius);
            float sx = 0, sy = 0;
            if (!camera_.visible(point) || !camera_.project(point, sx, sy)) continue;
            if (sx < 60 || sy < 140 || sx > ui_.virtual_width() - 60 ||
                sy > ui_.virtual_height() - 90)
                continue;
            std::string name = country.name;
            const std::string suffix = " of America";
            if (name.size() > suffix.size() &&
                name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0)
                name.erase(name.size() - suffix.size());
            const float width = ui_.text_width(ui_.font_display_bold(), size, name);
            // Sit the name above the anchor so it never fights the reticle.
            const float ly = sy - size * 1.15f;
            const Rect box(sx - width * 0.5f, ly - size, width, size * 1.5f);
            if (!free_space(box)) continue;
            used.push_back(box);
            TextStyle country_style = style(ui_.font_display_bold(), size,
                                            ink(0.92f * country_alpha * label_fade_), 1);
            country_style.shadow = false;
            ui_.text_shadowed(country_style, name, sx, ly - size * 0.75f,
                              paper(0.75f * country_alpha * label_fade_));
        }
    }

    // State and province names: spaced capitals, quiet, and only once they
    // are large enough on screen to be worth reading.
    const float region_alpha = static_cast<float>(smoothstep(4.8e6, 2.8e6, camera_.height));
    if (region_alpha > 0.02f) {
        const float min_area = camera_.height > 3.0e6 ? 3.0f
                               : camera_.height > 1.5e6 ? 0.8f : 0.25f;
        const auto regions = hub_.places().label_regions(camera_.lat, camera_.lon, half_lat,
                                                        half_lon, min_area, 140);
        for (const Region *region : regions) {
            const Vec3 point = latlon_to_unit(region->lat, region->lon) *
                               static_cast<float>(kEarthRadius);
            float sx = 0, sy = 0;
            if (!camera_.visible(point) || !camera_.project(point, sx, sy)) continue;
            if (sx < 60 || sy < 140 || sx > ui_.virtual_width() - 60 ||
                sy > ui_.virtual_height() - 90)
                continue;
            std::string label = region->name;
            for (char &c : label) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            TextStyle region_style = style(ui_.font_semibold(), 12.0f,
                                           ink(0.72f * region_alpha * label_fade_), 1);
            region_style.letter_spacing = 1.6f;
            const float width = ui_.text_width(ui_.font_semibold(), 12.0f, label) +
                                region_style.letter_spacing * static_cast<float>(label.size());
            const Rect box(sx - width * 0.5f, sy - 9, width, 20);
            if (!free_space(box)) continue;
            used.push_back(box);
            ui_.text_shadowed(region_style, label, box.x, sy - 7,
                              paper(0.55f * region_alpha * label_fade_));
        }
    }

    // Geographic water labels, from the Natural Earth derived table.  Each
    // kind gets its own weight so an ocean reads as a continent-scale name and
    // a river or lake reads as local detail.
    for (const WaterName &water : water_names_) {
        if (camera_.height > water.max_h || camera_.height < water.min_h) continue;
        if (std::fabs(water.lat - camera_.lat) > half_lat * 1.2) continue;
        if (std::fabs(wrap_longitude(water.lon - camera_.lon)) > half_lon * 1.2) continue;
        const float fade_in = static_cast<float>(
            smoothstep(water.max_h, water.max_h * 0.82f, camera_.height));
        const float fade_out = static_cast<float>(
            smoothstep(water.min_h, water.min_h * 1.25f, camera_.height));
        const float alpha = fade_in * fade_out * label_fade_;
        if (alpha < 0.03f) continue;
        const Vec3 point = latlon_to_unit(water.lat, water.lon) *
                           static_cast<float>(kEarthRadius);
        float sx = 0, sy = 0;
        if (!camera_.visible(point) || !camera_.project(point, sx, sy)) continue;
        if (sx < 70 || sy < 140 || sx > ui_.virtual_width() - 70 ||
            sy > ui_.virtual_height() - 90)
            continue;
        TextStyle label_style;
        switch (water.kind) {
            case kWaterOcean:
                label_style = style(ui_.font_display_bold(), 18.0f,
                                    hex(0x9BDCFF, 0.88f * alpha), 0);
                label_style.letter_spacing = 3.2f;
                break;
            case kWaterGulf:
            case kWaterBay:
                label_style = style(ui_.font_display_bold(), 15.5f,
                                    hex(0x8AD6FF, 0.86f * alpha), 0);
                label_style.letter_spacing = 1.8f;
                break;
            case kWaterStrait:
                label_style = style(ui_.font_semibold(), 14.0f,
                                    hex(0x8FD9FF, 0.86f * alpha), 0);
                label_style.letter_spacing = 0.8f;
                break;
            case kWaterLake:
                label_style = style(ui_.font_semibold(), 13.5f,
                                    hex(0x84D2FF, 0.90f * alpha), 0);
                break;
            case kWaterRiver:
                label_style = style(ui_.font_ui(), 12.5f,
                                    hex(0x7CCBFF, 0.88f * alpha), 0);
                break;
            case kWaterIsland:
                label_style = style(ui_.font_semibold(), 12.5f,
                                    ink(0.80f * alpha), 0);
                break;
            default:
                label_style = style(ui_.font_display_bold(), 13.0f,
                                    hex(0xBFE8F2, 0.52f * alpha), 0);
                label_style.letter_spacing = 2.2f;
                break;
        }
        const float width =
            ui_.text_width(label_style.font, label_style.size, water.name.c_str()) +
            label_style.letter_spacing * static_cast<float>(water.name.size());
        const Rect box(sx - width * 0.5f, sy - 11, width, 22);
        if (!free_space(box)) continue;
        used.push_back(box);
        // A tight, faint shadow: at +1.5 px the offset reads as a second copy
        // of the name on a thin face.
        {
            TextStyle shadow = label_style;
            shadow.color = gfx::hex(0x02101C, 0.38f * alpha);
            ui_.text(shadow, water.name.c_str(), box.x + 0.7f, sy - 9.3f);
            ui_.text(label_style, water.name.c_str(), box.x, sy - 10.0f);
        }
    }

    // The temperature pill under a label.  Capitals, state capitals and cities
    // all use it, so every named place shows its reading.
    const auto draw_temp_bubble = [&](float sx, float sy, double lat, double lon) {
        const bool wind_mode = settings_.weather_layer < 0 && settings_.wind_layer;
        const bool pressure_mode = false;   // pressure labels live on the isobars
        if (!wind_mode && settings_.weather_layer != 0) return;
        if (!hub_.grid().valid) return;
        // The pill samples the 0.25 degree field per place, and there is one per
        // label; while the camera is moving that sampling is pure frame cost -
        // the values are about to be rebuilt for a different set of places
        // anyway.  The plate and the dot are drawn by the label code and stay.
        if (earth_.view_moving()) return;
        const bool is_wind = wind_mode;
        float value = 0;
        float angle = 0;  // direction the wind blows towards, 0 = north
        if (is_wind) {
            float east = 0, north = 0;
            if (!hub_.grid().wind_at(lat, lon, east, north)) return;
            value = std::sqrt(east * east + north * north) * 3.6f;  // km/h
            angle = std::atan2(east, north);
        } else if (pressure_mode) {
            if (!hub_.grid().covers(lat, lon)) return;
            value = hub_.grid().sample(lat, lon, hub_.grid().pressure);
            if (!std::isfinite(value) || value < 800.0f || value > 1100.0f) return;
        } else {
            float hi_res = 0.0f;
            if (hub_.sample_gfs_temperature(lat, lon, hi_res)) {
                value = hi_res;
            } else {
                if (!hub_.grid().covers(lat, lon)) return;
                value = hub_.grid().sample(lat, lon, hub_.grid().temperature);
            }
            if (!std::isfinite(value)) return;
        }
        char buffer[16];
        if (is_wind) std::snprintf(buffer, sizeof(buffer), "%.0f", value);
        else if (pressure_mode) std::snprintf(buffer, sizeof(buffer), "%.0f", value);
        else {
            std::string text = temperature_text(value, settings_.celsius);
            std::snprintf(buffer, sizeof(buffer), "%s", text.c_str());
        }
        const std::string text = buffer;
        const float tw = ui_.text_width(ui_.font_semibold(), 12.0f, text);
        const float bh = 21.0f;
        const float bw = tw + (is_wind ? 38.0f : 20.0f);
        // Vertically centred in the pill: the text rect is the pill minus the
        // same padding on both sides.
        const float pad_x = 8.0f;
        const Rect bubble(sx + 11, sy - 3, bw, bh);
        gfx::Color fill = is_wind ? wind_colour(value) : temperature_colour(value);
        if (pressure_mode) {
            float r = 0, g = 0, b = 0;
            PressureScale::colour_at(PressureScale::fraction(value), r, g, b);
            fill = gfx::Color{r, g, b, 1.0f};
        }
        const float luma = 0.299f * fill.r + 0.587f * fill.g + 0.114f * fill.b;
        ui_.rounded_rect({bubble.x + 1.5f, bubble.y + 2.0f, bubble.w, bubble.h}, 10.5f,
                         hex(0x000000, 0.30f));
        ui_.rounded_rect({bubble.x - 1.0f, bubble.y - 1.0f, bubble.w + 2.0f, bubble.h + 2.0f},
                         11.5f, hex(0x8A949B, 0.90f));
        ui_.rounded_rect(bubble, 10.5f, with_alpha(fill, 1.0f));
        const gfx::Color label = luma < 0.56f ? hex(0xF4FBFF, 0.98f) : hex(0x08101A, 0.98f);
        ui_.text(style(ui_.font_semibold(), 12.0f, label, 0), text,
                 Rect{bubble.x + pad_x, bubble.y, bubble.w - pad_x * 2.0f, bubble.h});
        if (is_wind) {
            // A small arrow in the direction the wind is blowing towards.
            const float cx = bubble.x + bubble.w - 15.0f;
            const float cy = bubble.y + bubble.h * 0.5f;
            const float dx = std::sin(angle);
            const float dy = -std::cos(angle);
            ui_.line(cx - dx * 5.0f, cy - dy * 5.0f, cx + dx * 5.0f, cy + dy * 5.0f, 1.5f, label);
            ui_.line(cx + dx * 5.0f, cy + dy * 5.0f, cx + dx * 0.5f - dy * 3.6f,
                     cy + dy * 0.5f + dx * 3.6f, 1.5f, label);
            ui_.line(cx + dx * 5.0f, cy + dy * 5.0f, cx + dx * 0.5f + dy * 3.6f,
                     cy + dy * 0.5f - dx * 3.6f, 1.5f, label);
        }
    };

    // A capital outside this padded box cannot land inside the frame, so it is
    // skipped before the two trig calls in latlon_to_unit and the projection.
    // Both terms are widened (x1.3, +2 degrees) so the test is a strict
    // superset of the old "project and reject off-screen" filter: the settled
    // pixels are identical.  Near the poles the longitude term is dropped,
    // because meridians converge and a large lon difference is a short hop.
    const float cap_lat_allow = half_lat * 1.3f + 2.0f;
    const float cap_lon_allow = half_lon * 1.3f + 2.0f;
    auto capital_offscreen = [&](float la, float lo) {
        if (std::fabs(la - static_cast<float>(camera_.lat)) > cap_lat_allow) return true;
        const float polar =
            std::max(std::fabs(la), static_cast<float>(std::fabs(camera_.lat)));
        const float lon_cos = static_cast<float>(std::cos(polar * kDeg));
        if (lon_cos < 0.2f) return false;
        return std::fabs(wrap_longitude(lo - camera_.lon)) * lon_cos > cap_lon_allow;
    };

    // Capitals: every one gets its dot, whether or not there is room for the
    // name, so no country is ever without its capital on the map.
    const float capital_dots = static_cast<float>(smoothstep(1.2e7, 9.0e6, camera_.height));
    if (capital_dots > 0.02f) {
        const float names_alpha = static_cast<float>(smoothstep(9.5e6, 5.5e6, camera_.height));
        for (const Capital &capital : hub_.places().capitals()) {
            if (capital_offscreen(capital.lat, capital.lon)) continue;
            const Vec3 point = latlon_to_unit(capital.lat, capital.lon) *
                               static_cast<float>(kEarthRadius);
            float sx = 0, sy = 0;
            if (!camera_.visible(point) || !camera_.project(point, sx, sy)) continue;
            if (sx < 40 || sy < 120 || sx > ui_.virtual_width() - 40 ||
                sy > ui_.virtual_height() - 80)
                continue;
            if (point_reserved(sx, sy)) continue;
            ui_.circle(sx, sy, capital.territory ? 2.8f : 3.3f,
                       hex(0xFFC65C, 0.98f * capital_dots));
            ui_.ring(sx, sy, capital.territory ? 5.0f : 6.0f, 1.3f,
                     hex(0xFFE0A3, 0.55f * capital_dots));
            if (!capital.territory) {
                const float ray = 3.0f * capital_dots;
                ui_.line(sx - 9, sy, sx - 9 + ray, sy, 1.4f, hex(0xFFE0A3, 0.8f * capital_dots));
                ui_.line(sx + 9 - ray, sy, sx + 9, sy, 1.4f, hex(0xFFE0A3, 0.8f * capital_dots));
                ui_.line(sx, sy - 9, sx, sy - 9 + ray, 1.4f, hex(0xFFE0A3, 0.8f * capital_dots));
                ui_.line(sx, sy + 9 - ray, sx, sy + 9, 1.4f, hex(0xFFE0A3, 0.8f * capital_dots));
            }
            if (names_alpha <= 0.02f) continue;
            const float size = 16.0f;
            const float width = ui_.text_width(ui_.font_bold(), size, capital.name);
            const Rect box(sx + 7, sy - 32, width + 18, 28);
            if (!free_space(box)) continue;
            used.push_back(box);
            ui_.rounded_rect(box, 8, paper(0.70f * names_alpha));
            ui_.rect({box.x, box.y + 4, 2.8f, box.h - 8}, hex(0xFFC65C, 0.98f * names_alpha));
            ui_.text(style(ui_.font_bold(), size, ink(0.99f * names_alpha)), capital.name,
                     Rect{box.x + 13, box.y, box.w - 12, box.h});
            draw_temp_bubble(box.x, sy, capital.lat, capital.lon);
        }
    }

    // State and province capitals: a small dot as soon as the state layer is
    // visible, names once the camera is close enough to read them.
    const float state_cap_dots = static_cast<float>(smoothstep(4.5e6, 3.0e6, camera_.height));
    if (state_cap_dots > 0.02f) {
        const float names_alpha = static_cast<float>(smoothstep(3.2e6, 2.0e6, camera_.height));
        for (const StateCapital &capital : hub_.places().state_capitals()) {
            if (capital_offscreen(capital.lat, capital.lon)) continue;
            const Vec3 point = latlon_to_unit(capital.lat, capital.lon) *
                               static_cast<float>(kEarthRadius);
            float sx = 0, sy = 0;
            if (!camera_.visible(point) || !camera_.project(point, sx, sy)) continue;
            if (sx < 36 || sy < 110 || sx > ui_.virtual_width() - 36 ||
                sy > ui_.virtual_height() - 70)
                continue;
            if (point_reserved(sx, sy)) continue;
            // State capitals get their own mark: a square inside a gold ring,
            // distinct from the city dots and the country-capital star.
            ui_.rect({sx - 2.4f, sy - 2.4f, 4.8f, 4.8f}, hex(0xFFD27A, 0.95f * state_cap_dots));
            ui_.ring(sx, sy, 6.4f, 1.2f, hex(0xFFC65C, 0.55f * state_cap_dots));
            if (names_alpha <= 0.02f) continue;
            const float size = 15.5f;
            const float width = ui_.text_width(ui_.font_bold(), size, capital.name);
            const Rect box(sx + 6, sy - 29, width + 16, 26);
            if (!free_space(box)) continue;
            used.push_back(box);
            ui_.panel(box, 8, paper(0.55f * names_alpha),
                      hex(0xFFC65C, 0.42f * names_alpha));
            ui_.text(style(ui_.font_bold(), size, ink(0.94f * names_alpha)), capital.name,
                     Rect{box.x + 8, box.y, box.w - 8, box.h});
            draw_temp_bubble(box.x, sy, capital.lat, capital.lon);
        }
    }

    // Cities last: they sit on top of both.
    // Tier 1-3: show the full populated hierarchy, letting free_space drop the
    // ones that cannot be read instead of filtering by a hard count.
    const int wanted = camera_.height > 4.0e6 ? 40 : camera_.height > 1.5e6 ? 70 : 110;
    const int min_pop = camera_.height > 4.0e6 ? 1500000
                        : camera_.height > 1.5e6 ? 400000 : 120000;
    const auto cities = hub_.places().label_cities(camera_.lat, camera_.lon, half_lat, half_lon,
                                                   wanted, min_pop);
    // City zoom: every plate that survives free_space() still costs a rounded
    // rect, a run of glyphs and a temperature bubble, and at 5 km the screen
    // holds a handful of readable places among dozens of candidates.  Below
    // 10 km only the ten nearest the screen centre keep their text; the rest
    // keep their dot so the map still shows where they are.
    const float centre_x = ui_.virtual_width() * 0.5f;
    const float centre_y = ui_.virtual_height() * 0.5f;
    const bool cap_plates = camera_.height < 10000.0;
    std::unordered_set<const City *> plate_cities;
    if (cap_plates) {
        std::vector<std::pair<float, const City *>> by_centre;
        by_centre.reserve(cities.size());
        for (const City *city : cities) {
            const Vec3 point =
                latlon_to_unit(city->lat, city->lon) * static_cast<float>(kEarthRadius);
            float px = 0, py = 0;
            if (!camera_.visible(point) || !camera_.project(point, px, py)) continue;
            by_centre.emplace_back(std::hypot(px - centre_x, py - centre_y), city);
        }
        const size_t keep = std::min<size_t>(10, by_centre.size());
        std::partial_sort(by_centre.begin(),
                          by_centre.begin() + static_cast<std::ptrdiff_t>(keep), by_centre.end(),
                          [](const std::pair<float, const City *> &a,
                             const std::pair<float, const City *> &b) { return a.first < b.first; });
        for (size_t i = 0; i < keep; ++i) plate_cities.insert(by_centre[i].second);
    }
    for (const City *city : cities) {
        const Vec3 point = latlon_to_unit(city->lat, city->lon) * static_cast<float>(kEarthRadius);
        float sx = 0, sy = 0;
        if (!camera_.visible(point) || !camera_.project(point, sx, sy)) continue;
        if (sx < 44 || sy < 140 || sx > ui_.virtual_width() - 44 ||
            sy > ui_.virtual_height() - 96)
            continue;
        if (cap_plates && plate_cities.find(city) == plate_cities.end()) {
            ui_.circle(sx, sy, 2.6f, with_alpha(kAccent, 0.95f));
            continue;
        }
        const float size = camera_.height > 4.0e6 ? 14.0f : 15.0f;
        const float width = ui_.text_width(ui_.font_semibold(), size, city->name);
        const Rect box(sx, sy - 30, width + 18, 26);
        if (!free_space(box)) continue;
        used.push_back(box);
        ui_.circle(sx, sy, 2.6f, with_alpha(kAccent, 0.95f));
        ui_.ring(sx, sy, 5.0f, 1.2f, with_alpha(kAccent, 0.45f));
        ui_.rounded_rect({sx + 4, sy - 30, width + 14, 25}, 8, paper(0.55f));
        ui_.text(style(ui_.font_semibold(), size, ink(0.97f)), city->name,
                 Rect{sx + 11, sy - 30, width + 12, 25});
        draw_temp_bubble(sx, sy, city->lat, city->lon);
    }
    // Everything this pass claimed, published for the isobar labels: a contour
    // value printed under a city plaque is a label nobody can read.
    place_boxes_ = used;
}

void App::draw_center_reticle() {
    diag::ProfileScope scope("center_reticle");
    // Flush first: the reticle owns its own command with the white texture, so
    // no earlier label/plate batch can leave a bound texture that turns the
    // SDF quads into an opaque black square (seen intermittently on console).
    ui_.flush();
    const float cx = ui_.virtual_width() * 0.5f;
    const float cy = ui_.virtual_height() * 0.5f;
    const Color color = camera_.flying ? kWarm : kAccent;
    const float pulse = 1.0f + std::sin(frame_phase_ * 2.4f) * 0.15f;
    ui_.ring(cx, cy, 8.5f * pulse, 1.1f, with_alpha(color, 0.55f));
    // Centre dot as a mode-0 triangle fan, not ui_.circle(): a circle is a
    // rounded-rect SDF quad (mode 2), and on the console driver one of those
    // could resolve to an opaque black square during motion.  A mode-0 fan
    // reads no texture and no SDF varyings, so it cannot become a black box.
    constexpr int kDotSegments = 16;
    constexpr float kDotRadius = 2.0f;
    for (int i = 0; i < kDotSegments; ++i) {
        const float a0 = static_cast<float>(i) / kDotSegments * 6.2831853f;
        const float a1 = static_cast<float>(i + 1) / kDotSegments * 6.2831853f;
        ui_.triangle(cx, cy, cx + std::cos(a0) * kDotRadius, cy + std::sin(a0) * kDotRadius,
                     cx + std::cos(a1) * kDotRadius, cy + std::sin(a1) * kDotRadius, color);
    }
    ui_.line(cx - 18, cy, cx - 9, cy, 1.2f, with_alpha(color, 0.8f));
    ui_.line(cx + 9, cy, cx + 18, cy, 1.2f, with_alpha(color, 0.8f));
    ui_.line(cx, cy - 18, cx, cy - 9, 1.2f, with_alpha(color, 0.8f));
    ui_.line(cx, cy + 9, cx, cy + 18, 1.2f, with_alpha(color, 0.8f));

    if (camera_.flying) {
        const float progress = static_cast<float>(clamp(camera_.fly_t, 0.0, 1.0));
        ui_.rounded_rect({cx - 60, cy + 34, 120 * progress, 2}, 1, with_alpha(color, 0.8f));
    }
    // Flush the reticle's own batch here, while the white texture is freshly
    // bound, instead of letting the scale bar and attributions join the same
    // command.  Flush-first alone was not enough: the drawing half of the fix
    // is that the reticle is now all mode-0 geometry.
    ui_.flush();
}

void App::draw_cyclones() {
    const auto &storms = hub_.cyclones();
    if (storms.empty()) return;
    const float w = ui_.virtual_width();
    const Rect strip(w * 0.5f - 220, 112, 440, 34);
    ui_.panel(strip, 17, hex(0x180C0D, 0.86f), hex(0x6B3026, 0.55f));
    const float pulse = 0.5f + 0.5f * std::sin(frame_phase_ * 2.2f);
    ui_.ring(strip.x + 20, strip.y + 17, 7 + pulse * 2, 1.2f, with_alpha(hex(0xFF8A6B), 0.8f));
    ui_.circle(strip.x + 20, strip.y + 17, 3.0f, hex(0xFF8A6B));
    TextStyle label = style(ui_.font_semibold(), 9.5f, hex(0xFFC2AE));
    label.letter_spacing = 0.8f;
    ui_.text(label, std::to_string(storms.size()) + " ACTIVE TROPICAL " +
                        (storms.size() == 1 ? "SYSTEM" : "SYSTEMS"),
             strip.x + 34, strip.y + 6);
    const Cyclone &strongest = storms[0];
    ui_.text(style(ui_.font_ui(), 9.5f, kMuted),
             strongest.name + "  ·  " +
                 (strongest.category.empty() || strongest.category == "Tropical cyclone"
                      ? "active system"
                      : strongest.category),
             strip.x + 34, strip.y + 20);
    add_hit(strip, [this, strongest] {
        fly_to(strongest.lat, strongest.lon, 4200.0, 0.0, 3.0);
        toast(strongest.name + " · " + strongest.category);
    });
    const float scale = ui_.scale();
    for (size_t i = 0; i < storms.size(); ++i) {
        const Cyclone &storm = storms[i];
        const Vec3 point = latlon_to_unit(storm.lat, storm.lon) * static_cast<float>(kEarthRadius);
        if (!camera_.visible(point)) continue;
        float sx = 0, sy = 0;
        if (!camera_.project(point, sx, sy)) continue;
        sx /= scale;
        sy /= scale;
        if (sx < 0 || sy < 140 || sx > ui_.virtual_width() || sy > ui_.virtual_height() - 40) continue;
        const float pulse = 0.5f + 0.5f * std::sin(frame_phase_ * 1.7f + i);
        const Color storm_color = i == 0 ? hex(0xFF8A6B) : hex(0xFFB86B);
        ui_.ring(sx, sy, 18 + pulse * 10, 1.2f, with_alpha(storm_color, 0.25f));
        ui_.ring(sx, sy, 12, 1.5f, with_alpha(storm_color, 0.8f));
        ui_.circle(sx, sy, 3.2f, storm_color);
        ui_.arc(sx, sy, 7, frame_phase_ * 1.3f, frame_phase_ * 1.3f + 2.4f, 1.5f, storm_color, 14);
        ui_.arc(sx, sy, 7, frame_phase_ * 1.3f + 3.4f, frame_phase_ * 1.3f + 5.2f, 1.5f,
                with_alpha(storm_color, 0.6f), 10);
        const std::string label = storm.name + " · " + (storm.wind_kt > 0 ? number(storm.wind_kt) + " kt" : storm.category);
        ui_.text_shadowed(style(ui_.font_semibold(), 10.5f, storm_color), label, sx + 22, sy - 9,
                          hex(0x000000, 0.8f));
        add_hit({sx - 22, sy - 22, 220, 44}, [this, storm] {
            fly_to(storm.lat, storm.lon, 4200.0, 0.0, 3.0);
            toast(storm.name + " · " + number(storm.wind_kt) + " kt");
        });
    }
}

void App::draw_globe_hud() {
    diag::ProfileScope scope("globe_hud");
    const float w = ui_.virtual_width();
    const float h = ui_.virtual_height();
    label_rects_.push_back({0, 0, w, 120});

    draw_city_labels();
    draw_map_style_pill();
    draw_layer_rail();
    draw_temperature_legend();
    draw_rain_legend();
    draw_pressure_legend();
    draw_pressure_overlay();
    // The reticle goes last and starts a fresh batch: it must never be covered
    // by a label plate, and a stale texture binding from the previous batch
    // (which showed up as a black square behind the ring) cannot reach it.
    draw_center_reticle();
    draw_scale_bar();
    draw_attribution();
    if (modal_ != ModalNone) return;
    if (screen_fade_ < 1.0f) {
        ui_.rect({0, 0, w, h}, hex(0x000000, (1.0f - screen_fade_) * 0.55f));
    }
}

void App::draw_weather_minimal() {
    const WeatherPoint &point = hub_.point();
    const bool live = point.valid;
    const std::string name = live && !point.name.empty() ? point.name : settings_.home_name;
    const std::string country = live ? settings_.home_country : settings_.home_country;
    float temp_value = 0.0f;
    bool have_temp = map_temperature(settings_.home_lat, settings_.home_lon, temp_value);
    if (!have_temp && live) {
        temp_value = static_cast<float>(point.temperature);
        have_temp = true;
    } else if (!have_temp && hub_.grid().valid) {
        temp_value = hub_.grid().sample(settings_.home_lat, settings_.home_lon,
                                        hub_.grid().temperature);
        have_temp = true;
    }
    const std::string temp = have_temp ? temperature(temp_value) : "--";
    const std::string condition = live ? weather_condition(point.weather_code) : hub_.status().point_loading ? "Updating…" : "";

    const float w = ui_.virtual_width();
    const Rect card(48, 396, 430, 152);
    ui_.rounded_rect(card, 18, hex(0x061019, 0.62f));
    ui_.rounded_rect({card.x, card.y, card.w, 1}, 0.5f, hex(0xFFFFFF, 0.08f));

    ui_.text(style(ui_.font_semibold(), 17, hex(0xF2FAFF, 0.98f)), name, card.x + 24, card.y + 16);
    ui_.text(style(ui_.font_ui(), 11, hex(0x9FB3C2, 0.85f)),
             country, card.x + 24, card.y + 42);

    TextStyle big = style(ui_.font_display_bold(), 54, hex(0xF7FBFF), 0);
    ui_.text(big, temp, card.x + 22, card.y + 66);
    const float temp_w = ui_.text_width(ui_.font_display_bold(), 54, temp);

    ui_.icon(live ? weather_icon(point.weather_code, point.is_day != 0) : "cloud-sun",
             card.x + 34 + temp_w, card.y + 99, 18,
             live && point.is_day ? hex(0xFFE0A3) : hex(0xBFD4FF));
    if (!condition.empty()) {
        ui_.text(style(ui_.font_medium(), 12, hex(0xC7D8E4, 0.92f)), condition,
                 card.x + 26 + temp_w, card.y + 120);
    }
}

void App::draw_controller_prompts() {
    if (!hints_open_ || modal_ != ModalNone) return;
    const float w = ui_.virtual_width();
    const float h = ui_.virtual_height();
    struct Prompt {
        const char *glyph;
        const char *label;
    };
    const Prompt prompts[] = {
        {"cross", "Fly here"}, {"dpad", "Style · layer"}, {"l2", "Zoom"},
        {"l3", "Time"},        {"r3", "Discover"},       {"options", "Controls"},
    };
    constexpr int count = static_cast<int>(sizeof(prompts) / sizeof(prompts[0]));
    constexpr float gap = 30.0f;
    float widths[count];
    float total = 0;
    for (int i = 0; i < count; ++i) {
        widths[i] = prompt_width(prompts[i].glyph, prompts[i].label);
        total += widths[i];
    }
    total += gap * (count - 1);
    const float y = h - 66;
    float x = w * 0.5f - total * 0.5f;
    ui_.rounded_rect({x - 30, y - 14, total + 60, 54}, 27, hex(0x02050A, 0.42f));
    for (int i = 0; i < count; ++i) {
        draw_prompt(x, y, prompts[i].glyph, prompts[i].label);
        x += widths[i] + gap;
    }
}

float App::prompt_width(const char *glyph, const std::string &label) const {
    const std::string key = glyph;
    float key_width = 40.0f;
    if (key == "cross" || key == "circle" || key == "square" || key == "triangle" ||
        key == "dpad")
        key_width = 32.0f;
    else if (key == "options")
        key_width = 46.0f;
    else if (key == "touchpad")
        key_width = 60.0f;
    return key_width + 12.0f + ui_.text_width(ui_.font_medium(), 13.5f, label);
}

float App::draw_prompt(float x, float y, const char *glyph, const std::string &label) {
    const std::string key = glyph;
    const Color line = hex(0xEAF4FB, 0.95f);
    const float centre = y + 13.0f;
    float label_x = x + 42.0f;
    if (key == "cross" || key == "circle" || key == "square" || key == "triangle") {
        ui_.circle(x + 14, centre, 14, hex(0xFFFFFF, 0.10f));
        ui_.ring(x + 14, centre, 14, 1.1f, hex(0xFFFFFF, 0.22f));
        if (key == "cross") {
            ui_.line(x + 7, centre - 7, x + 21, centre + 7, 1.6f, line);
            ui_.line(x + 21, centre - 7, x + 7, centre + 7, 1.6f, line);
        } else if (key == "circle") {
            ui_.ring(x + 14, centre, 6.4f, 1.5f, line);
        } else if (key == "square") {
            ui_.line(x + 7.5f, centre - 7, x + 20.5f, centre - 7, 1.4f, line);
            ui_.line(x + 7.5f, centre + 7, x + 20.5f, centre + 7, 1.4f, line);
            ui_.line(x + 7.5f, centre - 7, x + 7.5f, centre + 7, 1.4f, line);
            ui_.line(x + 20.5f, centre - 7, x + 20.5f, centre + 7, 1.4f, line);
        } else {
            ui_.line(x + 21, centre + 5.5f, x + 14, centre - 8, 1.4f, line);
            ui_.line(x + 14, centre - 8, x + 7, centre + 5.5f, 1.4f, line);
            ui_.line(x + 7, centre + 5.5f, x + 21, centre + 5.5f, 1.4f, line);
        }
    } else if (key == "dpad") {
        ui_.rounded_rect({x + 3, centre - 5, 22, 10}, 3, hex(0xFFFFFF, 0.30f));
        ui_.rounded_rect({x + 9, centre - 11, 10, 22}, 3, hex(0xFFFFFF, 0.30f));
        ui_.circle(x + 14, centre, 3.0f, hex(0xFFFFFF, 0.75f));
    } else if (key == "options") {
        // Three dashes, the console's own "menu" mark, instead of the word.
        const float key_width = 46.0f;
        const Rect pill(x, centre - 13, key_width, 26);
        ui_.rounded_rect(pill, 13, hex(0xFFFFFF, 0.10f));
        for (int i = 0; i < 3; ++i)
            ui_.rounded_rect({pill.x + 12, pill.y + 7 + i * 5.5f, key_width - 24, 2.2f}, 1.1f,
                             hex(0xEAF4FB, 0.92f));
        label_x = x + key_width + 12.0f;
    } else {
        const float key_width = key == "touchpad" ? 82.0f : 44.0f;
        const Rect pill(x, centre - 13, key_width, 26);
        ui_.rounded_rect(pill, 13, hex(0xFFFFFF, 0.10f));
        TextStyle key_style = style(ui_.font_semibold(), 10.5f, line, 1);
        // No max_width here: with align=1 the wrap box starts at the given x,
        // so a max_width shifted the centred text to the pill's right edge.
        std::string text = key;
        for (auto &c : text) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        const float key_h = ui_.text_height(ui_.font_semibold(), 10.5f);
        ui_.text(key_style, text, pill.x + pill.w * 0.5f, pill.y + (pill.h - key_h) * 0.5f);
        label_x = x + key_width + 12.0f;
    }
    ui_.text(style(ui_.font_medium(), 13.5f, hex(0xE6F0F7, 0.95f)), label, label_x, y + 2);
    return prompt_width(glyph, label);
}

void App::draw_attribution() {
    const float w = ui_.virtual_width();
    const float h = ui_.virtual_height();
    const char *text = "";
    if (screen_ == ScreenGlobe)
        text = "Imagery © Esri · Weather © Open-Meteo (ICON/GFS)";
    else if (screen_ == ScreenFlights)
        text = "Live ADS-B © adsb.lol · World snapshot © OpenSky Network";
    else if (screen_ == ScreenSatellites)
        text = "TLEs © CelesTrak · SATCAT · SGP4 propagation";
    TextStyle attr = style(ui_.font_ui(), 8.5f, hex(0x9FB2C1, 0.55f), 2);
    attr.max_width = 700;
    ui_.text(attr, text, w - 44 - 700, h - 66);
}

void App::draw_flights_hud() {
    const float w = ui_.virtual_width();
    const float h = ui_.virtual_height();
    const auto &flights = hub_.flights();
    if (!flights.empty()) {
        if (flight_focus_ < 0) flight_focus_ = 0;
        if (flight_focus_ >= static_cast<int>(flights.size()))
            flight_focus_ = static_cast<int>(flights.size()) - 1;
    } else {
        flight_focus_ = 0;
    }

    // Aircraft markers first, so panels can cover labels near the edges.
    const float scale = ui_.scale();
    for (size_t i = 0; i < flights.size(); ++i) {
        const Aircraft &aircraft = flights[i];
        const double altitude_m = std::max(0.0, aircraft.altitude_ft * 0.3048);
        const Vec3 point = latlon_to_unit(aircraft.lat, aircraft.lon) *
                           static_cast<float>(kEarthRadius + altitude_m);
        if (!camera_.visible(point)) continue;
        float sx = 0, sy = 0;
        if (!camera_.project(point, sx, sy)) continue;
        sx /= scale;
        sy /= scale;
        if (sx < 0 || sy < 140 || sx > w || sy > h - 50) continue;
        const bool selected = static_cast<int>(i) == flight_focus_;
        const float size = selected ? 12.5f : 9.0f;
        Color color = aircraft.on_ground ? kWarm : (aircraft.altitude_ft > 28000 ? kAccent : kBlue);
        if (selected) color = kText;
        const float heading = static_cast<float>(aircraft.heading / 57.2957795);
        const float dir_x = std::sin(heading);
        const float dir_y = -std::cos(heading);
        const float side_x = -dir_y;
        const float side_y = dir_x;
        ui_.circle(sx, sy, selected ? 10.0f : 7.0f, hex(0x03080D, selected ? 0.55f : 0.38f));
        ui_.line(sx - dir_x * size * 0.8f, sy - dir_y * size * 0.8f, sx + dir_x * size,
                 sy + dir_y * size, selected ? 2.4f : 1.5f, color);
        ui_.line(sx - side_x * size * 0.55f, sy - side_y * size * 0.55f,
                 sx + side_x * size * 0.55f, sy + side_y * size * 0.55f, 1.1f,
                 with_alpha(color, 0.85f));
        ui_.circle(sx, sy, selected ? 3.4f : 2.2f, color);
        if (selected) {
            ui_.ring(sx, sy, 16, 1.2f, with_alpha(kAccent, 0.9f));
        }
        if (settings_.labels && (selected || i < 10)) {
            const std::string label = aircraft.callsign.empty() ? aircraft.hex : aircraft.callsign;
            const float tw = ui_.text_width(ui_.font_semibold(), selected ? 11.5f : 9.5f, label);
            ui_.rounded_rect({sx + 9, sy - 20, tw + 10, 17}, 8, hex(0x03080D, 0.62f));
            ui_.text(style(ui_.font_semibold(), selected ? 11.5f : 9.5f,
                           selected ? kText : with_alpha(kText, 0.9f)),
                     label, sx + 14, sy - 18);
        }
        add_hit({sx - 13, sy - 13, 26, 26}, [this, i] { flight_focus_ = static_cast<int>(i); });
    }

    label_rects_.push_back({0, 0, w, 138});
    label_rects_.push_back({44, 142, 398, 512});
    label_rects_.push_back({44, 668, 398, 232});
    label_rects_.push_back({0, h - 154, w, 154});
    if (settings_.labels) draw_city_labels();
    const Rect list(44, 142, 398, 512);
    ui_.panel(list, 22, kPanel, kBorder);
    draw_screen_title("LIVE AIRSPACE", settings_.home_name,
                      flight_world_ ? "World snapshot · OpenSky" : "Local radar · adsb.lol",
                      list.x + 22, list.y + 18);
    const bool loading = hub_.status().flights_loading;
    const Color status_color = hub_.status().flights_live ? kAccent : (loading ? kWarm : kDanger);
    ui_.circle(list.x + list.w - 28, list.y + 33, 3.0f, status_color);
    if (loading)
        ui_.ring(list.x + list.w - 28, list.y + 33, 7 + std::sin(frame_phase_ * 3.0f) * 1.2f,
                 1.0f, with_alpha(status_color, 0.5f));
    TextStyle count = style(ui_.font_semibold(), 10, kMuted, 2);
    count.max_width = 120;
    ui_.text(count, std::to_string(flights.size()) + " AIRCRAFT", list.x + list.w - 42,
             list.y + 27);

    const Rect mode(list.x + 22, list.y + 96, 188, 32);
    ui_.rounded_rect(mode, 15, hex(0x0A1B22, 0.9f));
    if (flight_world_)
        ui_.rounded_rect({mode.x + 94, mode.y + 3, 90, 26}, 13, hex(0x23313F, 0.95f));
    else
        ui_.rounded_rect({mode.x + 3, mode.y + 3, 90, 26}, 13, hex(0x123B3C, 0.95f));
    TextStyle mode_style = style(ui_.font_semibold(), 10,
                                 flight_world_ ? kMuted : kAccent, 1);
    mode_style.max_width = 90;
    ui_.text(mode_style, "LOCAL", mode.x + 3, mode.y + 10);
    mode_style.color = flight_world_ ? kText : kMuted;
    ui_.text(mode_style, "WORLD", mode.x + 94, mode.y + 10);
    add_hit(mode, [this] {
        flight_world_ = !flight_world_;
        camera_.set_focus(settings_.home_lat, settings_.home_lon, flight_world_ ? 12000000.0 : 2200000.0);
        hub_.request_flights(settings_.home_lat, settings_.home_lon, flight_world_);
        toast(flight_world_ ? "World traffic · 10 minute snapshot" : "Local radar · 30 second refresh");
    });
    ui_.icon("refresh-cw", list.x + list.w - 26, list.y + 92, 15, kMuted);
    add_hit({list.x + list.w - 44, list.y + 76, 36, 32}, [this] {
        hub_.request_flights(camera_.lat, camera_.lon, flight_world_);
        toast("Rescanning airspace");
    });

    const float list_y = list.y + 138;
    ui_.push_clip({list.x + 10, list_y, list.w - 20, 376});
    if (flights.empty()) {
        ui_.spinner(list.x + list.w * 0.5f, list_y + 90, 13, frame_phase_ * 2.8f, kAccent);
        ui_.text(style(ui_.font_medium(), 13, kMuted, 1), loading ? "Scanning the airspace…" : "No aircraft in range",
                 list.x + list.w * 0.5f - 200, list_y + 124);
        ui_.text(style(ui_.font_ui(), 10, kDim, 1), "Move the map and press R1 to rescan",
                 list.x + list.w * 0.5f - 200, list_y + 146);
    } else {
        const int visible = 8;
        int first = std::max(0, flight_focus_ - visible + 2);
        for (int i = 0; i < visible; ++i) {
            const int index = first + i;
            if (index >= static_cast<int>(flights.size())) break;
            const Aircraft &aircraft = flights[index];
            const Rect row(list.x + 10, list_y + i * 46, list.w - 20, 42);
            if (index == flight_focus_) {
                ui_.rounded_rect(row, 10, hex(0x123B3C, 0.72f));
                ui_.rounded_rect({row.x, row.y + 8, 2, 26}, 1, kAccent);
            }
            const std::string callsign = aircraft.callsign.empty() ? aircraft.hex : aircraft.callsign;
            ui_.text(style(ui_.font_semibold(), 12.5f, index == flight_focus_ ? kText : with_alpha(kText, 0.82f)),
                     ellipsize(ui_.font_semibold(), 12.5f, callsign, 130), row.x + 12, row.y + 6);
            const std::string sub = aircraft.on_ground ? "ON GROUND"
                                    : number(aircraft.altitude_ft) + " ft · " + number(aircraft.speed_kt) + " kt";
            ui_.text(style(ui_.font_ui(), 9.5f, kMuted), sub, row.x + 12, row.y + 23);
            ui_.text(style(ui_.font_ui(), 9.5f, kDim, 2),
                     aircraft.nearest_city.empty() ? aircraft.country : aircraft.nearest_city,
                     row.x + row.w - 68, row.y + 6);
            ui_.text(style(ui_.font_ui(), 9, kDim, 2), distance_string(aircraft.distance_km),
                     row.x + row.w - 14, row.y + 6);
            add_hit(row, [this, index] { flight_focus_ = index; });
        }
    }
    ui_.pop_clip();

    if (!flights.empty()) {
        const Aircraft &aircraft = flights[flight_focus_];
        const Rect detail(list.x, list.y + list.h + 14, list.w, 232);
        ui_.panel(detail, 20, kPanel, kBorder);
        const std::string callsign = aircraft.callsign.empty() ? aircraft.hex : aircraft.callsign;
        ui_.text(style(ui_.font_display_bold(), 24, kText), callsign, detail.x + 20, detail.y + 16);
        ui_.rounded_rect({detail.x + detail.w - 116, detail.y + 16, 96, 22}, 11,
                         hex(0x123B3C, 0.8f));
        TextStyle badge = style(ui_.font_semibold(), 8.5f, kAccent, 1);
        badge.max_width = 96;
        ui_.text(badge, flight_world_ ? "WORLD" : "ADS-B", detail.x + detail.w - 116,
                 detail.y + 23);
        const std::string city = aircraft.nearest_city.empty() ? aircraft.country
                                                                : aircraft.nearest_city + ", " + aircraft.nearest_country;
        ui_.text(style(ui_.font_ui(), 10.5f, kMuted), city, detail.x + 20, detail.y + 48);
        const char *labels[] = {"ALTITUDE", "GROUND SPEED", "HEADING", "VERTICAL RATE", "SQUAWK", "DISTANCE"};
        const std::string values[] = {
            aircraft.on_ground ? "On ground" : number(aircraft.altitude_ft) + " ft",
            number(aircraft.speed_kt) + " kt",
            number(aircraft.heading) + "°",
            (aircraft.vertical_rate >= 0 ? "↑ " : "↓ ") + number(std::fabs(aircraft.vertical_rate)) + " fpm",
            aircraft.squawk.empty() ? "—" : aircraft.squawk,
            distance_string(aircraft.distance_km),
        };
        for (int i = 0; i < 6; ++i) {
            const int col = i % 3;
            const int row = i / 3;
            const float x = detail.x + 20 + col * 122;
            const float y = detail.y + 78 + row * 62;
            ui_.text(style(ui_.font_semibold(), 7.5f, kDim), labels[i], x, y);
            ui_.text(style(ui_.font_semibold(), 13, kText), values[i], x, y + 15);
        }
        ui_.text(style(ui_.font_ui(), 8.5f, kDim),
                 "ADS-B position reports are not flight plans; routes are inferred.", detail.x + 20,
                 detail.y + detail.h - 24);
    }
    ui_.gradient_rect({0, h - 160, w, 160}, hex(0x02050A, 0.0f), hex(0x02050A, 0.92f));
    draw_attribution();
    if (screen_fade_ < 1.0f)
        ui_.rect({0, 0, w, h}, hex(0x000000, (1.0f - screen_fade_) * 0.55f));
}

void App::draw_satellite_markers() {
    const auto indices = filtered_satellites();
    const float scale = ui_.scale();
    const Satellite *selected = selected_satellite();
    for (int index : indices) {
        const Satellite &sat = hub_.satellites()[index];
        if (!sat.has_tle || !camera_.visible(sat.ecef)) continue;
        float sx = 0, sy = 0;
        if (!camera_.project(sat.ecef, sx, sy)) continue;
        sx /= scale;
        sy /= scale;
        if (sx < 0 || sy < 138 || sx > ui_.virtual_width() || sy > ui_.virtual_height() - 50) continue;
        const bool is_selected = selected && selected->norad == sat.norad;
        const Color color = category_color(sat.category);
        const float size = is_selected ? 4.0f : (sat.overhead ? 2.6f : 1.8f);
        ui_.circle(sx, sy, size, is_selected ? kText : color);
        if (is_selected) {
            ui_.ring(sx, sy, 12, 1.1f, with_alpha(color, 0.9f));
            ui_.text_shadowed(style(ui_.font_semibold(), 11, kText), sat.name, sx + 16, sy - 7,
                              hex(0x000000, 0.8f));
        } else if (sat.overhead && settings_.labels) {
            ui_.text_shadowed(style(ui_.font_medium(), 9, with_alpha(kText, 0.78f)), sat.name,
                              sx + 8, sy - 5, hex(0x000000, 0.75f));
        }
        if (is_selected) add_hit({sx - 14, sy - 14, 28, 28}, [this, index] { hub_.select_satellite(index); });
    }
}

gfx::Color App::category_color(const std::string &category) const {
    if (category == "Station") return hex(0x5EEAD4);
    if (category == "Weather") return hex(0x7DB8FF);
    if (category == "Navigation") return hex(0xF4D06F);
    if (category == "Science") return hex(0xC49BFF);
    return hex(0xA3B3C2);
}

void App::draw_satellite_detail(const Rect &rect) {
    ui_.panel(rect, 20, kPanel, kBorder);
    const Satellite *sat = selected_satellite();
    if (!sat) {
        ui_.text(style(ui_.font_medium(), 13, kMuted, 1), "No satellites match this filter",
                 rect.x, rect.y + 32);
        return;
    }
    const Color category = category_color(sat->category);
    ui_.rounded_rect({rect.x + 20, rect.y + 20, 3, 32}, 1.5f, category);
    ui_.text(style(ui_.font_semibold(), 8.5f, kMuted), "SELECTED OBJECT", rect.x + 32, rect.y + 18);
    ui_.text(style(ui_.font_display_bold(), 21, kText),
             ellipsize(ui_.font_display_bold(), 21, sat->name, rect.w - 48), rect.x + 32,
             rect.y + 30);
    ui_.text(style(ui_.font_ui(), 10.5f, kMuted),
             sat->country + " · NORAD " + std::to_string(sat->norad), rect.x + 32, rect.y + 58);
    ui_.rounded_rect({rect.x + rect.w - 106, rect.y + 24, 86, 22}, 11, with_alpha(category, 0.15f));
    TextStyle category_style = style(ui_.font_semibold(), 8, category, 1);
    category_style.max_width = 86;
    ui_.text(category_style, sat->category, rect.x + rect.w - 106, rect.y + 31);

    const char *labels[] = {"ALTITUDE", "VELOCITY", "PERIOD", "INCLINATION", "LAUNCH", "ORBIT"};
    const std::string values[] = {
        number(sat->altitude_km) + " km", number(sat->velocity_km_s, 2) + " km/s",
        number(sat->period_minutes, 1) + " min", number(sat->inclination, 1) + "°",
        sat->launch_date.empty() ? "—" : sat->launch_date.substr(0, 10), sat->orbit_class};
    for (int i = 0; i < 6; ++i) {
        const int col = i % 3;
        const int row = i / 3;
        const float x = rect.x + 20 + col * 116;
        const float y = rect.y + 90 + row * 54;
        ui_.text(style(ui_.font_semibold(), 7.5f, kDim), labels[i], x, y);
        ui_.text(style(ui_.font_semibold(), 11.5f, kText), values[i], x, y + 13);
    }
    const std::string above = sat->above_city.empty()
                                  ? "Over open ocean or remote terrain"
                                  : "Over " + sat->above_city + ", " + sat->above_country;
    ui_.text(style(ui_.font_ui(), 10, kMuted), above, rect.x + 20, rect.y + 206);
    ui_.text(style(ui_.font_semibold(), 8, sat->sunlit ? kWarm : kBlue),
             sat->sunlit ? "SUNLIT" : "IN EARTH SHADOW", rect.x + 20, rect.y + 228);
    ui_.text(style(ui_.font_ui(), 9, kDim, 2),
             "ELEV " + number(sat->elevation_home) + "° FROM HOME", rect.x + rect.w - 20,
             rect.y + 228);

    ui_.rounded_rect({rect.x + 18, rect.y + 250, rect.w - 36, 1}, 0.5f, hex(0xFFFFFF, 0.06f));
    ui_.text(style(ui_.font_semibold(), 8, kMuted), "NEXT PASS OVER " + settings_.home_name,
             rect.x + 20, rect.y + 264);
    if (settings_.show_orbits) {
        // A small orbital sweep animation gives the card life without clutter.
        ui_.arc(rect.x + rect.w - 42, rect.y + 282, 18, frame_phase_ * 0.8f,
                frame_phase_ * 0.8f + 4.0f, 1.2f, with_alpha(category, 0.55f), 26);
        ui_.circle(rect.x + rect.w - 24, rect.y + 276, 2.4f, category);
    }
    if (selected_satellite()) {
        double rise = 0, peak = 0, set = 0, peak_elevation = 0;
        static int cached_norad = -1;
        static double cached_at = -1;
        static bool cached_ok = false;
        static double cached_rise = 0, cached_peak_time = 0, cached_set = 0, cached_elevation = 0;
        const double now = platform::monotonic_seconds();
        if (cached_norad != sat->norad || now - cached_at > 25.0) {
            cached_ok = hub_.selected_pass(sky_time_, rise, peak, set, peak_elevation);
            cached_norad = sat->norad;
            cached_at = now;
            cached_rise = rise;
            cached_peak_time = peak;
            cached_set = set;
            cached_elevation = peak_elevation;
        }
        if (cached_ok) {
            ui_.text(style(ui_.font_semibold(), 11, kText),
                     "Rise " + time_string(cached_rise, true), rect.x + 20, rect.y + 286);
            ui_.text(style(ui_.font_ui(), 9.5f, kMuted),
                     "Peak " + number(cached_elevation) + "° at " + time_string(cached_peak_time, true) +
                         " · sets " + time_string(cached_set, true),
                     rect.x + 20, rect.y + 304);
        } else {
            if (sat->period_minutes > 1400.0 && sat->elevation_home > 0.0) {
                ui_.text(style(ui_.font_ui(), 9.5f, kMuted),
                         "Geostationary — continuously above the horizon",
                         rect.x + 20, rect.y + 286);
            } else {
                ui_.text(style(ui_.font_ui(), 9.5f, kMuted), "No pass above 10° in the next 24 hours",
                         rect.x + 20, rect.y + 286);
            }
        }
    }
    ui_.text(style(ui_.font_ui(), 8, kDim, 2), "CELESTRAK · SGP4", rect.x + rect.w - 20,
             rect.y + rect.h - 22);
}

void App::draw_satellites_hud() {
    const float w = ui_.virtual_width();
    const float h = ui_.virtual_height();
    draw_satellite_markers();
    const auto indices = filtered_satellites();
    if (!indices.empty()) {
        satellite_focus_ = std::max(0, std::min(static_cast<int>(indices.size()) - 1, satellite_focus_));
        hub_.select_satellite(indices[satellite_focus_]);
    } else {
        satellite_focus_ = 0;
    }
    const Rect list(44, 142, 398, 560);
    ui_.panel(list, 22, kPanel, kBorder);
    draw_screen_title("ORBITAL", "Satellites", "CelesTrak elements · live propagation", list.x + 22,
                      list.y + 16);
    ui_.circle(list.x + list.w - 28, list.y + 31, 3.0f,
               indices.empty() ? kDanger : kAccent);
    ui_.text(style(ui_.font_semibold(), 10, kMuted, 2), std::to_string(indices.size()) + " SHOWN",
             list.x + list.w - 42, list.y + 25);

    const char *filters[] = {"OVERHEAD", "STATIONS", "WEATHER", "NAV", "SCIENCE", "ALL"};
    float fx = list.x + 22;
    for (int i = 0; i < 6; ++i) {
        const float width = i == 0 ? 76 : i == 1 ? 70 : i == 2 ? 68 : i == 3 ? 44 : i == 4 ? 66 : 40;
        const Rect pill(fx, list.y + 72, width, 24);
        const bool active = satellite_filter_ == i;
        ui_.rounded_rect(pill, 12, active ? hex(0x123B3C, 0.9f) : hex(0xFFFFFF, 0.045f));
        ui_.text(style(ui_.font_semibold(), 7.5f, active ? kAccent : kMuted, 1), filters[i],
                 pill.x, pill.y + 8);
        add_hit(pill, [this, i] {
            satellite_filter_ = i;
            satellite_focus_ = 0;
            toast(std::string("Filter: ") + active_satellite_category());
        });
        fx += width + 6;
    }

    const float list_y = list.y + 110;
    ui_.push_clip({list.x + 10, list_y, list.w - 20, 410});
    if (indices.empty()) {
        ui_.text(style(ui_.font_medium(), 13, kMuted, 1), "No satellites in this filter",
                 list.x, list_y + 60);
    } else {
        const int visible = 8;
        const int first = std::max(0, satellite_focus_ - visible + 2);
        for (int i = 0; i < visible; ++i) {
            const int row_index = first + i;
            if (row_index >= static_cast<int>(indices.size())) break;
            const Satellite &sat = hub_.satellites()[indices[row_index]];
            const Rect row(list.x + 10, list_y + i * 49, list.w - 20, 45);
            if (row_index == satellite_focus_) {
                ui_.rounded_rect(row, 10, hex(0x123B3C, 0.72f));
                ui_.rounded_rect({row.x, row.y + 8, 2, 28}, 1, kAccent);
            }
            ui_.circle(row.x + 18, row.y + 22, 3.0f, category_color(sat.category));
            ui_.text(style(ui_.font_semibold(), 11.5f, row_index == satellite_focus_ ? kText : with_alpha(kText, 0.82f)),
                     ellipsize(ui_.font_semibold(), 11.5f, sat.name, 190), row.x + 30, row.y + 7);
            ui_.text(style(ui_.font_ui(), 9, kMuted),
                     sat.country + " · " + sat.category, row.x + 30, row.y + 24);
            ui_.text(style(ui_.font_semibold(), 10, kText, 2), number(sat.altitude_km) + " km",
                     row.x + row.w - 14, row.y + 7);
            ui_.text(style(ui_.font_ui(), 8.5f, kDim, 2),
                     sat.overhead ? "OVERHEAD" : "ELEV " + number(sat.elevation_home) + "°",
                     row.x + row.w - 14, row.y + 24);
            add_hit(row, [this, row_index] {
                satellite_focus_ = row_index;
                const auto idx = filtered_satellites();
                if (row_index < static_cast<int>(idx.size())) hub_.select_satellite(idx[row_index]);
            });
        }
    }
    ui_.pop_clip();

    ui_.text(style(ui_.font_ui(), 8.5f, kDim), "TLE EPOCH " + hub_.tle_epoch_text(), list.x + 22,
             list.y + list.h - 24);

    const Rect detail(w - 430, 142, 386, 432);
    draw_satellite_detail(detail);
    draw_attribution();
    if (screen_fade_ < 1.0f)
        ui_.rect({0, 0, w, h}, hex(0x000000, (1.0f - screen_fade_) * 0.55f));
}

void App::draw_ambient() {
    // Screensaver: the interface and every information banner are gone, only
    // the globe with the chosen layers is left.  Any controller input brings
    // the interface back (see update()).
}

void App::draw_boot() {
    const float w = ui_.virtual_width();
    const float h = ui_.virtual_height();
    const float progress = std::min(1.0f, static_cast<float>(boot_elapsed_ / 3.2));
    if (boot_tex_.id) {
        // The artwork already carries the wordmark; the bar sits in the gap
        // between it and the Earth limb.
        // Simple loader: a thin white rectangular border with a blue fill.
        const float cx = w * 0.5f;
        const float y = 300.0f;
        const float bar_w = 560.0f, bar_h = 12.0f;
        const Rect frame(cx - bar_w * 0.5f, y, bar_w, bar_h);
        const Color edge = hex(0xFFFFFF, 0.72f);
        ui_.rect({frame.x, frame.y, frame.w, 1.5f}, edge);
        ui_.rect({frame.x, frame.y + frame.h - 1.5f, frame.w, 1.5f}, edge);
        ui_.rect({frame.x, frame.y, 1.5f, frame.h}, edge);
        ui_.rect({frame.x + frame.w - 1.5f, frame.y, 1.5f, frame.h}, edge);
        const float fill_w = (bar_w - 5.0f) * progress;
        if (fill_w > 0.5f)
            ui_.rect({frame.x + 2.5f, frame.y + 2.5f, fill_w, bar_h - 5.0f},
                     hex(0x2F8CFF, 0.95f));
        return;
    }
    ui_.rect({0, 0, w, h}, hex(0x03070C));
    const float cx = w * 0.5f;
    const float cy = h * 0.46f;
    const float t = static_cast<float>(std::min(1.0, boot_elapsed_ / 1.2));
    const float alpha = std::min(1.0f, t * 2.0f);
    ui_.ring(cx, cy - 42, 58 + std::sin(frame_phase_ * 1.6f) * 2, 1.0f,
             with_alpha(kAccent, 0.20f * alpha));
    ui_.ring(cx, cy - 42, 43, 1.4f, with_alpha(kAccent, 0.72f * alpha));
    ui_.arc(cx, cy - 42, 52, -0.3f + frame_phase_ * 0.4f, 1.5f, 1.2f,
            with_alpha(kAccent, 0.30f * alpha), 30);
    ui_.circle(cx, cy - 42, 8, with_alpha(kAccent, 0.9f * alpha));
    ui_.line(cx - 58, cy - 29, cx + 58, cy - 55, 1.1f, with_alpha(kAccent, 0.45f * alpha));
    ui_.circle(cx + 61, cy - 56, 2.8f, with_alpha(hex(0xE9FFFC), alpha));
    TextStyle title = style(ui_.font_display_bold(), 46, with_alpha(kText, alpha));
    title.letter_spacing = 3.0f;
    title.align = 1;
    title.max_width = w;
    ui_.text(title, "EARTHRITU", 0, cy + 38);
    TextStyle sub = style(ui_.font_medium(), 10, with_alpha(kAccent, 0.75f * alpha));
    sub.letter_spacing = 2.2f;
    sub.align = 1;
    sub.max_width = w;
    ui_.text(sub, "SEE THE EARTH. FEEL ITS RHYTHM.", 0, cy + 102);
    ui_.rounded_rect({cx - 110, cy + 142, 220, 2}, 1, hex(0xFFFFFF, 0.07f));
    ui_.rounded_rect({cx - 110, cy + 142, 220 * progress, 2}, 1, kAccent);
    ui_.text(style(ui_.font_ui(), 8.5f, kDim, 1), "ASSEMBLING THE PLANET · OPEN DATA", 0, cy + 164);
}

void App::draw_toast() {
    if (toast_text_.empty() || platform::monotonic_seconds() > toast_until_) return;
    const float w = ui_.virtual_width();
    const float h = ui_.virtual_height();
    const float width = ui_.text_width(ui_.font_medium(), 11.5f, toast_text_) + 44;
    const Rect pill(w * 0.5f - width * 0.5f, h - 108, width, 34);
    ui_.panel(pill, 17, hex(0x08131C, 0.94f), hex(0x2C4052, 0.7f));
    ui_.circle(pill.x + 17, pill.y + 17, 3.0f, kAccent);
    ui_.text(style(ui_.font_medium(), 11.5f, kText), toast_text_, pill.x + 27, pill.y + 9);
}

void App::draw_search_modal() {
    const float w = ui_.virtual_width();
    const float h = ui_.virtual_height();
    ui_.rect({0, 0, w, h}, hex(0x020A14, 0.62f));
    ui_.gradient_rect({0, 0, w, h}, hex(0x0A3358, 0.20f), hex(0x01050A, 0.55f));
    const float margin = 48.0f;
    const Rect left(margin, 104.0f, w * 0.52f - margin - 12.0f, h - 224.0f);
    const Rect right(left.x + left.w + 24.0f, 104.0f, w - margin - (left.x + left.w + 24.0f),
                     h - 224.0f);
    ui_.panel(left, 26, hex(0x071A2E, 0.66f), hex(0x6FD8FF, 0.22f));
    ui_.panel(right, 26, hex(0x071A2E, 0.66f), hex(0x6FD8FF, 0.22f));

    ui_.text(style(ui_.font_display_bold(), 27, hex(0xF4FBFF), 0), "Search results", left.x + 30,
             left.y + 24);
    ui_.text(style(ui_.font_ui(), 11.0f, hex(0xA8C7DA, 0.85f), 0),
             "Places, cities and countries from Open-Meteo geocoding", left.x + 30, left.y + 62);

    const auto &results = hub_.search_results();
    const int count = static_cast<int>(results.size());
    if (hub_.search_loading()) {
        ui_.text(style(ui_.font_semibold(), 16, hex(0x8FE6FF), 0), "Searching the world…",
                 left.x + 30, left.y + 132);
    } else if (count == 0) {
        ui_.text(style(ui_.font_display_bold(), 21, hex(0xEAF6FF), 0),
                 "Enter a place to search.", left.x + 30, left.y + 128);
        ui_.text(style(ui_.font_ui(), 12, hex(0xA8C7DA, 0.8f), 0),
                 search_query_.empty() ? "Press X to open the keyboard."
                                       : "No internet matches for \"" + search_query_ + "\".",
                 left.x + 30, left.y + 164);
    }
    const float row_y = left.y + 104.0f;
    const float row_h = 58.0f;
    for (int i = 0; i < count; ++i) {
        const SearchPlace &place = results[i];
        const Rect row(left.x + 18, row_y + i * row_h, left.w - 36, row_h - 6);
        const bool focused = search_focus_ == i + 1;
        if (focused) {
            ui_.rounded_rect(row, 12, hex(0x2E7FA8, 0.30f));
            ui_.rounded_rect({row.x, row.y, 3, row.h}, 1.5f, hex(0x6EE7D8, 0.95f));
        }
        ui_.text(style(ui_.font_semibold(), 15.5f, hex(0xF4FBFF), 0), place.name, row.x + 16,
                 row.y + 8);
        std::string line = place.admin;
        if (!place.country.empty()) line += (line.empty() ? "" : " · ") + place.country;
        ui_.text(style(ui_.font_ui(), 10.5f, hex(0xA8C7DA, 0.85f), 0), line, row.x + 16,
                 row.y + 32);
        if (place.population > 0) {
            char pop[32];
            if (place.population >= 1000000)
                std::snprintf(pop, sizeof(pop), "%.1fM", place.population / 1000000.0);
            else
                std::snprintf(pop, sizeof(pop), "%dk", place.population / 1000);
            ui_.text(style(ui_.font_ui(), 10.0f, hex(0x8FB8CC, 0.8f), 0), pop,
                     row.x + row.w - 52, row.y + 20);
        }
        add_hit(row, [this, place] {
            fly_to(place.lat, place.lon, 280.0, 0.0, 3.2);
            hub_.request_point(place.lat, place.lon, place.name);
            toast(place.name);
            modal_ = ModalNone;
        });
    }
    char found[64];
    std::snprintf(found, sizeof(found), "%d %s", count, count == 1 ? "place" : "places");
    ui_.text(style(ui_.font_ui(), 10.0f, hex(0x8FB8CC, 0.8f), 0), found, left.x + 30,
             left.y + left.h - 30);

    ui_.text(style(ui_.font_display_bold(), 26, hex(0xF4FBFF), 0), "Search and filter",
             right.x + 28, right.y + 24);
    const Rect field(right.x + 26, right.y + 70, right.w - 52, 56);
    const bool field_focus = search_focus_ == 0;
    ui_.rounded_rect(field, 28, hex(0x0C2742, 0.76f));
    ui_.rounded_rect({field.x, field.y, field.w, field.h}, 28,
                     field_focus ? hex(0x6EE7D8, 0.85f) : hex(0x6FD8FF, 0.22f));
    ui_.rounded_rect({field.x + 2, field.y + 2, field.w - 4, field.h - 4}, 26,
                     hex(0x0C2742, 0.78f));
    ui_.icon("search", field.x + 30, field.y + 28, 20, hex(0x9FE7FF));
    ui_.text(style(ui_.font_ui(), 13.5f,
                   search_query_.empty() ? hex(0x7FA3B8, 0.9f) : hex(0xF4FBFF), 0),
             search_query_.empty() ? "Search a city, country or place" : search_query_,
             field.x + 56, field.y + 19);
    ui_.rounded_rect({field.x + field.w - 76, field.y + 14, 58, 28}, 14, hex(0x6EE7D8, 0.20f));
    ui_.text(style(ui_.font_semibold(), 10.0f, hex(0x6EE7D8), 0), "X  Type",
             field.x + field.w - 66, field.y + 21);
    add_hit(field, [this] { open_search_keyboard(); });

    ui_.text(style(ui_.font_semibold(), 9.0f, hex(0x8FB8CC, 0.9f), 0), "NARROW IT DOWN",
             right.x + 28, right.y + 150);
    const char *chips[] = {"Cities", "Countries", "Islands"};
    float chip_x = right.x + 26;
    for (int i = 0; i < 3; ++i) {
        const float cw = 74.0f + i * 10.0f;
        const Rect chip(chip_x, right.y + 174, cw, 34);
        ui_.rounded_rect(chip, 17, hex(i == 0 ? 0x2E7FA8 : 0x0C2742, i == 0 ? 0.46f : 0.66f));
        ui_.text(style(ui_.font_semibold(), 11.0f,
                       i == 0 ? hex(0xEAFBFF) : hex(0x9FB9C9), 0),
                 chips[i], chip.x + 16, chip.y + 9);
        chip_x += cw + 10;
    }
    char match[64];
    std::snprintf(match, sizeof(match), "%d", count);
    ui_.text(style(ui_.font_display_bold(), 30, hex(0xF4FBFF), 0), match, right.x + 28,
             right.y + 236);
    const float mw = ui_.text_width(ui_.font_display_bold(), 30, match);
    ui_.text(style(ui_.font_ui(), 12.0f, hex(0xA8C7DA, 0.9f), 0), "places match",
             right.x + 34 + mw, right.y + 252);
    ui_.text(style(ui_.font_ui(), 10.0f, hex(0x8FB8CC, 0.8f), 0),
             "Suggestions update from the internet as you type.", right.x + 28,
             right.y + 292);

    const Rect type_button(right.x + 26, right.y + right.h - 82, 150, 46);
    ui_.rounded_rect(type_button, 23, hex(0x6EE7D8, field_focus ? 0.24f : 0.16f));
    ui_.text(style(ui_.font_semibold(), 12.5f, hex(0xEAFBFF), 0), "Type a place",
             type_button.x + 24, type_button.y + 14);
    add_hit(type_button, [this] { open_search_keyboard(); });
    const Rect clear_button(right.x + 190, right.y + right.h - 82, 110, 46);
    ui_.rounded_rect(clear_button, 23, hex(0x0C2742, 0.68f));
    ui_.text(style(ui_.font_semibold(), 12.5f, hex(0x9FB9C9), 0), "Clear",
             clear_button.x + 30, clear_button.y + 14);
    add_hit(clear_button, [this] {
        search_query_.clear();
        search_focus_ = 0;
        hub_.search_places("");
    });

    const float hint_y = h - 66.0f;
    ui_.text(style(ui_.font_ui(), 11.0f, hex(0xA8C7DA, 0.85f), 0),
             "X  Select / Type      O  Close      D-pad  Choose      Square  Clear", 48,
             hint_y);
}

}  // namespace nimbus
