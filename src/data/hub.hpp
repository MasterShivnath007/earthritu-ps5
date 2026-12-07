#pragma once

#include <cstdint>
#include <string>
#include <deque>
#include <vector>

#include "app/astro.hpp"
#include "app/camera.hpp"
#include "app/settings.hpp"
#include "data/net.hpp"
#include "data/places.hpp"
#include "data/weather.hpp"
#include "gfx/earth.hpp"
#include "TLE.h"

namespace nimbus {

struct Aircraft {
    std::string hex;
    std::string callsign;
    std::string country;
    double lat = 0;
    double lon = 0;
    double altitude_ft = 0;
    double speed_kt = 0;
    double heading = 0;
    double vertical_rate = 0;
    std::string squawk;
    std::string category;
    std::string nearest_city;
    std::string nearest_country;
    double distance_km = 0;
    bool on_ground = false;
    bool world = false;
};

struct Satellite {
    int norad = 0;
    std::string name;
    std::string owner_code;
    std::string country;
    std::string category;
    std::string launch_date;
    double inclination = 0;
    double period_minutes = 0;
    double apogee_km = 0;
    double perigee_km = 0;
    bool has_tle = false;
    double tle_epoch_unix = 0;
    TLE tle{};
    // Per-frame state.
    Vec3 ecef{0, 0, 0};
    double lat = 0;
    double lon = 0;
    double altitude_km = 0;
    double velocity_km_s = 0;
    double elevation_home = 0;
    double azimuth_home = 0;
    double range_home_km = 0;
    bool sunlit = false;
    bool overhead = false;
    std::string above_city;
    std::string above_country;
    std::string orbit_class;
};

struct SearchPlace {
    std::string name;
    std::string admin;
    std::string country;
    double lat = 0;
    double lon = 0;
    int population = 0;
};

struct Cyclone {
    std::string name;
    std::string source;
    std::string basin;
    double lat = 0;
    double lon = 0;
    double wind_kt = 0;
    double pressure_hpa = 0;
    double updated_unix = 0;
    std::string category;
    bool nhc = false;
};

struct CityTemperature {
    float lat = 0;
    float lon = 0;
    float celsius = 0;
    double updated = 0;
};

struct DataStatus {
    bool weather_loading = false;
    bool weather_live = false;
    bool flights_loading = false;
    bool flights_live = false;
    bool point_loading = false;
    bool cyclones_loading = false;
    double weather_updated = 0;
    double flights_updated = 0;
    double point_updated = 0;
    double cyclones_updated = 0;
    std::string weather_error;
    std::string flights_error;
    std::string point_error;
    std::string cyclones_error;
    int weather_chunks = 0;
    double last_network_error = 0;
    double gis_updated = 0;
};

// Result of the GitHub release probe: which version is published, where to
// read about it, and why the last probe did not find anything newer.
struct VersionCheck {
    bool checked = false;
    bool available = false;
    std::string latest;
    std::string url;
    std::string error;
    double checked_at = 0;
};

class DataHub {
public:
    bool init(const std::string &asset_dir, const std::string &data_dir, const std::string &ca_path,
              Settings *settings);
    void shutdown();
    void update(double now, const Camera &camera, int screen, bool online, gfx::EarthRenderer &earth);
    void request_point(double lat, double lon, const std::string &name);
    void request_flights(double lat, double lon, bool world);
    void request_weather_now();
    // Weather is only polled while a layer that needs it is visible: every
    // grid call costs one unit of the free API budget per sampled location.
    void set_weather_wanted(bool wanted) { weather_wanted_ = wanted; }
    void request_cyclones_now();
    void search_places(const std::string &query);
    const std::vector<SearchPlace> &search_results() const { return search_results_; }
    bool search_loading() const { return search_loading_; }
    const std::string &search_error() const { return search_error_; }

    const WeatherGrid &grid() const { return grid_; }
    const WeatherPoint &point() const { return point_; }
    const std::vector<Aircraft> &flights() const { return flights_; }
    const std::vector<Satellite> &satellites() const { return satellites_; }
    const std::vector<Cyclone> &cyclones() const { return cyclones_; }
    const DataStatus &status() const { return status_; }
    // Station-level current temperature for a labelled city, from Open-Meteo
    // (elevation downscaled).  Falls back to false when the city is not in the
    // last batch, so the caller can use the model field.
    bool city_temperature(double lat, double lon, float &celsius) const;
    // The exact city labels currently on the map, so the batched station
    // request covers what is actually drawn instead of the hundred largest
    // cities in view (which misses hill stations like Shimla).
    void set_city_targets(const std::vector<std::pair<float, float>> &targets);
    const VersionCheck &version_check() const { return version_check_; }
    const Places &places() const { return places_; }
    int pending_requests() const { return net_.pending(); }
    bool online() const { return net_.online(); }
    void set_online(bool online) { net_.set_online(online); }
    void set_home(double lat, double lon);
    void refresh_satellites(double now);
    const Satellite *selected_satellite() const { return selected_satellite_; }
    void select_satellite(int index);
    int selected_satellite_index() const { return selected_satellite_index_; }
    std::vector<Vec3> orbit_path(int satellite_index, double now, int samples = 120);
    bool selected_pass(double now, double &rise_unix, double &peak_unix, double &set_unix,
                       double &peak_elevation) const;
    std::string tle_epoch_text() const;
    // The 1440x720 pressure field in hPa, exactly what the renderer uploads:
    // the isobar labels sample this copy so their anchors sit on the contour
    // lines the shader actually draws (the shader reads the same values through
    // pressure_bicubic).
    const std::vector<float> &gfs_pressure_values() const { return gfs_pressure_values_; }
    // Last update()'s stage timings, for the stall recorder.
    double last_drain_ms() const { return last_drain_ms_; }
    double last_schedule_ms() const { return last_schedule_ms_; }
    double last_satellites_ms() const { return last_satellites_ms_; }
    double last_prepare_ms() const { return last_prepare_ms_; }
    // Bumped whenever the field is replaced, so the label anchors rebuild when
    // the 0.25 degree field lands after the coarse grid.
    int gfs_pressure_generation() const { return gfs_pressure_gen_; }
    void load_cached_pressure(gfx::EarthRenderer &earth);

private:
    void drain_network(double now, gfx::EarthRenderer &earth);
    void handle_weather_grid(FetchResult &result);
    void handle_weather_met(FetchResult &result);
    void handle_gfs_das(FetchResult &result);
    void handle_gfs_field(FetchResult &result);
    void handle_gfs_cloud(FetchResult &result, gfx::EarthRenderer &earth);
    void handle_gfs_temp(FetchResult &result, gfx::EarthRenderer &earth);
    void handle_gfs_pressure(FetchResult &result, gfx::EarthRenderer &earth);
    void schedule_gis(double now, bool online);
    std::string gfs_field_url() const;
    std::string gfs_cloud_url() const;
    std::string gfs_temp_url() const;
    std::string gfs_pressure_url() const;
    void start_lattice_fetch(double now);
    void enqueue_global_fields(double now);
    void start_met_fallback(double now);
    void assemble_met_grid(double now, bool force);
    void apply_lattice(const WeatherLattice &lattice, double now);
    void finish_grid(double now);
    void load_weather_cache(gfx::EarthRenderer &earth, const Camera &camera);
    void save_weather_cache() const;
    void handle_weather_point(FetchResult &result);
    void handle_flights(FetchResult &result, bool world);
    void handle_cyclones(FetchResult &result);
    void handle_geocode(FetchResult &result);
    void handle_city_temps(FetchResult &result);
    void handle_version_check(FetchResult &result);
    void schedule(double now, int screen, bool online, gfx::EarthRenderer &earth,
                  const Camera &camera);
    void compute_satellites(double now);
    void compute_satellite(Satellite &satellite, double now, double home_lat, double home_lon,
                           const SkyState &sky);
    void load_satellites(const std::string &asset_dir);
    void apply_tle_lines(char *line1, char *line2, Satellite &satellite);
    std::string owner_country(const std::string &code) const;
    std::string satellite_category(const std::string &name, const std::string &owner) const;
    double weather_interval(double base) const;
    unsigned destination_seed_ = 0;

    NetClient net_;
    Places places_;
    Settings *settings_ = nullptr;
    std::string asset_dir_;
    std::string data_dir_;
    WeatherGrid grid_;
    WeatherPoint point_;
    std::vector<Aircraft> flights_;
    std::vector<Satellite> satellites_;
    std::vector<Cyclone> cyclones_;
    std::vector<SearchPlace> search_results_;
    std::vector<CityTemperature> city_temps_;
    std::vector<std::pair<float, float>> city_query_;
    std::vector<std::pair<float, float>> city_targets_;
    double city_targets_changed_ = 0;
    double city_next_ = 0;
    int city_inflight_ = 0;
    bool search_loading_ = false;
    std::string search_error_;
    uint64_t search_token_ = 0;
    DataStatus status_;
    VersionCheck version_check_;
    double version_next_ = 0;
    bool version_inflight_ = false;
    std::vector<Vec3> orbit_cache_;
    int orbit_cache_sat_ = -1;
    double orbit_cache_time_ = 0;
    double weather_next_ = 0;
    // A manual "reload now" bypasses the freshness checks and the HTTP caches
    // for a short window instead of waiting for the hourly cycle.
    double weather_force_until_ = 0;
    double pending_lat0_ = -86.25, pending_lon0_ = -176.25, pending_dlat_ = 7.5, pending_dlon_ = 7.5;
    double last_grid_request_ = -1.0e9;
    double point_next_ = 0;
    double flights_next_ = 0;
    double cyclones_next_ = 0;
    double satellites_next_ = 0;
    int weather_inflight_ = 0;
    int point_inflight_ = 0;
    int flights_inflight_ = 0;
    int cyclones_inflight_ = 0;
    bool world_flights_ = false;
    double request_lat_ = 0;
    double request_lon_ = 0;
    double point_lat_ = 0;
    double point_lon_ = 0;
    std::string request_point_name_;
    int selected_satellite_index_ = 0;
    const Satellite *selected_satellite_ = nullptr;
    double last_frame_now_ = 0;
    int frame_counter_ = 0;
    double tle_epoch_ = 0;
    double weather_uploaded_unix_ = -1;
    bool weather_scheduled_ = false;
    bool weather_wanted_ = true;
    bool weather_cache_loaded_ = false;
    int weather_fail_streak_ = 0;
    double weather_fetched_at_ = -1.0e9;
    // Last requested region, shared by both weather sources.
    double region_lat0_ = 0, region_lon0_ = 0, region_dlat_ = 0, region_dlon_ = 0;
    double last_cam_lat_ = 0, last_cam_lon_ = 0;
    WeatherLattice lattice_;
    WeatherLattice met_lattice_;
    std::array<bool, 72> met_ready_{};
    int met_inflight_ = 0;
    int met_received_ = 0;
    bool met_assembled_ = true;
    double met_next_ = 0;
    double met_started_ = 0;
    int gfs_stage_ = 0;  // 0 idle, 1 waiting for the .das, 2 waiting for the field
    int gfs_inflight_ = 0;
    int gfs_cloud_inflight_ = 0;
    int gfs_temp_inflight_ = 0;
    int gfs_pressure_inflight_ = 0;
    std::vector<float> gfs_pressure_values_;  // 1440x720 hPa values the shader samples
    int gfs_pressure_gen_ = 0;
    // Satellite cloud frames wait their turn: six of them land in one drain and
    // uploading ten megabytes of textures in a single frame is what trapped the
    // driver right after the grid texture step.
    enum class PendingImage { Cloud, West, Iodc, Meteosat, Himawari };
    struct DeferredImage {
        PendingImage kind;
        std::vector<uint8_t> pixels;
        int width = 0, height = 0;
    };
    std::deque<DeferredImage> deferred_images_;
    void apply_deferred_image(gfx::EarthRenderer &earth);
    double last_drain_ms_ = 0, last_schedule_ms_ = 0, last_satellites_ms_ = 0, last_prepare_ms_ = 0;
    void apply_pressure_field(const std::vector<float> &pressure, gfx::EarthRenderer &earth);
    double gfs_next_ = 0;
    double gis_next_ = 0;
    int gis_inflight_ = 0;
    double gfs_epoch_ = 0;
    int gfs_index_ = 0;
    int gfs_cloud_index_ = 0;
    bool satcat_loaded_ = false;
};

}  // namespace nimbus
