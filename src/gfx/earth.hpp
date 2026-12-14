#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <array>
#include <deque>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "app/astro.hpp"
#include "app/camera.hpp"
#include "data/weather.hpp"
#include "gfx/gl.hpp"
#include "gfx/mesh.hpp"
#include "gfx/shader.hpp"
#include "gfx/texture.hpp"

namespace nimbus::gfx {

enum class MapStyle : int { Satellite = 0, Atlas = 1, Streets = 2, Globe = 3 };

struct TileRequest {
    uint64_t token = 0;
    std::string url;
    std::string cache_key;
};

struct TileStats {
    int loaded = 0;
    int pending = 0;
    int visible = 0;
    int zoom = 0;
    int level = 0;
    std::size_t queue = 0;
};

class EarthRenderer {
public:
    bool init(const std::string &asset_dir, const std::string &data_dir);
    void warm_up();
    void release();

    void set_style(MapStyle style) { style_ = style; }
    void set_basemap(int basemap) { basemap_ = basemap; }
    MapStyle style() const { return style_; }
    void set_weather_layer(int layer) { weather_layer_ = layer; }
    // Inline isobar label gaps, in scene framebuffer pixels (gl_FragCoord
    // space, y up).  rects = cx,cy,half-w,half-h per label; rots = cos,sin of
    // the text angle per label.  Call before render(); the pressure pass
    // uploads them and the isobar breaks inside each rect.
    void set_isobar_gaps(const float *rects, const float *rots, int count);
    // True while the user is actively zooming/panning.  Tile texture uploads
    // pause completely: one upload can cost 80-90 ms, and the previous level,
    // ancestors and whole-earth globe stay on screen instead.
    void set_view_moving(bool moving) { view_moving_ = moving; }
    // True while the view is in motion.  The isobar label pass uses it to hold
    // its anchors instead of rebuilding them on a frame that is already moving.
    bool view_moving() const { return view_moving_; }
    float isobar_step() const { return isobar_step_; }
    // The grid the weather texture was built from.  The UI labels must use
    // this copy, not the hub's partially updated grid, or they drift off the
    // rendered contours during a refresh.
    const WeatherGrid &weather_grid() const { return weather_; }
    // The weather field is drawn on a shell above the surface; labels must be
    // projected at this radius or they sit inland of their contour by the
    // shell parallax (about 30 px at 800 km).
    float weather_offset() const { return weather_offset_m_; }
    int weather_layer() const { return weather_layer_; }
    void set_weather_opacity(float opacity) { weather_opacity_ = opacity; }
    void set_rain_source(int source) { rain_source_ = source; }
    void set_cloud_image(std::vector<uint8_t> pixels, int width, int height);
    void set_rain_image(std::vector<uint8_t> pixels, int width, int height);
    void set_cloud_image_west(std::vector<uint8_t> pixels, int width, int height);
    void set_cloud_image_himawari(std::vector<uint8_t> pixels, int width, int height);
    void set_cloud_image_meteosat(std::vector<uint8_t> pixels, int width, int height);
    void set_global_cloud(std::vector<uint8_t> pixels, int width, int height);
    void set_global_temp(std::vector<uint8_t> pixels, int width, int height);
    void set_global_pressure(const std::vector<float> &hpa, int width, int height);
    // True when the 0.25 degree MSLP field is the one on screen, so the label
    // pass can model the same pass the shader runs.
    bool pressure_hi_res() const { return pressure_hi_res_; }
    void load_coast_sdf();
    void load_elevation();
    // Hourly cloud frame published by the worker: one global field, no discs.
    void refresh_global_cloud(double now);
    void refresh_global_rain(double now);
    void set_cloud_image_iodc(std::vector<uint8_t> pixels, int width, int height);
    void set_wind_visible(bool visible) { wind_visible_ = visible; }
    void set_borders_visible(bool visible) { borders_visible_ = visible; }
    void set_coastlines_visible(bool visible) { coastlines_visible_ = visible; }
    void set_clouds_visible(bool visible) { clouds_visible_ = visible; }

    void update_weather(const WeatherGrid &grid);
    bool has_weather() const { return weather_valid_; }
    void update_wind(const WeatherGrid &grid);

    // Tile streaming.  The app fetches these URLs and hands the decoded pixels
    // back (or calls fail_tile).  Requests are already deduplicated.
    std::vector<TileRequest> prepare_tiles(const Camera &camera, bool online, int max_new,
                                            double now);
    void deliver_tile(uint64_t token, const uint8_t *rgba, int width, int height);
    void deliver_tile(uint64_t token, std::vector<uint8_t> &&rgba, int width, int height);
    void fail_tile(uint64_t token);
    // A request the network refused: park it for two seconds so it cannot be
    // re-asked on the next frame, then let the existing sweeps release it.
    void abandon_tile(uint64_t token);
    TileStats tile_stats() const { return stats_; }
    // Generation of the tile level.  Bumped on every level change; tile
    // requests carry it so the worker can drop imagery for a level the camera
    // has already left before it reads or decodes it.
    uint32_t level_epoch() const { return level_epoch_; }
    // Last frame's tile work, for the stall recorder.
    double last_prepare_ms() const { return last_prepare_ms_; }
    double last_upload_ms() const { return last_upload_ms_; }
    double last_upload_max_ms() const { return last_upload_max_ms_; }
    int last_uploads() const { return last_uploads_; }
    void trim_cache(double now);
    // Uploads at most a few milliseconds' worth of queued tiles.
    void pump_uploads(double budget_seconds);

    void render(const Camera &camera, const SkyState &sky, double now, float frame_dt,
                bool draw_earth = true);
    void draw_orbit_path(const Camera &camera, const std::vector<Vec3> &points, float r, float g,
                         float b, float a);

private:
    bool line_mesh_ready() const;
    struct TileSlot {
        // One texture per tile, as the frozen design requires - but the texture
        // object itself is recycled from a fixed pool.  Creating a texture per
        // tile made the console driver lay out a new surface each time: 80-90 ms
        // routinely and 8.6 s in the worst frame of one trace, all inside a
        // single pump_uploads call.
        GLuint tex_id = 0;
        int pool_index = -1;   // >= 0: owned by tile_pool_, never deleted here
        double last_used = 0;
    };
    // Geographic extent of one Web Mercator tile.  Built once per node when the
    // level is meshed and reused by every draw pass that paints it: the draw
    // loop was calling inverse_mercator twice per tile per pass (~264 a frame
    // at z15) for values that only change with the node.
    struct TileBounds {
        double lon0 = 0, lon1 = 0, merc0 = 0, merc1 = 0, lat0 = 0, lat1 = 0;
    };
    struct TileNode {
        uint64_t key = 0;
        int layer = 0;
        int z = 0;
        int x = 0;
        int y = 0;
        float priority = 0;
        TileBounds bounds;
        // Distance from the camera to the tile centre, stamped once when the
        // node is built.  The request order is sorted on it; computing the
        // great-circle twice per comparison was the expensive part of a pan.
        float cam_dist = 0;
    };
    struct Pending {
        double started = 0;
        bool overlay = false;
    };
    // Uniform handles for the tile shader, resolved once per linked program.
    // The tile pass writes ten uniforms for each of ~130 nodes; going through
    // Shader::set_*() costs two hashed lookups (~2,600 a frame at z15) on top
    // of the driver call, so the hot loop holds the handles and calls
    // glUniform*() itself.
    struct TileUniforms {
        GLuint program = 0;
        GLint radius = -1;
        GLint lon0 = -1, lon1 = -1, merc0 = -1, merc1 = -1;
        GLint night_mix = -1, overlay_mode = -1;
        GLint night_lights = -1, deep_color = -1, flat_map = -1;
        GLint uv_origin = -1, uv_scale = -1;
    };
    TileUniforms tile_uniforms_;

    void draw_base(const Camera &camera, const SkyState &sky, double now);
    void draw_tiles(const Camera &camera, const SkyState &sky, double now);
    void draw_weather(const Camera &camera, const SkyState &sky);
    void draw_atmosphere(const Camera &camera, const SkyState &sky);
    void draw_lines(const Camera &camera, double now);
    void draw_wind(const Camera &camera, float dt);
    void update_particles(float dt, const Camera &camera);
    void build_line_layer(const std::string &path, float radius_ratio, float r, float g, float b,
                          float a, std::vector<float> &out, int &count);
    void build_admin1_layer(const std::string &path, float radius_ratio, float r, float g, float b,
                            float a, std::vector<float> &out, int &count);
    std::string tile_url(int layer, int z, int x, int y) const;
    std::string tile_cache(int layer, int z, int x, int y) const;
    static TileBounds tile_bounds(int z, int x, int y);
    static uint64_t tile_key(int layer, int z, int x, int y);
    bool tile_loaded(uint64_t key) const;
    bool key_useful(uint64_t key) const;
    // Queue-full flood control: evict the oldest queued tile that neither this
    // frame nor the held level needs, so the newest arrival still gets in.
    bool evict_stale_queued(double now);

    Shader earth_shader_;
    Shader tile_shader_;
    Shader weather_shader_;
    Shader atmosphere_shader_;
    Shader line_shader_;

    Mesh sphere_;
    Mesh tile_grid_;
    Mesh quad_;
    Texture2D day_;
    Texture2D night_;
    Texture2D clouds_;
    Texture2D ocean_;
    // Fields that are refreshed while the app runs are double buffered: the new
    // pixels go into the texture the last drawn frame did NOT sample, and the
    // buffers are swapped when the upload is complete.  Writing into a texture
    // the GPU still had queued is what the glFinish calls around these updates
    // were guarding - at the cost of a 0.5-1.7 s freeze on every refresh, and
    // still with a crash reported minutes later.
    Texture2D weather_tex_[2];
    Texture2D global_temp_tex_[2];
    Texture2D global_pressure_tex_[2];
    int weather_tex_cur_ = 0;
    int temp_tex_cur_ = 0;
    // Set by the first successful upload of the 0.25 degree temperature field.
    // The two temp textures are created zeroed at init (the R8 value 0 decodes
    // to -90 C), so "id != 0" says nothing about the data being there; the
    // shader's fine path is gated on this flag instead.
    bool temp_hi_valid_ = false;
    int pressure_tex_cur_ = 0;
    Texture2D weather_cloud_tex_;
    Texture2D pressure_lut_tex_;
    Texture2D temp_lut_tex_;
    Texture2D gis_cloud_tex_;
    Texture2D gis_rain_tex_;
    Texture2D gis_cloud_west_tex_;
    Texture2D gis_cloud_himawari_tex_;
    Texture2D gis_cloud_meteosat_tex_;
    Texture2D gis_cloud_iodc_tex_;
    Texture2D global_cloud_tex_;
    Texture2D global_rain_tex_;
    // The grid texture is uploaded at the top of the next draw, never in the
    // same frame as a burst of fetches: that burst is where the driver trapped,
    // three builds running, always right after this upload.
    std::vector<uint8_t> pending_grid_pixels_;
    bool grid_tex_pending_ = false;
    bool pressure_hi_res_ = false;
    int pressure_precision_ = 0;   // 0 unprobed, 16 unorm, 15 half float, 8 byte
    Texture2D coast_sdf_tex_;
    Texture2D dem_tex_;        // 0.2 degree global elevation, sqrt-encoded R8
    Texture2D dem_coarse_tex_; // 0.6 degree model-scale mean, sqrt-encoded R8
    double rain_file_stamp_ = 0;
    double rain_next_check_ = 0;
    // A changed asset waits for a settled frame: the 4096x2048 upload is tens
    // of MB on the render thread and was the visible hitch every 60 s.
    bool rain_reload_pending_ = false;
    Texture2D rain_lut_tex_;
    Texture2D snow_lut_tex_;
    double cloud_file_stamp_ = 0;
    double cloud_next_check_ = 0;
    bool cloud_reload_pending_ = false;
    Texture2D empty_overlay_;

    std::unordered_map<uint64_t, TileSlot> tiles_;
    // Decoded tiles waiting for a texture slot.  Uploading a tile on this
    // driver allocates a tiled layout of about 2 MB, which costs more than a
    // frame; the queue keeps that work off the frame that is being drawn.
    struct QueuedTile {
        uint64_t token = 0;
        int width = 0;
        int height = 0;
        std::vector<uint8_t> pixels;
    };
    std::deque<QueuedTile> upload_queue_;
    // Tokens currently sitting in upload_queue_.  Without this, a decoded tile
    // whose request entry was already erased looks "not loaded and not pending"
    // to prepare_tiles, which asks for it again - the duplicate-upload churn.
    std::unordered_set<uint64_t> queued_set_;
    std::unordered_map<uint64_t, Pending> pending_;
    std::unordered_map<uint64_t, double> failed_;
    // Fixed pool of 256x256 RGBA tile textures, recycled through a free list.
    // The pool bounds how many surfaces the driver ever has to lay out.
    std::vector<Texture2D> tile_pool_;
    std::vector<int> tile_pool_free_;
    std::vector<std::pair<int, unsigned>> tile_pool_pending_;   // index, frame to free
    unsigned tile_frame_ = 0;
    // Diagnostics: how often the pool ran dry and how many tile textures exist.
    int pool_starved_ = 0;
    double last_prepare_ms_ = 0, last_upload_ms_ = 0, last_upload_max_ms_ = 0;
    int last_uploads_ = 0;
public:
    int tile_pool_starved() const { return pool_starved_; }
    int tile_pool_size() const { return static_cast<int>(tile_pool_.size()); }
private:
    int tile_textures_live_ = 0;
    GLuint acquire_tile_texture(uint64_t token, int w, int h, int &pool_index);
    void release_tile_texture(TileSlot &slot);
    void drop_tile(uint64_t key);

    std::vector<TileNode> visible_nodes_;
    std::unordered_set<uint64_t> visible_set_;
    TileStats stats_{};

    Mesh border_mesh_;
    Mesh admin1_mesh_;
    int admin1_vertices_ = 0;
    Shader dash_shader_;
    Shader wind2d_shader_;
    GLuint wind_vao_ = 0;
    GLuint wind_vbo_ = 0;
    GLuint wind_ibo_ = 0;
    int border_vertices_ = 0;
    Mesh coastline_mesh_;
    int coastline_vertices_ = 0;

    // A streak is a point on the ground.  Everything screen-space (where it is
    // drawn, how long it looks) is derived from the frame's own camera.
    static constexpr int kWindTrail = 12;   // ribbon samples: bending spread along the streak
    struct Particle {
        double lat = 0, lon = 0;  // ground-locked, the only position stored
        float age = 0, life = 1;
        float fade = 0;           // 0..1 alpha envelope (120 ms in/out)
        float speed = 0;          // m/s, drives length and brightness
        float gust = 1;
        float phase = 0;
        uint32_t rank = 0;        // stable priority for culling
        bool live = false;
        bool dying = false;
    };
    struct WindVertex {
        float x, y;      // CSS px
        float nx, ny;    // unit normal, for the glow pass expansion
        uint8_t r, g, b, a;
    };
    std::vector<Particle> particles_;  // pre-allocated pool
    int wind_live_ = 0;
    double wind_motion_ = 0.0;
    std::vector<WindVertex> wind_vertices_;
    std::vector<uint32_t> wind_indices_;
    float wind_css_w_ = 0;
    float wind_css_h_ = 0;
    float wind_time_ = 0;
    int wind_active_ = 0;        // particles in use at this zoom
    double wind_prev_height_ = 0;  // previous frame's camera height (the zoom)
    double wind_prev_heading_ = 0.0;
    unsigned wind_seed_ = 0x9e3779b9u;
    Camera wind_prev_camera_{};
    bool wind_prev_valid_ = false;
    std::array<std::array<float, WeatherGrid::kCols>, WeatherGrid::kRows> wind_u_{};
    std::array<std::array<float, WeatherGrid::kCols>, WeatherGrid::kRows> wind_v_{};
    bool wind_valid_ = false;
    double last_lat_span_ = 0.0;
    WeatherGrid weather_{};
    bool weather_valid_ = false;
    int weather_layer_ = 0;
    int rain_source_ = 1;  // 0 observed imagery, 1 model field (forecast default)
    float weather_offset_m_ = 0.0f;  // shell radius above the ground, metres
    float weather_opacity_ = 0.78f;
    float isobar_step_ = 4.0f;  // the step the pressure shader is drawing with
    bool wind_visible_ = true;
    bool borders_visible_ = true;
    bool coastlines_visible_ = true;
    bool clouds_visible_ = true;
    MapStyle style_ = MapStyle::Globe;
    int basemap_ = 0;
    // The regions covered by the shipped tile pack, and how deep they go.
    struct PackRegion {
        double lat0 = -90, lon0 = -180, lat1 = 90, lon1 = 180;
        int max_zoom = 0;
        int layer = -1;  // -1 = every layer, otherwise the tile layer id
    };
    std::vector<PackRegion> pack_regions_;
    // Finest level the shipped pack can serve at this point, or -1.
    int pack_cap(double lat, double lon, int layer) const {
        int best = -1;
        for (const PackRegion &region : pack_regions_) {
            if (region.layer >= 0 && region.layer != layer) continue;
            if (lat >= region.lat0 && lat <= region.lat1 && lon >= region.lon0 &&
                lon <= region.lon1)
                best = std::max(best, region.max_zoom);
        }
        return best;
    }
    std::string data_dir_;
    std::string asset_dir_;
    double start_time_ = 0.0;
    // The previous level's tiles stay on screen until the new level has
    // enough imagery to replace them, so a level change never flashes.
    std::vector<TileNode> prev_nodes_;
    // Keys of prev_nodes_ that are actually resident, rebuilt at the top of
    // draw_tiles: a missing visible tile whose parent is already drawn by the
    // held level must not draw that parent again.
    std::unordered_set<uint64_t> prev_drawn_keys_;
    double prev_until_ = 0.0;
    // When the held level is protecting the pool but the new level has nothing
    // resident, the hold only starves the arrivals.  -1 = not in that state.
    double prev_empty_since_ = -1.0;
    // Hysteresis so a slow zoom does not flip the tile level back and forth.
    int last_tile_z_ = -1;
    uint32_t level_epoch_ = 1;
    static constexpr int kMaxIsobarGaps = 48;
    float isobar_gap_rect_[kMaxIsobarGaps * 4] = {};
    float isobar_gap_rot_[kMaxIsobarGaps * 2] = {};
    int isobar_gap_count_ = 0;
    double last_height_ = -1.0;
    double last_tile_switch_ = -100.0;
    bool view_moving_ = false;
    double last_motion_ = 0.0;
    // z12/z13/z14 need satellite imagery on a narrow strip of altitude.  This
    // holds the number of online levels above the pack ceiling; each boundary is
    // crossed with 3 km of hysteresis so a slow zoom parked on one cannot flip
    // the level every frame.
    int cap_extra_tier_ = 3;
    int current_base_layer_ = -1;
    // Uploads pause briefly when a texture layout turns slow, so the driver's
    // one-time slow phase cannot hold the frame rate down.
    double upload_pause_until_ = 0.0;
    // Camera height for the frame the uploader is running in; the pause length
    // depends on it (a slow tile at 50 km is not a driver-wide slow phase).
    double upload_camera_height_ = 0.0;
    int last_probe_z_ = -1;
    bool ready_ = false;
};

}  // namespace nimbus::gfx
