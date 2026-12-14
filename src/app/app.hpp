#pragma once

#include <functional>
#include <string>
#include <vector>

#include "app/camera.hpp"
#include "app/screensaver.hpp"
#include "app/settings.hpp"
#include "data/hub.hpp"
#include "data/weather.hpp"
#include "gfx/earth.hpp"
#include "gfx/flare.hpp"
#include "gfx/glass.hpp"
#include "gfx/post.hpp"
#include "gfx/sky.hpp"
#include "gfx/ui.hpp"
#include "platform/platform.hpp"

namespace nimbus {

struct AppOptions {
    platform::Options platform;
    int screen = 0;
    std::string modal;
    double start_lat = 28.6139;
    double start_lon = 77.2090;
    double start_altitude_km = 14500.0;
    double start_tilt_degrees = 0.0;
    double start_heading_degrees = 0.0;
    std::string utc;
    std::string style;
    bool offline = false;
    bool demo = false;
    bool skip_boot = false;
    bool start_override = false;
    int layer_override = -2;
    int wind_override = -1;
    int basemap_override = -1;
    double screenshot_wait = 2.0;
    // Test-only: glide the camera between two altitudes so a screenshot run
    // can exercise a level change.  Inert unless NIMBUS_TEST_ZOOM is set.
    double test_zoom_from = 0.0;
    double test_zoom_to = 0.0;
    double test_zoom_seconds = 0.0;
    double test_zoom_delay = 0.0;
};

class App {
public:
    bool init(const AppOptions &options);
    void update(const platform::Input &input, double dt);
    void render();
    void shutdown();
    bool wants_quit() const { return quit_; }
    bool capture_requested() const { return capture_requested_; }
    const std::string &capture_path() const { return options_.platform.screenshot_path; }
    double camera_height() const { return camera_.height; }

private:
    enum Screen { ScreenGlobe = 0, ScreenFlights = 1, ScreenSatellites = 2, ScreenSettings = 3 };
    enum Modal { ModalNone = 0, ModalLocation, ModalDiscover, ModalHelp, ModalCredits, ModalSearch };
    static constexpr int kWaterOcean = 0;
    static constexpr int kWaterSea = 1;
    static constexpr int kWaterGulf = 2;
    static constexpr int kWaterStrait = 3;
    static constexpr int kWaterBay = 4;
    static constexpr int kWaterLake = 5;
    static constexpr int kWaterRiver = 6;
    static constexpr int kWaterIsland = 7;
    struct WaterName {
        std::string name;
        int kind = kWaterSea;
        float lat = 0;
        float lon = 0;
        float min_h = 0;
        float max_h = 0;
    };
    std::vector<WaterName> water_names_;
    int filter_focus_ = 0;   // 0 temp, 1 rain, 2 pressure, 3 wind
    bool filter_nav_ = false;
    bool search_keyboard_open_ = false;
    int search_focus_ = 0;
    int settings_page_ = 0;   // 0 = MAPS, 1 = EXPERIENCE, 2 = CREDITS
    int settings_scroll_ = 0;   // first visible row of the current page
    std::string search_query_;
    // Wordmark and boot artwork are drawn as textured quads; the UI batch only
    // carries glyphs and solid shapes.
    gfx::Texture2D logo_tex_;
    gfx::Texture2D boot_tex_;
    gfx::Texture2D basemap_imagery_;
    gfx::Texture2D basemap_terrain_;
    gfx::Texture2D support_qr_;
    gfx::Texture2D layer_button_imagery_;
    gfx::Texture2D layer_button_terrain_;
    gfx::Shader image_shader_;
    gfx::Mesh image_quad_;
    bool image_ready_ = false;
    enum SettingId {
        SetHome = 0, SetStyle, SetTemp, SetWindUnit, SetDistance, SetClock,
        SetLayerDefault, SetWindOverlay, SetBorders, SetClouds, SetLabels,
        SetAutoRotate, SetAmbient, SetSaverSize, SetSaverShowLabels,
        SetBloom, SetQuality, SetFps, SetDataSaver,
        SetLabelsNavigating, SetLabelsZooming,
        SetRefresh, SetHelp, SetCredits, SetCount
    };

    struct Hit {
        gfx::Rect rect;
        std::function<void()> action;
    };

    void process_input(const platform::Input &input, double dt);
    void handle_global(const platform::Input &input);
    void handle_globe(const platform::Input &input, double dt);
    void handle_flights(const platform::Input &input, double dt);
    void handle_satellites(const platform::Input &input, double dt);
    void handle_settings(const platform::Input &input);
    void handle_location(const platform::Input &input);
    void handle_discover(const platform::Input &input);
    void handle_help(const platform::Input &input);
    void process_mouse(const platform::Input &input);
    void add_hit(const gfx::Rect &rect, std::function<void()> action);

    void switch_screen(int screen);
    void reset_view(bool home = true);
    void fly_to(double lat, double lon, double altitude_km, double tilt_degrees, double duration);
    void focus_city(const City &city, bool inspect);
    void select_home(const City &city);
    void refresh_location_results();
    void on_keyboard_character(char32_t codepoint);
    void save_settings();
    void toast(const std::string &message, double seconds = 3.2);
    void update_ambient(double dt);

    const City *nearest_city_to_center(double max_degrees, double *distance = nullptr) const;
    const City *nearest_city_to_screen(float x, float y, double max_pixels) const;
    std::string temperature(double celsius_value, bool with_unit = true) const;
    std::string wind_speed(double meters_per_second) const;
    std::string distance_string(double km) const;
    std::string pressure_string(double hpa) const;
    std::string time_string(double unix_time, bool with_utc_offset) const;
    std::string number(double value, int decimals = 0) const;
    std::string ellipsize(int font, float size, const std::string &text, float width) const;
    std::string latlon_string(double lat, double lon) const;
    std::string layer_name(int layer) const;
    std::string map_style_name(int style) const;
    std::string basemap_name(int basemap) const;
    std::string setting_value(SettingId id) const;
    std::string current_clock() const;
    void cycle_setting(SettingId id, int direction);
    void activate_setting(SettingId id);
    void apply_settings();
    // True when the satellite basemap is showing nothing on top of it: the only
    // combination where the camera may dive to 100 km.
    bool allow_deep_zoom() const;
    // Applies the camera floor for the current settings; `dt` < 0 means "no
    // easing" (used from apply_settings, which has no frame clock).
    void update_zoom_floor(double dt);
    void request_current_location_weather();

    void draw_top_bar();
    void draw_globe_hud();
    void draw_weather_minimal();
    void draw_flights_hud();
    void draw_satellites_hud();
    void draw_settings_hud();
    void draw_boot();
    void draw_location_modal();
    void draw_discover_modal();
    void draw_help_modal();
    void draw_toast();
    void draw_ambient();
    void draw_weather_card(const gfx::Rect &rect);
    // ---- Screensaver -------------------------------------------------
    struct SaverHour {
        std::string label, temp, precip;
        int code = 0;
        bool day = true;
    };
    struct SaverDay {
        std::string name, precip;
        std::string hi, lo;
        float low_c = 0, high_c = 0;
        int code = 0;
        bool day = true;
    };
    struct SaverPanel {
        bool valid = false;
        bool stale = false;
        std::string city, time, date, condition, temp, feels;
        std::string wind_dir, wind_speed, updated;
        double wind_from_deg = 0.0;
        int code = 0;
        bool day = true;
        SaverHour hours[6];
        int hour_count = 0;
        SaverDay days[3];
        int day_count = 0;
    };
    void update_screensaver(double now, double dt);
    void build_saver_panel(double now);
    // The value the active map layer shows at a coordinate.  The screensaver
    // and the ambient card use these so their readings agree with the pills and
    // the heatmap instead of drifting to the point forecast's own numbers.
    bool map_temperature(double lat, double lon, float &celsius) const;
    bool map_wind(double lat, double lon, double &speed_ms, double &from_degrees) const;
    void prefetch_saver_data();
    void draw_screensaver();
    gfx::Rect saver_card_rect() const;
    float saver_scale() const;
    void saver_panel_offset(float &dx, float &dy) const;
    void draw_saver_icon(int code, bool day, float cx, float cy, float size, float alpha);
    void draw_layer_rail();
    void draw_city_labels();
    void draw_scale_bar();
    void draw_search_modal();
    void handle_search(const platform::Input &input);
    void open_search_keyboard();
    void draw_temperature_legend();
    void draw_rain_legend();
    void draw_pressure_legend();
    void draw_pressure_overlay();
    // Runs before earth_.render(): projects the cached isobar anchors, computes
    // the label gap rects in scene pixels and hands them to the renderer so the
    // pressure pass breaks the contour lines where the text will sit.
    void update_pressure_labels(float ui_scale, float render_scale, int scene_w, int scene_h);
    void draw_image(const gfx::Texture2D &texture, float x, float y, float w, float h,
                    float alpha, float radius = 0.0f,
                    const gfx::Color &border = gfx::Color{0, 0, 0, 0},
                    float border_width = 0.0f);
    gfx::Color ink(float alpha) const;
    gfx::Color paper(float alpha) const;
    void draw_center_reticle();
    void draw_cyclones();
    void draw_satellite_markers();
    void draw_controller_prompts();
    void draw_map_style_pill();
    void draw_satellite_detail(const gfx::Rect &rect);
    void draw_attribution();
    void draw_brand(float x, float y, float scale);
    gfx::Rect settings_row_rect(int index) const;
    float settings_focus_rect_[4] = {0, 0, 0, 0};
    bool settings_focus_ready_ = false;
    float settings_flash_ = 0.0f;
    bool deep_zoom_ = false;  // camera floor was 100 km on the previous frame
    bool hints_open_ = false;
    bool bloom_on_ = false;
    double hints_until_ = 0.0;
    double options_down_at_ = 0.0;
    bool options_long_ = false;
    float prompt_width(const char *glyph, const std::string &label) const;
    float draw_prompt(float x, float y, const char *glyph, const std::string &label);
    void draw_screen_title(const std::string &eyebrow, const std::string &title,
                           const std::string &subtitle, float x, float y);
    gfx::Color category_color(const std::string &category) const;
    std::string active_satellite_category() const;
    std::vector<int> filtered_satellites() const;
    const Satellite *selected_satellite() const;

    AppOptions options_;
    Settings settings_;
    DataHub hub_;
    Camera camera_;
    gfx::SkyRenderer sky_;
    gfx::FlareRenderer flare_;
    gfx::EarthRenderer earth_;
    gfx::PostProcessor post_;
    gfx::Ui ui_;

    // Screensaver: UI mode, animation springs and the frosted-glass pass.
    SaverState saver_;
    gfx::SceneGlass glass_;
    bool glass_tried_ = false;
    SaverPanel saver_panel_;
    double saver_blur_at_ = 0.0;
    double saver_fetch_at_ = 0.0;
    int64_t saver_built_minute_ = -1;
    double saver_built_point_ = -1.0;

    Screen screen_ = ScreenGlobe;
    Screen settings_return_ = ScreenGlobe;
    Modal modal_ = ModalNone;
    bool quit_ = false;
    bool capture_requested_ = false;
    bool initialized_ = false;
    bool online_ = true;
    bool ambient_ = false;
    bool hud_visible_ = true;
    bool settings_dirty_ = false;
    bool update_notified_ = false;
    bool location_for_home_ = true;
    bool flight_world_ = false;
    int settings_focus_ = 0;
    int flight_focus_ = 0;
    int flight_scroll_ = 0;
    int satellite_focus_ = 0;
    int satellite_scroll_ = 0;
    int satellite_filter_ = 1;
    int storm_focus_ = 0;
    int discover_focus_ = 0;
    int location_focus_ = 0;
    int keyboard_x_ = 0;
    int keyboard_y_ = 0;
    bool location_keyboard_ = false;
    bool dragging_ = false;
    bool mouse_drag_started_ = false;
    float drag_x_ = 0;
    float drag_y_ = 0;
    float screen_fade_ = 1.0f;
    double camera_still_since_ = 0.0;
    float label_fade_ = 1.0f;
    // 0 when the camera is still, 1 while it is being driven.  The sun and its
    // halo dim by this so the brightest thing on screen does not smear across a
    // moving frame, then come back as the picture settles.
    float sun_calm_ = 0.0f;
    // Pressure screen: label anchors are cached in geographic space; only the
    // projection and the gap rects are recomputed per frame.
    struct PressureLabelScreen {
        float sx, sy, angle, hw, hh, value;
    };
    struct PressureCentreScreen {
        float sx, sy, value;
        bool high;
    };
    std::vector<PressureLabelScreen> pressure_screen_;
    std::vector<PressureCentreScreen> pressure_centres_screen_;
    // Screen boxes claimed by city, region, water and country labels this frame:
    // the isobar labels stay out of them.
    std::vector<gfx::Rect> place_boxes_;

public:
    // Last frame's stage breakdown, for the stall recorder.
    struct FrameStats {
        double pre_ms = 0, post_ms = 0, sky_ms = 0, earth_ms = 0, composite_ms = 0, ui_ms = 0;
        double hub_drain_ms = 0, hub_sched_ms = 0, sats_ms = 0, hub_prepare_ms = 0;
        double tiles_prepare_ms = 0, tiles_upload_ms = 0, upload_max_ms = 0;
        int tiles = 0, visible = 0, uploads = 0, level = 0;
        std::size_t queue = 0;
    };
    const FrameStats &frame_stats() const { return frame_stats_; }

private:
    FrameStats frame_stats_;
    double boot_elapsed_ = 0.0;
    double idle_seconds_ = 0.0;
    double last_save_ = 0.0;
    double toast_until_ = 0.0;
    double screenshot_start_ = 0.0;
    double last_frame_ = 0.0;
    double sky_time_ = 0.0;
    double wall_time_ = 0.0;
    double scrub_offset_minutes_ = 0.0;
    bool scrubbing_ = false;
    std::string toast_text_;
    std::string location_query_;
    std::vector<const City *> location_results_;
    std::vector<Vec3> orbit_points_;
    double orbit_valid_until_ = 0.0;
    int orbit_satellite_ = -1;
    std::vector<Hit> hits_;
    std::vector<gfx::Rect> label_rects_;
    bool boot_active_ = true;
    bool has_captured_ = false;
    float frame_phase_ = 0.0f;
    int window_w_ = 1920;
    int window_h_ = 1080;
    unsigned random_seed_ = 0x51A7B00Bu;
};

}  // namespace nimbus
