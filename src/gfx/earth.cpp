#include "gfx/earth.hpp"

#include "gfx/rain_scale.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <set>
#include <vector>

#include "diag/trace.hpp"
#include "platform/platform.hpp"
#include "stb_image.h"

namespace nimbus::gfx {

namespace {

// Tunable: the brightest the cloud layer may get, so borders and place names
// read through it at every zoom.
constexpr float kCloudMaxAlpha = 0.19f;

// Clouds are drawn on the rainfall screen from the worker's amount frame, at
// the low cap.  The five-view satellite fallback stays off there: that is what
// painted grey-white over the whole map.
constexpr bool kCloudsOnRainScreen = true;

// The GIBS five-view fallback never draws over the rainfall heatmap.
constexpr bool kCloudFallbackOnRainScreen = false;

// State/province outlines come as one polyline per region, so every shared
// border is present twice and drew as two dots.  Quantise each segment and
// keep only its first occurrence.
std::array<int32_t, 4> segment_key(float lon0, float lat0, float lon1, float lat1) {
    int32_t a0 = static_cast<int32_t>(llround(static_cast<double>(lon0) * 10000.0));
    int32_t b0 = static_cast<int32_t>(llround(static_cast<double>(lat0) * 10000.0));
    int32_t a1 = static_cast<int32_t>(llround(static_cast<double>(lon1) * 10000.0));
    int32_t b1 = static_cast<int32_t>(llround(static_cast<double>(lat1) * 10000.0));
    if (a1 < a0 || (a1 == a0 && b1 < b0)) {
        std::swap(a0, a1);
        std::swap(b0, b1);
    }
    return {a0, b0, a1, b1};
}

// The orbital globe hands over to imagery somewhere below 5000 km.  The band
// is wide enough that the two maps cross-fade instead of cutting.
constexpr double kTileBlendHigh = 5.0e6;
constexpr double kTileBlendLow = 4.6e6;


std::string layer_name(int layer) {
    switch (layer) {
        case 0: return "s2cloudless-2025_3857";
        case 1: return "terrain-light_3857";
        case 2: return "osm_3857";
        case 3: return "overlay_3857";
        case 4: return "esri-street";
        case 5: return "esri-imagery";
        case 6: return "esri-topo";
        case 8: return "carto-light";
        case 9: return "esri-terrain";
        case 10: return "wikimedia";
        case 11: return "opentopo";
        default: return "esri-labels";
    }
}

const char *layer_ext(int layer) {
    return layer == 2 || layer == 3 || layer == 7 || layer == 8 || layer == 10 || layer == 11
               ? "png"
               : "jpg";
}

int base_layer(MapStyle style, int z, int basemap) {
    // Globe: the bundled day/night texture from orbit, then Esri World
    // Imagery close in — no highways, no baked city names, nothing to read
    // except terrain.  The app draws its own city card and fields on top.
    if (style == MapStyle::Globe) return basemap == 1 ? 9 : 5;
    // Satellite tiles come from Esri's World Imagery at every zoom: one host
    // for the whole view, no per-host pacing, and it answers far faster than
    // the EOX cloudless mosaic that used to serve the lower zooms.
    if (style == MapStyle::Satellite) return 5;
    if (style == MapStyle::Atlas) return z <= 14 ? 1 : 6;
    return z <= 14 ? 2 : 4;
}

int overlay_layer(MapStyle style, int z) {
    if (style == MapStyle::Globe) return -1;
    if (style == MapStyle::Streets) return -1;
    // Boundary labels are unreadable on a whole-globe view, and skipping them
    // there halves the number of requests the first frame has to wait for.
    if (z <= 3) return -1;
    if (style == MapStyle::Satellite) return 7;         // same host as the imagery
    if (style == MapStyle::Atlas && z >= 15) return -1;  // Esri topo has labels
    return 3;
}

double mercator_y(double lat_degrees) {
    const double lat = clamp(lat_degrees, -85.05112878, 85.05112878) * kDeg;
    return std::log(std::tan(kPi * 0.25 + lat * 0.5));
}

double inverse_mercator(double y) {
    return std::atan(std::sinh(y)) / kDeg;
}

struct GroundBox {
    double lat_n = 85;
    double lat_s = -85;
    double lon_w = -180;
    double lon_e = 180;
};

GroundBox screen_ground_box(const Camera &camera) {
    GroundBox box;
    const Vec3 focus = latlon_to_unit(camera.lat, camera.lon);
    const double horizon = std::acos(clamp(static_cast<double>(kEarthRadius) /
                                                std::max(static_cast<double>(camera.eye.length()),
                                                         kEarthRadius),
                                            -1.0, 1.0));
    const double ox = camera.eye.x, oy = camera.eye.y, oz = camera.eye.z;
    double min_lat = 90, max_lat = -90, min_lon = 180, max_lon = -180;
    bool any = false;
    const float margins[] = {-1.1f, 0.0f, 1.1f};
    for (float ny : margins) {
        for (float nx : margins) {
            const Vec3 d = camera.ray_direction(nx, ny);
            const double b = ox * d.x + oy * d.y + oz * d.z;
            const double c = ox * ox + oy * oy + oz * oz - kEarthRadius * kEarthRadius;
            const double disc = b * b - c;
            Vec3 hit;
            if (disc >= 0.0) {
                double t = -b - std::sqrt(std::max(0.0, disc));
                if (t <= 0) t = -b + std::sqrt(std::max(0.0, disc));
                if (t <= 0) continue;
                hit = Vec3(ox + d.x * t, oy + d.y * t, oz + d.z * t);
            } else {
                Vec3 tangent = d - focus * d.dot(focus);
                if (tangent.length() < 1e-5f) continue;
                hit = slerp_unit(focus, tangent.normalized(), horizon) *
                      static_cast<float>(kEarthRadius);
            }
            double lat = 0, lon = 0;
            unit_to_latlon(hit, lat, lon);
            const double rel = wrap_longitude(lon - camera.lon);
            min_lat = std::min(min_lat, lat);
            max_lat = std::max(max_lat, lat);
            min_lon = std::min(min_lon, rel);
            max_lon = std::max(max_lon, rel);
            any = true;
        }
    }
    if (!any) return box;
    // A wide margin is cheap on a local pack and means the tiles for the next
    // few screens are already decoded before they are needed, so panning does
    // not reveal squares filling in.  At altitude the margin is what costs the
    // levels: a 42% pad pushed the z6 grid past the 200-tile bound at 2000 km
    // and the camera fell to z5 (z4 at 2300 km).  Above 300 km a small pad
    // keeps the level the zoom asks for.  Below 300 km the pad was 42%, which
    // at 50 km asked for ~2.6x the tiles that fit; the ask was then cut and
    // re-cut every frame, so a pan at z12 kept restarting its downloads.
    // Deep zoom adds two bands under 10 km: at 1-3 km the pad was a fixed
    // 0.02 degrees per side, ~2.2 km, which inflated the box about five times
    // over the screen and pulled the level down with it.  The floor is
    // numerical (1e-6) so the pad is purely the fraction of the view.
    const double h = camera.height;
    const double pad_frac = h < 3000.0 ? 0.05
                            : h < 10000.0 ? 0.10
                            : h < 300000.0 ? 0.18
                                           : 0.05;
    const double pad_lat = std::max(1e-6, (max_lat - min_lat) * pad_frac);
    const double pad_lon = std::max(1e-6, (max_lon - min_lon) * pad_frac);
    box.lat_n = std::min(85.0, max_lat + pad_lat);
    box.lat_s = std::max(-85.0, min_lat - pad_lat);
    box.lon_w = camera.lon + min_lon - pad_lon;
    box.lon_e = camera.lon + max_lon + pad_lon;
    if (box.lon_e - box.lon_w > 350.0) {
        box.lon_w = -180.0;
        box.lon_e = 180.0;
    }
    return box;
}

Texture2D load_r8(const std::string &path) {
    int width = 0, height = 0, channels = 0;
    unsigned char *pixels = stbi_load(path.c_str(), &width, &height, &channels, 1);
    Texture2D texture;
    if (!pixels) {
        std::fprintf(stderr, "[texture] cannot load %s\n", path.c_str());
        return texture;
    }
    texture.create_r8(width, height, pixels, false);
    stbi_image_free(pixels);
    return texture;
}

}  // namespace

// Geographic extent of one Web Mercator tile, built once when the node is
// meshed (see TileNode::bounds).  Kept a member so TileBounds can stay private.
EarthRenderer::TileBounds EarthRenderer::tile_bounds(int z, int x, int y) {
    const int n = 1 << z;
    TileBounds b;
    b.lon0 = static_cast<double>(x) / n * 360.0 - 180.0;
    b.lon1 = static_cast<double>(x + 1) / n * 360.0 - 180.0;
    b.merc0 = kPi * (1.0 - 2.0 * y / n);
    b.merc1 = kPi * (1.0 - 2.0 * (y + 1) / n);
    b.lat0 = inverse_mercator(b.merc0);
    b.lat1 = inverse_mercator(b.merc1);
    return b;
}

uint64_t EarthRenderer::tile_key(int layer, int z, int x, int y) {
    return (static_cast<uint64_t>(layer & 0xF) << 60) |
           (static_cast<uint64_t>(z & 0x3F) << 54) |
           (static_cast<uint64_t>(x & 0x3FFFFFF) << 27) |
           static_cast<uint64_t>(y & 0x3FFFFFF);
}

std::string EarthRenderer::tile_url(int layer, int z, int x, int y) const {
    if (layer == 10) {
        return "https://maps.wikimedia.org/osm-intl/" + std::to_string(z) + "/" +
               std::to_string(x) + "/" + std::to_string(y) + ".png";
    }
    if (layer == 11) {
        return "https://a.tile.opentopomap.org/" + std::to_string(z) + "/" + std::to_string(x) +
               "/" + std::to_string(y) + ".png";
    }
    if (layer == 9) {
        return "https://server.arcgisonline.com/ArcGIS/rest/services/World_Terrain_Base/"
               "MapServer/tile/" + std::to_string(z) + "/" + std::to_string(y) + "/" +
               std::to_string(x);
    }
    if (layer == 8) {
        return "https://a.basemaps.cartocdn.com/light_nolabels/" + std::to_string(z) + "/" +
               std::to_string(x) + "/" + std::to_string(y) + ".png";
    }
    if (layer >= 4) {
        const char *service = layer == 4 ? "World_Street_Map"
                              : layer == 5 ? "World_Imagery"
                              : layer == 6 ? "World_Topo_Map"
                                           : "Reference/World_Boundaries_and_Places";
        return "https://server.arcgisonline.com/ArcGIS/rest/services/" + std::string(service) +
               "/MapServer/tile/" + std::to_string(z) + "/" + std::to_string(y) + "/" +
               std::to_string(x);
    }
    return "https://tiles.maps.eox.at/wmts/1.0.0/" + layer_name(layer) +
           "/default/g/" + std::to_string(z) + "/" + std::to_string(y) + "/" +
           std::to_string(x) + "." + layer_ext(layer);
}

std::string EarthRenderer::tile_cache(int layer, int z, int x, int y) const {
    return layer_name(layer) + "/" + std::to_string(z) + "/" + std::to_string(x) + "_" +
           std::to_string(y) + "." + layer_ext(layer);
}

namespace {
int probe_single_channel_precision();
// Tile surface pool, declared here so init() can pre-create every surface.
// The cache holds up to 320 resident tiles plus indices still in their 3-frame
// release delay, so 384 covers the pool at its historical high-water mark.
constexpr int kTilePoolMax = 384;
constexpr int kTileSize = 256;
}  // namespace

bool EarthRenderer::init(const std::string &asset_dir, const std::string &data_dir) {
    // Optional pack description written next to the tiles:
    //   lat0 lon0 lat1 lon1 max_zoom
    std::string pack_root = asset_dir;
    const std::string assets_suffix = "/assets";
    if (pack_root.size() > assets_suffix.size() &&
        pack_root.compare(pack_root.size() - assets_suffix.size(), assets_suffix.size(),
                          assets_suffix) == 0)
        pack_root.resize(pack_root.size() - assets_suffix.size());
    else if (pack_root == "assets")
        pack_root = ".";
    // Detailed coverage can be several boxes at different depths: a small
    // sharp core and a wider, shallower ring around it.  Each is one line of
    // "lat0 lon0 lat1 lon1 max_zoom"; the legacy single region still works.
    for (const char *name : {"/tilepack/regions.txt", "/tilepack/region.txt"}) {
        FILE *pack = std::fopen((pack_root + name).c_str(), "r");
        if (!pack) continue;
        double lat0 = 0, lon0 = 0, lat1 = 0, lon1 = 0;
        int max_zoom = 5;
        int layer = -1;
        for (;;) {
            char line[256];
            if (!std::fgets(line, sizeof(line), pack)) break;
            if (line[0] == '#' || line[0] == '\n') continue;
            layer = -1;
            const int fields = std::sscanf(line, "%lf %lf %lf %lf %d %d", &lat0, &lon0, &lat1,
                                           &lon1, &max_zoom, &layer);
            if (fields < 5) continue;
            PackRegion region;
            region.lat0 = std::min(lat0, lat1);
            region.lat1 = std::max(lat0, lat1);
            region.lon0 = std::min(lon0, lon1);
            region.lon1 = std::max(lon0, lon1);
            region.max_zoom = std::clamp(max_zoom, 0, 14);
            region.layer = fields >= 6 ? layer : -1;
            pack_regions_.push_back(region);
        }
        std::fclose(pack);
        break;
    }
    asset_dir_ = asset_dir;
    data_dir_ = data_dir;
    start_time_ = platform::monotonic_seconds();

    if (!earth_shader_.build_from_files("earth", asset_dir + "/shaders/earth.vert",
                                        asset_dir + "/shaders/earth.frag"))
        return false;
    if (!tile_shader_.build_from_files("tile", asset_dir + "/shaders/tile.vert",
                                       asset_dir + "/shaders/tile.frag"))
        return false;
    // The weather and atmosphere programs are compiled on their first use: on
    // this driver each compile costs about a second, and a launch that only
    // shows the map should not pay for overlay shaders it may never draw.
    if (!dash_shader_.build_from_files("dash", asset_dir + "/shaders/dash.vert",
                                       asset_dir + "/shaders/dash.frag"))
        return false;
    if (!line_shader_.build_from_files("line", asset_dir + "/shaders/line.vert",
                                       asset_dir + "/shaders/line.frag"))
        return false;

    // Every field texture is created HERE, once, before the first frame draws.
    // Creating a 720x360 or 1440x720 texture inside a draw (or inside a data
    // apply) trapped the console driver at a constant address in five different
    // builds; the only thing those crashes had in common was glTexImage2D of a
    // field texture mid-session.  With the storage allocated up front, the data
    // paths only ever call glTexSubImage2D.
    {
        const std::vector<uint8_t> grid_zeros(720 * 360 * 4, 0);
        weather_tex_[0].create_rgba(720, 360, grid_zeros.data(), false);
        weather_tex_[1].create_rgba(720, 360, grid_zeros.data(), false);
        const std::vector<uint8_t> temp_zeros(1440 * 720, 0);
        global_temp_tex_[0].create_r8(1440, 720, temp_zeros.data(), false);
        global_temp_tex_[1].create_r8(1440, 720, temp_zeros.data(), false);
        if (pressure_precision_ == 0) pressure_precision_ = probe_single_channel_precision();
        const std::vector<uint16_t> pres_zeros(1440 * 720, 0);
        if (pressure_precision_ >= 16) {
            global_pressure_tex_[0].create_r16(1440, 720, pres_zeros.data(), false);
            global_pressure_tex_[1].create_r16(1440, 720, pres_zeros.data(), false);
        } else if (pressure_precision_ == 15) {
            global_pressure_tex_[0].create_r16f(1440, 720, pres_zeros.data(), false);
            global_pressure_tex_[1].create_r16f(1440, 720, pres_zeros.data(), false);
        } else {
            const std::vector<uint8_t> p8(1440 * 720, 0);
            global_pressure_tex_[0].create_r8(1440, 720, p8.data(), false);
            global_pressure_tex_[1].create_r8(1440, 720, p8.data(), false);
        }
        diag::eventf("field textures pre-created grid=%d/%d temp=%d/%d pres=%d/%d prec=%d",
                     weather_tex_[0].id, weather_tex_[1].id, global_temp_tex_[0].id,
                     global_temp_tex_[1].id, global_pressure_tex_[0].id,
                     global_pressure_tex_[1].id, pressure_precision_);
    }
    // Pre-create the whole tile surface pool here, at boot, exactly like the
    // field textures above.  pool growth used to call glTexImage2D whenever a
    // new tile arrived, and a data refresh (grid upload + five satellite
    // frames + new tiles) put ~12 surface layouts a second into the driver -
    // the same mid-session glTexImage2D that trapped the console.  With every
    // surface allocated up front, acquire_tile_texture only ever binds and
    // uploads into memory the driver already owns.
    {
        tile_pool_.reserve(static_cast<size_t>(kTilePoolMax));
        tile_pool_free_.reserve(static_cast<size_t>(kTilePoolMax));
        for (int i = 0; i < kTilePoolMax; ++i) {
            Texture2D surface;
            if (!surface.create_rgba(kTileSize, kTileSize, nullptr, false)) {
                diag::eventf("tile pool pre-create stopped at %d", i);
                break;
            }
            surface.set_filter(true, false);
            tile_pool_.push_back(std::move(surface));
            tile_pool_free_.push_back(i);
        }
        diag::eventf("tile pool pre-created %zu surfaces", tile_pool_.size());
    }
    sphere_ = make_sphere(1.0f, 256, 128);
    tile_grid_ = make_grid(16);
    quad_ = make_quad();
    day_ = load_texture(asset_dir + "/earth_day.jpg", true, false);
    night_ = load_texture(asset_dir + "/earth_night.jpg", true, false);
    clouds_ = load_r8(asset_dir + "/earth_clouds.jpg");
    ocean_ = load_r8(asset_dir + "/earth_ocean.png");
    load_coast_sdf();
    load_elevation();
    {
        // One table for the field and the legend: 256 x 1 RGBA, built from the
        // same stops the legend draws with.
        std::array<uint8_t, RainScale::kLutSize * 4> lut{};
        RainScale::build_lut(lut);
        rain_lut_tex_.create_rgba(RainScale::kLutSize, 1, lut.data(), false);
        RainScale::build_snow_lut(lut);
        snow_lut_tex_.create_rgba(RainScale::kLutSize, 1, lut.data(), false);
        TemperatureScale::build_lut(lut);
        temp_lut_tex_.create_rgba(TemperatureScale::kLutSize, 1, lut.data(), false);
        PressureScale::build_lut(lut);
        pressure_lut_tex_.create_rgba(PressureScale::kLutSize, 1, lut.data(), false);
    }
    if (!day_.id || !night_.id || !clouds_.id || !ocean_.id) {
        std::fprintf(stderr, "[earth] missing core texture\n");
        return false;
    }
    for (Texture2D *texture : {&day_, &night_}) {
        glBindTexture(GL_TEXTURE_2D, texture->id);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glBindTexture(GL_TEXTURE_2D, 0);
    }
    const uint8_t transparent[4] = {0, 0, 0, 0};
    empty_overlay_.create_rgba(1, 1, transparent, false);
    std::vector<float> border_vertices;
    build_line_layer(asset_dir + "/borders.bin", 1.0f, 0.62f, 0.94f, 1.0f, 0.78f,
                     border_vertices, border_vertices_);
    // The same solid weight for the disputed stretches, so the national outline
    // is continuous over Kashmir and Arunachal Pradesh instead of dotted.
    build_line_layer(asset_dir + "/borders_disputed.bin", 1.0f, 0.62f, 0.94f, 1.0f, 0.78f,
                     border_vertices, border_vertices_);
    if (!border_vertices.empty()) {
        border_mesh_.upload(border_vertices.data(), border_vertices.size() * sizeof(float),
                            border_vertices_, GL_LINES, {3, 4});
    }
    std::vector<float> coast_vertices;
    build_line_layer(asset_dir + "/coastlines.bin", 1.0f, 0.55f, 0.88f, 1.0f, 0.55f,
                     coast_vertices, coastline_vertices_);
    if (!coast_vertices.empty()) {
        coastline_mesh_.upload(coast_vertices.data(), coast_vertices.size() * sizeof(float),
                               coastline_vertices_, GL_LINES, {3, 4});
    }

    // State and province boundaries: drawn as dots, below the solid national
    // outlines, only once the camera is close enough for them to mean anything.
    std::vector<float> admin1_vertices;
    build_admin1_layer(asset_dir + "/admin1.bin", 1.0f, 0.82f, 0.89f, 1.0f, 0.60f,
                       admin1_vertices, admin1_vertices_);
    if (!admin1_vertices.empty())
        admin1_mesh_.upload(admin1_vertices.data(), admin1_vertices.size() * sizeof(float),
                            admin1_vertices_, GL_LINES, {3, 4, 1});

    // The driver builds a shader variant the first time a program is drawn
    // with real textures, and that costs about a second on the console.  Draw
    // one pixel of each late-used program here so the boot pays for it, not
    // the first zoom.
    {
        GLint viewport[4] = {0, 0, 1, 1};
        glGetIntegerv(GL_VIEWPORT, viewport);
        glViewport(0, 0, 1, 1);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        const Mat4 identity = Mat4::identity();
        tile_shader_.use();
        tile_shader_.set_mat4("uViewProj", identity.m);
        tile_shader_.set_float("uRadius", static_cast<float>(kEarthRadius));
        tile_shader_.set_float("uLon0", 0.0f);
        tile_shader_.set_float("uLon1", 10.0f);
        tile_shader_.set_float("uMerc0", 0.2f);
        tile_shader_.set_float("uMerc1", 0.1f);
        tile_shader_.set_vec3("uSunDir", 1.0f, 0.0f, 0.0f);
        tile_shader_.set_vec3("uCamPos", 0.0f, 0.0f, static_cast<float>(kEarthRadius * 2));
        tile_shader_.set_float("uNightMix", 0.0f);
        tile_shader_.set_float("uNightStrength", 0.0f);
        tile_shader_.set_float("uNightLights", 0.0f);
        tile_shader_.set_float("uOverlayMix", 0.0f);
        tile_shader_.set_float("uLandShadow", 0.0f);
        tile_shader_.set_float("uOverlayMode", 0.0f);
        tile_shader_.set_float("uSaturation", 1.0f);
        tile_shader_.set_float("uBrightness", 1.0f);
        tile_shader_.set_float("uAlpha", 1.0f);
        tile_shader_.set_float("uTileGain", 1.0f);
        tile_shader_.set_float("uPoleMode", 0.0f);
        tile_shader_.set_vec2("uUVOrigin", 0.0f, 0.0f);
        tile_shader_.set_vec2("uUVScale", 1.0f, 1.0f);
        tile_shader_.set_int("uTile", 0);
        tile_shader_.set_int("uOverlay", 1);
        tile_shader_.set_int("uNightTex", 2);
    tile_shader_.set_int("uOceanMask", 3);
    tile_shader_.set_float("uLandShadow", 1.0f);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, empty_overlay_.id);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, empty_overlay_.id);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, night_.id);
        tile_grid_.draw();
        // The globe, the borders and the atmosphere compile their driver
        // variant on the first draw.  One pixel each, here, so the five-second
        // hang does not land when the boot animation ends.
        earth_shader_.use();
        earth_shader_.set_mat4("uViewProj", identity.m);
        earth_shader_.set_float("uRadius", static_cast<float>(kEarthRadius));
        earth_shader_.set_int("uDayTex", 0);
        earth_shader_.set_int("uNightTex", 1);
        earth_shader_.set_int("uOceanTex", 2);
        earth_shader_.set_int("uCloudTex", 3);
        earth_shader_.set_vec3("uSunDir", 1.0f, 0.0f, 0.0f);
        earth_shader_.set_vec3("uCamPos", 0.0f, 0.0f, static_cast<float>(kEarthRadius * 2));
        earth_shader_.set_float("uTime", 0.0f);
        earth_shader_.set_float("uClouds", 0.0f);
        earth_shader_.set_float("uNightBoost", 1.0f);
        earth_shader_.set_float("uOceanGloss", 0.0f);
        earth_shader_.set_float("uCityGlow", 0.0f);
        earth_shader_.set_float("uBaseFlat", 0.0f);
        earth_shader_.set_float("uMapFloor", 1.0f);
        earth_shader_.set_vec3("uUnderlay", 0.0f, 0.0f, 0.0f);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, day_.id);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, night_.id);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, ocean_.id);
        glActiveTexture(GL_TEXTURE3);
        glBindTexture(GL_TEXTURE_2D, clouds_.id);
        glActiveTexture(GL_TEXTURE0);
        sphere_.draw();

        line_shader_.use();
        line_shader_.set_mat4("uViewProj", identity.m);
        line_shader_.set_vec3("uCamPos", 0.0f, 0.0f, static_cast<float>(kEarthRadius * 2));
        line_shader_.set_float("uRadius", static_cast<float>(kEarthRadius));
        line_shader_.set_float("uAlpha", 0.0f);
        line_shader_.set_vec2("uNdcOffset", 0.0f, 0.0f);
        line_shader_.set_float("uColorMix", 0.0f);
        line_shader_.set_vec3("uLineColor", 0.0f, 0.0f, 0.0f);
        if (border_mesh_.vertex_count > 0) border_mesh_.draw();

        // The weather overlay draws for the first time when its grid arrives,
        // several seconds in; compile it here so that frame stays clean.
        if (weather_shader_.build_from_files("weather", asset_dir + "/shaders/earth.vert",
                                             asset_dir + "/shaders/weather.frag")) {
            weather_shader_.use();
            weather_shader_.set_mat4("uViewProj", identity.m);
            weather_shader_.set_float("uRadius", static_cast<float>(kEarthRadius + 3000.0));
            weather_shader_.set_int("uData", 0);
    weather_shader_.set_int("uOceanMask", 1);
            weather_shader_.set_int("uLayer", 0);
            weather_shader_.set_float("uMoving", 0.0f);
            weather_shader_.set_float("uTempMin", 0.0f);
            weather_shader_.set_float("uTempMax", 1.0f);
            weather_shader_.set_float("uHumidityMin", 0.0f);
            weather_shader_.set_float("uHumidityMax", 1.0f);
            weather_shader_.set_float("uPressureMin", 0.0f);
            weather_shader_.set_float("uPressureMax", 1.0f);
            weather_shader_.set_float("uOpacity", 0.0f);
            weather_shader_.set_float("uContourStep", 4.0f);
            weather_shader_.set_float("uContourAlpha", 0.0f);
            weather_shader_.set_vec3("uSunDir", 1.0f, 0.0f, 0.0f);
            weather_shader_.set_vec3("uCamPos", 0.0f, 0.0f, static_cast<float>(kEarthRadius * 2));
            weather_shader_.set_float("uTime", 0.0f);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, empty_overlay_.id);
            sphere_.draw();
        }

        if (atmosphere_shader_.build_from_files("atmosphere", asset_dir + "/shaders/earth.vert",
                                                 asset_dir + "/shaders/atmosphere.frag")) {
            atmosphere_shader_.use();
            atmosphere_shader_.set_mat4("uViewProj", identity.m);
            atmosphere_shader_.set_float("uRadius", static_cast<float>(kEarthRadius + 95000.0));
            atmosphere_shader_.set_vec3("uSunDir", 1.0f, 0.0f, 0.0f);
            atmosphere_shader_.set_vec3("uCamPos", 0.0f, 0.0f,
                                        static_cast<float>(kEarthRadius * 2));
            atmosphere_shader_.set_float("uNightBoost", 1.0f);
            sphere_.draw();
        }

        if (dash_shader_.valid()) {
            dash_shader_.use();
            dash_shader_.set_mat4("uViewProj", identity.m);
            dash_shader_.set_vec3("uCamPos", 0.0f, 0.0f, static_cast<float>(kEarthRadius * 2));
            dash_shader_.set_float("uRadius", static_cast<float>(kEarthRadius));
            dash_shader_.set_float("uAlpha", 0.0f);
            dash_shader_.set_float("uPeriod", 1.0f);
            dash_shader_.set_vec2("uNdcOffset", 0.0f, 0.0f);
            dash_shader_.set_float("uColorMix", 0.0f);
            dash_shader_.set_vec3("uLineColor", 0.0f, 0.0f, 0.0f);
            if (admin1_mesh_.vertex_count > 0) admin1_mesh_.draw();
        }
        glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        glEnable(GL_DEPTH_TEST);
        glActiveTexture(GL_TEXTURE0);
    }

    // The weather shader is the one program built lazily.  Build and use it
    // here, at 1x1, so the console driver compiles it behind the splash instead
    // of stalling the first temperature frame by ~1.4 s.
    warm_up();
    // The particle population is built on the first frame: its size follows the
    // viewport, and the streaks live in CSS pixels rather than on the globe.
    ready_ = true;
    return true;
}

void EarthRenderer::set_isobar_gaps(const float *rects, const float *rots, int count) {
    isobar_gap_count_ = std::clamp(count, 0, kMaxIsobarGaps);
    for (int i = 0; i < isobar_gap_count_; ++i) {
        for (int k = 0; k < 4; ++k) isobar_gap_rect_[i * 4 + k] = rects[i * 4 + k];
        for (int k = 0; k < 2; ++k) isobar_gap_rot_[i * 2 + k] = rots[i * 2 + k];
    }
}

void EarthRenderer::warm_up() {
    if (!weather_shader_.valid() &&
        !weather_shader_.build_from_files("weather", asset_dir_ + "/shaders/earth.vert",
                                          asset_dir_ + "/shaders/weather.frag"))
        return;
    if (!weather_shader_.valid()) return;
    glViewport(0, 0, 1, 1);
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    weather_shader_.use();
    const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    weather_shader_.set_mat4("uViewProj", identity);
    weather_shader_.set_float("uRadius", static_cast<float>(kEarthRadius));
    weather_shader_.set_int("uData", 0);
    weather_shader_.set_float("uLayer", 0.0f);
    sphere_.draw();
}

void EarthRenderer::release() { ready_ = false; }

void EarthRenderer::build_admin1_layer(const std::string &path, float radius_ratio, float r,
                                       float g, float b, float a, std::vector<float> &out,
                                       int &count) {
    std::FILE *file = std::fopen(path.c_str(), "rb");
    if (!file) return;
    char magic[4];
    uint32_t version = 0, polylines = 0;
    if (std::fread(magic, 1, 4, file) != 4 || std::memcmp(magic, "NIML", 4) != 0 ||
        std::fread(&version, 4, 1, file) != 1 || std::fread(&polylines, 4, 1, file) != 1) {
        std::fclose(file);
        return;
    }
    out.reserve(static_cast<size_t>(polylines) * 60 * 8);
    count = 0;
    std::set<std::array<int32_t, 4>> drawn;
    for (uint32_t i = 0; i < polylines; ++i) {
        uint32_t points = 0;
        if (std::fread(&points, 4, 1, file) != 1) break;
        Vec3 previous;
        float previous_dist = 0.0f, previous_lon = 0.0f, previous_lat = 0.0f;
        bool have_previous = false;
        for (uint32_t j = 0; j < points; ++j) {
            float lon = 0, lat = 0, dist = 0;
            if (std::fread(&lon, 4, 1, file) != 1 || std::fread(&lat, 4, 1, file) != 1 ||
                std::fread(&dist, 4, 1, file) != 1)
                break;
            const Vec3 point = latlon_to_unit(lat, lon) * radius_ratio;
            const std::array<int32_t, 4> key =
                have_previous ? segment_key(previous_lon, previous_lat, lon, lat)
                              : std::array<int32_t, 4>{0, 0, 0, 0};
            if (have_previous && !drawn.insert(key).second) {
                previous = point;
                previous_dist = dist;
                previous_lon = lon;
                previous_lat = lat;
                continue;
            }
            if (have_previous) {
                const float values[] = {previous.x, previous.y, previous.z, r, g, b, a,
                                        previous_dist, point.x, point.y, point.z, r, g, b, a,
                                        dist};
                out.insert(out.end(), values, values + 16);
                count += 2;
            }
            previous = point;
            previous_dist = dist;
            previous_lon = lon;
            previous_lat = lat;
            have_previous = true;
        }
    }
    std::fclose(file);
    (void)version;
}

void EarthRenderer::build_line_layer(const std::string &path, float radius_ratio, float r, float g,
                                     float b, float a, std::vector<float> &out, int &count) {
    std::FILE *file = std::fopen(path.c_str(), "rb");
    if (!file) return;
    char magic[4];
    uint32_t version = 0, polylines = 0;
    if (std::fread(magic, 1, 4, file) != 4 || std::memcmp(magic, "NIML", 4) != 0 ||
        std::fread(&version, 4, 1, file) != 1 || std::fread(&polylines, 4, 1, file) != 1) {
        std::fclose(file);
        return;
    }
    out.reserve(static_cast<size_t>(polylines) * 6 * 7);
    // Layers that share one mesh (country + disputed) accumulate: only a fresh
    // buffer resets the count.  Resetting here silently truncated the mesh to
    // the last layer's lines, which is how the northern border vanished.
    if (out.empty()) count = 0;
    std::set<std::array<int32_t, 4>> drawn;
    for (uint32_t i = 0; i < polylines; ++i) {
        uint32_t points = 0;
        if (std::fread(&points, 4, 1, file) != 1) break;
        Vec3 previous;
        float previous_lon = 0.0f, previous_lat = 0.0f;
        bool have_previous = false;
        for (uint32_t j = 0; j < points; ++j) {
            float lon = 0, lat = 0;
            if (std::fread(&lon, 4, 1, file) != 1 || std::fread(&lat, 4, 1, file) != 1) break;
            const Vec3 point = latlon_to_unit(lat, lon) * radius_ratio;
            if (have_previous) {
                const std::array<int32_t, 4> key = segment_key(previous_lon, previous_lat, lon, lat);
                if (drawn.insert(key).second) {
                    const float values[] = {previous.x, previous.y, previous.z, r, g, b, a,
                                            point.x, point.y, point.z, r, g, b, a};
                    out.insert(out.end(), values, values + 14);
                    count += 2;
                }
            }
            previous = point;
            previous_lon = lon;
            previous_lat = lat;
            have_previous = true;
        }
    }
    std::fclose(file);
    (void)version;
}


namespace {
// Satellite cloud/rain frames arrive at 4096x2048 RGBA (32 MB each, six of them
// resident).  They are smooth, low-frequency fields seen through a thin
// composite, so half resolution is indistinguishable on a TV and quarters the
// bytes.  Box-filtered 2x2, alpha preserved.
void halve_image(std::vector<uint8_t> &pixels, int &width, int &height) {
    if (width < 2048 || height < 1024) return;
    const int w = width / 2, h = height / 2;
    std::vector<uint8_t> out(static_cast<size_t>(w) * h * 4);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t o = (static_cast<size_t>(y) * w + x) * 4;
            for (int c = 0; c < 4; ++c) {
                const size_t i00 = (static_cast<size_t>(y * 2) * width + x * 2) * 4 + c;
                const size_t i01 = i00 + 4;
                const size_t i10 = i00 + static_cast<size_t>(width) * 4;
                const size_t i11 = i10 + 4;
                out[o + c] = static_cast<uint8_t>(
                    (pixels[i00] + pixels[i01] + pixels[i10] + pixels[i11] + 2) / 4);
            }
        }
    }
    // Swap the downsized rows into place, then release the full-size frame here
    // rather than at return: the caller keeps holding this vector across the
    // next texture step, so the old block would stay resident next to the new
    // one for the whole upload.  The 4 MB/8 MB overlap during the loop itself is
    // inherent to any downsample that allocates its output.
    out.swap(pixels);
    std::vector<uint8_t>().swap(out);
    width = w;
    height = h;
}
}  // namespace

void EarthRenderer::set_cloud_image(std::vector<uint8_t> pixels, int width, int height) {
    if (width <= 0 || height <= 0) return;
    halve_image(pixels, width, height);
    if (gis_cloud_tex_.width == 0) gis_cloud_tex_.create_rgba(width, height, pixels.data(), false);
    else gis_cloud_tex_.update_rgba(width, height, pixels.data());
    glBindTexture(GL_TEXTURE_2D, gis_cloud_tex_.id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void EarthRenderer::set_rain_image(std::vector<uint8_t> pixels, int width, int height) {
    if (width <= 0 || height <= 0) return;
    halve_image(pixels, width, height);
    if (gis_rain_tex_.width == 0) gis_rain_tex_.create_rgba(width, height, pixels.data(), false);
    else gis_rain_tex_.update_rgba(width, height, pixels.data());
    glBindTexture(GL_TEXTURE_2D, gis_rain_tex_.id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void EarthRenderer::set_cloud_image_west(std::vector<uint8_t> pixels, int width, int height) {
    if (width <= 0 || height <= 0) return;
    halve_image(pixels, width, height);
    if (gis_cloud_west_tex_.width == 0) gis_cloud_west_tex_.create_rgba(width, height, pixels.data(), false);
    else gis_cloud_west_tex_.update_rgba(width, height, pixels.data());
    glBindTexture(GL_TEXTURE_2D, gis_cloud_west_tex_.id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void EarthRenderer::set_cloud_image_himawari(std::vector<uint8_t> pixels, int width, int height) {
    if (width <= 0 || height <= 0) return;
    halve_image(pixels, width, height);
    if (gis_cloud_himawari_tex_.width == 0) gis_cloud_himawari_tex_.create_rgba(width, height, pixels.data(), false);
    else gis_cloud_himawari_tex_.update_rgba(width, height, pixels.data());
    glBindTexture(GL_TEXTURE_2D, gis_cloud_himawari_tex_.id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void EarthRenderer::set_cloud_image_iodc(std::vector<uint8_t> pixels, int width, int height) {
    if (width <= 0 || height <= 0) return;
    halve_image(pixels, width, height);
    if (gis_cloud_iodc_tex_.width == 0) gis_cloud_iodc_tex_.create_rgba(width, height, pixels.data(), false);
    else gis_cloud_iodc_tex_.update_rgba(width, height, pixels.data());
    glBindTexture(GL_TEXTURE_2D, gis_cloud_iodc_tex_.id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void EarthRenderer::refresh_global_rain(double now) {
    if (now < rain_next_check_) return;
    rain_next_check_ = now + 60.0;
    const std::string path = asset_dir_ + "/rain.png";
    struct stat st {};
    if (stat(path.c_str(), &st) != 0) return;
    const double stamp = static_cast<double>(st.st_mtime);
    if (stamp == rain_file_stamp_ && global_rain_tex_.id != 0) return;
    // Never pay a 32 MB texture upload on a frame the camera is moving under:
    // re-check in 2 s and load on the first settled check.  The 60 s stamp
    // check itself stays, so the frame is picked up the moment it changes.
    if (view_moving_) {
        if (!rain_reload_pending_) {
            rain_reload_pending_ = true;
            diag::event("rain reload deferred: view moving");
        }
        rain_next_check_ = now + 2.0;
        return;
    }
    diag::event("rain reload begin");
    Texture2D texture = load_r8(path);
    if (texture.id == 0) return;
    texture.set_filter(true, true);
    // release() defers the delete by three frames, so the move is safe without a
    // pipeline drain.  A glFinish here froze the app for ~0.5 s every hour.
    global_rain_tex_ = std::move(texture);
    rain_file_stamp_ = stamp;
    rain_reload_pending_ = false;
    diag::eventf("rain reload done %dx%d", global_rain_tex_.width, global_rain_tex_.height);
    std::fprintf(stderr, "[rain] frame loaded %dx%d\n", global_rain_tex_.width,
                 global_rain_tex_.height);
}

void EarthRenderer::refresh_global_cloud(double now) {
    if (now < cloud_next_check_) return;
    cloud_next_check_ = now + 60.0;
    const std::string path = asset_dir_ + "/cloud.png";
    struct stat st {};
    if (stat(path.c_str(), &st) != 0) return;
    const double stamp = static_cast<double>(st.st_mtime);
    if (stamp == cloud_file_stamp_ && global_cloud_tex_.id != 0) return;
    if (view_moving_) {
        if (!cloud_reload_pending_) {
            cloud_reload_pending_ = true;
            diag::event("cloud reload deferred: view moving");
        }
        cloud_next_check_ = now + 2.0;
        return;
    }
    diag::event("cloud reload begin");
    Texture2D texture = load_r8(path);
    if (texture.id == 0) return;
    // Trilinear with mipmaps: magnification stays smooth and minification does
    // not sparkle, which is what removes the blocky pixels when zooming in.
    texture.set_filter(true, true);
    // Same as the rain frame: the old texture is freed by the deferred list.
    global_cloud_tex_ = std::move(texture);
    cloud_file_stamp_ = stamp;
    cloud_reload_pending_ = false;
    diag::eventf("cloud reload done %dx%d", global_cloud_tex_.width, global_cloud_tex_.height);
    std::fprintf(stderr, "[cloud] frame loaded %dx%d\n", global_cloud_tex_.width,
                 global_cloud_tex_.height);
}

void EarthRenderer::load_elevation() {
    // ETOPO 2022 60 arc-second subsampled to 0.2 degrees, stored 16-bit in the
    // asset.  Uploaded as TWO 8-bit textures rather than one 16-bit texture with
    // mipmaps: generating a mip chain for GL_R16 is what the console driver
    // choked on, and it took the app down with it.  Height is sqrt-encoded, so a
    // 0-9000 m range still resolves ~16 m near sea level and ~40 m at 3 km - far
    // finer than the lapse correction needs.
    const std::string path = asset_dir_ + "/elevation.bin";
    std::FILE *file = std::fopen(path.c_str(), "rb");
    if (!file) { std::fprintf(stderr, "[dem] cannot open %s\n", path.c_str()); return; }
    uint32_t w = 0, h = 0;
    if (std::fread(&w, 4, 1, file) != 1 || std::fread(&h, 4, 1, file) != 1) {
        std::fclose(file);
        return;
    }
    if (w == 0 || h == 0 || w > 8192 || h > 8192) { std::fclose(file); return; }
    std::vector<uint16_t> field(static_cast<size_t>(w) * h);
    const bool ok = std::fread(field.data(), 2, field.size(), file) == field.size();
    std::fclose(file);
    if (!ok) return;

    std::vector<uint8_t> fine(static_cast<size_t>(w) * h);
    for (size_t i = 0; i < field.size(); ++i) {
        const float metres = static_cast<float>(field[i]) / 6.0f - 500.0f;
        const float t = std::sqrt(std::clamp(metres, 0.0f, 9000.0f) / 9000.0f);
        fine[i] = static_cast<uint8_t>(std::clamp(t, 0.0f, 1.0f) * 255.0f + 0.5f);
    }
    dem_tex_.create_r8(static_cast<int>(w), static_cast<int>(h), fine.data(), false);
    dem_tex_.set_filter(true, false);

    // Model-scale companion.  The coarse grid is 0.2 degrees for either asset:
    // the 0.1 degree field is averaged 2 x 2, the 0.2 degree field is used
    // as-is.  A radius-1 box on that grid is a 0.6 degree window.  That is
    // sharper than the old 1.0 degree mean, so the ridge/valley gradient
    // survives the 0.25 degree model field instead of being spread over four
    // cells.  The coarse texture is smooth by construction and only the
    // difference from the fine field is used.
    //
    // A CENTRED average matters: the earlier 2 x 2 block was taken from the
    // top-left corner, so it sampled half a cell away from the fine texel it
    // was subtracted from.  On any slope that offset is a systematic bias - one
    // side of every ridge read warm, the other cool - which is exactly the kind
    // of false band that was showing along coasts.  Ocean is 0 m, so a coastal
    // cell's mean includes the sea, which is what the model's 2 m temperature
    // actually averages over.
    const float fine_step = 360.0f / static_cast<float>(w);
    const uint32_t factor = std::max(1u, static_cast<uint32_t>(0.2f / fine_step + 0.5f));
    const uint32_t cw = std::max(1u, w / factor), ch = std::max(1u, h / factor);
    std::vector<float> metres(static_cast<size_t>(cw) * ch);
    const float inv_cells = 1.0f / static_cast<float>(factor * factor);
    for (uint32_t y = 0; y < ch; ++y) {
        for (uint32_t x = 0; x < cw; ++x) {
            float sum = 0.0f;
            for (uint32_t dy = 0; dy < factor; ++dy) {
                const uint16_t *row = &field[static_cast<size_t>(y * factor + dy) * w + x * factor];
                for (uint32_t dx = 0; dx < factor; ++dx)
                    sum += std::max(0.0f, static_cast<float>(row[dx]) / 6.0f - 500.0f);
            }
            metres[static_cast<size_t>(y) * cw + x] = sum * inv_cells;
        }
    }
    // Separable centred box, clamped at the edges: O(N), no summed-area table.
    std::vector<float> tmp(metres.size()), blurred(metres.size());
    const int radius = 1;
    const float inv = 1.0f / static_cast<float>(2 * radius + 1);
    for (uint32_t y = 0; y < ch; ++y) {
        const float *row = &metres[static_cast<size_t>(y) * cw];
        float *out = &tmp[static_cast<size_t>(y) * cw];
        float sum = 0.0f;
        for (int k = -radius; k <= radius; ++k)
            sum += row[std::clamp(k, 0, static_cast<int>(cw) - 1)];
        for (uint32_t x = 0; x < cw; ++x) {
            out[x] = sum * inv;
            const int add = std::clamp(static_cast<int>(x) + radius + 1, 0, static_cast<int>(cw) - 1);
            const int sub = std::clamp(static_cast<int>(x) - radius, 0, static_cast<int>(cw) - 1);
            sum += row[add] - row[sub];
        }
    }
    for (uint32_t x = 0; x < cw; ++x) {
        float sum = 0.0f;
        for (int k = -radius; k <= radius; ++k)
            sum += tmp[static_cast<size_t>(std::clamp(k, 0, static_cast<int>(ch) - 1)) * cw + x];
        for (uint32_t y = 0; y < ch; ++y) {
            blurred[static_cast<size_t>(y) * cw + x] = sum * inv;
            const int add = std::clamp(static_cast<int>(y) + radius + 1, 0, static_cast<int>(ch) - 1);
            const int sub = std::clamp(static_cast<int>(y) - radius, 0, static_cast<int>(ch) - 1);
            sum += tmp[static_cast<size_t>(add) * cw + x] - tmp[static_cast<size_t>(sub) * cw + x];
        }
    }
    std::vector<uint8_t> coarse8(blurred.size());
    for (size_t i = 0; i < blurred.size(); ++i) {
        const float t = std::sqrt(std::clamp(blurred[i], 0.0f, 9000.0f) / 9000.0f);
        coarse8[i] = static_cast<uint8_t>(std::clamp(t, 0.0f, 1.0f) * 255.0f + 0.5f);
    }
    dem_coarse_tex_.create_r8(static_cast<int>(cw), static_cast<int>(ch), coarse8.data(), false);
    dem_coarse_tex_.set_filter(true, false);
    std::fprintf(stderr, "[dem] elevation loaded %ux%u (coarse %ux%u, %u px cells, 0.6 deg, no mips)\n",
                 w, h, cw, ch, factor);
}

void EarthRenderer::load_coast_sdf() {
    // Coast signed distance field, built offline from Natural Earth land
    // polygons (public domain, naciscdn.org): distance to the nearest shore in
    // grid cells, positive on land.  The stroke reads it, so it is exact at
    // every zoom.
    // Plain stdio, not <fstream>: the PS5 libc++ does not carry the locale
    // objects iostreams need, and linking them broke the console build.
    const std::string path = asset_dir_ + "/coast_sdf.bin";
    std::FILE *file = std::fopen(path.c_str(), "rb");
    if (!file) return;
    uint32_t w = 0, h = 0;
    if (std::fread(&w, 4, 1, file) != 1 || std::fread(&h, 4, 1, file) != 1) {
        std::fclose(file);
        return;
    }
    if (w == 0 || h == 0 || w > 16384 || h > 8192) {
        std::fclose(file);
        return;
    }
    std::vector<uint8_t> field(static_cast<size_t>(w) * h);
    const bool ok = std::fread(field.data(), 1, field.size(), file) == field.size();
    std::fclose(file);
    if (!ok) return;
    // 8-bit sqrt encoding: 0.5 is the shore, +-1 spans 64 cells.  Finer near the
    // coast than a linear 8-bit field could hold.
    coast_sdf_tex_.create_r8(w, h, field.data(), true);
    coast_sdf_tex_.set_filter(true, true);
    std::fprintf(stderr, "[coast] sdf loaded %ux%u\n", w, h);
}

namespace {
// What precision the driver can hold a single-channel field in.  Probed once
// with a 2x2 texture and a read-back: 16-bit unorm first, half float second,
// 8-bit bytes last (which is what the old build always used, and what the
// contour quantisation came from).
int probe_single_channel_precision() {
    const char *force = std::getenv("NIMBUS_PRESSURE_PRECISION");
    if (force) {
        const int v = std::atoi(force);
        if (v == 8 || v == 15 || v == 16) return v;
    }
    {
        const uint16_t src[4] = {0, 21845, 43690, 65535};
        Texture2D probe;
        if (probe.create_r16(2, 2, src, false)) {
            uint16_t out[4] = {0, 0, 0, 0};
            glBindTexture(GL_TEXTURE_2D, probe.id);
            glPixelStorei(GL_PACK_ALIGNMENT, 2);
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RED, GL_UNSIGNED_SHORT, out);
            glBindTexture(GL_TEXTURE_2D, 0);
            if (out[0] < 600 && out[1] > 21000 && out[1] < 22600 && out[2] > 43000 &&
                out[2] < 44300 && out[3] > 64000) {
                return 16;
            }
        }
    }
    {
        const uint16_t half_one = 0x3C00;   // 1.0 in IEEE half
        const uint16_t src[4] = {0, 0x3800, 0x3C00, half_one};   // 0, .5, 1, 1
        uint16_t src2[4] = {0, 0x3800, 0x3C00, 0x3C00};
        (void)src;
        Texture2D probe;
        if (probe.create_r16f(2, 2, src2, false)) {
            float out[4] = {0, 0, 0, 0};
            glBindTexture(GL_TEXTURE_2D, probe.id);
            glPixelStorei(GL_PACK_ALIGNMENT, 4);
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RED, GL_FLOAT, out);
            glBindTexture(GL_TEXTURE_2D, 0);
            if (out[1] > 0.49f && out[1] < 0.51f && out[2] > 0.99f && out[3] > 0.99f) {
                return 15;
            }
        }
    }
    return 8;
}

uint16_t half_from_float(float f) {
    uint32_t x = 0;
    std::memcpy(&x, &f, sizeof(x));
    const uint32_t sign = (x >> 16) & 0x8000u;
    int exp = static_cast<int>((x >> 23) & 0xFFu) - 127 + 15;
    uint32_t mant = x & 0x7FFFFFu;
    if (exp <= 0) {
        if (exp < -10) return static_cast<uint16_t>(sign);
        mant |= 0x800000u;
        const int shift = 14 - exp;
        uint32_t m = mant >> shift;
        if ((mant >> (shift - 1)) & 1u) ++m;
        return static_cast<uint16_t>(sign | m);
    }
    if (exp >= 31) return static_cast<uint16_t>(sign | 0x7C00u);
    uint32_t m = mant >> 13;
    if (mant & 0x1000u) {
        ++m;
        if (m == 0x400u) {
            m = 0;
            if (++exp >= 31) return static_cast<uint16_t>(sign | 0x7C00u);
        }
    }
    return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exp) << 10) | m);
}
}  // namespace

void EarthRenderer::set_global_pressure(const std::vector<float> &hpa, int width, int height) {
    if (width <= 0 || height <= 0) return;
    const double update_start = platform::monotonic_seconds();
    if (hpa.size() < static_cast<size_t>(width) * static_cast<size_t>(height)) return;
    diag::eventf("pressure update begin %dx%d values=%zu", width, height, hpa.size());
    if (pressure_precision_ == 0) pressure_precision_ = probe_single_channel_precision();
    const size_t n = static_cast<size_t>(width) * static_cast<size_t>(height);
    // The back buffer is the one the last drawn frame did not sample.
    const int back = 1 - pressure_tex_cur_;
    Texture2D &dst = global_pressure_tex_[back];
    // Re-encode only when the field or the format changed; a 15 minute refresh
    // does not need a new texture object (the driver did not survive deleting
    // one it still references, and glGenerateMipmap on this NPOT field killed
    // the console).
    bool ok = false;
    if (pressure_precision_ >= 16) {
        static std::vector<uint16_t> enc;
        enc.resize(n);
        for (size_t i = 0; i < n; ++i) {
            const float v = std::clamp((hpa[i] - 880.0f) / 180.0f, 0.0f, 1.0f);
            enc[i] = static_cast<uint16_t>(v * 65535.0f + 0.5f);
        }
        ok = dst.update_r16_image(width, height, enc.data());
    } else if (pressure_precision_ == 15) {
        static std::vector<uint16_t> enc;
        enc.resize(n);
        for (size_t i = 0; i < n; ++i) {
            const float v = std::clamp((hpa[i] - 880.0f) / 180.0f, 0.0f, 1.0f);
            enc[i] = half_from_float(v);
        }
        ok = dst.update_r16f_image(width, height, enc.data());
    } else {
        static std::vector<uint8_t> enc;
        enc.resize(n);
        for (size_t i = 0; i < n; ++i) {
            const float v = std::clamp((hpa[i] - 880.0f) / 180.0f, 0.0f, 1.0f);
            enc[i] = static_cast<uint8_t>(v * 255.0f + 0.5f);
        }
        dst.update_r8_image(width, height, enc.data());
        ok = dst.id != 0;
    }
    if (!ok) {
        // Whatever the driver refused, fall back one step and try again.
        pressure_precision_ = pressure_precision_ >= 16 ? 15 : 8;
        diag::eventf("pressure texture rejected, retry at precision %d", pressure_precision_);
        std::vector<uint8_t> enc(n);
        for (size_t i = 0; i < n; ++i) {
            const float v = std::clamp((hpa[i] - 880.0f) / 180.0f, 0.0f, 1.0f);
            enc[i] = static_cast<uint8_t>(v * 255.0f + 0.5f);
        }
        dst.update_r8_image(width, height, enc.data());
    }
    dst.set_filter(true, false);
    const GLenum err = glGetError();
    pressure_hi_res_ = dst.id != 0;
    if (pressure_hi_res_) pressure_tex_cur_ = back;   // the new frame samples this one
    // No glFinish: this updates a texture that is not being deleted, and the
    // driver's own serialisation is enough.  The finish used to block the CPU
    // for hundreds of milliseconds while a frame queue full of tile uploads
    // drained, which is what a data refresh looked like on screen.
    diag::eventf("pressure tex id=%u %dx%d precision=%d err=%u in %.1f ms",
                 global_pressure_tex_[pressure_tex_cur_].id, width, height,
                 pressure_precision_, err,
                 (platform::monotonic_seconds() - update_start) * 1000.0);
    std::fprintf(stderr, "[pressure] field loaded %dx%d precision %d in %.1f ms\n", width, height,
                 pressure_precision_, (platform::monotonic_seconds() - update_start) * 1000.0);
}

void EarthRenderer::set_global_temp(std::vector<uint8_t> pixels, int width, int height) {
    if (width <= 0 || height <= 0) return;
    if (pixels.size() < static_cast<size_t>(width) * static_cast<size_t>(height)) {
        diag::eventf("temp update rejected: %zu bytes for %dx%d", pixels.size(), width, height);
        return;
    }
    diag::eventf("temp update begin %dx%d bytes=%zu", width, height, pixels.size());
    // Same in-place R8 update as pressure: no texture deletion, no mip chain
    // on the NPOT field.
    const int back = 1 - temp_tex_cur_;
    Texture2D &dst = global_temp_tex_[back];
    dst.update_r8_image(width, height, pixels.data());
    dst.set_filter(true, false);
    if (dst.id != 0) temp_tex_cur_ = back;
    temp_hi_valid_ = dst.id != 0;
    const GLenum err = glGetError();
    diag::eventf("temp tex id=%u %dx%d err=%u", dst.id, width, height, err);
    std::fprintf(stderr, "[temp] field loaded %dx%d\n", width, height);
}

void EarthRenderer::set_global_cloud(std::vector<uint8_t> pixels, int width, int height) {
    if (width <= 0 || height <= 0) return;
    if (weather_cloud_tex_.width == 0) {
        weather_cloud_tex_.create_rgba(width, height, pixels.data(), false);
    } else {
        weather_cloud_tex_.update_rgba(width, height, pixels.data());
    }
    glBindTexture(GL_TEXTURE_2D, weather_cloud_tex_.id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void EarthRenderer::set_cloud_image_meteosat(std::vector<uint8_t> pixels, int width, int height) {
    if (width <= 0 || height <= 0) return;
    halve_image(pixels, width, height);
    if (gis_cloud_meteosat_tex_.width == 0) gis_cloud_meteosat_tex_.create_rgba(width, height, pixels.data(), false);
    else gis_cloud_meteosat_tex_.update_rgba(width, height, pixels.data());
    glBindTexture(GL_TEXTURE_2D, gis_cloud_meteosat_tex_.id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void EarthRenderer::update_weather(const WeatherGrid &grid) {
    weather_ = grid;
    weather_valid_ = grid.valid;
    if (!weather_valid_) return;
    diag::event("grid texture build begin");
    std::vector<uint8_t> pixels;
    grid.build_texture(pixels, 720, 360);
    // Keep the bytes; the GL work happens at the start of the next draw.  Doing
    // it here put a texture create + upload into the same frame as six satellite
    // image uploads, and the driver trapped immediately afterwards every time.
    pending_grid_pixels_ = std::move(pixels);
    grid_tex_pending_ = true;
    diag::event("grid texture queued");
    // The cloud texture is not built from this one-degree grid: it comes from
    // the same GFS field at the model's native 0.25 degrees (set_global_cloud),
    // so the layer keeps its detail when the camera moves in.
}

void EarthRenderer::update_wind(const WeatherGrid &grid) {
    wind_u_ = grid.wind_u;
    wind_v_ = grid.wind_v;
    wind_valid_ = grid.valid;
}

void EarthRenderer::draw_base(const Camera &camera, const SkyState &sky, double now) {
    diag::ProfileScope scope("draw_base");
    earth_shader_.use();
    earth_shader_.set_mat4("uViewProj", camera.view_proj.m);
    const float base_radius = static_cast<float>(
        kEarthRadius - (camera.height < 250000.0 ? std::max(80.0, camera.height * 0.06) : 0.0));
    earth_shader_.set_float("uRadius", base_radius);
    earth_shader_.set_int("uDayTex", 0);
    earth_shader_.set_int("uNightTex", 1);
    earth_shader_.set_int("uOceanTex", 2);
    earth_shader_.set_int("uCloudTex", 3);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, day_.id);
    glActiveTexture(GL_TEXTURE0 + 1);
    glBindTexture(GL_TEXTURE_2D, night_.id);
    glActiveTexture(GL_TEXTURE0 + 2);
    glBindTexture(GL_TEXTURE_2D, ocean_.id);
    glActiveTexture(GL_TEXTURE0 + 3);
    glBindTexture(GL_TEXTURE_2D, clouds_.id);
    earth_shader_.set_vec3("uSunDir", sky.sun_ecef.x, sky.sun_ecef.y, sky.sun_ecef.z);
    earth_shader_.set_vec3("uCamPos", camera.eye.x, camera.eye.y, camera.eye.z);
    earth_shader_.set_float("uTime", static_cast<float>(std::fmod(now, 100000.0)));
    // Globe clouds are a photographic layer for the orbital view.  At city and
    // regional zoom their texels are tens of km wide and the shader's UV drift
    // reads as clouds crawling across the frame edge, so they fade out below
    // 8000 km and are gone by 4000 km.  Above the band the value is unchanged.
    const double globe_cloud_gate = smoothstep(4.0e6, 8.0e6, camera.height);
    earth_shader_.set_float(
        "uClouds", clouds_visible_ ? static_cast<float>((weather_layer_ >= 0 ? 0.30 : 0.72) *
                                                       globe_cloud_gate)
                                  : 0.0f);
    earth_shader_.set_float("uNightBoost", 1.3f);
    earth_shader_.set_float("uOceanGloss", 0.48f);
    earth_shader_.set_float("uCityGlow", 1.0f);
    // Below the orbital hand-over the streamed tile layer owns the ground.
    // The flat slate must be complete *before* the tile layer can have gaps:
    // at 1500-2500 km this was only 0.11-0.42, so a missing tile showed the
    // photographic day globe with clouds for a moment - the flash seen while
    // zooming out.  Ramp it out inside the 5000->4100 km cross-fade instead.
    // Under a missing tile, show the whole-earth globe, not the dark flat
    // slate: a blurry planet at the bottom of a zoom reads as "still loading",
    // a black hole reads as a bug.
    earth_shader_.set_float("uBaseFlat", 0.0f);
    earth_shader_.set_float("uMapFloor",
                           static_cast<float>(smoothstep(5.2e6, 4.4e6, camera.height)));
    const bool atlas = style_ == MapStyle::Atlas;
    const bool streets = style_ == MapStyle::Streets;
    earth_shader_.set_vec3("uUnderlay", streets ? 0.48f : atlas ? 0.36f : 0.035f,
                          streets ? 0.46f : atlas ? 0.34f : 0.050f,
                          streets ? 0.42f : atlas ? 0.30f : 0.062f);
    sphere_.draw();
}


std::vector<TileRequest> EarthRenderer::prepare_tiles(const Camera &camera, bool online,
                                                      int max_new, double now) {
    const double tile_prepare_start = platform::monotonic_seconds();
    struct PrepareTimer {
        EarthRenderer &self;
        double start;
        ~PrepareTimer() { self.last_prepare_ms_ = (platform::monotonic_seconds() - start) * 1000.0; }
    } prepare_timer{*this, tile_prepare_start};
    diag::ProfileScope scope("prepare_tiles_inner");
    std::vector<TileRequest> requests;
    // From orbit the planet is the bundled day/night globe with its clouds and
    // city lights; imagery only takes over as the camera descends.
    if (camera.height > kTileBlendHigh) return requests;
    // Texture creation is the expensive part of a refresh.  While the camera
    // is actually moving it is skipped altogether, so the zoom animation never
    // pays for the map updating underneath it; the moment the camera settles,
    // the queue drains in small slices.
    const double height_delta = last_height_ > 0.0
                                    ? std::fabs(camera.height - last_height_) / last_height_
                                    : 0.0;
    last_height_ = camera.height;
    upload_camera_height_ = camera.height;
    if (height_delta > 0.0006) last_motion_ = now;
    // Upload dispatch.  Texture creation is the expensive part of a refresh
    // (80 ms a tile while the driver is in its slow layout phase), so the work
    // is placed where it cannot be seen:
    //   * an active zoom uploads nothing at all.  The held level draws through
    //     the dolly (draw_tiles) and the queue drains the moment it stops;
    //   * panning keeps one texture per frame so the map still sharpens under
    //     the move instead of freezing on its ancestor;
    //   * a settled view drains a slice sized from the last upload: four times
    //     its cost, so the frame after a cheap upload clears four tiles and a
    //     slow driver backs off to one.  Clamped to 8-50 ms of frame time.
    const bool zooming = std::fabs(height_delta) > 0.002;
    if (!(view_moving_ && zooming)) {
        if (view_moving_ || now - last_motion_ <= 0.18) {
            if (!upload_queue_.empty()) pump_uploads(0.0015);
        } else {
            const double settle_budget =
                std::clamp(4.0 * last_upload_max_ms_ / 1000.0, 0.008, 0.05);
            pump_uploads(settle_budget);
        }
    }
    const int previous_z = last_tile_z_;
    std::vector<TileNode> previous_nodes = std::move(visible_nodes_);
    visible_nodes_.clear();
    visible_set_.clear();
    stats_ = TileStats{};
    const GroundBox box = screen_ground_box(camera);
    const double mpp = std::max(0.05, camera.meters_per_pixel());
    const double cos_lat = std::max(0.08, std::cos(camera.lat * kDeg));
    // One step sharper than a 1:1 tile-to-pixel mapping: enough to keep a
    // 4K panel crisp, without the two steps that quadrupled the tile count and
    // made the earth pass cost 12 ms a frame (most of a 60 Hz budget).
    const double ideal = std::log2(156543.03392 * cos_lat / mpp) + 1.0;
    int z = std::clamp(static_cast<int>(std::lround(ideal)), 3, 18);
    // Keep the tile count sane on a TV connection: one level coarser is four
    // times fewer requests and still reads well at sitting distance.
    if (style_ == MapStyle::Globe) {
        // Inside the detailed region the pack is sharp to its top level; outside
        // it holds the world to z6 (imagery) / z5 (terrain), so the whole map
        // is local and there is never a download to wait for.
        const int outside_cap = basemap_ == 1 ? 5 : 6;
        const int layer_id = basemap_ == 1 ? 9 : 5;
        const int inside_cap = pack_cap(camera.lat, camera.lon, layer_id);
        const int cap = inside_cap >= 0 ? inside_cap : outside_cap;
        // The shipped pack holds the world to z8.  Capping the level there made
        // every close zoom a blurred z8 tile - the pack was the ceiling, not a
        // floor.  Keep the pack as the instant cover (missing tiles draw their
        // ancestor, which is a z8 pack tile) and let the network supply the
        // sharper levels above it.
        // z12 is only usable on satellite imagery below 75 km, z13 below 60 km,
        // z14 below 30 km, z15 below 12 km, z16 below 8 km and z17-z18 (the
        // 1 km floor) below 4 km / 2.5 km; elsewhere keep the old z11 ceiling
        // so higher altitudes are unchanged.  Every boundary carries an 8 %
        // band (4 % either side), which is the guard against a single threshold
        // dropping a level, losing the fine tiles and re-asking for them on
        // alternate frames.  A tier only changes once the camera is clear of
        // the boundary it is crossing.
        auto tier_for = [](double h) {
            if (h < 2500.0) return 10;
            if (h < 4000.0) return 9;
            if (h < 8000.0) return 8;
            if (h < 12000.0) return 7;
            if (h < 30000.0) return 6;
            if (h < 60000.0) return 5;
            if (h < 75000.0) return 4;
            return 3;
        };
        auto tier_ceiling = [](int extra) {
            if (extra == 10) return 2500.0;
            if (extra == 9) return 4000.0;
            if (extra == 8) return 8000.0;
            if (extra == 7) return 12000.0;
            if (extra == 6) return 30000.0;
            if (extra == 5) return 60000.0;
            if (extra == 4) return 75000.0;
            return 1.0e30;
        };
        auto tier_margin = [](int extra) {
            if (extra == 10) return 200.0;   // 8 % of 2.5 km
            if (extra == 9) return 320.0;    // 8 % of 4 km
            if (extra == 8) return 640.0;    // 8 % of 8 km
            if (extra == 7) return 960.0;    // 8 % of 12 km
            if (extra == 6) return 2400.0;   // 8 % of 30 km
            if (extra == 5) return 4800.0;   // 8 % of 60 km
            if (extra == 4) return 6000.0;   // 8 % of 75 km
            return 3000.0;
        };
        const int target_tier = tier_for(camera.height);
        if (target_tier > cap_extra_tier_) {
            // Going finer: only once the camera is inside the new band's margin.
            if (camera.height < tier_ceiling(target_tier) - tier_margin(target_tier)) {
                cap_extra_tier_ = target_tier;
            }
        } else if (target_tier < cap_extra_tier_) {
            // Going coarser: only once it is clear above the ceiling it leaves.
            if (camera.height > tier_ceiling(cap_extra_tier_) + tier_margin(cap_extra_tier_)) {
                cap_extra_tier_ = target_tier;
            }
        }
        const int extra = !online ? 0 : cap_extra_tier_;
        z = std::min(z, cap + extra);
    }
    const double now_seconds = platform::monotonic_seconds();

    // The tile count is the real cost: every missing tile is one decode and
    // one upload.  So the count is used, but only as an upper bound, and the
    // level that is already on screen is kept while it still fits.  Previously
    // the bound silently overrode the zoom hysteresis on every frame, which is
    // what made the level change under a stationary camera and jump two levels
    // at once around 1500 / 2000 km.
    int x0 = 0, x1 = -1, y0 = 0, y1 = -1, grid_w = 0, grid_h = 0;
    auto grid_for = [&](int level) {
        const int n = 1 << level;
        const int a0 = static_cast<int>(std::floor((box.lon_w + 180.0) / 360.0 * n)) - 1;
        const int a1 = static_cast<int>(std::floor((box.lon_e + 180.0) / 360.0 * n)) + 1;
        const int b0 =
            static_cast<int>(std::floor((1.0 - mercator_y(box.lat_n) / kPi) * 0.5 * n)) - 1;
        const int b1 =
            static_cast<int>(std::floor((1.0 - mercator_y(box.lat_s) / kPi) * 0.5 * n)) + 1;
        int width = a1 - a0 + 1;
        int height = b1 - b0 + 1;
        if (width > n) width = n;
        if (height > n) height = n;
        x0 = a0;
        x1 = a0 + width - 1;
        y0 = std::clamp(b0, 0, n - 1);
        y1 = std::clamp(b0 + height - 1, 0, n - 1);
        grid_w = width;
        grid_h = height;
    };
    grid_for(z);
    while (z > 3 && grid_w * grid_h > 200) {
        --z;
        grid_for(z);
    }
    // Hysteresis: stay on the current level while the camera is still inside
    // its band and its tile count is affordable.  This is the fix for the
    // level flapping between sharp and blurred tiles.  Below 300 km the band
    // is wider (1.05 levels) and the hold budget larger (300 tiles): at
    // 50-100 km a z11/z12 pair sat either side of the 0.62 edge and the level
    // alternated every few frames while panning, re-asking for a level it had
    // just thrown away.  Above 300 km nothing changes.
    const bool low_altitude_hold = camera.height < 300000.0;
    const double hysteresis_band = low_altitude_hold ? 1.05 : 0.62;
    const int hold_budget = low_altitude_hold ? 300 : 240;
    if (last_tile_z_ >= 0 && std::fabs(ideal - last_tile_z_) <= hysteresis_band) {
        grid_for(last_tile_z_);
        if (grid_w * grid_h <= hold_budget) z = last_tile_z_;
        else grid_for(z);
    }
    if (z != last_tile_z_) {
        // Rate limit.  A dolly crosses several levels in a second, and each one
        // it commits spends the pool on a level the camera has already left
        // (and starts a fresh epoch that cancels the requests in flight).  While
        // the camera is still moving, keep the level that is on screen: its
        // ancestors overzoom for a moment, which is cheap and invisible, and the
        // switch happens the moment the zoom settles.  The first level is always
        // taken, and a level that no longer fits the count guard is committed
        // regardless so the frame cannot draw an unbounded grid.
        const bool first_level = last_tile_z_ < 0;
        bool commit = first_level || (now_seconds - last_tile_switch_ > 0.12 &&
                                      std::fabs(height_delta) < 0.004);
        if (!commit) {
            grid_for(last_tile_z_);
            if (grid_w * grid_h > hold_budget) {
                grid_for(z);
                commit = true;
            } else {
                z = last_tile_z_;
            }
        }
        if (commit) {
            diag::level_change(last_tile_z_ >= 0);
            last_tile_z_ = z;
            last_tile_switch_ = now_seconds;
            ++level_epoch_;
            if (level_epoch_ == 0) level_epoch_ = 1;
        }
    }
    // Zooming out onto a coarser level: the finer level that is on screen can
    // be held underneath until the new one has arrived.
    const bool zoomed_out = z != previous_z && previous_z > z && !previous_nodes.empty();
    const int n = 1 << z;
    stats_.zoom = z;
    stats_.visible = 0;
    const int base = base_layer(style_, z, basemap_);
    if (base < 0) return requests;
    current_base_layer_ = base;
    // A quick zoom changes level faster than the uploader.  Drop queued tiles
    // that are neither visible, nor an ancestor of a visible tile, nor part of
    // the level being held on screen; otherwise the first post-zoom frames
    // upload stale imagery while the new level is what the user is waiting for.
    if (z != previous_z || view_moving_ || height_delta > 0.0006) {
        for (auto it = upload_queue_.begin(); it != upload_queue_.end();) {
            if (!key_useful(it->token)) {
                queued_set_.erase(it->token);
                it = upload_queue_.erase(it);
            } else {
                ++it;
            }
        }
    }
    int loaded = 0;
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            const int wrapped = ((x % n) + n) % n;
            TileNode node;
            node.layer = base;
            node.z = z;
            node.x = wrapped;
            node.y = y;
            node.key = tile_key(base, z, wrapped, y);
            node.priority = z * 1000.0f;
            // The tile's geographic extent only depends on z/x/y, so it is
            // built once here and reused by every draw pass that paints the
            // node (main pass, ancestor fill and the held level).
            node.bounds = tile_bounds(z, wrapped, y);
            // Same distance the comparator used to compute per comparison, in
            // the same units and with the same arguments, but once per node.
            {
                const double c_lat = camera.lat;
                const double c_lon = camera.lon;
                const double nlon = (static_cast<double>(wrapped) + 0.5) / n * 360.0 - 180.0;
                const double nlat = inverse_mercator(kPi * (1.0 - 2.0 * (y + 0.5) / n));
                node.cam_dist = static_cast<float>(great_circle_degrees(c_lat, c_lon, nlat, nlon));
            }
            visible_nodes_.push_back(node);
            visible_set_.insert(node.key);
            ++stats_.visible;
            if (tile_loaded(node.key)) ++loaded;
        }
    }
    std::sort(visible_nodes_.begin(), visible_nodes_.end(),
              [](const TileNode &a, const TileNode &b) { return a.cam_dist < b.cam_dist; });
    // A fast zoom (a 1.5 %+ height change in one frame) is coalesced: the
    // level it would ask for now is not the level it will draw in 200 ms, and
    // every such request is a decode plus a texture create paid mid-dolly.  A
    // budget of one keeps the dolly nearly free while still letting the level
    // the camera is heading for start immediately - the nearest node (the list
    // is sorted by camera distance) is asked for on every fast-zoom frame, so
    // the coarse level is already decoding when the dolly stops.  Without it a
    // 50 km zoom-out landed on an empty level and waited a full chain of
    // ancestors before the first tile arrived.
    int budget = std::fabs(height_delta) > 0.015 ? 1 : max_new;
    static int dbg = 0;
    for (const TileNode &node : visible_nodes_) {
        if (budget <= 0 || !online) break;
        if (tile_loaded(node.key)) continue;
        // Already decoded and waiting for its upload slot: asking again would
        // only produce a duplicate delivery and a duplicate texture create.
        if (queued_set_.find(node.key) != queued_set_.end()) continue;
        const auto failed = failed_.find(node.key);
        if (failed != failed_.end() && failed->second > now) continue;
        const auto in_flight = pending_.find(node.key);
        if (in_flight != pending_.end()) {
            // A worker that never answered must not leave a permanent hole:
            // after a few seconds, ask again.
            if (now - in_flight->second.started < 8.0) continue;
            pending_.erase(in_flight);
        }
        pending_[node.key] = {now, false};
        TileRequest request;
        request.token = node.key;
        request.url = tile_url(node.layer, node.z, node.x, node.y);
        request.cache_key = tile_cache(node.layer, node.z, node.x, node.y);
        requests.push_back(std::move(request));
        --budget;
    }
    // While the current level streams in, ask for a coarse ancestor per frame
    // so even a cold view has something to draw instead of the bare globe.
    int ancestor_budget = 4;
    for (const TileNode &node : visible_nodes_) {
        if (ancestor_budget <= 0 || !online) break;
        if (tile_loaded(node.key)) continue;
        bool have_ancestor = false;
        uint64_t want = 0;
        for (int k = 3; k <= 6 && node.z - k >= 3; ++k) {
            const uint64_t ak = tile_key(node.layer, node.z - k, node.x >> k, node.y >> k);
            if (tile_loaded(ak) || pending_.find(ak) != pending_.end() ||
                queued_set_.find(ak) != queued_set_.end()) {
                have_ancestor = true;
                break;
            }
            if (!want) want = ak;
        }
        if (have_ancestor || !want) continue;
        const int k = 3;
        const int az = node.z - k;
        pending_[want] = {now, false};
        TileRequest request;
        request.token = want;
        request.url = tile_url(node.layer, az, node.x >> k, node.y >> k);
        request.cache_key = tile_cache(node.layer, az, node.x >> k, node.y >> k);
        requests.push_back(std::move(request));
        --ancestor_budget;
    }
    stats_.loaded = loaded;
    stats_.pending = static_cast<int>(pending_.size());
    stats_.level = z;
    stats_.queue = upload_queue_.size();
    if (z != last_probe_z_) {
        last_probe_z_ = z;
        std::fprintf(stderr, "[tiles] z=%d h=%.0fkm loaded=%d visible=%d resident=%zu\n", z,
                     camera.height / 1000.0, loaded, stats_.visible, tiles_.size());
    }
    // Hold the finer level that was on screen until the new, coarser level is
    // mostly there.  The old code decided this before the tile nodes for the
    // new level existed and read a zeroed ratio, so the hold never happened:
    // every zoom-out level change fell through to the base globe.
    if (zoomed_out) {
        int previous_loaded = 0;
        for (const TileNode &node : previous_nodes)
            if (tile_loaded(node.key)) ++previous_loaded;
        const bool previous_ok =
            previous_loaded * 2 >= static_cast<int>(previous_nodes.size());
        const double coverage = stats_.visible > 0
                                    ? static_cast<double>(stats_.loaded) / stats_.visible
                                    : 1.0;
        // The held level is drawn *and* must never lose its surface, so the hold
        // may only use what the pool can spare on top of the 48 surfaces a trim
        // leaves free for arrivals.  With up to 200 new-level keys on screen plus
        // the held ones, the pool ran out and acquire_tile_texture had to steal a
        // surface that was sampled this very frame - a driver sync inside the
        // frame.  Cap the hold from the pool's own headroom (nearest first), and
        // when there is no headroom at all do not arm the hold this frame: the
        // new level draws its ancestors instead, which is a brief slate rather
        // than a freeze.  Below 3 km the pool is the scarce thing, not the
        // level: a held grid plus a fresh z17 grid do not fit, and the hold only
        // starves the new level, so it is never armed there.
        const int hold_cap =
            camera.height < 3000.0
                ? 0
                : std::max(0, std::min(32, static_cast<int>(tile_pool_free_.size()) - 48));
        if (previous_ok && coverage < 0.8 && hold_cap > 0) {
            diag::level_change(true);
            prev_nodes_ = std::move(previous_nodes);
            if (prev_nodes_.size() > static_cast<size_t>(hold_cap))
                prev_nodes_.resize(static_cast<size_t>(hold_cap));
            prev_until_ = now_seconds + 10.0;
            prev_empty_since_ = -1.0;
        }
        // If that level has nothing to show, keep the hold that is already on
        // screen: a second zoom-out step must not uncover the base.
    } else if (z != previous_z) {
        prev_nodes_.clear();
        prev_empty_since_ = -1.0;
    }
    if (!prev_nodes_.empty()) {
        // Uploads drain at roughly one tile per frame on this driver, so a
        // hundred-tile level takes several seconds: keep the hold long enough
        // for that, release it the moment the new level is 80% there, and let
        // it expire absolutely if that never happens.
        // A hold with nothing resident underneath it is all cost: it protects
        // that many surfaces while the new level has not landed a single tile,
        // so the queue starves and the screen sits on the ancestors.  Once that
        // has been true for 1.5 s, drop the hold and let the new level acquire.
        if (stats_.loaded == 0) {
            if (prev_empty_since_ < 0.0) prev_empty_since_ = now_seconds;
        } else {
            prev_empty_since_ = -1.0;
        }
        const bool hold_starving =
            prev_empty_since_ >= 0.0 && now_seconds - prev_empty_since_ > 1.5;
        if (now_seconds > prev_until_ || hold_starving ||
            (stats_.visible > 0 && stats_.loaded * 5 >= stats_.visible * 4)) {
            prev_nodes_.clear();
            prev_empty_since_ = -1.0;
        } else {
            for (const TileNode &node : prev_nodes_) visible_set_.insert(node.key);
        }
    }

    // While the view is idle and complete, decode the level above it.  A zoom
    // out then crosses into a level that is already in memory instead of
    // waiting for a hundred uploads.
    if (online && z > 3 && stats_.loaded >= stats_.visible && prev_nodes_.empty() &&
        height_delta < 0.012 && upload_queue_.size() < 8) {
        // A couple per frame, never enough to delay the tiles that are on
        // screen; the queue check keeps a pan from flooding the uploader.
        int warm_budget = 2;
        for (const TileNode &node : visible_nodes_) {
            if (warm_budget <= 0) break;
            if (node.x % 2 || node.y % 2) continue;
            const int parent_layer = base_layer(style_, node.z - 1, basemap_);
            if (parent_layer < 0) continue;
            const uint64_t parent_key = tile_key(parent_layer, node.z - 1, node.x >> 1,
                                                 node.y >> 1);
            if (tile_loaded(parent_key) || pending_.find(parent_key) != pending_.end())
                continue;
            pending_[parent_key] = {now, false};
            TileRequest request;
            request.token = parent_key;
            request.url = tile_url(parent_layer, node.z - 1, node.x >> 1, node.y >> 1);
            request.cache_key = tile_cache(parent_layer, node.z - 1, node.x >> 1, node.y >> 1);
            requests.push_back(std::move(request));
            --warm_budget;
        }
    }
    // Overlay requests are only meaningful once the base tile exists.
    if (style_ != MapStyle::Streets) {
        int overlay_budget = std::min(2, max_new);
        for (const TileNode &node : visible_nodes_) {
            if (overlay_budget <= 0) break;
            if (node.z < 10 || node.z > 14) continue;
            if (!tile_loaded(node.key)) continue;
            const int layer = overlay_layer(style_, node.z);
            if (layer < 0) continue;
            const uint64_t key = tile_key(layer, node.z, node.x, node.y);
            if (tile_loaded(key) || pending_.find(key) != pending_.end()) continue;
            const auto failed = failed_.find(key);
            if (failed != failed_.end() && failed->second > now) continue;
            pending_[key] = {now, true};
            TileRequest request;
            request.token = key;
            request.url = tile_url(layer, node.z, node.x, node.y);
            request.cache_key = tile_cache(layer, node.z, node.x, node.y);
            requests.push_back(std::move(request));
            --overlay_budget;
        }
    }
    if (dbg < 4) {
        std::fprintf(stderr, "[tiles] style=%d z=%d base=%d nodes=%zu reqs=%zu\n",
                     static_cast<int>(style_), z, base, visible_nodes_.size(), requests.size());
        ++dbg;
    }
    scope.set_detail("z=%d vis=%d loaded=%d reqs=%zu queue=%zu", z, stats_.visible,
                     stats_.loaded, requests.size(), upload_queue_.size());
    return requests;
}

void EarthRenderer::deliver_tile(uint64_t token, std::vector<uint8_t> &&rgba, int width, int height) {
    diag::ProfileScope scope("deliver_tile");
    scope.set_detail("token=%llu %dx%d", static_cast<unsigned long long>(token), width, height);
    const auto pending = pending_.find(token);
    if (pending != pending_.end()) pending_.erase(pending);
    if (rgba.empty() || width <= 0 || height <= 0) {
        failed_[token] = platform::monotonic_seconds() + 45.0;
        return;
    }
    // The view may have moved while this request was in flight; do not pay
    // for a texture that can never be drawn.
    if (!key_useful(token)) return;
    // Never queue a tile that is already on the GPU or already waiting: the
    // old code popped the front when the queue was full, the dropped token was
    // no longer "pending", and prepare_tiles immediately asked for it again.
    // That loop re-decoded and re-created hundreds of 2 MB textures per second
    // and eventually pushed the driver into its 80 ms allocation phase.
    if (tiles_.find(token) != tiles_.end()) return;
    if (!queued_set_.insert(token).second) return;
    if (upload_queue_.size() >= 64) {
        // Full queue: make room by evicting the oldest tile that neither this
        // frame nor the held level needs.  The old code kept the queue and
        // dropped this arrival, which under a pan meant the visible tiles were
        // the ones refused while stale ones sat in front of them.  If nothing is
        // evictable the arrival is still dropped and retried shortly.
        const double drop_now = platform::monotonic_seconds();
        if (!evict_stale_queued(drop_now)) {
            queued_set_.erase(token);
            failed_[token] = drop_now + 1.5;
            return;
        }
    }
    QueuedTile queued;
    queued.token = token;
    queued.width = width;
    queued.height = height;
    queued.pixels = std::move(rgba);
    upload_queue_.push_back(std::move(queued));
    scope.set_detail("queued token=%llu %dx%d queue=%zu", static_cast<unsigned long long>(token),
                     width, height, upload_queue_.size());
}

void EarthRenderer::deliver_tile(uint64_t token, const uint8_t *rgba, int width, int height) {
    diag::ProfileScope scope("deliver_tile_copy");
    scope.set_detail("token=%llu %dx%d", static_cast<unsigned long long>(token), width, height);
    const auto pending = pending_.find(token);
    if (pending != pending_.end()) pending_.erase(pending);
    if (!rgba || width <= 0 || height <= 0) {
        failed_[token] = platform::monotonic_seconds() + 45.0;
        return;
    }
    if (!key_useful(token)) return;
    // Same rules as the move overload: no duplicate work, no dropped queue.
    if (tiles_.find(token) != tiles_.end()) return;
    if (!queued_set_.insert(token).second) return;
    if (upload_queue_.size() >= 64) {
        const double drop_now = platform::monotonic_seconds();
        if (!evict_stale_queued(drop_now)) {
            queued_set_.erase(token);
            failed_[token] = drop_now + 1.5;
            return;
        }
    }
    // Queue it: the texture is created on a later frame, inside a small time
    // budget, so a burst of decoded tiles can never stall a zoom.
    QueuedTile queued;
    queued.token = token;
    queued.width = width;
    queued.height = height;
    queued.pixels.assign(rgba, rgba + static_cast<size_t>(width) * height * 4);
    upload_queue_.push_back(std::move(queued));
    scope.set_detail("queued token=%llu %dx%d queue=%zu", static_cast<unsigned long long>(token),
                     width, height, upload_queue_.size());
}

bool EarthRenderer::evict_stale_queued(double now) {
    // Drop the oldest tile nothing on screen needs: front-to-back, so the tiles
    // the previous frames queued for a view that has already been left go first.
    // visible_set_ covers this frame's nodes and the held level (prev_nodes_ is
    // inserted into it while the hold is active), so membership is one lookup.
    for (auto it = upload_queue_.begin(); it != upload_queue_.end(); ++it) {
        if (visible_set_.find(it->token) != visible_set_.end()) continue;
        bool held = false;
        for (const TileNode &n : prev_nodes_) {
            if (n.key == it->token) {
                held = true;
                break;
            }
        }
        if (held) continue;
        queued_set_.erase(it->token);
        failed_[it->token] = now + 2.0;
        upload_queue_.erase(it);
        return true;
    }
    return false;
}

void EarthRenderer::abandon_tile(uint64_t token) {
    // The network refused the request (its own queue full, or it is closing).
    // Forgetting the token entirely made it re-askable on the very next frame,
    // so a full net queue was hammered with the same 32 tokens at 60 Hz and
    // every refusal was paid for again by prepare_tiles.  Park it on both
    // books for two seconds instead: failed_ is the backstop the ask loop tests
    // first, and pending_ carries the same horizon by back-dating the start
    // time, so it expires through the existing 8 s stale-request path.
    const double now = platform::monotonic_seconds();
    failed_[token] = now + 2.0;
    pending_[token] = Pending{now - 6.0, false};
}

void EarthRenderer::fail_tile(uint64_t token) {
    pending_.erase(token);
    failed_[token] = platform::monotonic_seconds() + 35.0;
}

bool EarthRenderer::tile_loaded(uint64_t key) const { return tiles_.find(key) != tiles_.end(); }

bool EarthRenderer::key_useful(uint64_t key) const {
    const int layer = static_cast<int>((key >> 60) & 0xF);
    const int kz = static_cast<int>((key >> 54) & 0x3F);
    const int kx = static_cast<int>((key >> 27) & 0x3FFFFFF);
    const int ky = static_cast<int>(key & 0x3FFFFFF);
    auto covers = [&](const TileNode &n) {
        if (n.layer != layer || n.z < kz) return false;
        const int k = n.z - kz;
        return (n.x >> k) == kx && (n.y >> k) == ky;
    };
    for (const auto &n : visible_nodes_) if (covers(n)) return true;
    for (const auto &n : prev_nodes_) if (covers(n)) return true;
    // An overlay tile is useful while its base tile is visible/ancestral.
    if (layer != current_base_layer_ && current_base_layer_ >= 0) {
        const uint64_t base_key = tile_key(current_base_layer_, kz, kx, ky);
        if (visible_set_.find(base_key) != visible_set_.end()) return true;
        for (const auto &n : visible_nodes_) {
            if (n.layer != current_base_layer_ || n.z < kz) continue;
            const int k = n.z - kz;
            if ((n.x >> k) == kx && (n.y >> k) == ky) return true;
        }
    }
    return false;
}

// --- tile texture pool -----------------------------------------------------
// The cache is bounded at 320 tiles but the *texture objects* used to be made
// and destroyed one per tile, so every pan and every level change asked the
// driver for a new surface.  On the console that layout is 80-90 ms in the good
// case; one trace frame spent 8.6 s in it, and a data refresh spent 1.7 s.
// A fixed pool means the driver lays out 320 surfaces once, and after that an
// upload is a plain glTexSubImage2D into memory it already owns.
namespace {
// The pool constants live near the top of the file so init() can pre-create the
// surfaces; the note there explains the sizing.
}  // namespace

GLuint EarthRenderer::acquire_tile_texture(uint64_t token, int w, int h, int &pool_index) {
    pool_index = -1;
    if (w != kTileSize || h != kTileSize) return 0;   // odd size: one-off texture
    if (!tile_pool_free_.empty()) {
        pool_index = tile_pool_free_.back();
        tile_pool_free_.pop_back();
        return tile_pool_[static_cast<size_t>(pool_index)].id;
    }
    if (static_cast<int>(tile_pool_.size()) >= kTilePoolMax) {
        // Pool full.  Reclaim the least recently used tile that is NOT drawn
        // this frame: during a level change the previous level's tiles are
        // protected and the new level then has nowhere to go, which is the
        // stall-and-flicker the pool was supposed to end.  A tile outside
        // visible_set_ was not sampled by this frame, so its surface can take
        // the new pixels now instead of waiting three frames.
        uint64_t victim = 0;
        double oldest = 1e18;
        for (const auto &entry : tiles_) {
            if (entry.first == token) continue;
            if (visible_set_.find(entry.first) != visible_set_.end()) continue;
            if (entry.second.pool_index < 0) continue;
            if (entry.second.last_used < oldest) {
                oldest = entry.second.last_used;
                victim = entry.first;
            }
        }
        if (victim == 0) {
            // Every resident surface is on screen or held this frame.  Taking
            // one was the freeze: the driver had to stall until the frame that
            // was sampling it finished, on the render thread, mid-frame.  Starve
            // the arrival instead - pump_uploads puts it back at the head of the
            // queue and stops for the frame, so the tile lands the moment a
            // surface frees.  (pump_uploads counts the starve.)
            static double last_starve_log = -1e18;
            const double now = platform::monotonic_seconds();
            if (now - last_starve_log > 1.0) {
                last_starve_log = now;
                diag::eventf("tile pool: all %zu surfaces in use, upload deferred",
                             tile_pool_.size());
            }
            return 0;
        }
        if (victim != 0) {
            const int idx = tiles_[victim].pool_index;
            tiles_[victim].pool_index = -1;
            tiles_[victim].tex_id = 0;
            tiles_.erase(victim);
            pool_index = idx;
            return tile_pool_[static_cast<size_t>(idx)].id;
        }
        return 0;
    }
    // No surface is available and the pool is already at its pre-created size;
    // never create one here (that is the mid-session glTexImage2D that trapped
    // the driver).  Starve this tile instead - it keeps its ancestor and the
    // next pump retries once a surface frees.
    diag::eventf("tile pool exhausted (%zu surfaces, no reclaimable tile)",
                 tile_pool_.size());
    return 0;
}

void EarthRenderer::release_tile_texture(TileSlot &slot) {
    if (slot.pool_index >= 0) {
        // Not immediately: a frame already queued may still be sampling it.
        tile_pool_pending_.emplace_back(slot.pool_index, tile_frame_ + 1);
        slot.pool_index = -1;
    } else if (slot.tex_id != 0) {
        gfx::defer_delete(slot.tex_id);   // one-off texture from an odd size
    }
    slot.tex_id = 0;
}

void EarthRenderer::drop_tile(uint64_t key) {
    const auto it = tiles_.find(key);
    if (it == tiles_.end()) return;
    release_tile_texture(it->second);
    tiles_.erase(it);
}

void EarthRenderer::pump_uploads(double budget_seconds) {
    last_uploads_ = 0;
    last_upload_max_ms_ = 0;
    const double upload_stage_start = platform::monotonic_seconds();
    struct UploadTimer {
        EarthRenderer &self;
        double start;
        ~UploadTimer() { self.last_upload_ms_ = (platform::monotonic_seconds() - start) * 1000.0; }
    } upload_timer{*this, upload_stage_start};
    ++tile_frame_;
    for (size_t i = 0; i < tile_pool_pending_.size();) {
        if (static_cast<int>(tile_pool_pending_[i].second) <= static_cast<int>(tile_frame_)) {
            tile_pool_free_.push_back(tile_pool_pending_[i].first);
            tile_pool_pending_[i] = tile_pool_pending_.back();
            tile_pool_pending_.pop_back();
        } else {
            ++i;
        }
    }
    diag::ProfileScope scope("pump_uploads_inner");
    scope.set_detail("budget=%.4f queue=%zu", budget_seconds, upload_queue_.size());
    const double start = platform::monotonic_seconds();
    // While the driver is in its slow layout phase, one upload costs 80-90 ms
    // and would drop the frame rate to ~10 fps.  Pausing keeps the scene at
    // full speed; the phase ends on its own and the queue drains fast after.
    if (start < upload_pause_until_) {
        scope.set_detail("paused queue=%zu", upload_queue_.size());
        return;
    }
    int uploaded = 0;
    // Per-frame cap, not just a time budget.  While the camera is moving the
    // frame belongs to the camera: one upload, two when settled.  The budget is
    // tested *before* the next item, so a single 60 ms layout cannot put two
    // more on the same frame after it.
    const int max_items = view_moving_ ? 1 : 2;
    // One starved item must not hold the whole queue behind it: a tile that
    // cannot get a surface is rotated to the back and the next one is tried.
    // Bounded by the queue length at entry (every iteration removes exactly one
    // element from the front), so a fully saturated pool cannot spin here.
    const size_t attempt_cap = upload_queue_.size();
    size_t attempts = 0;
    bool starved = false;
    while (!upload_queue_.empty() && attempts < attempt_cap) {
        if (uploaded >= max_items) break;
        if (uploaded > 0 && platform::monotonic_seconds() - start >= budget_seconds) break;
        ++attempts;
        QueuedTile item = std::move(upload_queue_.front());
        upload_queue_.pop_front();
        queued_set_.erase(item.token);
        TileSlot slot;
        // Mean luma of this tile: at coarse levels each Esri terrain tile comes
        // from a different source mosaic, so whole tiles sit at different
        // brightness.  Drawing them against one global reference removes those
        // rectangular steps without touching the imagery itself.
        // One texture per tile, no mipmap chain.  The atlas experiment made
        // the driver rewrite a whole surface per tile and paged live tiles
        // out; this path is the one that was stable.
        const double t_upload = platform::monotonic_seconds();
        {
            diag::ProfileScope item_scope("tile_texture");
            item_scope.set_detail("token=%llu %dx%d", static_cast<unsigned long long>(item.token),
                                  item.width, item.height);
            slot.tex_id = acquire_tile_texture(item.token, item.width, item.height,
                                              slot.pool_index);
            if (slot.tex_id != 0) {
                glBindTexture(GL_TEXTURE_2D, slot.tex_id);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, item.width, item.height, GL_RGBA,
                                GL_UNSIGNED_BYTE, item.pixels.data());
                glBindTexture(GL_TEXTURE_2D, 0);
            } else if (item.width != kTileSize || item.height != kTileSize) {
                // Odd size (never seen from the pack or Esri): one texture.
                Texture2D texture;
                texture.create_rgba(item.width, item.height, item.pixels.data(), false);
                slot.tex_id = texture.id;
                texture.id = 0;   // ownership moves to the slot
            } else {
                // Pool dry: rotate this tile to the back and try the next one
                // instead of stopping the frame.  Head-of-queue blocking left a
                // single unacquirable tile in front of a level that was ready to
                // upload, and every frame looked identical while it stayed there.
                // Creating a texture here is exactly the churn the pool exists to
                // prevent, so this item just waits its turn.
                upload_queue_.push_back(std::move(item));
                queued_set_.insert(upload_queue_.back().token);
                ++pool_starved_;
                starved = true;
                if (uploaded > 0) break;   // one success per frame once saturated
                continue;
            }
        }
        const double upload_ms = (platform::monotonic_seconds() - t_upload) * 1000.0;
        diag::upload(upload_ms, upload_queue_.size());
        if (upload_ms > last_upload_max_ms_) last_upload_max_ms_ = upload_ms;
        if (slot.tex_id == 0) {
            // A failed create used to enter tiles_ with id 0, and the tile
            // shader sampled the default texture: an opaque black square.
            failed_[item.token] = platform::monotonic_seconds() + 2.0;
            continue;
        }
        if (upload_ms > 30.0) {
            // A slow layout is the driver rewriting a surface, not one bad
            // tile, and it lasts a few frames wherever the camera is.  The
            // pause is a flat 150 ms: the old height branch kept a 750 ms
            // pause above 200 km, which parked the queue for half a second
            // after a single slow upload and read as the map freezing on its
            // ancestor mid-pan.
            upload_pause_until_ = platform::monotonic_seconds() + 0.15;
            diag::pause();
        }
        slot.last_used = platform::monotonic_seconds();
        const auto existing = tiles_.find(item.token);
        if (existing != tiles_.end()) {
            release_tile_texture(existing->second);
            existing->second = slot;
        } else {
            tiles_.emplace(item.token, slot);
        }
        ++uploaded;
        // Once a starve is seen the pool is saturated: let this one upload land
        // and leave the rest for the next frame instead of hunting for a second.
        if (starved) break;
    }
    scope.set_detail("uploaded=%d queue=%zu budget=%.4f", uploaded, upload_queue_.size(),
                     budget_seconds);
}

void EarthRenderer::trim_cache(double now) {
    diag::tiles(tiles_.size(), 0, last_tile_z_);
    // Ancestors are drawn in place of a tile that has not arrived yet
    // (ancestor_uv in draw_tiles), so evicting one leaves a hole until the child
    // lands.  Never drop an ancestor of this frame's nodes or of the held level,
    // however stale its last_used reads.
    std::unordered_set<uint64_t> ancestor_keys;
    const auto add_ancestors = [&](int layer, int z, int x, int y) {
        for (int k = 1; k <= 3 && z - k >= 3; ++k) {
            ancestor_keys.insert(tile_key(layer, z - k, x >> k, y >> k));
        }
    };
    for (const uint64_t key : visible_set_) {
        add_ancestors(static_cast<int>((key >> 60) & 0xF), static_cast<int>((key >> 54) & 0x3F),
                      static_cast<int>((key >> 27) & 0x3FFFFFF), static_cast<int>(key & 0x3FFFFFF));
    }
    for (const TileNode &node : prev_nodes_) add_ancestors(node.layer, node.z, node.x, node.y);

    // Hard ceiling first, least-recently-used and never the ones on screen.
    // The old rule only evicted tiles older than 60 s, so panning faster than
    // that grew the cache without bound - one texture per tile - until the
    // driver ran out and the app died a few minutes in.
    // The ceiling is derived from the pool, not a constant: it must always
    // leave 64 surfaces free so an arrival never has to steal one that this
    // frame is sampling (that steal was a driver sync inside the frame), and
    // the low water sits 60 below it so a trim does not thrash.
    const int low_water = std::max(120, std::min(320, static_cast<int>(tile_pool_.size()) - 64) - 60);
    const int ceiling = low_water + 60;
    if (static_cast<int>(tiles_.size()) > ceiling) {
        std::vector<std::pair<double, uint64_t>> candidates;
        candidates.reserve(tiles_.size());
        for (const auto &entry : tiles_) {
            if (visible_set_.find(entry.first) != visible_set_.end()) continue;
            if (ancestor_keys.find(entry.first) != ancestor_keys.end()) continue;
            candidates.emplace_back(entry.second.last_used, entry.first);
        }
        std::sort(candidates.begin(), candidates.end());
        for (const auto &c : candidates) {
            if (static_cast<int>(tiles_.size()) <= low_water) break;
            // Release the texture before dropping the slot: this loop used to
            // erase the map entry only, so every evicted tile left its GL
            // texture behind and the pool dried up (pool_starved_ climbing,
            // tiles stuck on their ancestor) after a few minutes of panning.
            const auto victim = tiles_.find(c.second);
            if (victim != tiles_.end()) release_tile_texture(victim->second);
            tiles_.erase(c.second);
        }
    }
    if (static_cast<int>(tiles_.size()) < low_water) return;
    for (auto it = tiles_.begin(); it != tiles_.end();) {
        if (visible_set_.find(it->first) == visible_set_.end() &&
            ancestor_keys.find(it->first) == ancestor_keys.end() &&
            now - it->second.last_used > 60.0) {
            release_tile_texture(it->second);
            it = tiles_.erase(it);
        } else {
            ++it;
        }
        if (tiles_.size() < 200) break;
    }
    for (auto it = failed_.begin(); it != failed_.end();) {
        // failed_ holds an absolute retry deadline (now + 2 s) for tiles whose
        // texture could not be created, so the prune compares against now, not
        // now - 30: the old test kept dead tokens for 28 s and every one of
        // them suppressed a fresh request for that tile.
        if (it->second < now) it = failed_.erase(it);
        else ++it;
    }
}

void EarthRenderer::draw_tiles(const Camera &camera, const SkyState &sky, double now) {
    diag::ProfileScope scope("draw_tiles");
    if (visible_nodes_.empty()) return;
    // Imagery fades in between 5000 km and 4100 km, so the hand-off from the
    // blue marble reads as a descent rather than a map swap.
    const float tile_alpha =
        static_cast<float>(smoothstep(kTileBlendHigh, kTileBlendLow, camera.height));
    if (tile_alpha <= 0.01f) return;
    const double base_offset = clamp(camera.height * 0.0012, 1.5, 6000.0);
    // Depth is on: without it every tile on the far side of the planet painted
    // over the near ones, which is what turned the map into a patchwork of
    // continents at orbital zoom.  Each quad is a polygonal chord, so it is
    // lifted by the sag of its own curvature and always sits above the globe.
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_TRUE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    tile_shader_.use();
    tile_shader_.set_float("uAlpha", tile_alpha);
    tile_shader_.set_mat4("uViewProj", camera.view_proj.m);
    tile_shader_.set_int("uTile", 0);
    tile_shader_.set_int("uOverlay", 1);
    tile_shader_.set_int("uNightTex", 2);
    tile_shader_.set_int("uOceanMask", 3);
    tile_shader_.set_float("uLandShadow", 1.0f);
    tile_shader_.set_vec3("uSunDir", sky.sun_ecef.x, sky.sun_ecef.y, sky.sun_ecef.z);
    tile_shader_.set_vec3("uCamPos", camera.eye.x, camera.eye.y, camera.eye.z);
    tile_shader_.set_float("uOverlayMix", 0.92f);
    tile_shader_.set_float("uOverlayMode", 0.0f);
    // Below 300 km the imagery is shown as the source renders it: the global
    // grade (saturation and brightness) is a look for the orbital map, and at
    // city zoom it turned the pack's JPEG tiles yellow against the network's
    // fresh ones, so the same field flipped colour as tiles swapped.
    const bool close_zoom = camera.height < 300000.0;
    tile_shader_.set_float("uSaturation",
                           close_zoom ? 1.0f
                                      : (style_ == MapStyle::Satellite ? 1.08f
                                         : style_ == MapStyle::Globe   ? 0.90f
                                                                       : 1.0f));
    tile_shader_.set_float("uBrightness",
                           close_zoom ? 1.0f
                                      : (style_ == MapStyle::Satellite ? 1.08f
                                         : style_ == MapStyle::Globe   ? 0.96f
                                                                       : 1.0f));
    tile_shader_.set_float("uNightStrength",
                           style_ == MapStyle::Globe ? 0.62f
                           : style_ == MapStyle::Satellite ? 0.36f
                                                           : 0.40f);
    glActiveTexture(GL_TEXTURE0 + 2);
    glBindTexture(GL_TEXTURE_2D, night_.id);
    glActiveTexture(GL_TEXTURE0 + 3);
    glBindTexture(GL_TEXTURE_2D, ocean_.id);

    tile_shader_.set_vec2("uUVOrigin", 0.0f, 0.0f);
    tile_shader_.set_vec2("uUVScale", 1.0f, 1.0f);
    tile_shader_.set_float("uPoleMode", 0.0f);

    // Resolve the per-tile uniform handles once per linked program and write
    // the values that do not change between tiles (night lights, the deep
    // ocean reference and the flat-map flag) a single time per frame.
    TileUniforms &tu = tile_uniforms_;
    if (tu.program != tile_shader_.id()) {
        tu.program = tile_shader_.id();
        tu.radius = tile_shader_.external("uRadius");
        tu.lon0 = tile_shader_.external("uLon0");
        tu.lon1 = tile_shader_.external("uLon1");
        tu.merc0 = tile_shader_.external("uMerc0");
        tu.merc1 = tile_shader_.external("uMerc1");
        tu.night_mix = tile_shader_.external("uNightMix");
        tu.overlay_mode = tile_shader_.external("uOverlayMode");
        tu.night_lights = tile_shader_.external("uNightLights");
        tu.deep_color = tile_shader_.external("uDeepColor");
        tu.flat_map = tile_shader_.external("uFlatMap");
        tu.uv_origin = tile_shader_.external("uUVOrigin");
        tu.uv_scale = tile_shader_.external("uUVScale");
    }
    glUniform1f(tu.night_lights, 0.0f);
    // One deep-ocean reference for every imagery tile.  Applied only to dark
    // water pixels, so the coast keeps its sediment and shelf detail.
    glUniform3f(tu.deep_color, 0.05f, 0.16f, 0.30f);
    glUniform1f(tu.flat_map, basemap_ == 1 ? 1.0f : 0.0f);
    float overlay_mode = 0.0f;
    glUniform1f(tu.overlay_mode, overlay_mode);
    GLuint last_tex = 0;

    // A tile that has not arrived yet is drawn from its nearest loaded
    // ancestor: the map keeps showing the previous level's imagery while the
    // next level streams in, instead of flashing to the bare globe.
    auto ancestor_uv = [&](uint64_t key, const TileNode &node, float &u0, float &v0,
                           float &du) -> uint64_t {
        const int layer = static_cast<int>((key >> 60) & 0xF);
        // Two levels is the reach of the held level during a dolly; walking to
        // six meant up to six hash lookups per missing tile per frame, and the
        // deep ones only ever found a blurry patch far below the transition.
        for (int k = 1; k <= 2 && node.z - k >= 3; ++k) {
            const int az = node.z - k;
            const int ax = node.x >> k;
            const int ay = node.y >> k;
            const uint64_t ak = tile_key(layer, az, ax, ay);
            if (tiles_.find(ak) == tiles_.end()) continue;
            const int span = 1 << k;
            u0 = static_cast<float>(node.x - (ax << k)) / span;
            v0 = static_cast<float>(node.y - (ay << k)) / span;
            du = 1.0f / span;
            return ak;
        }
        return 0;
    };

    // key is the texture; the quad it is painted on comes from the *node*.
    // Conflating the two put an ancestor's whole area on screen with a corner
    // of its texture stretched across it, which is the stray patch that
    // appeared for a frame or two during a zoom.
    auto draw_one = [&](uint64_t key, int quad_z, const TileBounds &b, bool overlay, float u0,
                        float v0, float du, double lift) {
        const auto found = tiles_.find(key);
        if (found == tiles_.end()) return;
        const int layer = static_cast<int>((key >> 60) & 0xF);
        const Vec3 center = latlon_to_unit((b.lat0 + b.lat1) * 0.5,
                                           (b.lon0 + b.lon1) * 0.5);
        const float ndl = center.dot(sky.sun_ecef);
        const float night = 1.0f - smoothstep(-0.16, 0.22, ndl);
        const double tile_span = 2.0 * kPi / (double)(1 << quad_z);
        const double sag = kEarthRadius * (1.0 - std::cos(tile_span * 0.5 / 16.0));
        const double offset = std::max(base_offset, sag * 1.35 + 60.0) + lift;
        glUniform1f(tu.radius,
                    static_cast<float>(kEarthRadius + offset + (overlay ? 1.2 : 0.0)));
        glUniform1f(tu.lon0, static_cast<float>(b.lon0));
        glUniform1f(tu.lon1, static_cast<float>(b.lon1));
        glUniform1f(tu.merc0, static_cast<float>(b.merc0));
        glUniform1f(tu.merc1, static_cast<float>(b.merc1));
        glUniform1f(tu.night_mix, night);
        if (overlay != (overlay_mode > 0.5f)) {
            overlay_mode = overlay ? 1.0f : 0.0f;
            glUniform1f(tu.overlay_mode, overlay_mode);
        }
        glUniform2f(tu.uv_origin, u0, v0);
        glUniform2f(tu.uv_scale, du, du);
        if (found->second.tex_id != last_tex) {
            last_tex = found->second.tex_id;
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, last_tex);
        }
        // Blend is already on for the whole pass (see draw_tiles): the overlay
        // tiles are the same source-over blend, so re-enabling it per tile and
        // disabling it afterwards only cost state changes.
        tile_grid_.draw();
        (void)layer;
    };

    // Levels change in one step, never tile by tile: while the new level is
    // still loading, the level we were already looking at stays on screen
    // underneath it.  That is what makes a zoom read as a smooth optical zoom
    // instead of a patchwork of squares appearing at different times.
    //
    // The held level is only a base layer, never a replacement.  The old gate
    // returned here until 80 % of the new level had loaded, so a zoom-out that
    // held the previous level drew that level and nothing else: the finer
    // tiles already on the GPU were hidden for the whole dolly and the map
    // only updated once the camera stopped.  Now every frame draws the held
    // level first and then the current nodes, each missing tile filling from
    // its nearest loaded ancestor and sharpening in place as its own lands.
    prev_drawn_keys_.clear();
    for (const TileNode &node : prev_nodes_) {
        if (tiles_.find(node.key) != tiles_.end()) {
            prev_drawn_keys_.insert(node.key);
            draw_one(node.key, node.z, node.bounds, false, 0.0f, 0.0f, 1.0f, -2.0);
        }
    }
    for (const TileNode &node : visible_nodes_) {
        const TileBounds &nb = node.bounds;
        if (tiles_.find(node.key) != tiles_.end()) {
            draw_one(node.key, node.z, nb, false, 0.0f, 0.0f, 1.0f, 0.0);
        } else {
            float u0 = 0.0f, v0 = 0.0f, du = 1.0f;
            const uint64_t ancestor = ancestor_uv(node.key, node, u0, v0, du);
            // The held level was drawn a moment ago, underneath this quad: if
            // that pass already painted this tile's parent, fill from it is a
            // second full draw of the same four corners for no pixel.
            const int layer = static_cast<int>((node.key >> 60) & 0xF);
            const bool covered =
                node.z > 3 && prev_drawn_keys_.count(tile_key(layer, node.z - 1, node.x >> 1,
                                                              node.y >> 1)) != 0;
            if (ancestor && !covered) draw_one(ancestor, node.z, nb, false, u0, v0, du, 0.0);
        }
        // Polar caps: Mercator stops at 85.05 degrees, so the top and bottom
        // rows are stretched over the last few degrees.
        const int nz = 1 << node.z;
        if (node.y == 0 || node.y == nz - 1) {
            const auto found = tiles_.find(node.key);
            if (found != tiles_.end()) {
                const int layer = static_cast<int>((node.key >> 60) & 0xF);
                tile_shader_.set_float("uPoleMode", node.y == 0 ? 1.0f : -1.0f);
                draw_one(tile_key(layer, node.z, node.x, node.y), node.z, nb, false, 0.0f, 0.0f,
                         1.0f, 0.5);
                tile_shader_.set_float("uPoleMode", 0.0f);
            }
        }
    }
    for (const TileNode &node : visible_nodes_) {
        if (node.z < 10) continue;
        const int layer = overlay_layer(style_, node.z);
        if (layer < 0) continue;
        draw_one(tile_key(layer, node.z, node.x, node.y), node.z, node.bounds, true, 0.0f, 0.0f,
                 1.0f, 1.2);
    }
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
    (void)now;
}

void EarthRenderer::draw_weather(const Camera &camera, const SkyState &sky) {
    if (grid_tex_pending_ && !pending_grid_pixels_.empty()) {
        grid_tex_pending_ = false;
        const int back = 1 - weather_tex_cur_;
        Texture2D &dst = weather_tex_[back];
        if (dst.width == 0) dst.create_rgba(720, 360, pending_grid_pixels_.data(), false);
        else dst.update_rgba(720, 360, pending_grid_pixels_.data());
        if (dst.id != 0) weather_tex_cur_ = back;
        pending_grid_pixels_.clear();
        pending_grid_pixels_.shrink_to_fit();
        diag::eventf("grid tex applied id=%u err=%u", dst.id, glGetError());
    }
    diag::ProfileScope scope("draw_weather");
    // With no weather layer selected but wind switched on, the wind speed is
    // the field: the same terrain heatmap, read from the texture's alpha.
    const int layer = (weather_layer_ < 0 && wind_visible_) ? 3 : weather_layer_;
    if (!weather_valid_ || layer < 0 || layer > 3) return;
    if (!weather_shader_.valid() &&
        !weather_shader_.build_from_files("weather", asset_dir_ + "/shaders/earth.vert",
                                          asset_dir_ + "/shaders/weather.frag"))
        return;
    const double offset = clamp(camera.height * 0.0018, 3000.0, 12000.0);
    weather_offset_m_ = static_cast<float>(offset);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_FALSE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_CULL_FACE);
    weather_shader_.use();
    weather_shader_.set_mat4("uViewProj", camera.view_proj.m);
    weather_shader_.set_float("uRadius", static_cast<float>(kEarthRadius + offset));
    weather_shader_.set_int("uData", 0);
    weather_shader_.set_int("uOceanMask", 1);
    weather_shader_.set_int("uLayer", layer);
    // Cost switch, not a look: while the camera moves the fine temperature
    // field is sampled with one tap instead of the 16-tap bicubic.  Explicitly
    // cleared every frame so a settled view is byte-identical to before.
    weather_shader_.set_float("uMoving", view_moving_ ? 1.0f : 0.0f);
    // Absolute scale, not the field's own min/max: the colours then mean the
    // same thing everywhere and always match the legend.
    weather_shader_.set_float("uTempMin", TemperatureScale::kLow);
    weather_shader_.set_float("uTempMax", TemperatureScale::kLow + TemperatureScale::kSpan);
    weather_shader_.set_float("uHumidityMin", weather_.humidity_min);
    weather_shader_.set_float("uHumidityMax", weather_.humidity_max);
    weather_shader_.set_float("uPressureMin", weather_.pressure_min);
    weather_shader_.set_float("uPressureMax", weather_.pressure_max);
    float layer_opacity = weather_opacity_;
    // Temperature draws solid: at 0.85 the basemap diluted every difference,
    // which is why 27 C and 29 C looked like the same yellow.
    if (layer == 0) layer_opacity = 1.0f;
    if (layer == 1) layer_opacity = 0.75f;  // rainfall reads as a data layer
    // Pressure used to draw at 0.22, which is why the screen looked like lines
    // over a blank map whenever the fine field had not arrived: the fallback
    // path in the console was nearly transparent.  A pressure map is a filled
    // map, so it draws at full strength.
    // The tint sits on the bottom layer, under the field, so the isobars and the
    // wind streaks stay on top of it.  For that tint to be seen at all the field
    // has to be a wash rather than a coat of paint.
    else if (layer == 2) layer_opacity = 0.85f;
    else if (layer == 3) layer_opacity = std::min(0.94f, weather_opacity_ * 1.04f);
    weather_shader_.set_float("uOpacity", layer_opacity);
    weather_shader_.set_float("uScrim", 0.0f);
    weather_shader_.set_float("uScrimAlpha", 0.0f);
    weather_shader_.set_float("uCloudLayer", 0.0f);
    weather_shader_.set_float("uGisCloud", 0.0f);
    weather_shader_.set_float("uGisRain", 0.0f);
    weather_shader_.set_int("uCloudTex", 2);
    {
        static const bool pressure_debug = std::getenv("NIMBUS_PRESSURE_DEBUG") != nullptr;
        weather_shader_.set_float("uPressureDebug", pressure_debug ? 1.0f : 0.0f);
    }
    weather_shader_.set_int("uCoastSdf", 12);
    weather_shader_.set_vec2("uCoastSdfSize", static_cast<float>(coast_sdf_tex_.width),
                             static_cast<float>(coast_sdf_tex_.height));
    weather_shader_.set_float("uCoastCellDeg", 360.0f / std::max(1, coast_sdf_tex_.width));
    glActiveTexture(GL_TEXTURE0 + 12);
    glBindTexture(GL_TEXTURE_2D, coast_sdf_tex_.id);
    // The rain bar and its curve: the legend draws from the same table.
    weather_shader_.set_int("uRainLut", 8);
    weather_shader_.set_int("uSnowLut", 9);
    weather_shader_.set_vec4("uRainTicks", RainScale::kTicks[0], RainScale::kTicks[1],
                             RainScale::kTicks[2], RainScale::kTicks[3]);
    weather_shader_.set_vec4("uRainFracs", RainScale::kTickAt[0], RainScale::kTickAt[1],
                             RainScale::kTickAt[2], RainScale::kTickAt[3]);
    weather_shader_.set_float("uRainDryRate", RainScale::kRainDryRate);
    weather_shader_.set_float("uRainFullRate", RainScale::kRainFullRate);
    weather_shader_.set_float("uRainAlphaDry", RainScale::kRainAlphaDry);
    weather_shader_.set_float("uRainAlphaWet", RainScale::kRainAlphaWet);
    weather_shader_.set_float("uRainMaxRate", 40.0f);
    weather_shader_.set_float("uCloudMaxAlpha", kCloudMaxAlpha);
    weather_shader_.set_vec2("uDataSize", static_cast<float>(weather_tex_[weather_tex_cur_].width),
                             static_cast<float>(weather_tex_[weather_tex_cur_].height));
    glActiveTexture(GL_TEXTURE0 + 8);
    glBindTexture(GL_TEXTURE_2D, rain_lut_tex_.id);
    glActiveTexture(GL_TEXTURE0 + 9);
    glBindTexture(GL_TEXTURE_2D, snow_lut_tex_.id);
    // Isobars every 4 hPa at every zoom; the width is handled in the shader.
    // Isobar density the way the wind streaks are budgeted: a target number of
    // lines across the view that rises with zoom, then the interval that
    // achieves it for this field.  Zoomed out you get the big systems; zoomed
    // in the same field is divided finer.
    // The isobar interval is LOCKED to a zoom band.  Recomputing it from the
    // visible field every frame made the whole contour pattern shift and blink
    // while panning, and the per-frame sampling was work the console paid for
    // on every frame of a drag.  It now changes only when the camera crosses a
    // band boundary, or when new data arrives.
    float iso_step_global = 4.0f;
    {
        const double h = std::max(1.0, static_cast<double>(camera.height));
        int band = 0;
        const double edges[] = {1.0e5, 2.5e5, 5.0e5, 1.0e6, 2.0e6, 4.0e6, 8.0e6, 1.6e7};
        for (double e : edges)
            if (h > e) ++band;

        static int cached_band = -1;
        static double cached_stamp = -1.0;
        static float cached_step = 4.0f;
        const double stamp = weather_.updated_unix;
        if (band != cached_band || stamp != cached_stamp) {
            cached_band = band;
            cached_stamp = stamp;
            // band 0 is the closest zoom: many lines.  band 7 is the whole
            // planet: few, or the globe turns into a moire.
            int target = 30;
            if (band >= 1) target = 24;
            if (band >= 2) target = 18;
            if (band >= 3) target = 14;
            if (band >= 4) target = 10;
            if (band >= 5) target = 8;
            if (band >= 6) target = 6;
            if (band >= 7) target = 5;
            // Range of the field on screen at the moment the band is entered.
            const double rr = static_cast<double>(kEarthRadius);
            const double visible_deg =
                2.0 * std::acos(std::min(1.0, rr / (rr + h))) * 180.0 / kPi;
            float lo_v = 1e9f, hi_v = -1e9f;
            if (weather_valid_) {
                for (int i = 0; i <= 8; ++i) {
                    for (int j = 0; j <= 8; ++j) {
                        const double lat = camera.lat + (i / 8.0 - 0.5) * visible_deg;
                        if (lat < -89.0 || lat > 89.0) continue;
                        const double lon = camera.lon +
                                           (j / 8.0 - 0.5) * visible_deg /
                                               std::max(0.2, std::cos(lat * kDeg));
                        if (!weather_.covers(lat, lon)) continue;
                        const float pv = weather_.sample(lat, lon, weather_.pressure);
                        lo_v = std::min(lo_v, pv);
                        hi_v = std::max(hi_v, pv);
                    }
                }
            }
            float span = (hi_v > lo_v) ? (hi_v - lo_v) : 0.0f;
            if (!(span > 0.5f)) span = std::max(6.0f, weather_.pressure_max - weather_.pressure_min);
            span = std::max(2.0f, span);
            const float wanted = span / static_cast<float>(target);
            static const float kSteps[] = {0.5f, 1.0f, 1.5f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f,
                                           8.0f, 10.0f, 12.0f, 16.0f, 20.0f, 25.0f, 32.0f};
            cached_step = kSteps[14];
            for (float step : kSteps) {
                if (step >= wanted) { cached_step = step; break; }
            }
            if (std::getenv("NIMBUS_PERF")) {
                std::fprintf(stderr, "[pressure] band %d: interval %.1f hPa (span %.0f)\n",
                             band, cached_step, span);
            }
        }
        iso_step_global = cached_step;
    }
    isobar_step_ = iso_step_global;
    weather_shader_.set_float("uContourStep", iso_step_global);
    weather_shader_.set_int("uIsobarLabelCount", isobar_gap_count_);
    {
        float minx = 0, miny = 0, maxx = 0, maxy = 0;
        for (int i = 0; i < isobar_gap_count_; ++i) {
            const float cx = isobar_gap_rect_[i * 4 + 0], cy = isobar_gap_rect_[i * 4 + 1];
            const float hw = isobar_gap_rect_[i * 4 + 2], hh = isobar_gap_rect_[i * 4 + 3];
            const float r = std::max(hw, hh);
            if (i == 0) { minx = cx - r; maxx = cx + r; miny = cy - r; maxy = cy + r; }
            minx = std::min(minx, cx - r); maxx = std::max(maxx, cx + r);
            miny = std::min(miny, cy - r); maxy = std::max(maxy, cy + r);
        }
        weather_shader_.set_vec4("uIsobarLabelBounds", minx, miny, maxx, maxy);
    }
    if (isobar_gap_count_ > 0) {
        weather_shader_.set_vec4_array("uIsobarLabelRect", isobar_gap_rect_, isobar_gap_count_);
        weather_shader_.set_vec2_array("uIsobarLabelRot", isobar_gap_rot_, isobar_gap_count_);
    }
    {
        static float last_step = -1.0f;
        if (std::fabs(last_step - iso_step_global) > 0.01f) {
            last_step = iso_step_global;
            std::fprintf(stderr, "[pressure] isobar interval %.0f hPa at h=%.0f\n",
                         iso_step_global, static_cast<double>(camera.height));
        }
    }
    weather_shader_.set_int("uDemTex", 16);
    weather_shader_.set_int("uDemCoarse", 17);
    glActiveTexture(GL_TEXTURE0 + 16);
    glBindTexture(GL_TEXTURE_2D, dem_tex_.id);
    glActiveTexture(GL_TEXTURE0 + 17);
    glBindTexture(GL_TEXTURE_2D, dem_coarse_tex_.id);
    weather_shader_.set_int("uTempLut", 15);
    glActiveTexture(GL_TEXTURE0 + 15);
    glBindTexture(GL_TEXTURE_2D, temp_lut_tex_.id);
    weather_shader_.set_int("uPressureLut", 13);
    glActiveTexture(GL_TEXTURE0 + 13);
    glBindTexture(GL_TEXTURE_2D, pressure_lut_tex_.id);
    // Coast weight: a whisper at world view, full strength from continental
    // zoom down, so the coast never disappears at low zoom and never shouts.
    const double fade_raw = 1.0 - clamp((camera.height - 1500000.0) / 4500000.0, 0.0, 1.0);
    weather_shader_.set_float("uCoastFade", static_cast<float>(0.25 + 0.75 * fade_raw));
    weather_shader_.set_float("uContourAlpha", 0.85f);
    weather_shader_.set_vec3("uSunDir", sky.sun_ecef.x, sky.sun_ecef.y, sky.sun_ecef.z);
    weather_shader_.set_float("uTime", static_cast<float>(sky.unix_time));
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, weather_tex_[weather_tex_cur_].id);
    glActiveTexture(GL_TEXTURE0 + 1);
    glBindTexture(GL_TEXTURE_2D, ocean_.id);
    // Observed rain can arrive two ways: the worker's rate frame, or NASA's
    // image when no frame has been published yet.  Either one means the model
    // field must stay off entirely - drawing both was the double plot.
    const bool worker_rain = layer == 1 && rain_source_ == 0 && global_rain_tex_.id != 0;
    const bool gis_observed = layer == 1 && rain_source_ == 0 && !worker_rain &&
                              gis_rain_tex_.id != 0;
    const bool observed_rain = worker_rain || gis_observed;

    // Flat shade under the rainfall layer so the map does not compete with the
    // cloud and the cells.  Without it, white cloud over bright imagery just
    // reads as haze.  Observed rain brings its own field and skips it.
    if (layer == 1 && !observed_rain) {
        weather_shader_.set_float("uScrim", 1.0f);
        weather_shader_.set_float("uScrimAlpha", 0.40f);
        sphere_.draw();
        weather_shader_.set_float("uScrim", 0.0f);
        weather_shader_.set_float("uScrimAlpha", 0.0f);
    }

    // Pressure with the wind on arrives with the same shade the temperature
    // layer uses, and it is drawn BEFORE the field: the field pass carries the
    // isobars, so they end up above the tint instead of being dimmed by it.
    if (layer == 2 && wind_visible_) {
        weather_shader_.set_float("uScrim", 1.0f);
        weather_shader_.set_float("uScrimAlpha", 0.40f);
        sphere_.draw();
        weather_shader_.set_float("uScrim", 0.0f);
        weather_shader_.set_float("uScrimAlpha", 0.0f);
    }

    // Cloud, from the five geostationary views that cover the planet between
    // them.  Each is turned into cloud opacity only where it has data, and
    // they are averaged by how much of this point each spacecraft can see, so
    // the field is continuous: no switch, no boundary, no missing region.
    // Same gate as the globe: a 4096x2048 cloud sphere at 50 km draws texels
    // metres wide.  Fade 600->400 km and skip the draw entirely below 400 km.
    const float rain_cloud_gate = static_cast<float>(smoothstep(4.0e5, 6.0e5, camera.height));
    if (layer == 1 && kCloudsOnRainScreen && global_cloud_tex_.id != 0 &&
        rain_cloud_gate > 0.001f) {
        weather_shader_.set_int("uCloudTex", 2);
        weather_shader_.set_vec2("uCloudSize", static_cast<float>(global_cloud_tex_.width),
                                 static_cast<float>(global_cloud_tex_.height));
        weather_shader_.set_float("uCloudMaxAlpha", kCloudMaxAlpha * rain_cloud_gate);
        weather_shader_.set_float("uCloudLayer", 1.0f);
        glActiveTexture(GL_TEXTURE0 + 2);
        glBindTexture(GL_TEXTURE_2D, global_cloud_tex_.id);
        sphere_.draw();
        weather_shader_.set_float("uCloudLayer", 0.0f);
        weather_shader_.set_float("uCloudMaxAlpha", kCloudMaxAlpha);
    } else if (layer == 1 && kCloudFallbackOnRainScreen && gis_cloud_tex_.id != 0) {
        weather_shader_.set_int("uGisCloudTex", 2);
        weather_shader_.set_int("uGisCloudTex2", 4);
        weather_shader_.set_int("uGisCloudTex3", 5);
        weather_shader_.set_int("uGisCloudTex4", 6);
        weather_shader_.set_int("uGisCloudTex5", 7);
        weather_shader_.set_float("uGisCloud", 1.0f);
        glActiveTexture(GL_TEXTURE0 + 2);
        glBindTexture(GL_TEXTURE_2D, gis_cloud_tex_.id);
        glActiveTexture(GL_TEXTURE0 + 4);
        glBindTexture(GL_TEXTURE_2D, gis_cloud_west_tex_.id);
        glActiveTexture(GL_TEXTURE0 + 5);
        glBindTexture(GL_TEXTURE_2D, gis_cloud_himawari_tex_.id);
        glActiveTexture(GL_TEXTURE0 + 6);
        glBindTexture(GL_TEXTURE_2D, gis_cloud_meteosat_tex_.id);
        glActiveTexture(GL_TEXTURE0 + 7);
        glBindTexture(GL_TEXTURE_2D, gis_cloud_iodc_tex_.id);
        sphere_.draw();
        weather_shader_.set_float("uGisCloud", 0.0f);
    }

    // Observed rain as a rate field, built by the worker: the shader turns it
    // into the legend colours, so observed and forecast rain share one scale.
    if (worker_rain) {
        weather_shader_.set_float("uRainFullRate", 12.0f);
        weather_shader_.set_float("uRainAlphaWet", 0.72f);
        weather_shader_.set_int("uRainTex", 10);
        weather_shader_.set_vec2("uRainSize", static_cast<float>(global_rain_tex_.width),
                                 static_cast<float>(global_rain_tex_.height));
        weather_shader_.set_float("uRainLogK", 3.931826f);   // ln(51)
        weather_shader_.set_float("uRainLayer", 1.0f);
        glActiveTexture(GL_TEXTURE0 + 10);
        glBindTexture(GL_TEXTURE_2D, global_rain_tex_.id);
        sphere_.draw();
        weather_shader_.set_float("uRainLayer", 0.0f);
    } else if (gis_observed) {
        weather_shader_.set_int("uGisRainTex", 3);
        weather_shader_.set_float("uGisRain", 1.0f);
        glActiveTexture(GL_TEXTURE0 + 3);
        glBindTexture(GL_TEXTURE_2D, gis_rain_tex_.id);
        sphere_.draw();
        weather_shader_.set_float("uGisRain", 0.0f);
    }

    // The field itself: temperature and pressure draw once here, and the model
    // rain takes its pass.  With observed rain on screen this draws nothing, so
    // exactly one rain field is ever visible.
    // Temperature at the model's own 0.25 degree resolution: four times the
    // detail of the 1 degree grid, sampled bicubically, coloured after the
    // interpolation.  Drawn instead of the coarse field, not on top of it.
    // Isobars and their fill come from the 0.25 degree MSLP fetch, the same
    // GFS cycle and forecast step as the 1 degree grid (the pressure request is
    // enqueued from the same stage with gfs_index_), so the two describe one
    // run.  Drawing the coarse grid here was what made the contours step at
    // every 1 degree cell and what put the labels - which were always snapped
    // against the fine field - off the line that was actually drawn.
    Texture2D &pressure_tex = global_pressure_tex_[pressure_tex_cur_];
    Texture2D &temp_tex = global_temp_tex_[temp_tex_cur_];
    if (layer == 2 && pressure_hi_res_ && pressure_tex.id != 0) {
        // 80 % transparent dark screen: it takes the basemap down so the fill
        // colours and the isobars read at a glance.
        weather_shader_.set_float("uScrim", 1.0f);
        // 55 % dark under the field: over the pale terrain basemap a near-white
        // 1013 hPa band was indistinguishable from the map, which read as an
        // uncovered region.  With the base taken down, every filled pixel is
        // visibly different from the unfiltered map.
        weather_shader_.set_float("uScrimAlpha", 0.50f);
        sphere_.draw();
        weather_shader_.set_float("uScrim", 0.0f);
        weather_shader_.set_float("uScrimAlpha", 0.0f);
        weather_shader_.set_int("uPressureTex", 14);
        weather_shader_.set_vec2("uPressureSize", static_cast<float>(pressure_tex.width),
                                 static_cast<float>(pressure_tex.height));
        weather_shader_.set_float("uPressureLayer", 1.0f);
        static double last_log = 0.0;
        const double t_now = platform::monotonic_seconds();
        if (t_now - last_log > 5.0) {
            last_log = t_now;
            std::fprintf(stderr, "[pressure] draw tex=%u h=%.0f\n",
                         pressure_tex.id, camera.height);
        }
        // Contour interval follows the zoom: 12 hPa from orbit, 8 continental,
        // 4 close in and 2 at city scale, so the lines thin out as you pull back.
        weather_shader_.set_float("uContourStep", iso_step_global);
        weather_shader_.set_float("uOpacity", 1.0f);
        glActiveTexture(GL_TEXTURE0 + 14);
        glBindTexture(GL_TEXTURE_2D, pressure_tex.id);
        sphere_.draw();
        weather_shader_.set_float("uPressureLayer", 0.0f);
    } else if (layer == 0 && temp_tex.id != 0 && temp_hi_valid_) {
        weather_shader_.set_int("uTempTex", 11);
        weather_shader_.set_vec2("uTempSize", static_cast<float>(temp_tex.width),
                                 static_cast<float>(temp_tex.height));
        weather_shader_.set_float("uTempLayer", 1.0f);
        glActiveTexture(GL_TEXTURE0 + 11);
        glBindTexture(GL_TEXTURE_2D, temp_tex.id);
        sphere_.draw();
        weather_shader_.set_float("uTempLayer", 0.0f);
    } else if (layer != 1 || !observed_rain) {
        if (layer == 1) {
            // The model heatmap at the density it had in the build you liked.
            weather_shader_.set_float("uRainFullRate", 5.0f);
            // 0.90 x the old 0.75 layer opacity: the strength it had before.
            weather_shader_.set_float("uRainAlphaWet", 0.66f);
        }
        sphere_.draw();
        // The model field is drawn twice, as it always was: the second pass is
        // what gives it the saturated, colourful look.  Observed rain comes
        // from the worker already carrying its own opacity and draws once.
        if (layer == 1) sphere_.draw();
    }

    // Temperature layer with the wind on top: shade the field so the streaks
    // have somewhere to sit.  Tuned by kWindScrimAlpha; 0 disables it.
    if (layer == 0 && wind_visible_) {
        weather_shader_.set_float("uScrim", 1.0f);
        weather_shader_.set_float("uScrimAlpha", 0.40f);  // 70 % transparency
        sphere_.draw();
        weather_shader_.set_float("uScrim", 0.0f);
        weather_shader_.set_float("uScrimAlpha", 0.0f);
    weather_shader_.set_float("uCloudLayer", 0.0f);
    weather_shader_.set_float("uGisCloud", 0.0f);
    weather_shader_.set_float("uGisRain", 0.0f);
    weather_shader_.set_int("uCloudTex", 2);
    // The rain bar and its curve: the legend draws from the same table.
    weather_shader_.set_int("uRainLut", 8);
    weather_shader_.set_int("uSnowLut", 9);
    weather_shader_.set_vec4("uRainTicks", RainScale::kTicks[0], RainScale::kTicks[1],
                             RainScale::kTicks[2], RainScale::kTicks[3]);
    weather_shader_.set_vec4("uRainFracs", RainScale::kTickAt[0], RainScale::kTickAt[1],
                             RainScale::kTickAt[2], RainScale::kTickAt[3]);
    weather_shader_.set_float("uRainDryRate", RainScale::kRainDryRate);
    weather_shader_.set_float("uRainFullRate", RainScale::kRainFullRate);
    weather_shader_.set_float("uRainAlphaDry", RainScale::kRainAlphaDry);
    weather_shader_.set_float("uRainAlphaWet", RainScale::kRainAlphaWet);
    weather_shader_.set_float("uRainMaxRate", 40.0f);
    weather_shader_.set_float("uCloudMaxAlpha", kCloudMaxAlpha);
    weather_shader_.set_vec2("uDataSize", static_cast<float>(weather_tex_[weather_tex_cur_].width),
                             static_cast<float>(weather_tex_[weather_tex_cur_].height));
    glActiveTexture(GL_TEXTURE0 + 8);
    glBindTexture(GL_TEXTURE_2D, rain_lut_tex_.id);
    glActiveTexture(GL_TEXTURE0 + 9);
    glBindTexture(GL_TEXTURE_2D, snow_lut_tex_.id);
    }
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
}

void EarthRenderer::draw_atmosphere(const Camera &camera, const SkyState &sky) {
    diag::ProfileScope scope("draw_atmosphere");
    if (camera.height < 280000.0) return;
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE);
    glDisable(GL_CULL_FACE);
    if (!atmosphere_shader_.valid() &&
        !atmosphere_shader_.build_from_files("atmosphere", asset_dir_ + "/shaders/earth.vert",
                                             asset_dir_ + "/shaders/atmosphere.frag"))
        return;
    atmosphere_shader_.use();
    atmosphere_shader_.set_mat4("uViewProj", camera.view_proj.m);
    atmosphere_shader_.set_float("uRadius", static_cast<float>(kEarthRadius + 95000.0));
    atmosphere_shader_.set_vec3("uSunDir", sky.sun_ecef.x, sky.sun_ecef.y, sky.sun_ecef.z);
    atmosphere_shader_.set_vec3("uCamPos", camera.eye.x, camera.eye.y, camera.eye.z);
    atmosphere_shader_.set_float("uNightBoost", 1.0f);
    sphere_.draw();
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
}

void EarthRenderer::draw_lines(const Camera &camera, double now) {
    diag::ProfileScope scope("draw_lines");
    if ((!borders_visible_ && !coastlines_visible_) || !line_mesh_ready()) return;
    double line_alpha = 1.0;
    if (!camera.orbit_mode) {
        line_alpha = smoothstep(22000.0, 350000.0, camera.height);
    }
    // Below this the whole set (11 passes of every coast and border in the
    // world) is drawn at 2-4 % alpha: invisible on the panel, 3.7 ms a frame.
    // 0.05 is reached at ~67 km, so the lines still fade in exactly as before
    // above it and simply stop existing under it.
    if (line_alpha < 0.05) return;
    // The border sits a few kilometres above the ground, and a depth test over
    // an orbital distance cannot resolve that: the lines lost the test and the
    // map looked borderless.  The vertex shader discards the far hemisphere
    // instead, so the lines simply draw on top of the imagery.
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    const float inner_fade =
        static_cast<float>(smoothstep(1.9e6, 1.05e6, camera.height)) *
        static_cast<float>(line_alpha);
    const float px_x = 2.0f / std::max(1, camera.viewport_w);
    const float px_y = 2.0f / std::max(1, camera.viewport_h);
    if (admin1_mesh_.vertex_count > 0 && inner_fade > 0.01f) {
        if (dash_shader_.valid()) {
            dash_shader_.use();
            dash_shader_.set_mat4("uViewProj", camera.view_proj.m);
            dash_shader_.set_vec3("uCamPos", camera.eye.x, camera.eye.y, camera.eye.z);
            // Borders sit above the weather shell, not inside it: the cloud
            // layer is lifted up to 12 km and a line at 11.5 km simply vanished
            // under it at continental zoom.
            const double line_radius =
                kEarthRadius + std::max(11600.0, static_cast<double>(weather_offset_m_) + 900.0);
            dash_shader_.set_float("uRadius", static_cast<float>(line_radius));
            const bool pale = basemap_ == 1;
            // On the pale terrain map a one-pixel dot disappears; the state
            // line gets a darker ink and two extra passes to carry it.
            dash_shader_.set_float("uColorMix", pale ? 1.0f : 0.0f);
            dash_shader_.set_vec3("uLineColor", pale ? 0.05f : 0.13f, pale ? 0.07f : 0.17f,
                                  pale ? 0.10f : 0.22f);
            // Dashes stay a constant size on screen as the camera moves.
            const float period = static_cast<float>(clamp(8.0e-8 * camera.height, 0.006, 2.0));
            dash_shader_.set_float("uPeriod", period);
            // Border weight: two offset passes either side of the centre line,
            // so this is half the drawn width.  Countries are the heavier of
            // the two, states the lighter.
            const float dash_px = pale ? 1.4f : 0.95f;
            const float dash_alpha = (pale ? 1.0f : 0.95f) * inner_fade;
            const float dash_offsets[3][2] = {{0.0f, 0.0f}, {dash_px, 0.0f}, {-dash_px, 0.0f}};
            const int dash_passes = pale ? 3 : 1;
            for (int pass = 0; pass < dash_passes; ++pass) {
                dash_shader_.set_vec2("uNdcOffset", dash_offsets[pass][0] * px_x,
                                      dash_offsets[pass][1] * px_y);
                dash_shader_.set_float("uAlpha", pass == 0 ? dash_alpha : dash_alpha * 0.7f);
                admin1_mesh_.draw();
            }
            dash_shader_.set_vec2("uNdcOffset", 0.0f, 0.0f);
        }
    }

    line_shader_.use();
    line_shader_.set_mat4("uViewProj", camera.view_proj.m);
    line_shader_.set_vec3("uCamPos", camera.eye.x, camera.eye.y, camera.eye.z);
    line_shader_.set_float("uRadius", static_cast<float>(kEarthRadius * 1.0018));
    // The terrain basemap is nearly white: white borders vanish on it, so the
    // national outlines go dark slate there.
    const bool pale_map = basemap_ == 1;
    line_shader_.set_float("uColorMix", pale_map ? 1.0f : 0.0f);
    line_shader_.set_vec3("uLineColor", 0.10f, 0.13f, 0.18f);
    // A continent's outline is a hairline from orbit and gains weight as you
    // descend; a fixed width made the whole planet look drawn over.
    const float wide = static_cast<float>(smoothstep(3.0e5, 9.0e6, camera.height));
    const float spread = 1.05f - 0.78f * wide;
    const float offsets[5][2] = {{0.0f, 0.0f},   {spread, 0.0f}, {-spread, 0.0f},
                                 {0.0f, spread}, {0.0f, -spread}};
    for (int pass = 0; pass < 5; ++pass) {
        line_shader_.set_vec2("uNdcOffset", offsets[pass][0] * px_x, offsets[pass][1] * px_y);
        const float pass_alpha = static_cast<float>(line_alpha) * (pass == 0 ? 1.0f : 0.62f) *
                                 (1.0f - 0.40f * wide);
        line_shader_.set_float("uAlpha", pass_alpha);
        if (coastlines_visible_ && coastline_mesh_.vertex_count > 0) coastline_mesh_.draw();
        if (borders_visible_ && border_mesh_.vertex_count > 0) border_mesh_.draw();
    }
    line_shader_.set_vec2("uNdcOffset", 0.0f, 0.0f);
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
    (void)now;
}

bool EarthRenderer::line_mesh_ready() const {
    return border_mesh_.vertex_count > 0 || coastline_mesh_.vertex_count > 0;
}

namespace {

// Streak look, in CSS pixels on a 1080-tall canvas.
constexpr int kWindMax = 14000;
constexpr float kWindPxPerMs = 4.0f;      // advection, px/s per m/s
constexpr float kWindHeadWidth = 3.2f;
constexpr float kWindTailWidth = 0.6f;
constexpr float kWindHeadAlpha = 0.9f;
constexpr float kWindGlowWidth = 8.0f;
constexpr float kWindGlowAlpha = 0.08f;      // whisper of glow, not a halo
// ---------------------------------------------------------------- streak look
// All sizes are CSS pixels on the 1080-tall design canvas, so they look the
// same on a 1080p panel and on a 4K one.  Wind speeds are m/s (km/h in the
// comments) because the field is m/s; the shape uses a normalised t.
// Contrast on bright ground.  Upward contrast is capped: on a #F7D92E field the
// background already sits at luminance ~202 of 255, so white streaks can only
// gain ~50 levels.  The readable contrast therefore comes from a dark edge, and
// from a cool hue that complements the yellow.
constexpr float kWindShadowWidth = 2.6f;    // px of dark edge around the core
constexpr float kWindShadowAlpha = 0.0f;     // rim off: it made each streak a comma
constexpr float kWindBrightTint[3] = {0.84f, 0.96f, 1.0f};  // cool white on yellow
constexpr float kWindLookMinSpeed = 0.3f;    // 1 km/h   - below this: a dot
constexpr float kWindLookMaxSpeed = 16.7f;   // 60 km/h  - saturated look
constexpr float kWindLookMinLength = 10.0f;  // px at minSpeed (Apple-style: longer, thinner)
constexpr float kWindLookMaxLength = 90.0f;  // px at maxSpeed
constexpr float kWindLookLengthExponent = 0.90f;
constexpr float kWindLookMinWidth = 1.8f;    // head width, px (doubled)
constexpr float kWindLookMaxWidth = 4.0f;
constexpr float kWindLookMinAlpha = 0.35f;   // head alpha: calm stays faint
constexpr float kWindLookMaxAlpha = 0.95f;
constexpr float kWindLookTailWidth = 0.30f;  // tail width as a fraction of head
constexpr float kWindLookTrailSeconds = 2.0f;  // time the tail represents
constexpr float kWindLookTintLow[3] = {0.918f, 0.965f, 1.0f};   // pale white
constexpr float kWindLookTintHigh[3] = {0.84f, 0.95f, 1.0f};    // near white: speed shows in length
// A streak must arrive and leave over a visible amount of time, not between two
// frames: the old ramp was 0.12 s and read as a blink.
constexpr float kWindFadeInSec = 0.25f;   // head only: the growth is the birth animation
constexpr float kWindFadeOutSec = 0.85f;
constexpr float kWindMinSpeed = 0.3f;

// 0 at calm, 1 at the top of the look range, shaped so light winds still read.
float wind_shape(float speed_ms) {
    const float t = std::clamp((speed_ms - kWindLookMinSpeed) /
                                   (kWindLookMaxSpeed - kWindLookMinSpeed),
                               0.0f, 1.0f);
    return std::pow(t, kWindLookLengthExponent);
}

float wind_lerp(float a, float b, float t) { return a + (b - a) * t; }

uint32_t wind_random(unsigned &seed) {
    seed = seed * 1664525u + 1013904223u;
    return seed >> 8;
}

float wind_unit(unsigned &seed) { return (wind_random(seed) & 0xFFFF) / 65536.0f; }

// Screen position -> ground lat/lon. False when the ray misses the globe.
bool ground_latlon(const Camera &camera, float sx, float sy, float css_w, float css_h,
                   double &lat, double &lon) {
    const float ndc_x = (sx / css_w) * 2.0f - 1.0f;
    const float ndc_y = 1.0f - (sy / css_h) * 2.0f;
    const Vec3 d = camera.ray_direction(ndc_x, ndc_y);
    const Vec3 o = camera.eye;
    const double b = o.x * d.x + o.y * d.y + o.z * d.z;
    const double c = static_cast<double>(o.x) * o.x + static_cast<double>(o.y) * o.y +
                     static_cast<double>(o.z) * o.z - kEarthRadius * kEarthRadius;
    const double disc = b * b - c;
    if (disc < 0.0) return false;
    const double t = -b - std::sqrt(disc);
    if (t <= 0.0) return false;
    const Vec3 hit(o.x + d.x * t, o.y + d.y * t, o.z + d.z * t);
    const double len = hit.length();
    if (len < 1.0) return false;
    lat = std::asin(std::clamp(static_cast<double>(hit.z) / len, -1.0, 1.0)) / kDeg;
    lon = std::atan2(hit.y, hit.x) / kDeg;
    return true;
}

}  // namespace

void EarthRenderer::update_particles(float dt, const Camera &camera) {
    if (!wind_valid_ || !wind_visible_ || dt <= 0) return;
    dt = std::min(dt, 0.05f);
    wind_time_ += dt;
    const bool frozen = std::getenv("NIMBUS_WIND_FREEZE") != nullptr;

    // CSS space: a 1080-tall design canvas, so the size and density are the
    // same on a 1080p panel and on a 4K one.
    const float css_scale = std::max(0.25f, camera.viewport_h / 1080.0f);
    const float css_w = camera.viewport_w / css_scale;
    const float css_h = 1080.0f;

    // Deg per CSS px at this altitude: the advection scale, so a m/s maps to
    // the same on-screen speed at every zoom.
    const double eye = std::max(static_cast<double>(camera.eye.length()),
                                static_cast<double>(kEarthRadius));
    const double horizon_deg = std::clamp(2.0 * std::acos(kEarthRadius / eye) / kDeg, 4.0, 180.0);
    const float deg_per_px = static_cast<float>(horizon_deg / std::max(1.0f, css_h));

    const float cell_px = 64.0f;
    const int grid_cols = std::max(1, static_cast<int>(std::ceil(css_w * 1.16f / cell_px)));
    const int grid_rows = std::max(1, static_cast<int>(std::ceil(css_h * 1.16f / cell_px)));
    const int target_total = static_cast<int>(std::lround(grid_cols * grid_rows * 1.3f));
    const int capacity = std::min(kWindMax, std::max(32, target_total));
    if (static_cast<int>(particles_.size()) != capacity) {
        particles_.assign(static_cast<size_t>(capacity), Particle{});
        wind_live_ = 0;
    }

    // Camera motion drives the replacement budget: a fast gesture has to be
    // able to refresh half the pool in a frame or two.
    const double now_height = std::max(1.0, static_cast<double>(camera.height));
    const double zoom_ratio = wind_prev_height_ > 0.0 ? wind_prev_height_ / now_height : 1.0;
    const float zoom_rate = static_cast<float>(std::fabs(1.0 - zoom_ratio));
    const float turn_rate = static_cast<float>(
        std::fabs(std::remainder(static_cast<double>(camera.heading) - wind_prev_heading_, 2 * kPi)));
    const float motion = std::clamp(zoom_rate * 20.0f + turn_rate * 1.5f, 0.0f, 1.0f);
    wind_motion_ = motion;
    const int budget = std::max(8, static_cast<int>(capacity * (0.10f + 0.40f * motion)));

    // ---------------------------------------------------------------- advect
    for (Particle &p : particles_) {
        if (!p.live) continue;
        // Advect while the streak is still visible, dying included: freezing a
        // particle the moment it starts to fade left rows of streaks stopped in
        // place and starved the bottom of the map of fresh ones.
        if (!p.dying || p.fade > 0.0f) {
            float u = 0, v = 0;
            if (!frozen && weather_.wind_at(p.lat, p.lon, u, v)) {
                const float gust = p.gust * (1.0f + 0.10f * std::sin(wind_time_ * 0.7f + p.phase));
                const float su = u * gust;
                const float sv = v * gust;
                p.speed = std::sqrt(su * su + sv * sv);
                if (p.speed >= 0.3f) {
                    // Ground-locked motion: lat/lon only.  The scale keeps the
                    // on-screen speed at about 4 px/s per m/s at any zoom.
                    const double step = kWindPxPerMs * deg_per_px * dt;
                    p.lat += sv * step;
                    p.lon += su * step / std::max(0.2, std::cos(p.lat * kDeg));
                    if (p.lat > 89.0) p.lat = 89.0;
                    if (p.lat < -89.0) p.lat = -89.0;
                    if (p.lon > 180.0) p.lon -= 360.0;
                    if (p.lon < -180.0) p.lon += 360.0;
                }
            } else {
                p.speed = 0;
            }
            p.age += dt;
            // Fade out, then die: the trail is already gone when the slot frees.
            if (!p.dying && p.age >= p.life - kWindFadeOutSec) p.dying = true;
        }
        // 120 ms envelope, so a birth or a death is not an event.
        const float fade_in = static_cast<float>(dt) / kWindFadeInSec;
        const float fade_out = static_cast<float>(dt) / kWindFadeOutSec;
        p.fade = std::clamp(p.fade + (p.dying ? -fade_out : fade_in), 0.0f, 1.0f);
        if (p.dying && p.fade <= 0.0f) {
            p.live = false;
            p.fade = 0.0f;
        }
    }

    // ------------------------------------------------------- occupancy grid
    // 64 px cells over the viewport plus an 8 % margin, counted from this
    // frame's projection: the population is measured in screen space, which is
    // what "uniform density" means.
    const float cell = cell_px;
    const float margin_x = css_w * 0.08f;
    const float margin_y = css_h * 0.08f;
    const int cols = grid_cols;
    const int rows = grid_rows;
    const int cells = std::max(1, cols * rows);
    static std::vector<int> counts;
    static std::vector<int> order;
    counts.assign(static_cast<size_t>(cells), 0);
    order.clear();

    struct Projected {
        float x = 0, y = 0;
        bool ok = false;
        int cell = -1;
    };
    static std::vector<Projected> proj;
    proj.assign(particles_.size(), Projected{});

    auto project_particle = [&](const Particle &p, Projected &out) {
        const Vec3 world = latlon_to_unit(p.lat, p.lon) * static_cast<float>(kEarthRadius);
        float sx = 0, sy = 0;
        if (!camera.visible(world) || !camera.project(world, sx, sy)) {
            out.ok = false;
            return;
        }
        out.x = sx / css_scale;
        out.y = sy / css_scale;
        if (out.x < -margin_x || out.y < -margin_y || out.x > css_w + margin_x ||
            out.y > css_h + margin_y) {
            out.ok = false;
            return;
        }
        const int cx = std::clamp(static_cast<int>((out.x + margin_x) / cell), 0, cols - 1);
        const int cy = std::clamp(static_cast<int>((out.y + margin_y) / cell), 0, rows - 1);
        out.cell = cy * cols + cx;
        out.ok = true;
    };

    for (size_t i = 0; i < particles_.size(); ++i) {
        Particle &p = particles_[i];
        if (!p.live) continue;
        project_particle(p, proj[i]);
        if (!proj[i].ok) {
            // Off the globe, off the screen, or behind it: retire it, do not
            // leave it hanging where the map used to be.
            p.dying = true;
            continue;
        }
        if (!p.dying) ++counts[static_cast<size_t>(proj[i].cell)];
    }

    // --------------------------------------------------- population control
    const double target_per_cell = 1.3;

    int spawned = 0;
    int killed = 0;

    // Over-full cells: fade the excess out, lowest stable priority first.
    for (int c = 0; c < cells && killed < budget; ++c) {
        int count = counts[static_cast<size_t>(c)];
        if (count <= std::ceil(target_per_cell * 1.3)) continue;
        order.clear();
        for (size_t i = 0; i < particles_.size(); ++i) {
            const Particle &p = particles_[i];
            if (!p.live || p.dying || !proj[i].ok || proj[i].cell != c) continue;
            order.push_back(static_cast<int>(i));
        }
        std::sort(order.begin(), order.end(), [&](int a, int b) {
            return particles_[static_cast<size_t>(a)].rank >
                   particles_[static_cast<size_t>(b)].rank;
        });
        for (int idx : order) {
            if (killed >= budget) break;
            if (count <= std::ceil(target_per_cell * 1.3)) break;
            particles_[static_cast<size_t>(idx)].dying = true;
            --count;
            ++killed;
        }
        counts[static_cast<size_t>(c)] = count;
    }

    // Under-full cells: spawn the deficit at jittered points inside the cell,
    // unprojected through THIS frame's camera.
    // Start each frame at a different cell: the loop used to begin at the
    // top-left, so a tight budget was spent on the upper rows and the bottom of
    // the screen never caught up.
    static int spawn_cursor = 0;
    spawn_cursor = (spawn_cursor + 23) % std::max(1, cells);
    for (int n = 0; n < cells && spawned < budget; ++n) {
        const int c = (n + spawn_cursor) % std::max(1, cells);
        int count = counts[static_cast<size_t>(c)];
        const int floor_count = static_cast<int>(std::floor(target_per_cell * 0.8));
        if (count >= floor_count) continue;
        const int cx = c % cols;
        const int cy = c / cols;
        for (int k = 0; k < floor_count - count && spawned < budget; ++k) {
            const float sx = (cx + wind_unit(wind_seed_)) * cell - margin_x;
            const float sy = (cy + wind_unit(wind_seed_)) * cell - margin_y;
            double lat = 0, lon = 0;
            if (!ground_latlon(camera, sx, sy, css_w, css_h, lat, lon)) continue;
            // Free slot from the pool.
            int slot = -1;
            for (size_t i = 0; i < particles_.size(); ++i) {
                if (!particles_[i].live) {
                    slot = static_cast<int>(i);
                    break;
                }
            }
            if (slot < 0) break;
            Particle &p = particles_[static_cast<size_t>(slot)];
            p = Particle{};
            p.lat = lat;
            p.lon = lon;
            p.age = -wind_unit(wind_seed_) * 0.15f;  // stagger the fade-ins
            p.life = 1.5f + wind_unit(wind_seed_) * 2.5f;
            p.gust = 0.9f + wind_unit(wind_seed_) * 0.2f;
            p.phase = wind_unit(wind_seed_) * 6.2831853f;
            p.rank = wind_random(wind_seed_);
            p.live = true;
            p.dying = false;
            p.fade = 0.0f;
            p.speed = 0.0f;
            project_particle(p, proj[static_cast<size_t>(slot)]);
            if (proj[static_cast<size_t>(slot)].ok) ++counts[static_cast<size_t>(c)];
            ++spawned;
        }
        counts[static_cast<size_t>(c)] = counts[static_cast<size_t>(c)];
    }
    wind_live_ = 0;
    for (const Particle &p : particles_) {
        if (p.live) ++wind_live_;
    }

    // ------------------------------------------------------------- harness
    if (std::getenv("NIMBUS_WIND_TEST")) {
        static int tick = 0;
        if ((tick++ % 15) == 0) {
            // Ground-lock: the drawn position must be this frame's projection.
            float max_err = 0.0f;
            float len_min = 1e9f;
            float len_max = 0.0f;
            int sampled = 0;
            for (size_t i = 0; i < particles_.size(); ++i) {
                const Particle &p = particles_[i];
                if (!p.live || p.dying || !proj[i].ok) continue;
                Projected again;
                project_particle(p, again);
                const float err = std::sqrt((again.x - proj[i].x) * (again.x - proj[i].x) +
                                            (again.y - proj[i].y) * (again.y - proj[i].y));
                max_err = std::max(max_err, err);
                const float len = wind_lerp(kWindLookMinLength, kWindLookMaxLength,
                                            wind_shape(p.speed));
                len_min = std::min(len_min, len);
                len_max = std::max(len_max, len);
                ++sampled;
            }
            // Density: 4x4 over the viewport, compared with the target.
            int quad[4][4] = {{0}};
            for (size_t i = 0; i < particles_.size(); ++i) {
                if (!particles_[i].live || particles_[i].dying || !proj[i].ok) continue;
                const int qx = std::clamp(static_cast<int>(proj[i].x / css_w * 4.0f), 0, 3);
                const int qy = std::clamp(static_cast<int>(proj[i].y / css_h * 4.0f), 0, 3);
                ++quad[qy][qx];
            }
            int ground_quads = 0;
            for (int qy = 0; qy < 4; ++qy) {
                for (int qx = 0; qx < 4; ++qx) {
                    double qlat = 0, qlon = 0;
                    if (ground_latlon(camera, (qx + 0.5f) * css_w * 0.25f,
                                      (qy + 0.5f) * css_h * 0.25f, css_w, css_h, qlat, qlon)) {
                        ++ground_quads;
                    }
                }
            }
            const double quad_target = ground_quads > 0 ? wind_live_ / ground_quads : 0.0;
            double worst = 0.0;
            std::fprintf(stderr, "[wind] live=%d spawned=%d killed=%d motion=%.2f h=%.0f\n",
                         wind_live_, spawned, killed, motion, camera.height / 1000.0);
            for (int qy = 0; qy < 4; ++qy) {
                std::fprintf(stderr, "[wind] ");
                for (int qx = 0; qx < 4; ++qx) {
                    const double ratio = quad_target > 0 ? quad[qy][qx] / quad_target : 1.0;
                    worst = std::max(worst, std::fabs(ratio - 1.0));
                    std::fprintf(stderr, "%5d(%3.0f%%)", quad[qy][qx], ratio * 100.0);
                }
                std::fprintf(stderr, "\n");
            }
            std::fprintf(stderr, "[wind] lock=%.3fpx len=%.0f..%.0f sampled=%d worst_quad=%.0f%%\n",
                         max_err, sampled ? len_min : 0.0f, len_max, sampled, worst * 100.0);
        }
    }

    if (std::getenv("NIMBUS_WIND_TEST")) {
        static int style_tick = 0;
        if ((style_tick++ % 60) == 0) {
            // The resolved streak style.  It is built from constants only, so
            // the values printed here are identical in every filter mode; the
            // only thing that differs is the field underneath.
            std::fprintf(stderr,
                         "[style] mode=%s blend=alpha len=%.0f..%.0f px width=%.2f..%.2f "
                         "alpha=%.2f..%.2f shadow=%.1fpx@%.2f tint=#%02X%02X%02X..#%02X%02X%02X\n",
                         weather_layer_ == 0 ? "temperature"
                                             : (weather_layer_ == 3 ? "wind" : "none"),
                         kWindLookMinLength, kWindLookMaxLength, kWindLookMinWidth,
                         kWindLookMaxWidth, kWindLookMinAlpha, kWindLookMaxAlpha,
                         kWindShadowWidth, kWindShadowAlpha,
                         static_cast<unsigned>(kWindLookTintLow[0] * 255.0f),
                         static_cast<unsigned>(kWindLookTintLow[1] * 255.0f),
                         static_cast<unsigned>(kWindLookTintLow[2] * 255.0f),
                         static_cast<unsigned>(kWindLookTintHigh[0] * 255.0f),
                         static_cast<unsigned>(kWindLookTintHigh[1] * 255.0f),
                         static_cast<unsigned>(kWindLookTintHigh[2] * 255.0f));
        }
    }

    wind_prev_camera_ = camera;
    wind_prev_valid_ = true;
    wind_prev_height_ = now_height;
    wind_prev_heading_ = camera.heading;
}

void EarthRenderer::draw_wind(const Camera &camera, float dt) {
    diag::ProfileScope scope("draw_wind");
    if (!wind_visible_ || !wind_valid_) return;
    update_particles(dt, camera);
    if (particles_.empty()) return;

    if (!wind2d_shader_.valid() &&
        !wind2d_shader_.build_from_files("wind2d", asset_dir_ + "/shaders/wind2d.vert",
                                         asset_dir_ + "/shaders/wind2d.frag"))
        return;

    const float css_scale = std::max(0.25f, camera.viewport_h / 1080.0f);
    const float css_w = camera.viewport_w / css_scale;
    const float css_h = 1080.0f;

    // One vertex buffer, one index buffer: 16 body vertices plus a six-vertex
    // rounded head per streak.
    constexpr int kVertsPerStreak = kWindTrail * 2 + 6;
    constexpr int kIdxPerStreak = (kWindTrail - 1) * 6 + 4 * 3;
    if (wind_vao_ == 0) {
        glGenVertexArrays(1, &wind_vao_);
        glGenBuffers(1, &wind_vbo_);
        glGenBuffers(1, &wind_ibo_);
        glBindVertexArray(wind_vao_);
        glBindBuffer(GL_ARRAY_BUFFER, wind_vbo_);
        glBufferData(GL_ARRAY_BUFFER,
                     static_cast<GLsizeiptr>(sizeof(WindVertex) * kVertsPerStreak * kWindMax),
                     nullptr, GL_DYNAMIC_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(WindVertex),
                              reinterpret_cast<void *>(offsetof(WindVertex, x)));
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(WindVertex),
                              reinterpret_cast<void *>(offsetof(WindVertex, nx)));
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(WindVertex),
                              reinterpret_cast<void *>(offsetof(WindVertex, r)));
        std::vector<uint32_t> indices(static_cast<size_t>(kIdxPerStreak) * kWindMax);
        size_t cursor = 0;
        for (int s = 0; s < kWindMax; ++s) {
            const uint32_t base = static_cast<uint32_t>(s * kVertsPerStreak);
            for (int i = 0; i < kWindTrail - 1; ++i) {
                const uint32_t a = base + static_cast<uint32_t>(i * 2);
                indices[cursor++] = a;
                indices[cursor++] = a + 1;
                indices[cursor++] = a + 2;
                indices[cursor++] = a + 1;
                indices[cursor++] = a + 3;
                indices[cursor++] = a + 2;
            }
            const uint32_t center = base + kWindTrail * 2;
            for (uint32_t i = 0; i < 4; ++i) {
                indices[cursor++] = center;
                indices[cursor++] = center + 1 + i;
                indices[cursor++] = center + 2 + i;
            }
        }
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, wind_ibo_);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER,
                     static_cast<GLsizeiptr>(indices.size() * sizeof(uint32_t)), indices.data(),
                     GL_STATIC_DRAW);
        glBindVertexArray(0);
    }

    wind_vertices_.clear();
    wind_vertices_.reserve(particles_.size() * kVertsPerStreak);
    constexpr int kHeadColor[3] = {0xF4, 0xFE, 0xFF};
    constexpr int kTailColor[3] = {0xBF, 0xEF, 0xFF};

    auto append_streak = [&](const Particle &p) {
        constexpr int kPts = kWindTrail;
        const float speed = std::isfinite(p.speed) ? p.speed : 0.0f;
        // Movement speed stays the real wind (see update_particles); the look
        // is a separate, shaped function of the same speed.
        const float t = wind_shape(speed);
        float len = wind_lerp(kWindLookMinLength, kWindLookMaxLength, t);
        // Birth: the head appears at the spawn point and the body is laid down
        // behind it at the speed the streak actually travels, so a newborn
        // draws itself forward instead of appearing at full length.  Calm air
        // gets a small floor so a zero-speed streak still grows out of its dot.
        {
            const float age = static_cast<float>(p.age > 0.0 ? p.age : 0.0);
            const float speed_ms = static_cast<float>(p.speed > 0.0 ? p.speed : 0.0);
            const float speed_px = speed_ms * kWindPxPerMs;   // px/s
            len = std::min(len, std::max(speed_px, 40.0f) * age);
        }
        const float head_width = wind_lerp(kWindLookMinWidth, kWindLookMaxWidth, t);
        const float head_alpha = wind_lerp(kWindLookMinAlpha, kWindLookMaxAlpha, t);
        float tint[3] = {wind_lerp(kWindLookTintLow[0], kWindLookTintHigh[0], t),
                         wind_lerp(kWindLookTintLow[1], kWindLookTintHigh[1], t),
                         wind_lerp(kWindLookTintLow[2], kWindLookTintHigh[2], t)};
        // The style is speed-only: it never looks at which filter is active.

        const float e = p.fade;
        const float alpha_env = e * e * (3.0f - 2.0f * e);   // smooth in and out

        auto collapse = [&]() {
            for (int k = 0; k < kVertsPerStreak; ++k) {
                wind_vertices_.push_back(WindVertex{0, 0, 0, 0, 0, 0, 0, 0});
            }
        };
        if (!p.live || alpha_env <= 0.01f) {
            collapse();
            return;
        }
        const Vec3 world = latlon_to_unit(p.lat, p.lon) * static_cast<float>(kEarthRadius);
        float sx = 0, sy = 0;
        if (!camera.visible(world) || !camera.project(world, sx, sy)) {
            collapse();
            return;
        }
        float hx = sx / css_scale;
        float hy = sy / css_scale;

        // The tail is built in screen space every frame: step backwards along
        // the local flow, re-reading the direction as we go, so it bends with
        // the field and is exactly L px long at every zoom.
        // Every slot starts at the head: if the trace stops early (limb, no
        // ground, a degenerate projection) the remaining points collapse onto
        // the head instead of reading uninitialised stack, which drew long
        // random meteor lines across the map.
        float pts[kPts * 2];
        for (int i = 0; i < kPts; ++i) {
            pts[i * 2] = hx;
            pts[i * 2 + 1] = hy;
        }
        const float step_px = len / (kPts - 1);
        float dir_x = 0, dir_y = 0;
        bool have_dir = false;
        for (int i = 1; i < kPts; ++i) {
            // Every other sample re-reads the field: half the lookups per streak
            // for the same bend, which is what the console was spending time on.
            const bool resample = (i % 2) == 1 || !have_dir;
            if (resample) {
                double tlat = 0, tlon = 0;
                float tu = 0, tv = 0;
                if (!ground_latlon(camera, hx, hy, css_w, css_h, tlat, tlon) ||
                    !weather_.wind_at(tlat, tlon, tu, tv)) {
                    break;
                }
                const double cos_lat = std::max(0.2, std::cos(tlat * kDeg));
                const Vec3 a = latlon_to_unit(tlat, tlon) * static_cast<float>(kEarthRadius);
                const Vec3 b = latlon_to_unit(tlat + tv * 0.05,
                                              tlon + tu * 0.05 / cos_lat) *
                               static_cast<float>(kEarthRadius);
                float ax = 0, ay = 0, bx = 0, by = 0;
                if (!camera.project(a, ax, ay) || !camera.project(b, bx, by)) break;
                const float dx = bx - ax;
                const float dy = by - ay;
                const float mag = std::sqrt(dx * dx + dy * dy);
                if (mag < 1e-4f) break;
                dir_x = dx / mag;
                dir_y = dy / mag;
                have_dir = true;
            }
            hx -= dir_x * step_px;
            hy -= dir_y * step_px;
            pts[i * 2] = hx;
            pts[i * 2 + 1] = hy;
        }
        // Points the trace did not reach stay on the last one that it did, so
        // the ribbon ends in a point rather than a streak to nowhere.
        int built = 1;
        for (int i = 1; i < kPts; ++i) {
            if (pts[i * 2] != pts[(i - 1) * 2] || pts[i * 2 + 1] != pts[(i - 1) * 2 + 1]) {
                built = i + 1;
            } else {
                break;
            }
        }
        for (int i = built; i < kPts; ++i) {
            pts[i * 2] = pts[(built - 1) * 2];
            pts[i * 2 + 1] = pts[(built - 1) * 2 + 1];
        }

        constexpr int kHeadColor[3] = {0xF4, 0xFE, 0xFF};
        constexpr int kTailColor[3] = {0xBF, 0xEF, 0xFF};

        float nx[kPts] = {0};
        float ny[kPts] = {0};
        for (int i = 0; i < kPts; ++i) {
            const int prev = std::max(0, i - 1);
            const int next = std::min(kPts - 1, i + 1);
            const float tx = pts[prev * 2] - pts[next * 2];
            const float ty = pts[prev * 2 + 1] - pts[next * 2 + 1];
            const float l = std::sqrt(tx * tx + ty * ty);
            if (l > 1e-3f) {
                nx[i] = -ty / l;
                ny[i] = tx / l;
            }
        }
        for (int i = 0; i < kPts; ++i) {
            const float u = static_cast<float>(i) / (kPts - 1);  // 0 head .. 1 tail
            const float width = head_width * wind_lerp(1.0f, kWindLookTailWidth, u) * 0.5f;
            const float a = head_alpha * (1.0f - u) * alpha_env;
            const uint8_t r = static_cast<uint8_t>(std::clamp(tint[0] * 255.0f, 0.0f, 255.0f));
            const uint8_t g = static_cast<uint8_t>(std::clamp(tint[1] * 255.0f, 0.0f, 255.0f));
            const uint8_t b = static_cast<uint8_t>(std::clamp(tint[2] * 255.0f, 0.0f, 255.0f));
            const uint8_t alpha = static_cast<uint8_t>(std::clamp(a, 0.0f, 1.0f) * 255.0f);
            wind_vertices_.push_back(WindVertex{pts[i * 2] + nx[i] * width,
                                                pts[i * 2 + 1] + ny[i] * width, nx[i], ny[i], r,
                                                g, b, alpha});
            wind_vertices_.push_back(WindVertex{pts[i * 2] - nx[i] * width,
                                                pts[i * 2 + 1] - ny[i] * width, -nx[i], -ny[i], r,
                                                g, b, alpha});
        }
        // Rounded head.
        const float head_radius = head_width * 0.5f;
        const float dxn = pts[0] - pts[2];
        const float dyn = pts[1] - pts[3];
        const float dlen = std::max(1e-3f, std::sqrt(dxn * dxn + dyn * dyn));
        const float dirx = dxn / dlen;
        const float diry = dyn / dlen;
        const uint8_t head_a =
            static_cast<uint8_t>(std::clamp(head_alpha * alpha_env, 0.0f, 1.0f) * 255.0f);
        const uint8_t tint_r = static_cast<uint8_t>(std::clamp(tint[0] * 255.0f, 0.0f, 255.0f));
        const uint8_t tint_g = static_cast<uint8_t>(std::clamp(tint[1] * 255.0f, 0.0f, 255.0f));
        const uint8_t tint_b = static_cast<uint8_t>(std::clamp(tint[2] * 255.0f, 0.0f, 255.0f));
        wind_vertices_.push_back(WindVertex{pts[0], pts[1], 0, 0, tint_r, tint_g, tint_b, head_a});
        for (int i = 0; i <= 4; ++i) {
            const float ang = 3.14159265f * static_cast<float>(i) / 4.0f;
            const float ox = dirx * std::sin(ang) + nx[0] * std::cos(ang);
            const float oy = diry * std::sin(ang) + ny[0] * std::cos(ang);
            wind_vertices_.push_back(WindVertex{pts[0] + ox * head_radius,
                                                pts[1] + oy * head_radius, ox, oy, tint_r,
                                                tint_g, tint_b,
                                                static_cast<uint8_t>(head_a * 0.55f)});
        }
    };

    for (const Particle &p : particles_) append_streak(p);
    const size_t streaks = std::min<size_t>(kWindMax, particles_.size());

    if (wind_vertices_.empty()) return;
    glBindVertexArray(wind_vao_);
    glBindBuffer(GL_ARRAY_BUFFER, wind_vbo_);
    glBufferSubData(GL_ARRAY_BUFFER, 0,
                    static_cast<GLsizeiptr>(wind_vertices_.size() * sizeof(WindVertex)),
                    wind_vertices_.data());

    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    wind2d_shader_.use();
    wind2d_shader_.set_vec2("uViewport", css_w, css_h);

    const GLsizei index_count = static_cast<GLsizei>(streaks * kIdxPerStreak);
    // Glow first, then the core.
    wind2d_shader_.set_float("uWidthAdd", kWindGlowWidth * 0.5f);
    wind2d_shader_.set_float("uAlphaScale", kWindGlowAlpha);
    glDrawElements(GL_TRIANGLES, index_count, GL_UNSIGNED_INT, nullptr);
    wind2d_shader_.set_float("uWidthAdd", 0.0f);
    wind2d_shader_.set_float("uAlphaScale", 1.0f);
    glDrawElements(GL_TRIANGLES, index_count, GL_UNSIGNED_INT, nullptr);

    glBindVertexArray(0);
    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
}

void EarthRenderer::render(const Camera &camera, const SkyState &sky, double now, float frame_dt,
                           bool draw_earth) {
    diag::ProfileScope scope("earth_render");
    if (!ready_ || !draw_earth) return;
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_TRUE);
    draw_base(camera, sky, now);
    draw_tiles(camera, sky, now);
    glDisable(GL_CULL_FACE);
    draw_weather(camera, sky);
    draw_atmosphere(camera, sky);
    draw_lines(camera, now);
    draw_wind(camera, frame_dt);
}

void EarthRenderer::draw_orbit_path(const Camera &camera, const std::vector<Vec3> &points, float r,
                                    float g, float b, float a) {
    if (points.size() < 2 || !line_shader_.valid()) return;
    LineBatch batch;
    batch.begin();
    for (size_t i = 1; i < points.size(); ++i) {
        const Vec3 &p0 = points[i - 1];
        const Vec3 &p1 = points[i];
        const float c0[] = {p0.x, p0.y, p0.z, r, g, b, a * 0.18f};
        const float c1[] = {p1.x, p1.y, p1.z, r, g, b, a};
        batch.add_colored(c0, c0 + 3, c1, c1 + 3);
    }
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_FALSE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE);
    line_shader_.use();
    line_shader_.set_mat4("uViewProj", camera.view_proj.m);
    line_shader_.set_float("uRadius", 1.0f);
    line_shader_.set_float("uAlpha", 1.0f);
    line_shader_.set_vec3("uCamPos", camera.eye.x, camera.eye.y, camera.eye.z);
    line_shader_.set_vec2("uNdcOffset", 0.0f, 0.0f);
    glBindVertexArray(0);
    batch.flush();
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
}

}  // namespace nimbus::gfx
