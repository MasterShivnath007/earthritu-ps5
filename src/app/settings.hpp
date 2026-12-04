#pragma once

#include <string>

namespace nimbus {

struct Settings {
    int version = 4;
    std::string home_name = "New Delhi";
    std::string home_country = "India";
    double home_lat = 28.6139;
    double home_lon = 77.2090;
    int home_utc_offset = 19800;
    bool celsius = true;
    bool wind_kmh = true;
    bool distance_km = true;
    bool clock_24h = true;
    int map_style = 3;          // fixed: globe / terrain only for now
    int basemap = 0;            // 0 Esri imagery, 1 Esri terrain (the only two offered)
    int weather_layer = -1;     // 0 temperature, 1 humidity, 2 pressure, -1 none
    // Rainfall screen source: 0 = observed (NASA GIBS IMERG + GOES), 1 = model (GFS).
    // The forecast model is the default whenever the rain layer is applied.
    int rain_source = 1;
    bool wind_layer = true;
    bool borders = true;
    bool clouds = true;
    bool bloom = true;
    bool auto_rotate = true;
    bool labels = true;
    bool labels_while_navigating = false;   // keep isobar/city labels on the map while panning
    bool labels_while_zooming = false;      // ... and while zooming
    bool show_orbits = true;
    int ambient_seconds = 120;  // 0 = screensaver never starts
    int saver_size = 0;         // 0 Large (1.0), 1 Medium (0.8), 2 Small (0.65)
    bool saver_show_labels = false;  // show map/city labels during screensaver
    int quality = 1;            // 0 performance, 1 balanced, 2 quality
    float render_scale = 1.0f;
    int data_saver = 0;
    bool first_run = true;
    bool live_time = true;
    int time_offset_minutes = 0;
    bool show_fps = false;
    bool boot_animation = true;

    bool load(const std::string &data_dir);
    bool save(const std::string &data_dir) const;
    std::string path(const std::string &data_dir) const;
};

}  // namespace nimbus
