#include "app/app.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "app/astro.hpp"
#include "app/app_version.hpp"
#include "gfx/math.hpp"

namespace nimbus {

using namespace nimbus::gfx;

namespace {
// Palette and proportions of the ps5-homebrew-ui "Code" theme (Primer):
// ink-blue night, hairline borders, blue focus and a green call to action.
const Color kText = hex(0xE6EDF3);
const Color kMuted = hex(0x8B949E);
const Color kDim = hex(0x6E7681);
const Color kAccent = hex(0x58A6FF);
const Color kBorder = hex(0x30363D, 0.95f);
const Color kPanel = hex(0x161B22, 0.94f);
const Color kBlue = hex(0x1F6FEB);
const Color kWarm = hex(0x3FB950);


std::string compact_population_setting(int population) {
    char buffer[32];
    if (population >= 1000000) std::snprintf(buffer, sizeof(buffer), "%.1fM", population / 1000000.0);
    else if (population >= 1000) std::snprintf(buffer, sizeof(buffer), "%.0fk", population / 1000.0);
    else std::snprintf(buffer, sizeof(buffer), "%d", population);
    return buffer;
}

TextStyle style(int font, float size, Color color, int align = 0) {
    TextStyle out;
    out.font = font;
    out.size = size;
    out.color = color;
    out.align = align;
    return out;
}

const char *kSettingLabels[] = {
    "Home location", "Basemap", "Temperature", "Wind speed", "Distance",
    "Clock", "Default layer", "Wind streamlines", "Borders", "Clouds",
    "City labels", "Auto orbit", "Screensaver", "Widget size", "Background labels",
    "Bloom", "Render quality", "Performance overlay", "Data saver",
    "Labels while panning", "Labels while zooming",
    "Refresh live data", "Controls & help", "Data sources",
};

const char *kSettingDescriptions[] = {
    "Where every launch begins", "Bundled, or a tile source", "Celsius or Fahrenheit",
    "km/h or mph", "Kilometres or miles", "24-hour or 12-hour", "Weather on launch",
    "Animated 10 m flow", "Country outlines", "Real cloud layer", "Names and temperatures",
    "Slow drift when idle", "Screensaver timeout", "Large, Medium or Small panel",
    "Show map labels in screensaver",
    "Cinematic glow", "Resolution and effects",
    "Frame rate overlay", "Longer refresh intervals",
    "Keep labels on while panning", "Keep labels on while zooming",
    "Reload weather now", "Controller map", "Credits and licenses",
};

const char *kSettingIcons[] = {
    "map-pin", "layers", "thermometer", "wind", "navigation", "clock", "gauge",
    "wind", "globe", "cloud", "map-pin", "orbit", "moon", "sliders-horizontal", "map-pin",
    "sun", "sliders-horizontal", "activity", "radio", "map-pin", "map-pin",
    "refresh-cw", "info", "github",
};

}  // namespace

gfx::Rect App::settings_row_rect(int index) const {
    const float w = ui_.virtual_width();
    const float panel_w = std::min(w - 96.0f, 1240.0f);
    const float panel_x = (w - panel_w) * 0.5f;
    const int row = std::clamp(index % 12, 0, 11) - settings_scroll_;
    return {panel_x + 18.0f, 264.0f + row * 62.0f, panel_w - 36.0f, 56.0f};
}

void App::draw_settings_hud() {
    const float w = ui_.virtual_width();
    const float h = ui_.virtual_height();
    // The map stays alive behind the settings: a translucent scrim and frosted
    // glass panels carry the text instead of an opaque sheet.
    ui_.rect({0, 0, w, h}, hex(0x020A14, 0.38f));
    ui_.gradient_rect({0, 0, w, h}, hex(0x0A2C4A, 0.12f), hex(0x01050A, 0.42f));
    ui_.rounded_rect_gradient({0, 0, w, 280}, 0, hex(0x07131F, 0.58f), hex(0x07131F, 0.0f));
    draw_brand(44, 26, 1.0f);
    // "Settings" sits centred at the top, on the logo's own baseline, instead of
    // the old left-hand eyebrow + title + strapline block.
    ui_.text(style(ui_.font_display_bold(), 30, kText, 1), "Settings", w * 0.5f, 30);

    const float panel_top = 214;
    const float panel_h = 704;
    const float panel_w = std::min(w - 96.0f, 1240.0f);
    const float panel_x = (w - panel_w) * 0.5f;
    const Rect panel(panel_x, panel_top, panel_w, panel_h);
    ui_.panel(panel, 20, hex(0x071A2E, 0.62f), hex(0x6FD8FF, 0.20f));

    // Page tabs sit at the top centre of the screen, under the Settings title,
    // like the two-pane search header.
    const char *tabs[3] = {"MAPS", "EXPERIENCE", "CREDITS"};
    float tab_w[3] = {0, 0, 0};
    for (int page = 0; page < 3; ++page) {
        const float spacing = 1.4f;
        tab_w[page] = ui_.text_width(ui_.font_semibold(), 20.0f, tabs[page]) +
                      spacing * static_cast<float>(std::strlen(tabs[page]));
    }
    const float tab_total = tab_w[0] + tab_w[1] + tab_w[2] + 128.0f;
    float tab_x = w * 0.5f - tab_total * 0.5f;
    // L1 / R1 keycaps at both ends of the tab row, like the system UI.
    // Same pill as the footer prompts, vertically centred on the tab text
    // (tabs are drawn at y=106 with size 20, so their centre is ~118).
    const float tab_h = ui_.text_height(ui_.font_semibold(), 20.0f);
    const float tab_centre = 106.0f + tab_h * 0.5f;
    auto keycap = [&](float x, const char *label) {
        const Rect pill(x, tab_centre - 13.0f, 44.0f, 26.0f);
        ui_.rounded_rect(pill, 13.0f, hex(0xFFFFFF, 0.10f));
        TextStyle key_style = style(ui_.font_semibold(), 10.5f, hex(0xEAF4FB, 0.95f), 1);
        key_style.max_width = pill.w;
        ui_.text(key_style, label, pill.x, pill.y + 4.5f);
    };
    keycap(tab_x - 44.0f - 22.0f, "L1");
    keycap(tab_x + tab_total + 22.0f, "R1");
    for (int page = 0; page < 3; ++page) {
        const bool on = settings_page_ == page;
        TextStyle tab = style(ui_.font_semibold(), 20.0f, on ? kText : kDim);
        tab.letter_spacing = 1.4f;
        ui_.text(tab, tabs[page], tab_x, 106.0f);
        if (on) ui_.rounded_rect({tab_x, 136.0f, tab_w[page], 3.0f}, 1.5f, kAccent);
        add_hit({tab_x - 8, 98.0f, tab_w[page] + 16, 44.0f}, [this, page] {
            settings_page_ = page;
            settings_focus_ = page * 12;
        });
        tab_x += tab_w[page] + 64.0f;
    }

    if (settings_page_ < 2) {
        const Rect focus(settings_focus_rect_[0], settings_focus_rect_[1],
                         settings_focus_rect_[2], settings_focus_rect_[3]);
        ui_.rounded_rect(focus, 12, hex(0x1F6FEB, 0.20f));
        ui_.rounded_rect({focus.x, focus.y + 9, 3.0f, focus.h - 18}, 1.5f, hex(0x1F6FEB));
        if (settings_flash_ > 0.01f) {
            ui_.rounded_rect(focus, 14, hex(0xE9FFFC, 0.12f * settings_flash_));
        }
        const int per_page = 12;
        const int first = settings_page_ * per_page;
        const int last = std::min(static_cast<int>(SetCount), first + per_page);
        // Scroll so the focused row is always on screen.  Ten rows fit.
        {
            const int focus_row = std::clamp(settings_focus_ - first, 0, per_page - 1);
            const int rows = last - first;
            if (focus_row < settings_scroll_) settings_scroll_ = focus_row;
            if (focus_row > settings_scroll_ + 9) settings_scroll_ = focus_row - 9;
            settings_scroll_ = std::clamp(settings_scroll_, 0, std::max(0, rows - 10));
        }
        for (int i = first; i < last; ++i) {
            const int row_in_page = i - first - settings_scroll_;
            if (row_in_page < 0 || row_in_page > 9) continue;
            const Rect rect = settings_row_rect(i);
            const bool active = i == settings_focus_;
            ui_.icon(kSettingIcons[i], rect.x + 30, rect.y + rect.h * 0.5f, 22,
                     active ? kAccent : kMuted);
            ui_.text(style(ui_.font_medium(), 20.0f,
                           active ? kText : with_alpha(kText, 0.88f)),
                     kSettingLabels[i], rect.x + 62, rect.y + 5);
            ui_.text(style(ui_.font_ui(), 13.0f,
                           active ? with_alpha(kMuted, 0.95f) : kDim),
                     kSettingDescriptions[i], rect.x + 62, rect.y + 34);
            const std::string value = setting_value(static_cast<SettingId>(i));
            const float value_size = 18.0f;
            const std::string shown = ellipsize(ui_.font_ui(), value_size, value, 260);
            if (i == SetRefresh && hub_.weather_refreshing()) {
                // A manual refresh takes a few seconds; the row spins so the
                // press reads as work rather than as a dead control.
                const float tw = ui_.text_width(ui_.font_ui(), value_size, shown);
                ui_.spinner(rect.x + rect.w - 82.0f - tw, rect.y + rect.h * 0.5f, 7.0f,
                            frame_phase_ * 2.6f, kAccent);
            }
            ui_.text(style(ui_.font_ui(), value_size,
                           active ? with_alpha(kAccent, 1.0f) : kMuted, 2),
                     shown, rect.x + rect.w - 70, rect.y + 14);
            if (i == SetHome || i == SetRefresh || i == SetHelp || i == SetCredits) {
                ui_.icon("chevron-right", rect.x + rect.w - 22, rect.y + rect.h * 0.5f, 18,
                         active ? kAccent : kDim);
            } else {
                ui_.icon("chevron-left", rect.x + rect.w - 52, rect.y + rect.h * 0.5f, 16,
                         kDim);
                ui_.icon("chevron-right", rect.x + rect.w - 22, rect.y + rect.h * 0.5f, 16,
                         active ? kAccent : kDim);
            }
            add_hit(rect, [this, i] {
                settings_focus_ = i;
                activate_setting(static_cast<SettingId>(i));
            });
        }
        // Scrollbar: a page holds eleven rows and ten fit, so show that the
        // list continues and where it is, instead of silently hiding the last
        // entry.  Nothing is ever removed from the list to make it fit.
        if (last - first > 10) {
            const float track_x = panel.x + panel.w - 14.0f;
            const float track_y = 270.0f;
            const float track_h = 10.0f * 62.0f - 14.0f;
            ui_.rounded_rect({track_x, track_y, 4.0f, track_h}, 2.0f, hex(0xFFFFFF, 0.09f));
            const float rows = static_cast<float>(last - first);
            const float thumb_h = std::max(28.0f, track_h * 10.0f / rows);
            const float max_scroll = std::max(1, last - first - 10);
            const float t = static_cast<float>(settings_scroll_) / static_cast<float>(max_scroll);
            ui_.rounded_rect({track_x, track_y + (track_h - thumb_h) * t, 4.0f, thumb_h}, 2.0f,
                             hex(0x6FD8FF, 0.55f));
        }
    } else {
        // CREDITS: dedicated to the one developer behind EarthRitu.
        const float cx = panel.x + 46.0f;
        ui_.text(style(ui_.font_semibold(), 10.0f, kAccent, 0),
                 "SUPPORT THE NEXT RELEASE", cx, panel_top + 56);
        ui_.text(style(ui_.font_display_bold(), 40, hex(0xF4FBFF), 0),
                 "Build by MasterShivnath007", cx, panel_top + 78);
        ui_.text(style(ui_.font_ui(), 16.0f, hex(0xA8C7DA, 0.92f), 0),
                 "Design, engineering and every console test — one developer.", cx,
                 panel_top + 140);
        ui_.rounded_rect({cx, panel_top + 176, 36.0f, 36.0f}, 10.0f, hex(0xFFFFFF, 0.08f));
        {
            // Heart: the classic parametric heart curve, filled as a triangle
            // fan, with a soft glow behind it.  It beats on wall time with a
            // two-thump envelope ("lub-dub") and rests between beats.
            const float hx = cx + 18.0f, hy = panel_top + 194.0f;
            const double period = 0.80;
            const double phase = std::fmod(wall_time_, period) / period;
            auto bump = [](double t, double at, double width) {
                const double d = (t - at) / width;
                return std::exp(-d * d);
            };
            const float beat = static_cast<float>(0.70 * bump(phase, 0.06, 0.045) +
                                                  0.30 * bump(phase, 0.24, 0.045));
            const float s = 1.0f + 0.35f * beat;
            const Color pink = hex(0xE8408F, 0.96f);
            ui_.radial_gradient(hx, hy, (17.0f + 10.0f * beat) * s, (15.0f + 9.0f * beat) * s,
                                hex(0xE8408F, 0.20f + 0.20f * beat));
            constexpr int kSegments = 64;
            constexpr float kUnit = 0.78f;
            // Curve (x, y) = (16 sin^3 t, 13 cos t - 5 cos 2t - 2 cos 3t - cos 4t)
            // spans x in [-16, 16], y in [-17, 12]; y is flipped for screen space
            // and recentred so the shape sits centred in the 36 px chip.
            const float fan_x = hx;
            const float fan_y = hy - 3.0f * kUnit * s;
            float prev_x = hx;
            float prev_y = hy - 7.5f * kUnit * s;
            auto edge = [&](int i, float &px, float &py) {
                const double t = 2.0 * 3.141592653589793 * i / kSegments;
                const double sx = std::sin(t);
                px = hx + static_cast<float>(16.0 * sx * sx * sx) * kUnit * s;
                py = hy - static_cast<float>(13.0 * std::cos(t) - 5.0 * std::cos(2 * t) -
                                             2.0 * std::cos(3 * t) - std::cos(4 * t) + 2.5) *
                             kUnit * s;
            };
            for (int i = 1; i <= kSegments; ++i) {
                float px = 0, py = 0;
                edge(i, px, py);
                ui_.triangle(fan_x, fan_y, prev_x, prev_y, px, py, pink);
                prev_x = px;
                prev_y = py;
            }
        }
        TextStyle body = style(ui_.font_ui(), 19.0f, hex(0xDCEBF5, 0.94f), 0);
        body.max_width = 700.0f;
        ui_.text(body,
                 "If EarthRitu is useful to you, buy me a coffee or sponsor the next release. "
                 "Every contribution pays for console testing, data and new features.",
                 cx, panel_top + 232);
        ui_.text(style(ui_.font_display_bold(), 24, hex(0x6EE7D8), 0),
                 "github.com/sponsors/MasterShivnath007", cx, panel_top + 312);
        ui_.text(style(ui_.font_ui(), 14.0f, hex(0x8FB8CC, 0.88f), 0),
                 "Scan the code with your phone to support the next release.", cx,
                 panel_top + 356);
        ui_.text(style(ui_.font_ui(), 14.0f, hex(0x8FB8CC, 0.88f), 0),
                 "MasterShivnath007 · PPSA99060 · open data and open source.", cx,
                 panel_top + 382);
        // Version block: what is installed, on what, from what.
        ui_.rounded_rect({cx, panel_top + 470, 640.0f, 1.0f}, 0.5f, hex(0xFFFFFF, 0.10f));
        ui_.text(style(ui_.font_semibold(), 11.0f, hex(0x6EE7D8, 0), 1.6f), "VERSION",
                 cx, panel_top + 486);
        ui_.text(style(ui_.font_display_bold(), 20, hex(0xF4FBFF), 0),
                 std::string("EarthRitu ") + kAppVersion, cx, panel_top + 504);
        ui_.text(style(ui_.font_ui(), 14.5f, hex(0xA8C7DA, 0.92f), 0),
                 "Title PPSA99060 · native PS5 homebrew · single-scene build", cx,
                 panel_top + 538);
        ui_.text(style(ui_.font_ui(), 14.5f, hex(0xA8C7DA, 0.92f), 0),
                 "Weather Open-Meteo / NOAA GFS · imagery Esri, EOX, Solar System Scope",
                 cx, panel_top + 560);
        ui_.text(style(ui_.font_ui(), 14.5f, hex(0xA8C7DA, 0.92f), 0),
                 "Settings, tile cache and forecast cache stay on this console.", cx,
                 panel_top + 582);
        // Update notice: only when the GitHub probe found a newer release.  The
        // two lines sit under the version block and push the thank-you line
        // down, so nothing overlaps the block at +538/+560/+582.
        const bool update_available = hub_.version_check().available;
        if (update_available) {
            ui_.text(style(ui_.font_semibold(), 13.5f, hex(0x6EE7D8, 0.95f), 0),
                     "Update available: " + hub_.version_check().latest, cx, panel_top + 606);
            ui_.text(style(ui_.font_ui(), 11.0f, hex(0x8FB8CC, 0.78f), 0),
                     "github.com/MasterShivnath007/earthritu-ps5/releases", cx, panel_top + 624);
        }
        ui_.text(style(ui_.font_ui(), 11.0f, hex(0x8FB8CC, 0.75f), 0),
                 "Thank you for flying with EarthRitu.", cx,
                 panel_top + (update_available ? 654 : 626));
    }

    const float footer = h - 62;
    struct Prompt {
        const char *glyph;
        const char *label;
    };
    const Prompt prompts[] = {{"cross", "Change"},   {"dpad", "Navigate"}, {"l1", "Page"},
                              {"circle", "Back"},   {"triangle", "Controls"}};
    float prompt_x = 64;
    for (const auto &item : prompts) {
        draw_prompt(prompt_x, footer, item.glyph, item.label);
        prompt_x += prompt_width(item.glyph, item.label) + 28;
    }
    const std::string status = online_ ? (hub_.status().weather_live ? "LIVE · data current" : "SYNCING · first data")
                                       : "OFFLINE · cached tiles only";
    ui_.text(style(ui_.font_ui(), 10.5f, kDim, 2), status, w - 64, footer + 2);
    ui_.text(style(ui_.font_ui(), 9.5f, kDim, 2),
             std::string("EARTHRITU ") + kAppVersion + " · PPSA99060", w - 64, footer + 22);
}

void App::draw_location_modal() {
    const float w = ui_.virtual_width();
    const float h = ui_.virtual_height();
    ui_.rect({0, 0, w, h}, hex(0x02060B, 0.72f));
    const float panel_w = 1120;
    const float panel_h = 760;
    const Rect panel((w - panel_w) * 0.5f, (h - panel_h) * 0.5f - 18, panel_w, panel_h);
    ui_.panel(panel, 28, kPanel, kBorder);
    ui_.text(style(ui_.font_semibold(), 9.5f, kAccent), "EARTHRITU · HOME",
             panel.x + 36, panel.y + 30);
    ui_.text(style(ui_.font_display_bold(), 34, kText),
             location_for_home_ ? "Choose your home sky" : "Fly somewhere", panel.x + 36,
             panel.y + 48);
    ui_.text(style(ui_.font_ui(), 12.5f, kMuted),
             "Every launch begins here. You can change it any time from Settings.", panel.x + 36,
             panel.y + 92);

    const Rect search(panel.x + 36, panel.y + 126, 430, 44);
    ui_.rounded_rect(search, 14, hex(0xFFFFFF, 0.045f));
    ui_.ring(search.cx() - search.h * 0.5f + 18, search.cy() + 1, 7, 1.2f, kDim);
    ui_.line(search.cx() - search.h * 0.5f + 13, search.cy() + 6, search.cx() - search.h * 0.5f + 19,
             search.cy() + 12, 1.2f, kDim);
    const float query_x = search.x + 38;
    const bool empty = location_query_.empty();
    ui_.text(style(ui_.font_medium(), 14, empty ? kDim : kText),
             empty ? "Search cities, countries…" : location_query_, query_x, search.y + 13);
    if (location_keyboard_) {
        const float cursor = std::fmod(static_cast<float>(frame_phase_ * 2.4), 2.0f) < 1.0f ? 1.0f : 0.0f;
        const float qw = ui_.text_width(ui_.font_medium(), 13, location_query_);
        ui_.rounded_rect({query_x + qw + 2, search.y + 12, 1.4f, 18}, 0.7f,
                         with_alpha(kAccent, cursor));
    }
    add_hit(search, [this] {
        location_keyboard_ = true;
        keyboard_x_ = 0;
        keyboard_y_ = 0;
    });

    const float keyboard_x = panel.x + 36;
    const float keyboard_y = panel.y + 190;
    const float key_w = 39;
    const float key_h = 42;
    const char *key_rows[] = {"1234567890", "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM<>_"};
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 10; ++col) {
            const Rect key(keyboard_x + col * (key_w + 3), keyboard_y + row * (key_h + 4),
                           key_w, key_h);
            const bool focus = location_keyboard_ && keyboard_x_ == col && keyboard_y_ == row;
            const char c = key_rows[row][col];
            if (focus) {
                ui_.rounded_rect(key, 9, hex(0x123B3C, 0.85f));
                ui_.rounded_rect({key.x, key.y + key.h - 2, key.w, 2}, 1, kAccent);
            } else {
                ui_.rounded_rect(key, 9, hex(0xFFFFFF, 0.045f));
            }
            std::string label(1, c);
            if (c == '<') label = "DEL";
            else if (c == '>') label = "OK";
            else if (c == '_') label = "SPACE";
            TextStyle key_style = style(ui_.font_semibold(), label.size() > 1 ? 8.0f : 13,
                                        focus ? kAccent : with_alpha(kText, 0.78f), 1);
            key_style.max_width = key.w;
            ui_.text(key_style, label, key.x, key.y + (key_h - 15) * 0.5f);
            add_hit(key, [this, c] {
                location_keyboard_ = true;
                if (c == '<') {
                    if (!location_query_.empty()) location_query_.pop_back();
                    refresh_location_results();
                } else if (c == '>') {
                    location_keyboard_ = false;
                } else if (c == '_') {
                    location_query_.push_back(' ');
                    refresh_location_results();
                } else {
                    on_keyboard_character(static_cast<unsigned char>(c));
                }
            });
        }
    }
    ui_.text(style(ui_.font_ui(), 9, kDim), "SQUARE DEL · TRIANGLE RESULTS", keyboard_x,
             keyboard_y + 4 * (key_h + 4) + 8);

    const Rect results(panel.x + 506, panel.y + 126, 578, 560);
    ui_.text(style(ui_.font_semibold(), 8.5f, kDim), "PLACES", results.x, results.y - 20);
    ui_.text(style(ui_.font_ui(), 8.5f, kDim, 2),
             location_query_.empty() ? "Curated starting points" : "Best matches",
             results.x + results.w, results.y - 20);
    if (location_results_.empty()) {
        TextStyle empty_style = style(ui_.font_medium(), 12, kMuted, 1);
        empty_style.max_width = results.w;
        ui_.text(empty_style, "No place matches that search", results.x, results.y + 30);
    }
    ui_.push_clip({results.x - 8, results.y, results.w + 16, results.h});
    const int visible = 9;
    const int first = std::max(0, location_focus_ - visible + 2);
    for (int i = 0; i < visible; ++i) {
        const int index = first + i;
        if (index >= static_cast<int>(location_results_.size())) break;
        const City *city = location_results_[index];
        const Rect row(results.x, results.y + i * 55, results.w, 50);
        const bool focus = index == location_focus_;
        if (focus) {
            ui_.rounded_rect(row, 12, hex(0x123B3C, 0.66f));
            ui_.rounded_rect({row.x, row.y + 9, 2.4f, 32}, 1.2f, kAccent);
        }
        ui_.icon("map-pin", row.x + 22, row.y + 24, 15, focus ? kAccent : kDim);
        ui_.text(style(ui_.font_semibold(), 14.5f, focus ? kText : with_alpha(kText, 0.86f)),
                 city->name, row.x + 40, row.y + 8);
        ui_.text(style(ui_.font_ui(), 10.5f, kMuted),
                 city->country + (city->admin.empty() ? "" : " · " + city->admin), row.x + 40,
                 row.y + 26);
        ui_.text(style(ui_.font_ui(), 8.5f, kDim, 2), compact_population_setting(city->population),
                 row.x + row.w - 16, row.y + 9);
        ui_.text(style(ui_.font_ui(), 8.5f, kDim, 2), latlon_string(city->lat, city->lon),
                 row.x + row.w - 16, row.y + 26);
        add_hit(row, [this, index] {
            location_focus_ = index;
            if (!location_results_.empty()) {
                const City *choice = location_results_[std::min<int>(location_focus_, location_results_.size() - 1)];
                if (location_for_home_) select_home(*choice);
                else {
                    focus_city(*choice, true);
                    modal_ = ModalNone;
                }
            }
        });
    }
    ui_.pop_clip();

    const float footer_y = panel.y + panel.h - 54;
    ui_.text(style(ui_.font_ui(), 9.5f, kDim), "Physical keyboard works too. Search is offline, city data © Natural Earth.",
             panel.x + 36, footer_y);
    draw_prompt(panel.x + 36, footer_y + 20, "dpad", "Navigate");
    draw_prompt(panel.x + 180, footer_y + 20, "square", "Keyboard");
    draw_prompt(panel.x + 328, footer_y + 20, "cross", "Use place");
    draw_prompt(panel.x + 486, footer_y + 20, "circle", "Close");
    const Rect skip(panel.x + panel.w - 208, footer_y + 8, 172, 36);
    ui_.rounded_rect(skip, 18, hex(0xFFFFFF, 0.06f));
    TextStyle skip_style = style(ui_.font_semibold(), 10, kMuted, 1);
    skip_style.max_width = skip.w;
    ui_.text(skip_style, settings_.first_run ? "USE CURRENT HOME" : "CANCEL", skip.x, skip.y + 12);
    add_hit(skip, [this] {
        if (settings_.first_run) {
            settings_.first_run = false;
            settings_dirty_ = true;
            modal_ = ModalNone;
        } else {
            modal_ = ModalNone;
        }
    });
}

void App::draw_discover_modal() {
    const float w = ui_.virtual_width();
    const float h = ui_.virtual_height();
    ui_.rect({0, 0, w, h}, hex(0x02060B, 0.7f));
    const Rect panel((w - 1220) * 0.5f, (h - 760) * 0.5f - 16, 1220, 760);
    ui_.panel(panel, 28, kPanel, kBorder);
    ui_.text(style(ui_.font_semibold(), 9.5f, kAccent), "FIELD NOTES", panel.x + 36, panel.y + 28);
    ui_.text(style(ui_.font_display_bold(), 34, kText), "Places worth the descent", panel.x + 36,
             panel.y + 46);
    ui_.text(style(ui_.font_ui(), 11.5f, kMuted),
             "Press Cross to fly. The camera arcs out of orbit and dives into the street grid.",
             panel.x + 36, panel.y + 90);

    const auto &destinations = hub_.places().destinations();
    const int columns = 3;
    const int page = std::max(0, std::min(static_cast<int>(destinations.size()) / 6,
                                        discover_focus_ / 6));
    const int start = page * 6;
    const float card_w = 378;
    const float card_h = 256;
    for (int i = 0; i < 6; ++i) {
        const int index = start + i;
        if (index >= static_cast<int>(destinations.size())) break;
        const Destination &destination = destinations[index];
        const int col = i % columns;
        const int row = i / columns;
        const Rect card(panel.x + 36 + col * (card_w + 14), panel.y + 128 + row * (card_h + 14),
                        card_w, card_h);
        const bool focus = index == discover_focus_;
        const Color tint = mix(hex(0x123B3C), hex(0x1B2A43), (index % 5) / 4.0f);
        ui_.rounded_rect_gradient(card, 18, with_alpha(tint, 0.92f), hex(0x0A131C, 0.95f));
        if (focus) {
            ui_.rounded_rect({card.x - 2, card.y - 2, card.w + 4, card.h + 4}, 20, with_alpha(kAccent, 0.9f));
            ui_.rounded_rect({card.x, card.y, card.w, card.h}, 18, with_alpha(tint, 0.98f));
        }
        // A small abstract map: meridians, a coordinate cross and a pin.
        for (int g = 1; g < 5; ++g) {
            ui_.line(card.x + card.w * g / 5.0f, card.y + 16, card.x + card.w * g / 5.0f,
                     card.y + 128, 0.8f, hex(0xFFFFFF, 0.045f));
            ui_.line(card.x + 16, card.y + 16 + 112.0f * g / 5.0f, card.x + card.w - 16,
                     card.y + 16 + 112.0f * g / 5.0f, 0.8f, hex(0xFFFFFF, 0.045f));
        }
        ui_.icon("map-pin", card.x + 28, card.y + 42, 26, with_alpha(kAccent, 0.9f));
        ui_.text(style(ui_.font_semibold(), 23, kText),
                 ellipsize(ui_.font_semibold(), 23, destination.name, card.w - 56),
                 card.x + 24, card.y + 74);
        ui_.text(style(ui_.font_ui(), 10, kAccent, 0), destination.country, card.x + 24,
                 card.y + 104);
        TextStyle description = style(ui_.font_ui(), 11.5f, with_alpha(kText, 0.78f));
        description.max_width = card.w - 48;
        ui_.text(description, destination.description, card.x + 24, card.y + 128);
        ui_.text(style(ui_.font_ui(), 8.5f, kDim), latlon_string(destination.lat, destination.lon),
                 card.x + 24, card.y + card.h - 28);
        ui_.icon("chevron-right", card.x + card.w - 24, card.y + card.h - 22, 12,
                 focus ? kAccent : kDim);
        add_hit(card, [this, index] {
            discover_focus_ = index;
            const auto &list = hub_.places().destinations();
            const Destination &d = list[index];
            modal_ = ModalNone;
            screen_ = ScreenGlobe;
            fly_to(d.lat, d.lon, settings_.map_style == 0 ? 16.0 : 2.6,
                   0.0, 5.0);
            hub_.request_point(d.lat, d.lon, d.name);
            toast(std::string("Diving into ") + d.name);
        });
    }

    const float footer_y = panel.y + panel.h - 52;
    draw_prompt(panel.x + 36, footer_y, "cross", "Fly here");
    draw_prompt(panel.x + 178, footer_y, "dpad", "Browse");
    draw_prompt(panel.x + 306, footer_y, "l1", "Page");
    draw_prompt(panel.x + 416, footer_y, "square", "Surprise me");
    draw_prompt(panel.x + 576, footer_y, "circle", "Close");
    ui_.text(style(ui_.font_ui(), 9, kDim, 2),
             std::to_string(page + 1) + " / " + std::to_string((destinations.size() + 5) / 6),
             panel.x + panel.w - 36, footer_y + 4);
}

void App::draw_help_modal() {
    const float w = ui_.virtual_width();
    const float h = ui_.virtual_height();
    ui_.rect({0, 0, w, h}, hex(0x020A14, 0.66f));
    ui_.gradient_rect({0, 0, w, h}, hex(0x0A2C4A, 0.16f), hex(0x01050A, 0.50f));
    const bool credits = modal_ == ModalCredits;
    const float panel_w = std::min(w - 96.0f, 1360.0f);
    // The controller map has seven rows per column; the credits list has ten.
    const float panel_h = std::min(h - 96.0f, credits ? 820.0f : 700.0f);
    const Rect panel((w - panel_w) * 0.5f, (h - panel_h) * 0.5f, panel_w, panel_h);
    ui_.panel(panel, 24, hex(0x071A2E, 0.70f), hex(0x6FD8FF, 0.20f));

    ui_.text(style(ui_.font_semibold(), 10.0f, kAccent), credits ? "TRANSPARENCY" : "DUALSENSE",
             panel.x + 42, panel.y + 30);
    ui_.text(style(ui_.font_display_bold(), 36, hex(0xF4FBFF), 0),
             credits ? "Data sources & credits" : "Controls & craft", panel.x + 42,
             panel.y + 48);
    ui_.text(style(ui_.font_ui(), 13.0f, hex(0xA8C7DA, 0.9f), 0),
             credits ? "EarthRitu is built from open data and open source. Nothing is hidden."
                     : "Built to be read at 10 feet. Every action is reachable from the controller.",
             panel.x + 42, panel.y + 96);

    const float col1 = panel.x + 42.0f;
    const float col2 = panel.x + panel_w * 0.5f + 12.0f;
    const float label_offset = 108.0f;
    const float col_w = panel_w * 0.5f - 60.0f;
    float y1 = panel.y + 142.0f;
    float y2 = panel.y + 142.0f;
    if (!credits) {
        struct Row { const char *glyph; const char *label; };
        // Every line here is checked against the input handlers in
        // handle_global / handle_globe.  Only real controls belong here: the
        // data attributions and the screensaver/satellite notes live in
        // Credits, not in the controller map.
        const Row rows1[] = {
            {"lstick", "Left stick — pan the globe"},
            {"rstick", "Right stick — pan (faster)"},
            {"r2", "R2 — zoom in"},
            {"l2", "L2 — zoom out"},
            {"cross", "Cross — fly to the city under the reticle"},
            {"circle", "Circle — hide the interface; twice for screensaver"},
            {"square", "Square — wind streamlines on or off"},
        };
        const Row rows2[] = {
            {"dpad", "D-pad up/down — layer rail; left/right — basemap"},
            {"l1", "L1 / R1 — satellite or model rain (rain layer)"},
            {"l3", "L3 + right stick — scrub the forecast"},
            {"r3", "R3 — surprise destination"},
            {"triangle", "Triangle — search for a place"},
            {"touchpad", "Touchpad — return home"},
            {"options", "Options — open Settings"},
        };
        auto draw_key = [&](const char *glyph, float x, float y) {
            const std::string key = glyph;
            // Every key is centred on the same 44 px slot, so pills, face
            // buttons and stick clicks all line up down the column.
            const float slot = 44.0f;
            const float cx = x + slot * 0.5f;
            const float key_text_h = ui_.text_height(ui_.font_semibold(), 10.5f);
            auto centered_key_text = [&](const std::string &text) {
                ui_.text(style(ui_.font_semibold(), 10.5f, hex(0xEAF4FB, 0.95f), 1), text, cx,
                         y + 13.0f - key_text_h * 0.5f);
            };
            if (key == "l3" || key == "r3") {
                // Stick clicks: a circle with the label centred inside.
                ui_.circle(cx, y + 13.0f, 13.0f, hex(0xFFFFFF, 0.10f));
                ui_.ring(cx, y + 13.0f, 13.0f, 1.0f, hex(0xFFFFFF, 0.22f));
                centered_key_text(key == "l3" ? "L3" : "R3");
                return;
            }
            if (key == "lstick" || key == "rstick") {
                ui_.circle(cx, y + 13, 15, hex(0xFFFFFF, 0.07f));
                ui_.ring(cx, y + 13, 15, 1.0f, hex(0xFFFFFF, 0.18f));
                ui_.ring(cx, y + 13, 6.0f, 1.2f, kAccent);
                ui_.circle(cx, y + 13, 2.0f, kAccent);
                return;
            }
            if (key == "plane" || key == "satellite" || key == "moon" || key == "clock" ||
                key == "search" || key == "info") {
                ui_.circle(cx, y + 13, 15, hex(0xFFFFFF, 0.07f));
                ui_.ring(cx, y + 13, 15, 1.0f, hex(0xFFFFFF, 0.18f));
                ui_.icon(key.c_str(), cx, y + 13, 17, kAccent);
            } else if (key == "cross" || key == "circle" || key == "square" ||
                       key == "triangle") {
                // Face keys keep their drawn glyph, centred on the slot.
                draw_prompt(cx - 14.0f, y - 1, glyph, "");
            } else if (key == "dpad") {
                // The D-pad is drawn as the key itself; a pill behind it made a
                // wide oval that does not match the console's round D-pad.
                ui_.rounded_rect({cx - 11, y + 8, 22, 10}, 3, hex(0xFFFFFF, 0.30f));
                ui_.rounded_rect({cx - 5, y + 2, 10, 22}, 3, hex(0xFFFFFF, 0.30f));
                ui_.circle(cx, y + 13, 3.0f, hex(0xFFFFFF, 0.75f));
            } else {
                // Triggers, Touchpad and Options: one pill centred on the slot.
                const float key_width = key == "touchpad" ? 82.0f : 44.0f;
                const Rect pill(cx - key_width * 0.5f, y + 0.0f, key_width, 26.0f);
                ui_.rounded_rect(pill, 13.0f, hex(0xFFFFFF, 0.10f));
                if (key == "options") {
                    for (int i = 0; i < 3; ++i)
                        ui_.rounded_rect({cx - 11, y + 7 + i * 5.5f, 22, 2.2f}, 1.1f,
                                         hex(0xEAF4FB, 0.92f));
                } else {
                    std::string text = key;
                    for (auto &c : text)
                        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                    centered_key_text(text);
                }
            }
        };
        auto draw_rows = [&](const Row *rows, int count, float x, float &y) {
            for (int i = 0; i < count; ++i) {
                draw_key(rows[i].glyph, x, y);
                ui_.text(style(ui_.font_medium(), 15.5f, hex(0xF4FBFF), 0), rows[i].label,
                         Rect{x + label_offset, y - 1, col_w - label_offset, 28});
                y += 48;
            }
        };
        draw_rows(rows1, 7, col1, y1);
        draw_rows(rows2, 7, col2, y2);
        ui_.rounded_rect({panel.x + 42, panel.y + panel.h - 84, panel_w - 84, 1}, 0.5f,
                         hex(0xFFFFFF, 0.07f));
        ui_.text(style(ui_.font_ui(), 11.0f, hex(0x8FB8CC, 0.8f), 0),
                 "Tip: click a city label with the mouse. Hold L3 and move the right stick to scrub the forecast.",
                 panel.x + 42, panel.y + panel.h - 64);
    } else {
        const char *lines1[] = {
            "Earth imagery — Solar System Scope (CC BY 4.0), based on NASA data.",
            "City imagery — Sentinel-2 cloudless 2025 by EOX IT Services (CC BY 4.0).",
            "Atlas — Terrain Light by EOX::Maps, data © OpenStreetMap contributors.",
            "Streets & labels — © OpenStreetMap contributors, rendered by EOX.",
            "Weather grid & point forecasts — Open-Meteo (CC BY 4.0).",
            "Live flights — adsb.lol community ADS-B network.",
            "World flight snapshot — OpenSky Network (non-commercial research).",
            "Orbital elements — CelesTrak GP data; SGP4 by CSSI / A. Holinch.",
            "Tropical systems — NASA EONET and NOAA NHC.",
            "Cities & borders — Natural Earth (public domain).",
        };
        const std::string lines2[] = {
            "Fonts — Manrope and Space Grotesk (SIL OFL 1.1).",
            "Icons — Lucide (ISC).",
            "Satellite propagation — SGP4/SDP4, public domain implementation.",
            "Map tile access — EOX::Maps public WMTS, with attribution.",
            "Nothing here is affiliated with or endorsed by Sony Interactive Entertainment.",
            "EarthRitu stores settings and a tile cache on this console only.",
            "No account, no analytics, no telemetry. Weather coordinates leave the console only",
            "when a forecast or flight scan is requested, to the public services named here.",
            "License — GPL-3.0-or-later for EarthRitu's own source.",
            std::string("Build — ") + kAppVersion + " (PPSA99060) · native PS5 homebrew.",
        };
        for (int i = 0; i < 10; ++i) {
            ui_.circle(col1 + 4, y1 + 9, 2.2f, with_alpha(kAccent, 0.75f));
            TextStyle text = style(ui_.font_ui(), 12.5f, with_alpha(hex(0xF4FBFF), 0.88f));
            text.max_width = col_w - 20;
            ui_.text(text, lines1[i], col1 + 18, y1);
            y1 += 42;
            ui_.circle(col2 + 4, y2 + 9, 2.2f, with_alpha(kAccent, 0.75f));
            text.max_width = col_w - 20;
            ui_.text(text, lines2[i], col2 + 18, y2);
            y2 += 42;
        }
    }

    draw_prompt(panel.x + 42, panel.y + panel.h - 38, "circle", "Close");
    ui_.text(style(ui_.font_ui(), 9.5f, kDim, 2), "EARTHRITU · OPEN DATA · OPEN SOURCE",
             panel.x + panel.w - 42, panel.y + panel.h - 32);
}

}  // namespace nimbus
