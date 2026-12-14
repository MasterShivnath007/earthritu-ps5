#include "app/app.hpp"

#include <algorithm>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "app/astro.hpp"
#include "app/timeutil.hpp"
#include "data/json.hpp"
#include "diag/trace.hpp"
#include "gfx/math.hpp"

namespace nimbus {

namespace {
double parse_utc(const std::string &text) {
    if (text.empty()) return 0.0;
    std::tm tm{};
    if (std::sscanf(text.c_str(), "%d-%d-%dT%d:%d:%d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday,
                    &tm.tm_hour, &tm.tm_min, &tm.tm_sec) < 3)
        return 0.0;
    return static_cast<double>(unix_from_utc(tm.tm_year, static_cast<unsigned>(tm.tm_mon),
                                             static_cast<unsigned>(tm.tm_mday),
                                             static_cast<unsigned>(tm.tm_hour),
                                             static_cast<unsigned>(tm.tm_min),
                                             static_cast<unsigned>(tm.tm_sec)));
}

const char *kCuratedCities[] = {
    "New Delhi", "Mumbai", "Bengaluru", "Tokyo", "London", "New York", "Paris", "Singapore",
    "Dubai", "Sydney", "Cape Town", "Los Angeles", "Sao Paulo", "Cairo", "Bangkok", "Seoul",
    "Istanbul", "Mexico City", "Toronto", "Berlin", "Madrid", "Rome", "Amsterdam", "Hong Kong",
};
}  // namespace

bool App::init(const AppOptions &options) {
    options_ = options;
    online_ = !options.offline;
    settings_.load(platform::data_dir());
    if (options.platform.screenshot) boot_active_ = false;
    if (options.skip_boot || !settings_.boot_animation) boot_active_ = false;
    boot_elapsed_ = 0;

    const double init_t0 = platform::monotonic_seconds();
    if (!sky_.init(platform::asset_dir())) {
        std::fprintf(stderr, "nimbus: sky init failed\n");
        return false;
    }
    if (!flare_.init(platform::asset_dir())) {
        std::fprintf(stderr, "nimbus: flare init failed\n");
        return false;
    }
    if (!earth_.init(platform::asset_dir(), platform::data_dir())) {
        std::fprintf(stderr, "nimbus: earth init failed\n");
        return false;
    }
    std::fprintf(stderr, "[boot] sky %.0f ms\n",
                 (platform::monotonic_seconds() - init_t0) * 1000.0);
    const double earth_t0 = platform::monotonic_seconds();
    if (!post_.init(platform::asset_dir())) {
        std::fprintf(stderr, "nimbus: post init failed\n");
        return false;
    }
    post_.warm_up(options_.platform.width, options_.platform.height,
                  settings_.render_scale);
    // Warm the bloom path once: the first frame that turns bloom on used to
    // spend most of a second building the driver's shader variant.
    {
        const int w = std::max(320, options.platform.width);
        const int h = std::max(240, options.platform.height);
        const int warm_w = 640, warm_h = 360;
        post_.begin(warm_w, warm_h, 1.0f);
        post_.end(true, 1.18f, 0.55f);
        (void)w;
        (void)h;
        std::fprintf(stderr, "[boot] post warm %.0f ms\n",
                     (platform::monotonic_seconds() - earth_t0) * 1000.0);
    }
    const double ui_t0 = platform::monotonic_seconds();
    // The frosted-glass pass for the screensaver.  A failure is not fatal: the
    // panel falls back to a flat translucent fill (see draw_screensaver).
    if (!glass_.init(platform::asset_dir()))
        std::fprintf(stderr, "[boot] glass init failed - flat panel fallback\n");
    glass_tried_ = true;
    if (!ui_.init(4096) || !ui_.load_fonts(platform::asset_dir())) {
        std::fprintf(stderr, "nimbus: ui init failed\n");
        return false;
    }
    // Every glyph the map labels can need, baked once at load in one batch,
    // then one hidden large UI batch: the console compiles the UI program and
    // its atlas here instead of on the first zoom's label pass.
    {
        const double prebake_t0 = platform::monotonic_seconds();
        ui_.warm_up();
        std::fprintf(stderr, "[boot] font prebake %.0f ms, %d glyphs, %d rows\n",
                     (platform::monotonic_seconds() - prebake_t0) * 1000.0,
                     ui_.glyph_count(), ui_.atlas_rows());
    }
    std::fprintf(stderr, "[boot] ui %.0f ms\n",
                 (platform::monotonic_seconds() - ui_t0) * 1000.0);
    {
        // Natural Earth derived oceans, seas, gulfs, straits, lakes, rivers and
        // islands: name, kind, lat, lon, closest and farthest altitude.  Plain
        // C stdio here: the console toolchain's libc++ locale is incomplete and
        // std::ifstream fails to link.
        std::FILE *file =
            std::fopen((platform::asset_dir() + "/waternames.tsv").c_str(), "r");
        if (file) {
            char line[512];
            std::fgets(line, sizeof(line), file);  // header
            while (std::fgets(line, sizeof(line), file)) {
                if (line[0] == '#') continue;
                char name[160] = {0};
                char kind[20] = {0};
                float lat = 0, lon = 0, min_h = 0, max_h = 0;
                if (std::sscanf(line, "%159[^\t]\t%19[^\t]\t%f\t%f\t%f\t%f", name, kind,
                                &lat, &lon, &min_h, &max_h) != 6)
                    continue;
                WaterName water;
                water.name = name;
                water.lat = lat;
                water.lon = lon;
                water.min_h = min_h;
                water.max_h = max_h;
                if (!std::strcmp(kind, "ocean")) water.kind = kWaterOcean;
                else if (!std::strcmp(kind, "gulf")) water.kind = kWaterGulf;
                else if (!std::strcmp(kind, "strait")) water.kind = kWaterStrait;
                else if (!std::strcmp(kind, "bay")) water.kind = kWaterBay;
                else if (!std::strcmp(kind, "lake")) water.kind = kWaterLake;
                else if (!std::strcmp(kind, "river")) water.kind = kWaterRiver;
                else if (!std::strcmp(kind, "island")) water.kind = kWaterIsland;
                else water.kind = kWaterSea;
                water_names_.push_back(std::move(water));
            }
            std::fclose(file);
        }
        std::fprintf(stderr, "[boot] water labels %zu\n", water_names_.size());
    }
    if (const char *page = std::getenv("NIMBUS_PAGE")) settings_page_ = std::atoi(page);
    if (const char *nav = std::getenv("NIMBUS_NAV")) {
        filter_nav_ = true;
        filter_focus_ = std::max(0, std::min(4, std::atoi(nav)));
    }
    if (image_shader_.build_from_files("image", platform::asset_dir() + "/shaders/image.vert",
                                       platform::asset_dir() + "/shaders/image.frag")) {
        logo_tex_ = gfx::load_texture(platform::asset_dir() + "/earthritu_wordmark.png", false,
                                      false);
        boot_tex_ = gfx::load_texture(platform::asset_dir() + "/earthritu_loading.jpg", false,
                                      false);
        basemap_imagery_ =
            gfx::load_texture(platform::asset_dir() + "/basemap_imagery.jpg", false, false);
        basemap_terrain_ =
            gfx::load_texture(platform::asset_dir() + "/basemap_terrain.jpg", false, false);
        layer_button_imagery_ = gfx::load_texture(
            platform::asset_dir() + "/basemap_imagery_button.png", false, false);
        layer_button_terrain_ = gfx::load_texture(
            platform::asset_dir() + "/basemap_terrain_button.png", false, false);
        support_qr_ = gfx::load_texture(platform::asset_dir() + "/support_qr.png", false, false);
        const float quad[24] = {0, 0, 0, 0, 1, 0, 1, 0, 0, 1, 0, 1,
                                1, 0, 1, 0, 1, 1, 1, 1, 0, 1, 0, 1};
        image_quad_.upload(quad, sizeof(quad), 6, GL_TRIANGLES, {2, 2});
        image_ready_ = logo_tex_.id && boot_tex_.id;
        std::fprintf(stderr, "[boot] logo %ux%u art %ux%u\n",
                     static_cast<unsigned>(logo_tex_.width),
                     static_cast<unsigned>(logo_tex_.height),
                     static_cast<unsigned>(boot_tex_.width),
                     static_cast<unsigned>(boot_tex_.height));
    }
    const double data_t0 = platform::monotonic_seconds();
    const std::string ca = platform::asset_dir() + "/cacert.pem";
    if (!hub_.init(platform::asset_dir(), platform::data_dir(), ca, &settings_)) {
        std::fprintf(stderr, "nimbus: data init failed\n");
        return false;
    }
    hub_.set_online(online_);
    std::fprintf(stderr, "[boot] data %.0f ms\n",
                 (platform::monotonic_seconds() - data_t0) * 1000.0);

    if (!options.style.empty()) {
        if (options.style == "atlas") settings_.map_style = 1;
        else if (options.style == "streets") settings_.map_style = 2;
        else if (options.style == "globe") settings_.map_style = 3;
        else settings_.map_style = 0;
    }
    if (options.layer_override != -2) settings_.weather_layer = options.layer_override;
    if (options.wind_override >= 0) settings_.wind_layer = options.wind_override != 0;
    if (options.basemap_override >= 0) settings_.basemap = options.basemap_override;
    apply_settings();

    const double start_lat = options.start_override ? options.start_lat : settings_.home_lat;
    const double start_lon = options.start_override ? options.start_lon : settings_.home_lon;
    const double altitude = options.start_altitude_km > 0 ? options.start_altitude_km * 1000.0
                                                           : 12000000.0;
    camera_.set_focus(start_lat, start_lon, altitude);
    camera_.tilt = options.start_tilt_degrees * kDeg;
    camera_.heading = options.start_heading_degrees * kDeg;
    camera_.update(1920, 1080);
    if (settings_.first_run && !options.platform.screenshot) {
        modal_ = ModalLocation;
        location_for_home_ = true;
        location_keyboard_ = false;
        location_query_.clear();
        refresh_location_results();
    }
    screen_ = static_cast<Screen>(std::max(0, std::min(3, options.screen)));
    if (screen_ == ScreenSettings) {
        settings_return_ = ScreenGlobe;
    } else {
        settings_return_ = ScreenGlobe;
    }
    if (screen_ == ScreenFlights) {
        camera_.set_focus(start_lat, start_lon, 900000.0);
        satellite_filter_ = 1;
    } else if (screen_ == ScreenSatellites) {
        camera_.set_focus(start_lat, start_lon, 12500000.0);
        satellite_filter_ = 1;
    }

    if (options.start_override) {
        double distance = 0;
        const City *city = hub_.places().nearest(start_lat, start_lon, 2.0, &distance);
        hub_.request_point(start_lat, start_lon, city ? city->name : "Selected location");
    } else {
        hub_.request_point(settings_.home_lat, settings_.home_lon, settings_.home_name);
    }
    if (options.modal == "location") {
        modal_ = ModalLocation;
        location_for_home_ = true;
        location_query_.clear();
        refresh_location_results();
    } else if (options.modal == "discover") {
        modal_ = ModalDiscover;
    } else if (options.modal == "help") {
        modal_ = ModalHelp;
    } else if (options.modal == "credits") {
        modal_ = ModalCredits;
    }
    hub_.request_weather_now();
    hub_.request_cyclones_now();
    hub_.request_flights(settings_.home_lat, settings_.home_lon, false);

    wall_time_ = options.utc.empty() ? platform::wall_seconds() : parse_utc(options.utc);
    if (wall_time_ <= 0) wall_time_ = platform::wall_seconds();
    sky_time_ = wall_time_;
    last_frame_ = platform::monotonic_seconds();
    screenshot_start_ = last_frame_;
    if (const char *search = std::getenv("NIMBUS_SEARCH")) {
        modal_ = ModalSearch;
        search_query_ = search;
        hub_.search_places(search);
    }
    // Test hook: start in the screensaver so the desktop screenshot harness
    // can capture the enter animation and the steady panel.
    if (std::getenv("NIMBUS_SAVER")) {
        saver_.enter(platform::monotonic_seconds());
        prefetch_saver_data();
        saver_fetch_at_ = platform::monotonic_seconds() + 720.0;
        saver_blur_at_ = 0.0;
        // Test hook: pretend this entry came from the idle timer, so the
        // "exit must reset idle" path is exercised by the desktop harness.
        if (std::getenv("NIMBUS_SAVER_TEST_EXIT")) {
            idle_seconds_ = static_cast<double>(std::max(1, settings_.ambient_seconds));
        }
    }
    initialized_ = true;
    std::fprintf(stderr, "[app] ready at %.3f, %.3f\n", settings_.home_lat, settings_.home_lon);
    return true;
}

void App::shutdown() {
    if (settings_dirty_) settings_.save(platform::data_dir());
    hub_.shutdown();
    earth_.release();
    sky_.release();
    post_.release();
    initialized_ = false;
}

void App::apply_settings() {
    settings_.map_style = std::max(0, std::min(3, settings_.map_style));
    settings_.weather_layer = std::max(-1, std::min(2, settings_.weather_layer));
    settings_.quality = std::max(0, std::min(2, settings_.quality));
    settings_.ambient_seconds = std::max(0, std::min(3600, settings_.ambient_seconds));
    switch (settings_.quality) {
        // Three distinct steps again: Balanced and Cinematic were both 1.0
        // after the frame-time work, so the setting did nothing between them.
        case 0: settings_.render_scale = 0.85f; break;   // Performance
        case 2: settings_.render_scale = 1.15f; break;   // Cinematic (was 1.25)
        default: settings_.render_scale = 1.0f; break;   // Balanced
    }
    online_ = !options_.offline;
    hub_.set_online(online_);
    earth_.set_style(static_cast<gfx::MapStyle>(settings_.map_style));
    earth_.set_weather_layer(settings_.weather_layer);
    earth_.set_rain_source(settings_.rain_source);
    earth_.refresh_global_cloud(platform::monotonic_seconds());
    earth_.refresh_global_rain(platform::monotonic_seconds());
    earth_.set_wind_visible(settings_.wind_layer);
    earth_.set_borders_visible(settings_.borders);
    earth_.set_clouds_visible(settings_.clouds);
    update_zoom_floor(-1.0);
}

bool App::allow_deep_zoom() const {
    // Satellite imagery with nothing drawn over it is the only view where the
    // tiles are still sharp at 100 km; every overlay would need a finer field.
    return online_ && settings_.basemap == 0 && settings_.weather_layer < 0 &&
           !settings_.wind_layer;
}

void App::update_zoom_floor(double dt) {
    if (allow_deep_zoom()) {
        camera_.set_min_height(5.0e3);
        deep_zoom_ = true;
        return;
    }
    if (deep_zoom_ && camera_.height < 1.0e6) {
        // Leaving the deep view: ease back out while the floor is still low, so
        // the camera never snaps a whole kilometre in one frame.
        camera_.set_min_height(5.0e3);
        if (dt > 0.0) camera_.height += (1.0e6 - camera_.height) * std::min(1.0, dt * 8.0);
        if (camera_.height >= 1.0e6 - 1.0) {
            camera_.height = 1.0e6;
            camera_.set_min_height(1.0e6);
            deep_zoom_ = false;
        }
        return;
    }
    camera_.set_min_height(1.0e6);
    deep_zoom_ = false;
}

void App::update(const platform::Input &raw_input, double dt) {
    platform::Input input = raw_input;
    if (!initialized_) return;
    {
        const double now_ui = platform::monotonic_seconds();
        static const double test_zoom_start = now_ui;
        const bool test_zoom_moving =
            options_.test_zoom_seconds > 0.0 &&
            (now_ui - test_zoom_start) >= options_.test_zoom_delay &&
            (now_ui - test_zoom_start) <
                options_.test_zoom_delay + options_.test_zoom_seconds;
        // Labels hide only for the controls that actually move the camera:
        // L stick (pan), R stick / L2 / R2 / wheel (zoom).  A press of any other
        // button used to hide them too, which read as "labels vanish when I
        // touch the pad".  Each group can also be told to keep the labels on.
        const bool nav_activity = std::fabs(input.lx) > 0.08f || std::fabs(input.ly) > 0.08f ||
                                  input.mouse_down || camera_.flying || test_zoom_moving;
        const bool zoom_activity = std::fabs(input.rx) > 0.08f || std::fabs(input.ry) > 0.08f ||
                                   input.l2 > 0.05f || input.r2 > 0.05f ||
                                   std::fabs(input.wheel) > 0.01f;
        const bool labels_blocked =
            (nav_activity && !settings_.labels_while_navigating) ||
            (zoom_activity && !settings_.labels_while_zooming);
        const bool interacting =
            labels_blocked || input.any_input || input.pressed ||
            input.mouse_pressed || camera_.flying || test_zoom_moving;
        if (labels_blocked) camera_still_since_ = now_ui;
        label_fade_ = static_cast<float>(
            std::clamp((now_ui - camera_still_since_ - 0.12) / 0.22, 0.0, 1.0));
        // P1 map loading pauses while the user is moving; the renderer keeps
        // the previous level, ancestors and globe up instead of uploading.
        earth_.set_view_moving(interacting);
        // Same signal, smoothed: the disc goes in a fraction of a second and
        // the halo is all but gone in motion, so a pan does not drag a bright
        // smear across the frame.  At rest both gains are exactly 1.0.
        const float step = static_cast<float>(std::min(0.1, std::max(0.0, dt))) * 6.0f;
        const float target = interacting ? 1.0f : 0.0f;
        sun_calm_ = std::clamp(sun_calm_ + (target - sun_calm_) * std::min(1.0f, step), 0.0f,
                               1.0f);
        sky_.set_sun_gain(1.0f - 0.45f * sun_calm_);
        sky_.set_halo_gain(1.0f - 0.90f * sun_calm_);
    }
    // The worker publishes a new cloud frame every hour; pick it up when it
    // changes without touching anything else.
    {
        diag::ProfileScope scope("refresh_cloud");
        earth_.refresh_global_cloud(platform::monotonic_seconds());
    }
    {
        diag::ProfileScope scope("refresh_rain");
        earth_.refresh_global_rain(platform::monotonic_seconds());
    }
    if (search_keyboard_open_) {
        std::string text;
        const platform::KeyboardState state = platform::keyboard_poll(text);
        if (state == platform::KeyboardState::Open) return;
        search_keyboard_open_ = false;
        if (state == platform::KeyboardState::Accepted && !text.empty()) {
            search_query_ = text;
            search_focus_ = 0;
            modal_ = ModalSearch;
            hub_.search_places(text);
            toast("Search: " + text);
        }
        return;
    }
    dt = std::max(0.0, std::min(0.1, dt));
    window_w_ = std::max(1, input.view_w);
    window_h_ = std::max(1, input.view_h);
    const float ui_scale = std::max(0.35f, static_cast<float>(window_h_) / 1080.0f);
    const int virtual_w = static_cast<int>(window_w_ / ui_scale + 0.5f);
    if (options_.test_zoom_seconds > 0.0) {
        static const double zoom_t0 = platform::monotonic_seconds();
        const double elapsed = platform::monotonic_seconds() - zoom_t0 - options_.test_zoom_delay;
        const double t = std::clamp(elapsed / options_.test_zoom_seconds, 0.0, 1.0);
        camera_.height = options_.test_zoom_from +
                         (options_.test_zoom_to - options_.test_zoom_from) * t;
    }
    update_zoom_floor(dt);
    camera_.update(virtual_w, 1080);

    // One highlight for the settings list, gliding between rows and panels
    // instead of jumping: the eye follows it.
    settings_flash_ = std::max(0.0f, settings_flash_ - static_cast<float>(dt) * 4.0f);
    if (screen_ == ScreenSettings) {
        const gfx::Rect target = settings_row_rect(settings_focus_);
        if (!settings_focus_ready_) {
            settings_focus_rect_[0] = target.x;
            settings_focus_rect_[1] = target.y;
            settings_focus_rect_[2] = target.w;
            settings_focus_rect_[3] = target.h;
            settings_focus_ready_ = true;
        } else {
            const float k = std::min(1.0f, static_cast<float>(dt) * 16.0f);
            settings_focus_rect_[0] += (target.x - settings_focus_rect_[0]) * k;
            settings_focus_rect_[1] += (target.y - settings_focus_rect_[1]) * k;
            settings_focus_rect_[2] += (target.w - settings_focus_rect_[2]) * k;
            settings_focus_rect_[3] += (target.h - settings_focus_rect_[3]) * k;
        }
    }

    wall_time_ = options_.utc.empty() ? platform::wall_seconds() : parse_utc(options_.utc);
    if (wall_time_ <= 0) wall_time_ = platform::wall_seconds();
    const double offset = scrubbing_ ? scrub_offset_minutes_
                                     : (settings_.live_time ? 0.0 : settings_.time_offset_minutes);
    sky_time_ = wall_time_ + offset * 60.0;
    frame_phase_ += dt;
    screen_fade_ = std::min(1.0f, screen_fade_ + static_cast<float>(dt) * 3.2f);

    if (boot_active_) {
        boot_elapsed_ += dt;
        if (boot_elapsed_ > 3.2 || options_.platform.screenshot)
            boot_active_ = false;
        if (boot_active_) {
            idle_seconds_ = 0;
            return;
        }
        // The loading artwork is 2 x 3840x2325 RGBA = 68 MB of GPU memory that
        // nothing draws once the app is live.  Give it back.
        boot_tex_.release();
        gfx::flush_deferred_deletes();
        // Leaving the loader must never land in the screensaver.
        idle_seconds_ = 0;
        hud_visible_ = true;
        ambient_ = false;
    }

    // ---- Screensaver routing ------------------------------------------------
    // First Circle press hides the interface (the exact old behaviour), the
    // second enters the screensaver.  Any input leaves it; the leaving input
    // is swallowed until everything is released plus 200 ms, and the first
    // 400 ms inside is ignored.  The state machine lives in screensaver.hpp.
    const double saver_now = platform::monotonic_seconds();
    saver_.tick(saver_now, dt);
    SaverInput saver_in;
    saver_in.pressed = input.pressed != 0;
    saver_in.held = input.buttons != 0;
    saver_in.mouse_click = input.mouse_pressed;
    const float stick_l = input.lx * input.lx + input.ly * input.ly;
    const float stick_r = input.rx * input.rx + input.ry * input.ry;
    saver_in.analog_high =
        input.l2 > SaverState::kTriggerThreshold || input.r2 > SaverState::kTriggerThreshold ||
        stick_l > SaverState::kStickThreshold * SaverState::kStickThreshold ||
        stick_r > SaverState::kStickThreshold * SaverState::kStickThreshold;

    if (const char *exit_after = std::getenv("NIMBUS_SAVER_TEST_EXIT")) {
        // Test hook: one synthetic button press after N seconds, so the desktop
        // harness can prove any input leaves the panel and it does not re-enter.
        static double injected_at = -1.0;
        static bool injected = false;
        if (injected_at < 0.0 && exit_after[0])
            injected_at = static_cast<double>(std::atof(exit_after));
        if (!injected && injected_at >= 0.0 && saver_now - screenshot_start_ > injected_at &&
            saver_.mode() == UiMode::Screensaver) {
            saver_in.pressed = true;
            saver_in.held = true;
            injected = true;
            diag::event("test: synthetic saver exit press");
        }
    }
    if (saver_.mode() != UiMode::Screensaver && modal_ == ModalNone &&
        screen_ == ScreenGlobe && !filter_nav_ && !boot_active_ &&
        (input.pressed & platform::BtnCircle)) {
        if (saver_.mode() == UiMode::Normal) {
            // The old toggle: HUD and labels off, interface still responsive.
            hud_visible_ = false;
            ambient_ = false;
            saver_.press_circle(saver_now);
        } else {
            saver_.press_circle(saver_now);
            prefetch_saver_data();
            saver_fetch_at_ = saver_now + 720.0;
            saver_blur_at_ = 0.0;
        }
        // Swallow the press: handle_globe would otherwise toggle the HUD again.
        input.pressed &= ~platform::BtnCircle;
    }
    const bool saver_was_active = saver_.mode() == UiMode::Screensaver;
    const bool saver_swallow = saver_.consume(saver_in, saver_now);
    if (saver_swallow) {
        input.buttons = 0;
        input.pressed = 0;
        input.lx = input.ly = input.rx = input.ry = 0.0f;
        input.l2 = input.r2 = 0.0f;
        input.wheel = 0.0f;
        input.mouse_down = input.mouse_pressed = input.mouse_released = false;
        input.any_input = false;
    }
    // The press that leaves the saver is swallowed, so the idle timer below
    // would otherwise still be over its threshold and re-enter the saver on the
    // very next frame - the panel flickers and no button appears to dismiss it.
    if (saver_was_active && saver_.mode() != UiMode::Screensaver) {
        idle_seconds_ = 0;
        ambient_ = false;
        hud_visible_ = true;
    }
    if (std::getenv("NIMBUS_SAVER_CYCLE_SIZE") && saver_.visible()) {
        // Crash-reporter repro harness: drive Large -> Medium -> Small while
        // the panel is up, through the same settings path the user uses.
        static double next_cycle = 0.0;
        static int cycle_index = 0;
        if (saver_now >= next_cycle) {
            next_cycle = saver_now + 0.7;
            settings_.saver_size = (cycle_index++) % 3;
            apply_settings();
            diag::eventf("test: saver size -> %d", settings_.saver_size);
        }
    }
    if (saver_.mode() == UiMode::Screensaver && saver_now >= saver_fetch_at_) {
        prefetch_saver_data();
        saver_fetch_at_ = saver_now + 720.0;   // stale-while-revalidate, 12 min
    }
    // With the interface only hidden, anything but another Circle press brings
    // it back (the original HUD toggle behaviour).  The Circle that started
    // this state is excluded so the double-press gesture still works.
    if (saver_.mode() == UiMode::LabelsHidden && input.any_input &&
        raw_input.pressed != platform::BtnCircle) {
        saver_.leave_labels();
    }

    const bool had_input = input.any_input || input.pressed || input.mouse_pressed ||
                           std::fabs(input.lx) > 0.12f || std::fabs(input.ly) > 0.12f;
    if (had_input) {
        idle_seconds_ = 0;
        if (ambient_) {
            ambient_ = false;
            hud_visible_ = true;
        }
    } else {
        idle_seconds_ += dt;
    }

    process_mouse(input);
    if (modal_ != ModalNone) {
        if (input.pressed & platform::BtnOptions) {
            modal_ = ModalNone;
        } else if (input.pressed & platform::BtnCircle) {
            if (modal_ == ModalLocation && location_keyboard_) location_keyboard_ = false;
            else if (modal_ == ModalLocation && settings_.first_run) {
                // Keep the first-run picker available rather than trapping the
                // user in a modal they cannot dismiss.
                modal_ = ModalNone;
            } else {
                modal_ = ModalNone;
            }
        } else if (modal_ == ModalSearch) {
            handle_search(input);
        } else if (modal_ == ModalLocation) {
            handle_location(input);
        } else if (modal_ == ModalDiscover) {
            handle_discover(input);
        } else {
            handle_help(input);
        }
        // Modals pause camera input, not the network: the search pane needs
        // its geocoding results while it is open.
        hub_.set_weather_wanted(settings_.weather_layer >= 0 || settings_.wind_layer);
        {
            diag::ProfileScope scope("hub_update_modal");
            hub_.update(platform::monotonic_seconds(), camera_, static_cast<int>(screen_),
                        online_, earth_);
        }
        return;
    }

    handle_global(input);
    if (quit_) return;
    if (screen_ == ScreenSettings) {
        handle_settings(input);
    } else if (screen_ == ScreenFlights) {
        handle_flights(input, dt);
    } else if (screen_ == ScreenSatellites) {
        handle_satellites(input, dt);
    } else {
        handle_globe(input, dt);
    }
    update_ambient(dt);
    // The interface is visible exactly while the mode is Normal: LabelsHidden
    // and Screensaver both draw without chrome.
    hud_visible_ = saver_.mode() == UiMode::Normal;
    if (saver_.mode() == UiMode::Screensaver) ambient_ = true;

    // Camera must be valid before data projection and rendering.
    {
        diag::ProfileScope scope("camera_update");
        camera_.update(virtual_w, 1080);
    }
    hub_.set_weather_wanted(settings_.weather_layer >= 0 || settings_.wind_layer);
    {
        diag::ProfileScope scope("hub_update");
        hub_.update(platform::monotonic_seconds(), camera_, static_cast<int>(screen_), online_,
                    earth_);
    }

    if (hub_.point().valid) {
        // Keep the point card's local time in sync with the selected location.
        if (settings_.home_utc_offset == 0 || std::fabs(hub_.point().latitude - settings_.home_lat) < 0.35)
            settings_.home_utc_offset = hub_.point().utc_offset_seconds;
    }

    // One toast per session when the GitHub probe finds a release newer than
    // this build.  The Credits panel keeps the link; this is the nudge.
    if (hub_.version_check().available && !update_notified_) {
        update_notified_ = true;
        toast("Update available: " + hub_.version_check().latest, 14.0);
    }

    if (settings_dirty_ && platform::monotonic_seconds() - last_save_ > 1.5) {
        settings_.save(platform::data_dir());
        settings_dirty_ = false;
        last_save_ = platform::monotonic_seconds();
    }
}

void App::open_search_keyboard() {
    if (platform::keyboard_open("Search EarthRitu", "City, country or place", search_query_,
                                64)) {
        search_keyboard_open_ = true;
        platform::set_rumble(0.2f, 0.25f);
    }
}

void App::handle_search(const platform::Input &input) {
    const int count = static_cast<int>(hub_.search_results().size());
    if (input.pressed & (platform::BtnCircle | platform::BtnOptions)) {
        modal_ = ModalNone;
        location_for_home_ = false;
        return;
    }
    if (input.pressed & platform::BtnTriangle) {
        open_search_keyboard();
        return;
    }
    if (input.pressed & platform::BtnSquare) {
        search_query_.clear();
        search_focus_ = 0;
        hub_.search_places("");
        return;
    }
    if (input.pressed & (platform::BtnUp | platform::BtnDown)) {
        const int step = (input.pressed & platform::BtnDown) ? 1 : -1;
        search_focus_ = (search_focus_ + step + count + 1) % (count + 1);
        return;
    }
    if (input.pressed & platform::BtnCross) {
        if (search_focus_ == 0) {
            open_search_keyboard();
            return;
        }
        const int index = search_focus_ - 1;
        if (index >= 0 && index < count) {
            const SearchPlace &place = hub_.search_results()[index];
            if (location_for_home_) {
                City home;
                home.name = place.name;
                home.country = place.country;
                home.lat = static_cast<float>(place.lat);
                home.lon = static_cast<float>(place.lon);
                select_home(home);
                location_for_home_ = false;
                modal_ = ModalNone;
                toast("Home location · " + place.name);
                return;
            }
            fly_to(place.lat, place.lon, 280.0, 0.0, 3.2);
            hub_.request_point(place.lat, place.lon, place.name);
            toast(place.name + (place.country.empty() ? "" : " · " + place.country));
            modal_ = ModalNone;
            platform::set_rumble(0.3f, 0.4f);
        }
    }
}

void App::handle_global(const platform::Input &input) {
    // Options opens Settings, as it did before.  The controller hints live in
    // that screen's footer and nowhere else.
    if (input.pressed & platform::BtnOptions) {
        if (screen_ == ScreenSettings) {
            screen_ = settings_return_;
        } else {
            settings_return_ = screen_;
            screen_ = ScreenSettings;
            settings_focus_ = 0;
        }
        screen_fade_ = 0;
        return;
    }
    if (input.pressed & platform::BtnTouchpad) reset_view(true);
    if ((input.pressed & platform::BtnTriangle) && screen_ == ScreenGlobe) {
        ambient_ = false;
        hud_visible_ = true;
        modal_ = ModalSearch;
        search_query_.clear();
        search_focus_ = 0;
        hub_.search_places("");
        open_search_keyboard();
    }
    if (screen_ != ScreenSettings && modal_ == ModalNone) {
    }
    if (input.pressed & platform::BtnR3) {
        const Destination *destination = hub_.places().random_destination(random_seed_++);
        if (destination) {
            screen_ = ScreenGlobe;
            fly_to(destination->lat, destination->lon, 2.2, 58.0, 5.2);
            hub_.request_point(destination->lat, destination->lon, destination->name);
            toast(std::string("Flying to ") + destination->name);
        }
    }
}

void App::switch_screen(int screen) {
    if (screen < 0 || screen > 3) return;
    if (screen == static_cast<int>(screen_)) return;
    screen_ = static_cast<Screen>(screen);
    screen_fade_ = 0;
    label_rects_.clear();
    if (screen_ == ScreenFlights) {
        flight_focus_ = 0;
        flight_scroll_ = 0;
        flight_world_ = false;
        const double altitude = 900000.0;
        camera_.set_focus(settings_.home_lat, settings_.home_lon, altitude);
        camera_.tilt = 0;
        hub_.request_flights(settings_.home_lat, settings_.home_lon, false);
        toast("Live airspace around home");
    } else if (screen_ == ScreenSatellites) {
        satellite_focus_ = 0;
        satellite_scroll_ = 0;
        satellite_filter_ = 1;
        camera_.set_focus(settings_.home_lat, settings_.home_lon, 12500000.0);
        camera_.tilt = 0;
        toast("Orbital traffic — D-pad selects");
    } else if (screen_ == ScreenGlobe) {
        toast("Live Earth");
    } else if (screen_ == ScreenSettings) {
        settings_return_ = ScreenGlobe;
        settings_focus_ = 0;
    }
}

void App::update_ambient(double dt) {
    (void)dt;
    if (settings_.ambient_seconds <= 0) return;
    if (modal_ != ModalNone || screen_ == ScreenSettings) return;
    if (saver_.mode() == UiMode::Screensaver) return;
    if (idle_seconds_ > static_cast<double>(settings_.ambient_seconds)) {
        // The idle timer opens the same screensaver the second Circle press
        // opens; leaving it restores the interface exactly as it was.
        saver_.enter(platform::monotonic_seconds());
        prefetch_saver_data();
        saver_fetch_at_ = platform::monotonic_seconds() + 720.0;
        saver_blur_at_ = 0.0;
        ambient_ = true;
    }
}

void App::reset_view(bool home) {
    const double lat = home ? settings_.home_lat : camera_.lat;
    const double lon = home ? settings_.home_lon : camera_.lon;
    camera_.fly_to(lat, lon, 12000000.0, 0.0, 2.8);
    if (home) {
        screen_ = ScreenGlobe;
        hub_.request_point(settings_.home_lat, settings_.home_lon, settings_.home_name);
    }
    toast(home ? "Returning home" : "Orbit restored");
}

void App::fly_to(double lat, double lon, double altitude_km, double tilt_degrees, double duration) {
    camera_.fly_to(lat, lon, std::max(0.03, altitude_km) * 1000.0, tilt_degrees * kDeg, duration);
}

void App::focus_city(const City &city, bool inspect) {
    const bool satellite = settings_.map_style == 0;
    const double altitude = inspect ? (satellite ? 18.0 : 2.4) : 7.0;
    const double tilt = 0.0;
    fly_to(city.lat, city.lon, altitude, tilt, inspect ? 4.4 : 3.2);
    hub_.request_point(city.lat, city.lon, city.name);
    screen_ = ScreenGlobe;
    toast(city.name + ", " + city.country);
}

void App::select_home(const City &city) {
    settings_.home_name = city.name;
    settings_.home_country = city.country;
    settings_.home_lat = city.lat;
    settings_.home_lon = city.lon;
    settings_.first_run = false;
    settings_dirty_ = true;
    hub_.set_home(city.lat, city.lon);
    hub_.request_point(city.lat, city.lon, city.name);
    modal_ = ModalNone;
    screen_ = ScreenGlobe;
    fly_to(city.lat, city.lon, 9000.0, 0.0, 3.6);
    toast("Home set to " + city.name);
    apply_settings();
}

void App::save_settings() {
    settings_.save(platform::data_dir());
    settings_dirty_ = false;
}

void App::toast(const std::string &message, double seconds) {
    toast_text_ = message;
    toast_until_ = platform::monotonic_seconds() + seconds;
}

void App::handle_globe(const platform::Input &input, double dt) {
    if (input.any_input) {
        // no-op: idle bookkeeping already happened
    }
    const bool surface = camera_.height < 260000.0;
    if (std::fabs(input.lx) > 0.1f || std::fabs(input.ly) > 0.1f) {
        camera_.pan_pixels(-input.lx * 680.0f * dt, -input.ly * 680.0f * dt);
    }
    if (surface) {
        if (std::fabs(input.rx) > 0.1f) {
            camera_.heading += input.rx * dt * 0.9;
            camera_.heading = std::fmod(camera_.heading, 6.2831853f);
        }
        if (std::fabs(input.ry) > 0.1f) {
            // Surface views stay north-up; the orbital view owns the drama.
        }
    } else if (std::fabs(input.rx) > 0.1f || std::fabs(input.ry) > 0.1f) {
        camera_.pan_pixels(-input.rx * 1100.0f * dt, -input.ry * 1100.0f * dt);
    }
    const float zoom = std::max(0.0f, input.r2) - std::max(0.0f, input.l2);
    if (std::fabs(zoom) > 0.04f) {
        camera_.zoom_by(std::exp(-static_cast<double>(zoom) * dt * 2.4));
        if (input.has_gamepad) platform::set_rumble(0.0f, 0.06f + std::fabs(zoom) * 0.10f);
    }
    if (input.wheel != 0) camera_.zoom_by(std::pow(0.84, input.wheel));
    if (input.mouse_down) {
        if (!mouse_drag_started_) {
            mouse_drag_started_ = true;
            drag_x_ = input.mouse_x;
            drag_y_ = input.mouse_y;
        }
        camera_.pan_pixels((input.mouse_x - drag_x_) * 1.6f,
                           (input.mouse_y - drag_y_) * 1.6f);
        drag_x_ = input.mouse_x;
        drag_y_ = input.mouse_y;
    } else {
        mouse_drag_started_ = false;
    }
    if (input.key_left) camera_.pan_pixels(-620.0f * dt, 0);
    if (input.key_right) camera_.pan_pixels(620.0f * dt, 0);
    if (input.key_up) camera_.pan_pixels(0, -620.0f * dt);
    if (input.key_down) camera_.pan_pixels(0, 620.0f * dt);

    // The temperature layer owns the terrain basemap: while it is on, the map
    // switch (rail entry, D-pad left/right and the HUD button) is closed.
    // Pressure is a terrain-map filter like temperature and rain: the map is
    // fixed and its button leaves the rail.
    const bool map_locked = settings_.weather_layer == 0 || settings_.weather_layer == 1 ||
                            settings_.weather_layer == 2;
    const int rail_count = map_locked ? 5 : 6;  // 3 filters, wind, [map], search
    if (input.pressed & (platform::BtnUp | platform::BtnDown)) {
        const int step = (input.pressed & platform::BtnDown) ? 1 : rail_count - 1;
        if (!filter_nav_) {
            filter_nav_ = true;
            filter_focus_ = settings_.weather_layer >= 0 ? settings_.weather_layer : 0;
        } else {
            filter_focus_ = (filter_focus_ + step) % rail_count;
        }
    }
    // Each source has its own button, so there is no toggle to get lost in:
    // L1 is the satellite (observed) rain, R2 the forecast.  The edge is taken
    // from the held mask here rather than from input.pressed: the platform
    // table does not report L1/R2 after the first frame of a press, which is
    // why the switch only worked once per launch.
    static uint32_t prev_buttons = 0;
    const uint32_t switch_edge = input.buttons & ~prev_buttons;
    prev_buttons = input.buttons;
    const uint32_t rain_press = switch_edge | input.pressed;
    if (settings_.weather_layer == 1 && (rain_press & platform::BtnL1) &&
        settings_.rain_source != 0) {
        settings_.rain_source = 0;
        settings_dirty_ = true;
        apply_settings();
        toast("Rain: satellite (observed)");
    }
    // R2 is the analog trigger on a DualSense (it is the zoom axis), so the
    // forecast button has to be R1.  Both are accepted in case of a pad that
    // reports the trigger as a button.
    if (settings_.weather_layer == 1 &&
        (rain_press & (platform::BtnR1 | platform::BtnR2)) &&
        settings_.rain_source != 1) {
        settings_.rain_source = 1;
        settings_dirty_ = true;
        apply_settings();
        toast("Rain: model forecast");
    }
    if (!map_locked && settings_.weather_layer != 1 &&
        (input.pressed & (platform::BtnLeft | platform::BtnRight))) {
        settings_.basemap = (settings_.basemap + 1) % 2;
        settings_dirty_ = true;
        apply_settings();
        toast(basemap_name(settings_.basemap));
    }
    if (input.pressed & platform::BtnSquare) {
        settings_.wind_layer = !settings_.wind_layer;
        settings_dirty_ = true;
        apply_settings();
        toast(settings_.wind_layer ? "Wind streamlines on" : "Wind streamlines off");
    }
    if (input.pressed & platform::BtnCross) {
        if (filter_nav_) {
            if (filter_focus_ < 3) {
                settings_.weather_layer =
                    settings_.weather_layer == filter_focus_ ? -1 : filter_focus_;
                if (settings_.weather_layer >= 0) {
                    hub_.request_weather_now();
                    // Temperature belongs on the terrain map; rainfall belongs
                    // on the imagery, where the dark ground lets it glow.
                    settings_.basemap = settings_.weather_layer == 0 ? 1 : 0;
                    settings_dirty_ = true;
                    apply_settings();
                }
                toast(settings_.weather_layer >= 0 && !hub_.grid().valid
                          ? "Weather data syncing — layer will appear shortly"
                          : layer_name(settings_.weather_layer));
            } else if (filter_focus_ == 3) {
                settings_.wind_layer = !settings_.wind_layer;
                toast(settings_.wind_layer && !hub_.grid().valid
                          ? "Weather data syncing — wind will appear shortly"
                          : (settings_.wind_layer ? "Wind on" : "Wind off"));
            } else if (filter_focus_ == 4 && !map_locked) {
                settings_.basemap = (settings_.basemap + 1) % 2;
                toast(basemap_name(settings_.basemap));
            } else {
                filter_nav_ = false;
                ambient_ = false;
                hud_visible_ = true;
                modal_ = ModalSearch;
                search_query_.clear();
                search_focus_ = 0;
                hub_.search_places("");
                open_search_keyboard();
                return;
            }
            settings_dirty_ = true;
            apply_settings();
            filter_nav_ = false;
            platform::set_rumble(0.2f, 0.25f);
            return;
        }
        const City *city = nearest_city_to_center(camera_.height > 1500000.0 ? 8.0 : 2.2);
        if (city) {
            focus_city(*city, true);
            platform::set_rumble(0.25f, 0.35f);
        } else {
            toast("No city under the reticle — drag the globe");
        }
    }
    if ((input.pressed & platform::BtnCircle) && filter_nav_) filter_nav_ = false;
    if (input.buttons & platform::BtnL3) {
        if (!scrubbing_) {
            scrubbing_ = true;
            scrub_offset_minutes_ = 0;
        }
        scrub_offset_minutes_ += input.rx * dt * 240.0f;
        scrub_offset_minutes_ = clamp(scrub_offset_minutes_, -720.0, 720.0);
    } else if (scrubbing_) {
        scrubbing_ = false;
        scrub_offset_minutes_ = 0;
        toast("Live time restored");
    }

    if (settings_.auto_rotate && idle_seconds_ > 6.0 && !camera_.flying && !ambient_ &&
        camera_.orbit_mode) {
        camera_.lon = wrap_longitude(camera_.lon + dt * 0.45);
    } else if (settings_.auto_rotate && ambient_ && camera_.orbit_mode) {
        camera_.lon = wrap_longitude(camera_.lon + dt * 0.22);
    }
    camera_.fly_update(dt);
}

const City *App::nearest_city_to_center(double max_degrees, double *distance) const {
    return hub_.places().nearest(camera_.lat, camera_.lon, max_degrees, distance);
}

const City *App::nearest_city_to_screen(float x, float y, double max_pixels) const {
    const double half_lat = std::max(0.4, camera_.height / kEarthRadius / kDeg * 3.0);
    const double half_lon = half_lat / std::max(0.2, std::cos(camera_.lat * kDeg)) *
                            static_cast<double>(camera_.viewport_w) / camera_.viewport_h;
    const auto candidates = hub_.places().label_cities(camera_.lat, camera_.lon, half_lat, half_lon,
                                                       30, 0);
    const City *best = nullptr;
    double best_distance = max_pixels * max_pixels;
    for (const City *city : candidates) {
        const Vec3 point = latlon_to_unit(city->lat, city->lon) * static_cast<float>(kEarthRadius);
        if (!camera_.visible(point)) continue;
        float sx = 0, sy = 0;
        if (!camera_.project(point, sx, sy)) continue;
        const double dx = sx - x, dy = sy - y;
        const double distance = dx * dx + dy * dy;
        if (distance < best_distance) {
            best_distance = distance;
            best = city;
        }
    }
    return best;
}

std::string App::temperature(double value, bool with_unit) const {
    char buffer[32];
    if (settings_.celsius) {
        std::snprintf(buffer, sizeof(buffer), "%.0f%s", value, with_unit ? "°C" : "");
    } else {
        std::snprintf(buffer, sizeof(buffer), "%.0f%s", value * 9.0 / 5.0 + 32.0,
                      with_unit ? "°F" : "");
    }
    return buffer;
}

std::string App::wind_speed(double meters_per_second) const {
    char buffer[40];
    if (settings_.wind_kmh) {
        std::snprintf(buffer, sizeof(buffer), "%.0f km/h", meters_per_second * 3.6);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%.0f mph", meters_per_second * 2.237);
    }
    return buffer;
}

std::string App::distance_string(double km) const {
    char buffer[40];
    if (settings_.distance_km) {
        if (km < 10.0) std::snprintf(buffer, sizeof(buffer), "%.1f km", km);
        else std::snprintf(buffer, sizeof(buffer), "%.0f km", km);
    } else {
        if (km < 10.0) std::snprintf(buffer, sizeof(buffer), "%.1f mi", km * 0.621371);
        else std::snprintf(buffer, sizeof(buffer), "%.0f mi", km * 0.621371);
    }
    return buffer;
}

std::string App::pressure_string(double hpa) const {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.0f hPa", hpa);
    return buffer;
}

std::string App::time_string(double unix_time, bool with_utc_offset) const {
    return format_local(unix_time, with_utc_offset ? settings_.home_utc_offset : 0,
                        settings_.clock_24h);
}

std::string App::number(double value, int decimals) const {
    char buffer[40];
    std::snprintf(buffer, sizeof(buffer), "%.*f", decimals, value);
    return buffer;
}

std::string App::ellipsize(int font, float size, const std::string &text, float width) const {
    if (ui_.text_width(font, size, text) <= width) return text;
    std::string result = text;
    while (!result.empty() && ui_.text_width(font, size, result + "…") > width) result.pop_back();
    return result + "…";
}

std::string App::latlon_string(double lat, double lon) const {
    char buffer[48];
    std::snprintf(buffer, sizeof(buffer), "%.2f°%c  %.2f°%c", std::fabs(lat), lat >= 0 ? 'N' : 'S',
                  std::fabs(lon), lon >= 0 ? 'E' : 'W');
    return buffer;
}

std::string App::layer_name(int layer) const {
    switch (layer) {
        case 0: return "Temperature";
        case 1: return "Rainfall";
        case 2: return "Pressure";
        default: return "Weather off";
    }
}

std::string App::basemap_name(int basemap) const {
    return basemap == 1 ? "Esri Terrain" : "Esri Imagery";
}

std::string App::map_style_name(int style) const {
    switch (style) {
        case 0: return "Satellite";
        case 1: return "Atlas";
        case 2: return "Streets";
        case 3: return "Globe";
        default: return "Globe";
    }
}

std::string App::current_clock() const {
    return time_string(wall_time_, true);
}

void App::handle_flights(const platform::Input &input, double dt) {
    if (std::fabs(input.lx) > 0.1f || std::fabs(input.ly) > 0.1f)
        camera_.pan_pixels(-input.lx * 680.0f * static_cast<float>(dt),
                           -input.ly * 680.0f * static_cast<float>(dt));
    const float zoom = std::max(0.0f, input.r2) - std::max(0.0f, input.l2);
    if (std::fabs(zoom) > 0.04f)
        camera_.zoom_by(std::exp(-static_cast<double>(zoom) * dt * 2.4));
    if (input.wheel != 0) camera_.zoom_by(std::pow(0.84, input.wheel));
    if (input.mouse_down) {
        if (!mouse_drag_started_) {
            mouse_drag_started_ = true;
            drag_x_ = input.mouse_x;
            drag_y_ = input.mouse_y;
        }
        camera_.pan_pixels((input.mouse_x - drag_x_) * 1.6f, (input.mouse_y - drag_y_) * 1.6f);
        drag_x_ = input.mouse_x;
        drag_y_ = input.mouse_y;
    } else {
        mouse_drag_started_ = false;
    }
    if (input.pressed & platform::BtnUp) {
        --flight_focus_;
        if (flight_focus_ < 0) flight_focus_ = std::max(0, static_cast<int>(hub_.flights().size()) - 1);
    }
    if (input.pressed & platform::BtnDown) {
        ++flight_focus_;
        if (flight_focus_ >= static_cast<int>(hub_.flights().size())) flight_focus_ = 0;
    }
    if (input.pressed & platform::BtnSquare) {
        flight_world_ = !flight_world_;
        flight_focus_ = 0;
        camera_.set_focus(settings_.home_lat, settings_.home_lon,
                          flight_world_ ? 12000000.0 : 900000.0);
        hub_.request_flights(settings_.home_lat, settings_.home_lon, flight_world_);
        toast(flight_world_ ? "World snapshot — every 10 minutes" : "Local radar — every 30 seconds");
    }
    if (input.pressed & platform::BtnR1) {
        hub_.request_flights(camera_.lat, camera_.lon, flight_world_);
        toast("Scanning airspace");
    }
    if (input.pressed & platform::BtnCross && !hub_.flights().empty()) {
        const Aircraft &aircraft = hub_.flights()[flight_focus_ % hub_.flights().size()];
        fly_to(aircraft.lat, aircraft.lon, 160.0, 35.0, 3.2);
        toast(aircraft.callsign.empty() ? "Aircraft" : aircraft.callsign);
    }
    if (input.pressed & platform::BtnCircle) switch_screen(ScreenGlobe);
    if (input.pressed & platform::BtnTriangle) {
        settings_.show_orbits = !settings_.show_orbits;
        settings_dirty_ = true;
        toast(settings_.show_orbits ? "Trails shown" : "Trails hidden");
    }
    camera_.fly_update(dt);
}

std::vector<int> App::filtered_satellites() const {
    std::vector<int> indices;
    const auto &all = hub_.satellites();
    const std::string filter = active_satellite_category();
    for (size_t i = 0; i < all.size(); ++i) {
        if (!all[i].has_tle) continue;
        if (filter == "Overhead" && !all[i].overhead) continue;
        if (filter != "All" && filter != "Overhead" && all[i].category != filter) continue;
        indices.push_back(static_cast<int>(i));
    }
    return indices;
}

std::string App::active_satellite_category() const {
    switch (satellite_filter_) {
        case 0: return "Overhead";
        case 1: return "Station";
        case 2: return "Weather";
        case 3: return "Navigation";
        case 4: return "Science";
        default: return "All";
    }
}

const Satellite *App::selected_satellite() const {
    const auto indices = filtered_satellites();
    if (indices.empty()) return nullptr;
    const int index = indices[std::max(0, std::min(static_cast<int>(indices.size()) - 1, satellite_focus_))];
    return &hub_.satellites()[index];
}

void App::handle_satellites(const platform::Input &input, double dt) {
    if (std::fabs(input.lx) > 0.1f) camera_.pan_pixels(-input.lx * 680.0f * static_cast<float>(dt), 0);
    if (std::fabs(input.ly) > 0.1f)
        camera_.pan_pixels(0, -input.ly * 680.0f * static_cast<float>(dt));
    const float zoom = std::max(0.0f, input.r2) - std::max(0.0f, input.l2);
    if (std::fabs(zoom) > 0.04f)
        camera_.zoom_by(std::exp(-static_cast<double>(zoom) * dt * 2.1));
    if (input.wheel != 0) camera_.zoom_by(std::pow(0.84, input.wheel));
    const auto indices = filtered_satellites();
    if (input.pressed & platform::BtnUp) {
        --satellite_focus_;
        if (satellite_focus_ < 0) satellite_focus_ = std::max(0, static_cast<int>(indices.size()) - 1);
    }
    if (input.pressed & platform::BtnDown) {
        ++satellite_focus_;
        if (satellite_focus_ >= static_cast<int>(indices.size())) satellite_focus_ = 0;
    }
    if (input.pressed & platform::BtnLeft) {
        satellite_filter_ = (satellite_filter_ + 5) % 6;
        satellite_focus_ = 0;
        toast("Filter: " + active_satellite_category());
    }
    if (input.pressed & platform::BtnRight) {
        satellite_filter_ = (satellite_filter_ + 1) % 6;
        satellite_focus_ = 0;
        toast("Filter: " + active_satellite_category());
    }
    if (!indices.empty()) hub_.select_satellite(indices[std::min<int>(satellite_focus_, indices.size() - 1)]);
    if (input.pressed & platform::BtnTriangle) {
        settings_.show_orbits = !settings_.show_orbits;
        settings_dirty_ = true;
        toast(settings_.show_orbits ? "Orbit shown" : "Orbit hidden");
    }
    if (input.pressed & platform::BtnCross) {
        const Satellite *sat = selected_satellite();
        if (sat) {
            const double altitude = std::max(8000.0, std::min(45000.0, sat->altitude_km * 2.2));
            fly_to(sat->lat, sat->lon, altitude, 12.0, 3.0);
            toast(sat->name);
        }
    }
    if (input.pressed & platform::BtnSquare) {
        hub_.refresh_satellites(platform::monotonic_seconds());
        toast("Orbital elements refreshed");
    }
    if (input.pressed & platform::BtnCircle) switch_screen(ScreenGlobe);
    camera_.fly_update(dt);
}

void App::handle_help(const platform::Input &input) {
    if (input.pressed & (platform::BtnCircle | platform::BtnCross | platform::BtnOptions)) {
        modal_ = ModalNone;
    }
}

void App::process_mouse(const platform::Input &input) {
    if (!input.mouse_pressed) return;
    for (auto it = hits_.rbegin(); it != hits_.rend(); ++it) {
        if (it->rect.contains(input.mouse_x, input.mouse_y)) {
            if (it->action) it->action();
            return;
        }
    }
}

void App::add_hit(const gfx::Rect &rect, std::function<void()> action) {
    hits_.push_back({rect, std::move(action)});
}

void App::refresh_location_results() {
    location_results_.clear();
    if (location_query_.empty()) {
        for (const char *name : kCuratedCities) {
            auto found = hub_.places().search(name, 1);
            if (!found.empty()) {
                bool duplicate = false;
                for (const City *city : location_results_) {
                    if (city == found[0]) duplicate = true;
                }
                if (!duplicate) location_results_.push_back(found[0]);
            }
        }
    } else {
        location_results_ = hub_.places().search(location_query_, 12);
    }
    location_focus_ = std::max(0, std::min(location_focus_,
                                          static_cast<int>(location_results_.size()) - 1));
}

void App::on_keyboard_character(char32_t codepoint) {
    if (codepoint < 32 || codepoint > 126) return;
    if (location_query_.size() >= 40) return;
    location_query_.push_back(static_cast<char>(codepoint));
    refresh_location_results();
}

void App::handle_location(const platform::Input &input) {
    if (input.text_input) {
        on_keyboard_character(static_cast<char32_t>(input.text.empty() ? 0 : input.text[0]));
        for (size_t i = 1; i < input.text.size(); ++i)
            on_keyboard_character(static_cast<unsigned char>(input.text[i]));
    }
    if (input.backspace && !location_query_.empty()) {
        location_query_.pop_back();
        refresh_location_results();
    }
    if (input.enter && !location_results_.empty()) {
        const City *city = location_results_[std::min<int>(location_focus_, location_results_.size() - 1)];
        if (location_for_home_) select_home(*city);
        else focus_city(*city, true);
        return;
    }
    if (location_keyboard_) {
        const char *keys[] = {
            "1234567890", "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM<>_",
        };
        const int rows = 4;
        const int cols = 10;
        if (input.pressed & platform::BtnLeft) keyboard_x_ = (keyboard_x_ + cols - 1) % cols;
        if (input.pressed & platform::BtnRight) keyboard_x_ = (keyboard_x_ + 1) % cols;
        if (input.pressed & platform::BtnUp) keyboard_y_ = (keyboard_y_ + rows - 1) % rows;
        if (input.pressed & platform::BtnDown) keyboard_y_ = (keyboard_y_ + 1) % rows;
        if (input.pressed & platform::BtnCross) {
            const char key = keys[std::min(keyboard_y_, rows - 1)][std::min(keyboard_x_, cols - 1)];
            if (key == '<') {
                if (!location_query_.empty()) location_query_.pop_back();
                refresh_location_results();
            } else if (key == '>') {
                location_keyboard_ = false;
            } else if (key == '_') {
                location_query_.push_back(' ');
                refresh_location_results();
            } else if (key != ' ') {
                on_keyboard_character(static_cast<unsigned char>(key));
            }
        }
        if (input.pressed & platform::BtnSquare) {
            if (!location_query_.empty()) {
                location_query_.pop_back();
                refresh_location_results();
            }
        }
        if (input.pressed & platform::BtnTriangle) location_keyboard_ = false;
        return;
    }
    if (input.pressed & platform::BtnUp) {
        location_focus_ = std::max(0, location_focus_ - 1);
    }
    if (input.pressed & platform::BtnDown) {
        location_focus_ = std::min(static_cast<int>(location_results_.size()) - 1, location_focus_ + 1);
    }
    if (input.pressed & platform::BtnCross && !location_results_.empty()) {
        const City *city = location_results_[location_focus_];
        if (location_for_home_) select_home(*city);
        else {
            focus_city(*city, true);
            modal_ = ModalNone;
        }
        return;
    }
    if (input.pressed & platform::BtnSquare) {
        location_keyboard_ = true;
        return;
    }
    if (input.pressed & platform::BtnTriangle) {
        modal_ = ModalNone;
        settings_.first_run = false;
        settings_dirty_ = true;
        return;
    }
}

void App::handle_discover(const platform::Input &input) {
    const int columns = 3;
    const auto &destinations = hub_.places().destinations();
    if (input.pressed & platform::BtnLeft) discover_focus_ = std::max(0, discover_focus_ - 1);
    if (input.pressed & platform::BtnRight)
        discover_focus_ = std::min(static_cast<int>(destinations.size()) - 1, discover_focus_ + 1);
    if (input.pressed & platform::BtnUp)
        discover_focus_ = std::max(0, discover_focus_ - columns);
    if (input.pressed & platform::BtnDown)
        discover_focus_ = std::min(static_cast<int>(destinations.size()) - 1, discover_focus_ + columns);
    if (input.pressed & platform::BtnL1) {
        discover_focus_ = std::max(0, discover_focus_ - 6);
    }
    if (input.pressed & platform::BtnR1) {
        discover_focus_ = std::min(static_cast<int>(destinations.size()) - 1, discover_focus_ + 6);
    }
    if (input.pressed & platform::BtnSquare) {
        discover_focus_ = static_cast<int>(random_seed_++ % destinations.size());
    }
    if (input.pressed & platform::BtnCross && !destinations.empty()) {
        const Destination &destination = destinations[discover_focus_];
        modal_ = ModalNone;
        screen_ = ScreenGlobe;
        fly_to(destination.lat, destination.lon, 2.2, 58.0, 5.0);
        hub_.request_point(destination.lat, destination.lon, destination.name);
        toast(std::string("Diving into ") + destination.name);
    }
    if (input.pressed & platform::BtnTriangle) modal_ = ModalNone;
}

void App::handle_settings(const platform::Input &input) {
    // 12 rows per page (the list scrolls).  Keep this in sync with
    // screens_settings.cpp.
    constexpr int kRowsPerPage = 12;
    if (input.pressed & platform::BtnL1) {
        settings_page_ = (settings_page_ + 2) % 3;
        settings_focus_ = settings_page_ * kRowsPerPage;
        settings_scroll_ = 0;
    }
    if (input.pressed & platform::BtnR1) {
        settings_page_ = (settings_page_ + 1) % 3;
        settings_focus_ = settings_page_ * kRowsPerPage;
        settings_scroll_ = 0;
    }
    if (settings_page_ >= 2) return;
    if (input.pressed & platform::BtnUp) {
        const int local = (settings_focus_ % kRowsPerPage + kRowsPerPage - 1) % kRowsPerPage;
        settings_focus_ = std::min(settings_page_ * kRowsPerPage + local,
                                   static_cast<int>(SetCount) - 1);
    }
    if (input.pressed & platform::BtnDown) {
        const int local = (settings_focus_ % kRowsPerPage + 1) % kRowsPerPage;
        settings_focus_ = std::min(settings_page_ * kRowsPerPage + local,
                                   static_cast<int>(SetCount) - 1);
    }
    if (input.pressed & platform::BtnLeft) cycle_setting(static_cast<SettingId>(settings_focus_), -1);
    if (input.pressed & platform::BtnRight) cycle_setting(static_cast<SettingId>(settings_focus_), 1);
    if (input.pressed & platform::BtnCross) activate_setting(static_cast<SettingId>(settings_focus_));
    if (input.pressed & platform::BtnCircle) screen_ = settings_return_;
    if (input.pressed & platform::BtnTriangle) {
        modal_ = ModalHelp;
    }
}

void App::cycle_setting(SettingId id, int direction) {
    switch (id) {
        case SetStyle:
            settings_.basemap = (settings_.basemap + direction + 2) % 2;
            break;
        case SetTemp: settings_.celsius = !settings_.celsius; break;
        case SetWindUnit: settings_.wind_kmh = !settings_.wind_kmh; break;
        case SetDistance: settings_.distance_km = !settings_.distance_km; break;
        case SetClock: settings_.clock_24h = !settings_.clock_24h; break;
        case SetLayerDefault:
            settings_.weather_layer = std::max(-1, std::min(2, settings_.weather_layer + direction));
            if (settings_.weather_layer >= 0) {
                hub_.request_weather_now();
                settings_.basemap = 1;
                settings_dirty_ = true;
                apply_settings();
            }
            break;
        case SetWindOverlay: settings_.wind_layer = !settings_.wind_layer; break;
        case SetBorders: settings_.borders = !settings_.borders; break;
        case SetClouds: settings_.clouds = !settings_.clouds; break;
        case SetLabels: settings_.labels = !settings_.labels; break;
        case SetLabelsNavigating:
            settings_.labels_while_navigating = !settings_.labels_while_navigating;
            break;
        case SetLabelsZooming:
            settings_.labels_while_zooming = !settings_.labels_while_zooming;
            break;
        case SetAutoRotate: settings_.auto_rotate = !settings_.auto_rotate; break;
        case SetAmbient: {
            static const int values[] = {0, 5, 15, 30, 60, 180, 300};
            constexpr int count = static_cast<int>(sizeof(values) / sizeof(values[0]));
            int index = 0;
            for (int i = 0; i < count; ++i)
                if (values[i] == settings_.ambient_seconds) index = i;
            index = (index + direction + count) % count;
            settings_.ambient_seconds = values[index];
            toast(settings_.ambient_seconds ? "Screensaver after " + std::to_string(settings_.ambient_seconds) + " s"
                                            : std::string("Screensaver off"));
            break;
        }
        case SetSaverSize:
            settings_.saver_size = (settings_.saver_size + direction + 3) % 3;
            toast(settings_.saver_size == 0 ? "Screensaver size: Large"
                 : settings_.saver_size == 1 ? "Screensaver size: Medium"
                                             : "Screensaver size: Small");
            break;
        case SetSaverShowLabels:
            settings_.saver_show_labels = !settings_.saver_show_labels;
            toast(settings_.saver_show_labels ? "Screensaver labels: On" : "Screensaver labels: Off");
            break;
        case SetBloom: settings_.bloom = !settings_.bloom; break;
        case SetQuality: settings_.quality = std::max(0, std::min(2, settings_.quality + direction)); break;
        case SetFps: settings_.show_fps = !settings_.show_fps; break;
        case SetDataSaver: settings_.data_saver = settings_.data_saver ? 0 : 1; break;
        default: break;
    }
    settings_dirty_ = true;
    settings_flash_ = 1.0f;
    apply_settings();
}

void App::activate_setting(SettingId id) {
    switch (id) {
        case SetHome:
            location_for_home_ = true;
            location_keyboard_ = false;
            modal_ = ModalSearch;
            search_query_.clear();
            search_focus_ = 0;
            hub_.search_places("");
            open_search_keyboard();
            break;
        case SetTemp:
        case SetWindUnit:
        case SetDistance:
        case SetClock:
        case SetStyle:
        case SetLayerDefault:
        case SetWindOverlay:
        case SetBorders:
        case SetClouds:
        case SetLabels:
        case SetAutoRotate:
        case SetAmbient:
        case SetSaverSize:
        case SetSaverShowLabels:
        case SetBloom:
        case SetQuality:
        case SetFps:
        case SetDataSaver:
            cycle_setting(id, 1);
            break;
        case SetRefresh:
            hub_.request_weather_now();
            hub_.request_cyclones_now();
            toast("Updating live data…");
            break;
        case SetHelp: modal_ = ModalHelp; break;
        case SetCredits: modal_ = ModalCredits; break;
        default: break;
    }
}

std::string App::setting_value(SettingId id) const {
    switch (id) {
        case SetHome: return settings_.home_name;
        case SetStyle: return basemap_name(settings_.basemap);
        case SetTemp: return settings_.celsius ? "Celsius" : "Fahrenheit";
        case SetWindUnit: return settings_.wind_kmh ? "km/h" : "mph";
        case SetDistance: return settings_.distance_km ? "Kilometres" : "Miles";
        case SetClock: return settings_.clock_24h ? "24-hour" : "12-hour";
        case SetLayerDefault: return layer_name(settings_.weather_layer);
        case SetWindOverlay: return settings_.wind_layer ? "On" : "Off";
        case SetBorders: return settings_.borders ? "On" : "Off";
        case SetClouds: return settings_.clouds ? "On" : "Off";
        case SetLabels: return settings_.labels ? "On" : "Off";
        case SetLabelsNavigating: return settings_.labels_while_navigating ? "On" : "Off";
        case SetLabelsZooming: return settings_.labels_while_zooming ? "On" : "Off";
        case SetAutoRotate: return settings_.auto_rotate ? "On" : "Off";
        case SetAmbient: {
            if (settings_.ambient_seconds <= 0) return "Never";
            if (settings_.ambient_seconds < 60)
                return std::to_string(settings_.ambient_seconds) + " s";
            return std::to_string(settings_.ambient_seconds / 60) + " min";
        }
        case SetSaverSize:
            return settings_.saver_size == 0 ? "Large"
                 : settings_.saver_size == 1 ? "Medium"
                                             : "Small";
        case SetSaverShowLabels:
            return settings_.saver_show_labels ? "On" : "Off";
        case SetBloom: return settings_.bloom ? "On" : "Off";
        case SetQuality:
            return settings_.quality == 0 ? "Performance" : settings_.quality == 2 ? "Cinematic" : "Balanced";
        case SetFps: return settings_.show_fps ? "Show" : "Hide";
        case SetDataSaver: return settings_.data_saver ? "On" : "Off";
        case SetRefresh: {
            // A forced refresh is a network round trip of a few seconds; say so
            // in the row instead of leaving a stale "Now" beside a dead click.
            if (hub_.weather_refreshing()) return "Updating…";
            const std::string &error = hub_.status().weather_error;
            if (!error.empty()) return error;
            return "Now";
        }
        case SetHelp: return "Controls & data";
        case SetCredits: return "Sources";
        default: return {};
    }
}

void App::request_current_location_weather() {
    hub_.request_point(camera_.lat, camera_.lon, "Selected location");
}

void App::draw_image(const gfx::Texture2D &texture, float x, float y, float w, float h,
                     float alpha, float radius, const gfx::Color &border,
                     float border_width) {
    if (!texture.id || !image_shader_.valid() || !image_quad_.vertex_count) return;
    const float vw = std::max(1.0f, static_cast<float>(ui_.virtual_width()));
    const float vh = std::max(1.0f, static_cast<float>(ui_.virtual_height()));
    const float rx = x / vw * 2.0f - 1.0f;
    const float ry = 1.0f - (y + h) / vh * 2.0f;
    const float rw = w / vw * 2.0f;
    const float rh = h / vh * 2.0f;
    // Never restore a stale clip: the UI batch flushes later and would be
    // clipped to whatever box happened to be active here (which hid the whole
    // HUD on the console).  Leave scissor off; the UI enables it per command.
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    image_shader_.use();
    image_shader_.set_vec4("uRect", rx, ry, rw, rh);
    image_shader_.set_int("uTex", 0);
    image_shader_.set_float("uAlpha", alpha);
    image_shader_.set_float("uRadius", radius);
    image_shader_.set_vec4("uBorderColor", border.r, border.g, border.b, border.a);
    image_shader_.set_float("uBorderWidth", border_width);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture.id);
    image_quad_.draw();
    glDisable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);
}

void App::render() {
    if (!initialized_) return;
    const double perf_start = platform::monotonic_seconds();
    const int window_w = window_w_;
    const int window_h = window_h_;
    const float ui_scale = std::max(0.35f, static_cast<float>(window_h) / 1080.0f);
    const int virtual_w = static_cast<int>(window_w / ui_scale + 0.5f);
    const int virtual_h = 1080;
    // The loading artwork (2 x 3840x2325 RGBA = 68 MB) is dead weight once the
    // app is live, whether boot ran or was skipped.  Release it on the first
    // live frame.
    if (!boot_active_ && boot_tex_.id) {
        boot_tex_.release();
        gfx::flush_deferred_deletes();
    }
    diag::mark("render.begin");
    camera_.update(virtual_w, virtual_h);

    const SkyState sky = compute_sky(sky_time_);
    const double sun_elevation = sun_elevation_degrees(sky, camera_.lat, camera_.lon);
    const float surface = static_cast<float>(1.0 - smoothstep(80000.0, 2500000.0, camera_.height));
    float star_alpha = static_cast<float>(1.0 - smoothstep(-12.0, 5.0, sun_elevation));
    if (camera_.height > 1500000.0) star_alpha = 1.0f;
    if (surface > 0.05f) star_alpha *= surface;

    const float render_scale = options_.platform.screenshot ? 1.0f : settings_.render_scale;
    const double t_begin = platform::monotonic_seconds();
    frame_stats_.pre_ms = (t_begin - perf_start) * 1000.0;
    diag::mark("post.begin");
    {
        diag::ProfileScope scope("post_begin");
        post_.begin(window_w, window_h, render_scale);
    }
    // Isobar label gaps must reach the renderer before the pressure pass
    // draws: the shader breaks the contour inside each label rect.
    update_pressure_labels(static_cast<float>(window_h) / 1080.0f, render_scale,
                           post_.scene_width(), post_.scene_height());
    const double t_post_begin = platform::monotonic_seconds();
    diag::mark("sky");
    {
        diag::ProfileScope scope("sky_render");
        sky_.render(camera_, sky, star_alpha, surface, sky_time_);
    }
    const double t_sky = platform::monotonic_seconds();
    diag::mark("earth");
    earth_.render(camera_, sky, sky_time_, 1.0f / 60.0f);
    const double t_earth = platform::monotonic_seconds();

    if (screen_ == ScreenSatellites && settings_.show_orbits) {
        const auto filtered = filtered_satellites();
        if (!filtered.empty() && selected_satellite()) {
            const int index = filtered[std::min<int>(satellite_focus_, filtered.size() - 1)];
            if (orbit_satellite_ != index || orbit_valid_until_ < platform::monotonic_seconds()) {
                orbit_points_ = hub_.orbit_path(index, sky_time_, 140);
                orbit_satellite_ = index;
                orbit_valid_until_ = platform::monotonic_seconds() + 20.0;
            }
            earth_.draw_orbit_path(camera_, orbit_points_, 0.32f, 0.95f, 0.88f, 0.55f);
        }
    }

    // Up close the sun's glare covers the map with a bright disc, so the bloom
    // only runs when the whole planet is in view.
    // Bloom has a dead band: flipping it at a single altitude made the whole
    // frame brighten and darken while zooming across that point.
    // Bloom used to be forced on only above 2,300 km and forced off below
    // 1,900 km, so the settings toggle did nothing at map scale.  The setting
    // now decides; the altitude value is only a default for a fresh profile.
    bloom_on_ = true;
    // Bloom is four full-screen passes.  While the camera is moving the eye
    // cannot see it and the frame budget cannot afford it, so it comes back
    // the moment the view settles - the still image keeps every bit of the
    // look, and panning/zooming keeps its frames.
    // Bloom is off while the screensaver owns the frame: the panel is the
    // subject and four full-screen passes are not worth it behind glass.
    const bool bloom = settings_.bloom && bloom_on_ && label_fade_ > 0.6f && !saver_.visible();
    const float saver_dim =
        1.0f - kSaverVignette.exposure_dip * std::clamp(saver_.progress(), 0.0f, 1.0f);
    diag::mark("post.end");
    {
        diag::ProfileScope scope("post_end");
        scope.set_detail("bloom=%d", bloom ? 1 : 0);
        // The filmic grade is a look for the orbital map; at city zoom it tints
        // the imagery, so it fades out between 300 km and 150 km.
        post_.set_grade(static_cast<float>(smoothstep(150000.0, 300000.0, camera_.height)));
        post_.end(bloom, 1.18f * saver_dim, 0.55f);
    }
    // Lens flare: only when the sun is actually in front of the camera and
    // clear of the globe's disc.  The angle between the earth's centre and the
    // sun is compared with the earth's angular radius from the eye, so the
    // flare blooms as the sun clears the limb and vanishes behind the planet.
    {
        const Vec3 &sdir = sky.sun_ecef;
        const double fwd = sdir.dot(camera_.forward);
        float flare = 0.0f;
        float sun_x = 0.5f, sun_y = 0.5f;
        if (fwd > 0.08) {
            const double nx = sdir.dot(camera_.right) /
                              (fwd * camera_.tan_half_fov * camera_.aspect);
            const double ny = sdir.dot(camera_.true_up) / (fwd * camera_.tan_half_fov);
            sun_x = static_cast<float>(nx * 0.5 + 0.5);
            sun_y = static_cast<float>(ny * 0.5 + 0.5);
            const double edge = std::max(std::fabs(sun_x - 0.5), std::fabs(sun_y - 0.5)) * 2.0;
            if (edge < 1.7) {
                const double eye_len = std::max(1.0, static_cast<double>(camera_.eye.length()));
                const double earth_r = std::asin(std::min(1.0, kEarthRadius / eye_len));
                const double ux = camera_.eye.x / eye_len;
                const double uy = camera_.eye.y / eye_len;
                const double uz = camera_.eye.z / eye_len;
                const double cosang = std::clamp(-(ux * sdir.x + uy * sdir.y + uz * sdir.z),
                                                 -1.0, 1.0);
                const double ang = std::acos(cosang);
                const float visible = static_cast<float>(
                    smoothstep(earth_r + 0.004, earth_r + 0.060, ang));
                const float edge_fade = 1.0f - static_cast<float>(smoothstep(1.15, 1.65, edge));
                flare = visible * edge_fade;
            }
        }
        {
            // The flare pass costs nothing in the still image and has two
            // full-screen passes of its own.  The stall log put a 4,950 ms
            // frame inside this stage while the camera was moving, so it now
            // draws only when the view has settled - same picture when you look
            // at it, nothing to stall on while you navigate.
            if (label_fade_ > 0.6f && !saver_.visible()) {
                diag::ProfileScope scope("flare_render");
                // The flare is many times brighter than the disc it belongs to,
                // so it follows the camera in motion as well: down to 15 % at
                // full motion, back to full at rest.
                flare_.render(window_w, window_h, sun_x, sun_y,
                             flare * (1.0f - 0.85f * sun_calm_));
            }
        }
    }
    const double t_composite = platform::monotonic_seconds();
    // ---- Screensaver glass --------------------------------------------------
    // Blur the composed scene at 12 fps (the background moves slowly) and draw
    // the frosted card.  The blur target persists between refreshes; no FBO is
    // created or destroyed after the first frame of a given size.
    if (saver_.visible() && modal_ == ModalNone && glass_.available()) {
        const float p = std::clamp(saver_.progress(), 0.0f, 1.0f);
        if (perf_start - saver_blur_at_ > 1.0 / 12.0) {
            glass_.capture(post_.scene_texture(), window_w, window_h);
            saver_blur_at_ = perf_start;
        }
        const float s = ui_scale;
        const gfx::Rect card = saver_card_rect();
        float drift_x = 0.0f, drift_y = 0.0f;
        saver_panel_offset(drift_x, drift_y);
        const float sc = saver_scale();
        const float rise = 24.0f * sc * (1.0f - p);
        const float alpha = 0.94f * std::min(1.0f, p * 1.6f);
        glass_.draw((card.x + drift_x) * s, (card.y + drift_y + rise) * s, card.w * s, card.h * s,
                    32.0f * sc * s, alpha, window_w, window_h);
    }
    diag::mark("ui.atlas");
    {
        diag::ProfileScope scope("ui_flush_atlas");
        ui_.flush_atlas();
    }
    glDisable(GL_SCISSOR_TEST);
    {
        diag::ProfileScope scope("ui_begin");
        ui_.begin(window_w, window_h);
    }
    hits_.clear();
    label_rects_.clear();

    if (boot_active_) {
        if (boot_tex_.id) {
            // Close the (empty) first batch so the artwork is never drawn
            // between UI vertices: doing that broke the console's UI state.
            ui_.end();
            const float vw = static_cast<float>(ui_.virtual_width());
            const float vh = static_cast<float>(ui_.virtual_height());
            const float scale = std::max(vw / 3840.0f, vh / 2325.0f);
            const float iw = 3840.0f * scale;
            const float ih = 2325.0f * scale;
            draw_image(boot_tex_, (vw - iw) * 0.5f, (vh - ih) * 0.5f, iw, ih, 1.0f);
            ui_.begin(window_w, window_h);
        }
        draw_boot();
        ui_.end();
        return;
    }

    if (saver_.visible()) {
        if (settings_.saver_show_labels) {
            draw_city_labels();
            // The isobar pass is the same one the map draws: labels are fitted
            // to the field the shader samples, so reusing it keeps the saver's
            // contours and their numbers in agreement.  It is a no-op unless
            // the pressure layer is active.
            draw_pressure_overlay();
        }
        draw_screensaver();
    } else if (modal_ != ModalNone) {
        draw_toast();
        if (modal_ == ModalLocation) draw_location_modal();
        else if (modal_ == ModalDiscover) draw_discover_modal();
        else if (modal_ == ModalSearch) draw_search_modal();
        else draw_help_modal();
    } else if (ambient_ || (!hud_visible_ && screen_ == ScreenGlobe)) {
        draw_ambient();
    } else {
        if (screen_ == ScreenFlights) {
            // A night-radar scrim over the crisp street map; it sits under the
            // HUD and keeps the cyan traffic legible at any hour.
            ui_.rect({0, 0, static_cast<float>(virtual_w), 1080}, gfx::hex(0x02060B, 0.52f));
        }
        if (screen_ != ScreenSettings) draw_top_bar();
        if (screen_ == ScreenGlobe) draw_globe_hud();
        else if (screen_ == ScreenFlights) draw_flights_hud();
        else if (screen_ == ScreenSatellites) draw_satellites_hud();
        else if (screen_ == ScreenSettings) draw_settings_hud();
        draw_toast();
        if (settings_.show_fps) {
            gfx::TextStyle fps;
            fps.font = ui_.font_ui();
            fps.size = 11;
            fps.color = gfx::hex(0x8FA6B8, 0.9f);
            ui_.text(fps, std::to_string(static_cast<int>(1.0 / std::max(0.001, 1.0 / 60.0))) + " fps",
                     virtual_w - 86, 96);
        }
    }
    {
        diag::ProfileScope scope("ui_end");
        ui_.end();
    }
    // Textures released during this frame can be freed now: the frames that
    // could still have referenced them have been drawn.
    gfx::flush_deferred_deletes();
    const double t_ui = platform::monotonic_seconds();
    // Stage maxima go to the recorder; no per-frame line to stderr.
    {
        const auto stats = earth_.tile_stats();
        FrameStats &fs = frame_stats_;
        fs.post_ms = (t_post_begin - t_begin) * 1000.0;
        fs.sky_ms = (t_sky - t_post_begin) * 1000.0;
        fs.earth_ms = (t_earth - t_sky) * 1000.0;
        fs.composite_ms = (t_composite - t_earth) * 1000.0;
        fs.ui_ms = (t_ui - t_composite) * 1000.0;
        fs.tiles = stats.loaded;
        fs.visible = stats.visible;
        fs.tiles_prepare_ms = earth_.last_prepare_ms();
        fs.tiles_upload_ms = earth_.last_upload_ms();
        fs.upload_max_ms = earth_.last_upload_max_ms();
        fs.uploads = earth_.last_uploads();
        fs.level = earth_.isobar_step() > 0 ? fs.level : fs.level;   // keep
        fs.level = stats.level;
        fs.queue = stats.queue;
        fs.hub_drain_ms = hub_.last_drain_ms();
        fs.hub_sched_ms = hub_.last_schedule_ms();
        fs.sats_ms = hub_.last_satellites_ms();
        fs.hub_prepare_ms = hub_.last_prepare_ms();
    }
    if (const char *crash_after = std::getenv("NIMBUS_TEST_CRASH_AFTER")) {
        // Crash-reporter self-test: prove the handler runs and flushes.
        static bool fired = false;
        if (!fired && crash_after[0] &&
            platform::monotonic_seconds() - screenshot_start_ > std::atof(crash_after)) {
            fired = true;
            diag::event("test: deliberate crash requested");
            std::raise(SIGSEGV);
        }
    }
    {
        // Session state for the crash report / previous-run check.  Kept
        // compact; the once-a-second state file rotates this string.
        float map_c = 0.0f;
        const bool have_map_c = map_temperature(camera_.lat, camera_.lon, map_c);
        char state[512];
        std::snprintf(state, sizeof(state),
                      "screen=%d modal=%d hud=%d ambient=%d saver=%d mode=%d layer=%d "
                      "wind=%d size=%d slabels=%d labels=%d cam=%.3f,%.3f h=%.0f "
                      "mapt=%.1f(%d) pointt=%.1f tex=%d bytes=%zu fb=%d rss=%llu",
                      static_cast<int>(screen_), static_cast<int>(modal_), hud_visible_ ? 1 : 0,
                      ambient_ ? 1 : 0, saver_.visible() ? 1 : 0,
                      static_cast<int>(saver_.mode()), settings_.weather_layer,
                      settings_.wind_layer ? 1 : 0, settings_.saver_size,
                      settings_.saver_show_labels ? 1 : 0, settings_.labels ? 1 : 0,
                      camera_.lat, camera_.lon, camera_.height, map_c, have_map_c ? 1 : 0,
                      hub_.point().valid ? hub_.point().temperature : -999.0,
                      gfx::textures_created(), gfx::texture_bytes(),
                      gfx::framebuffer_count(), diag::rss_kb_public());
        diag::statef("%s", state);
    }
    diag::render_breakdown((t_post_begin - t_begin) * 1000.0,
                           (t_sky - t_post_begin) * 1000.0,
                           (t_earth - t_sky) * 1000.0,
                           (t_composite - t_earth) * 1000.0,
                           (t_ui - t_composite) * 1000.0);

    {
        // One line every 30 s: if the app dies, the last line says how many
        // tiles and textures it was holding.  Two lines a minute cost nothing.
        static double last_watch = 0.0;
        const double now = platform::monotonic_seconds();
        if (now - last_watch > 30.0) {
            last_watch = now;
            const auto stats = earth_.tile_stats();
            // Texture churn is what killed the driver once (id 3920 in two
            // minutes): the count must flatten out after the pool fills.
            static int last_tex = -1;
            const int tex = gfx::textures_created();
            const int delta = last_tex < 0 ? 0 : tex - last_tex;
            last_tex = tex;
            char watch[220];
            std::snprintf(watch, sizeof(watch),
                          "[watch] t=%.0fs tiles=%d/%d tex=%d(+%d) gpu=%.1fMB/%d pool=%d "
                          "starved=%d fbo=%d",
                          now, stats.loaded, stats.visible, tex, delta,
                          nimbus::gfx::texture_bytes() / (1024.0 * 1024.0),
                          nimbus::gfx::texture_count(), earth_.tile_pool_size(),
                          earth_.tile_pool_starved(), nimbus::gfx::framebuffer_count());
            // stderr is discarded on the console; the trace file is the only log
            // that survives, so the numbers go there.
            diag::event(watch);
        }
    }
    if (std::getenv("NIMBUS_PERF")) {
        static double acc = 0.0; static int n = 0; static double last = 0.0;
        const double now = platform::monotonic_seconds();
        acc += now - perf_start; ++n;
        if (now - last > 2.0) {
            last = now;
            std::fprintf(stderr, "[perf] layer=%d avg_render_ms=%.2f frames=%d\n",
                         settings_.weather_layer, 1000.0 * acc / std::max(1, n), n);
            acc = 0.0; n = 0;
        }
    }
    if (!boot_active_ && modal_ == ModalNone && hud_visible_ && !ambient_ && image_ready_) {
        const float logo_h = 42.0f;
        const float logo_w = logo_h * 1392.0f / 307.0f;
        draw_image(logo_tex_, 84.0f, 26.0f, logo_w, logo_h, 1.0f);
        // Hidden on every filter that pins the basemap: temperature, rain and
        // pressure.  Restored automatically when the filter is switched off.
        if (screen_ != ScreenSettings &&
            (settings_.weather_layer < 0 || settings_.weather_layer > 2)) {
            const float vh = static_cast<float>(ui_.virtual_height());
            const gfx::Texture2D &button =
                settings_.basemap == 1 ? layer_button_imagery_ : layer_button_terrain_;
            const bool map_focus = filter_nav_ && filter_focus_ == 4;
            draw_image(button, 44.0f, vh - 280.0f, 120.0f, 120.0f, 1.0f, 0.14f,
                       map_focus ? gfx::hex(0x6EE7D8, 0.98f) : gfx::hex(0xFFFFFF, 0.22f),
                       map_focus ? 0.045f : 0.02f);
        }
        if (screen_ == ScreenSettings && settings_page_ == 2) {
            const float vw = static_cast<float>(ui_.virtual_width());
            const float panel_w = std::min(vw - 96.0f, 1240.0f);
            const float panel_x = (vw - panel_w) * 0.5f;
            const float qr = 340.0f;
            draw_image(support_qr_, panel_x + panel_w - 42.0f - qr, 214.0f + 150.0f, qr, qr,
                       1.0f);
        }
    }
    if (options_.platform.screenshot) {
        const double elapsed = platform::monotonic_seconds() - screenshot_start_;
        const bool data_ready = hub_.status().weather_live || elapsed > options_.screenshot_wait + 8.0;
        const bool screen_ready = screen_ != ScreenFlights || hub_.status().flights_updated > 0.0 ||
                                  elapsed > options_.screenshot_wait + 7.0;
        const bool tiles_ready = camera_.height > 2500000.0 ||
                                earth_.tile_stats().loaded >= std::max(0, earth_.tile_stats().visible - 2) ||
                                elapsed > options_.screenshot_wait + 14.0;
        if (!has_captured_ && elapsed > options_.screenshot_wait && data_ready && tiles_ready && screen_ready) {
            std::vector<uint8_t> pixels(static_cast<size_t>(window_w) * window_h * 4);
            glReadPixels(0, 0, window_w, window_h, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            if (gfx::write_png(options_.platform.screenshot_path, window_w, window_h, pixels.data())) {
                std::fprintf(stderr, "[app] screenshot %s\n", options_.platform.screenshot_path.c_str());
            }
            has_captured_ = true;
            capture_requested_ = true;
            quit_ = true;
        }
    }
}

}  // namespace nimbus
