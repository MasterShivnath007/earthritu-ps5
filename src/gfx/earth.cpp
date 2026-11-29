#include "gfx/earth.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <set>
#include <vector>

#include "diag/trace.hpp"
#include "platform/platform.hpp"
#include "stb_image.h"

namespace nimbus::gfx {

namespace {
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

struct TileBounds {
    double lon0 = 0, lon1 = 0, merc0 = 0, merc1 = 0, lat0 = 0, lat1 = 0;
};

TileBounds tile_bounds(int z, int x, int y) {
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
    // not reveal squares filling in.
    const double pad_lat = std::max(0.02, (max_lat - min_lat) * 0.42);
    const double pad_lon = std::max(0.02, (max_lon - min_lon) * 0.42);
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

    sphere_ = make_sphere(1.0f, 256, 128);
    tile_grid_ = make_grid(16);
    quad_ = make_quad();
    day_ = load_texture(asset_dir + "/earth_day.jpg", true, false);
    night_ = load_texture(asset_dir + "/earth_night.jpg", true, false);
    clouds_ = load_r8(asset_dir + "/earth_clouds.jpg");
    ocean_ = load_r8(asset_dir + "/earth_ocean.png");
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

    // The particle population is built on the first frame: its size follows the
    // viewport, and the streaks live in CSS pixels rather than on the globe.
    ready_ = true;
    return true;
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
    count = 0;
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

void EarthRenderer::update_weather(const WeatherGrid &grid) {
    weather_ = grid;
    weather_valid_ = grid.valid;
    if (!weather_valid_) return;
    std::vector<uint8_t> pixels;
    grid.build_texture(pixels, 720, 360);
    if (weather_tex_.width == 0) {
        weather_tex_.create_rgba(720, 360, pixels.data(), false);
    } else {
        weather_tex_.update_rgba(720, 360, pixels.data());
    }
    glBindTexture(GL_TEXTURE_2D, weather_tex_.id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void EarthRenderer::update_wind(const WeatherGrid &grid) {
    wind_u_ = grid.wind_u;
    wind_v_ = grid.wind_v;
    wind_valid_ = grid.valid;
}

void EarthRenderer::draw_base(const Camera &camera, const SkyState &sky, double now) {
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
    earth_shader_.set_float("uClouds",
                           clouds_visible_ ? (weather_layer_ >= 0 ? 0.30f : 0.72f) : 0.0f);
    earth_shader_.set_float("uNightBoost", 1.3f);
    earth_shader_.set_float("uOceanGloss", 0.48f);
    earth_shader_.set_float("uCityGlow", 1.0f);
    // Below the orbital hand-over the streamed tile layer owns the ground.
    // The flat slate must be complete *before* the tile layer can have gaps:
    // at 1500-2500 km this was only 0.11-0.42, so a missing tile showed the
    // photographic day globe with clouds for a moment - the flash seen while
    // zooming out.  Ramp it out inside the 5000->4100 km cross-fade instead.
    earth_shader_.set_float("uBaseFlat",
                           static_cast<float>(smoothstep(4.6e6, 4.2e6, camera.height)));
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
    if (height_delta < 0.012) {
        pump_uploads(0.008);
    } else if (upload_queue_.size() > 24) {
        // Even mid-zoom the queue must not starve: a tile that never reaches
        // the GPU stays a coarse square on screen.
        pump_uploads(0.0015);
    }
    const int previous_z = last_tile_z_;
    std::vector<TileNode> previous_nodes = std::move(visible_nodes_);
    visible_nodes_.clear();
    visible_set_.clear();
    stats_ = TileStats{};
    const GroundBox box = screen_ground_box(camera);
    const double mpp = std::max(0.05, camera.meters_per_pixel());
    const double cos_lat = std::max(0.08, std::cos(camera.lat * kDeg));
    // Aim one level sharper than the textbook 1:1 ratio: a 256 px tile on a
    // 4K panel is otherwise stretched by more than 2x and reads as blur.
    const double ideal = std::log2(156543.03392 * cos_lat / mpp) + 2.0;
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
        z = std::min(z, cap);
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
    // level flapping between sharp and blurred tiles.
    if (last_tile_z_ >= 0 && std::fabs(ideal - last_tile_z_) <= 0.62) {
        grid_for(last_tile_z_);
        if (grid_w * grid_h <= 240) z = last_tile_z_;
        else grid_for(z);
    }
    if (z != last_tile_z_) {
        diag::level_change(last_tile_z_ >= 0);
        last_tile_z_ = z;
        last_tile_switch_ = now_seconds;
    }
    // Zooming out onto a coarser level: the finer level that is on screen can
    // be held underneath until the new one has arrived.
    const bool zoomed_out = z != previous_z && previous_z > z && !previous_nodes.empty();
    const int n = 1 << z;
    stats_.zoom = z;
    stats_.visible = 0;
    const int base = base_layer(style_, z, basemap_);
    if (base < 0) return requests;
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
            visible_nodes_.push_back(node);
            visible_set_.insert(node.key);
            ++stats_.visible;
            if (tile_loaded(node.key)) ++loaded;
        }
    }
    std::sort(visible_nodes_.begin(), visible_nodes_.end(),
              [&](const TileNode &a, const TileNode &b) {
                  const double ax = (static_cast<double>(a.x) + 0.5) / (1 << a.z) * 360.0 - 180.0;
                  const double ay = inverse_mercator(kPi * (1.0 - 2.0 * (a.y + 0.5) / (1 << a.z)));
                  const double bx = (static_cast<double>(b.x) + 0.5) / (1 << b.z) * 360.0 - 180.0;
                  const double by = inverse_mercator(kPi * (1.0 - 2.0 * (b.y + 0.5) / (1 << b.z)));
                  return great_circle_degrees(camera.lat, camera.lon, ay, ax) <
                         great_circle_degrees(camera.lat, camera.lon, by, bx);
              });
    int budget = max_new;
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
        if (previous_ok && coverage < 0.8) {
            diag::level_change(true);
            prev_nodes_ = std::move(previous_nodes);
            prev_until_ = now_seconds + 10.0;
        }
        // If that level has nothing to show, keep the hold that is already on
        // screen: a second zoom-out step must not uncover the base.
    } else if (z != previous_z) {
        prev_nodes_.clear();
    }
    if (!prev_nodes_.empty()) {
        // Uploads drain at roughly one tile per frame on this driver, so a
        // hundred-tile level takes several seconds: keep the hold long enough
        // for that, release it the moment the new level is 80% there, and let
        // it expire absolutely if that never happens.
        if (now_seconds > prev_until_ ||
            (stats_.visible > 0 && stats_.loaded * 5 >= stats_.visible * 4)) {
            prev_nodes_.clear();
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
    return requests;
}

void EarthRenderer::deliver_tile(uint64_t token, std::vector<uint8_t> &&rgba, int width, int height) {
    const auto pending = pending_.find(token);
    if (pending != pending_.end()) pending_.erase(pending);
    if (rgba.empty() || width <= 0 || height <= 0) {
        failed_[token] = platform::monotonic_seconds() + 45.0;
        return;
    }
    // Never queue a tile that is already on the GPU or already waiting: the
    // old code popped the front when the queue was full, the dropped token was
    // no longer "pending", and prepare_tiles immediately asked for it again.
    // That loop re-decoded and re-created hundreds of 2 MB textures per second
    // and eventually pushed the driver into its 80 ms allocation phase.
    if (tiles_.find(token) != tiles_.end()) return;
    if (!queued_set_.insert(token).second) return;
    if (upload_queue_.size() >= 160) {
        // Keep the work already queued and retry this tile shortly.  Dropping
        // the oldest instead starved the front of the queue and churned.
        queued_set_.erase(token);
        failed_[token] = platform::monotonic_seconds() + 1.5;
        return;
    }
    QueuedTile queued;
    queued.token = token;
    queued.width = width;
    queued.height = height;
    queued.pixels = std::move(rgba);
    upload_queue_.push_back(std::move(queued));
}

void EarthRenderer::deliver_tile(uint64_t token, const uint8_t *rgba, int width, int height) {
    const auto pending = pending_.find(token);
    if (pending != pending_.end()) pending_.erase(pending);
    if (!rgba || width <= 0 || height <= 0) {
        failed_[token] = platform::monotonic_seconds() + 45.0;
        return;
    }
    // Same rules as the move overload: no duplicate work, no dropped queue.
    if (tiles_.find(token) != tiles_.end()) return;
    if (!queued_set_.insert(token).second) return;
    if (upload_queue_.size() >= 160) {
        queued_set_.erase(token);
        failed_[token] = platform::monotonic_seconds() + 1.5;
        return;
    }
    // Queue it: the texture is created on a later frame, inside a small time
    // budget, so a burst of decoded tiles can never stall a zoom.
    QueuedTile queued;
    queued.token = token;
    queued.width = width;
    queued.height = height;
    queued.pixels.assign(rgba, rgba + static_cast<size_t>(width) * height * 4);
    upload_queue_.push_back(std::move(queued));
}

void EarthRenderer::abandon_tile(uint64_t token) {
    pending_.erase(token);
    failed_.erase(token);
}

void EarthRenderer::fail_tile(uint64_t token) {
    pending_.erase(token);
    failed_[token] = platform::monotonic_seconds() + 35.0;
}

bool EarthRenderer::tile_loaded(uint64_t key) const { return tiles_.find(key) != tiles_.end(); }

void EarthRenderer::pump_uploads(double budget_seconds) {
    const double start = platform::monotonic_seconds();
    // While the driver is in its slow layout phase, one upload costs 80-90 ms
    // and would drop the frame rate to ~10 fps.  Pausing keeps the scene at
    // full speed; the phase ends on its own and the queue drains fast after.
    if (start < upload_pause_until_) return;
    while (!upload_queue_.empty()) {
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
        slot.texture.create_rgba(item.width, item.height, item.pixels.data(), false);
        const double upload_ms = (platform::monotonic_seconds() - t_upload) * 1000.0;
        diag::upload(upload_ms, upload_queue_.size());
        if (upload_ms > 30.0) {
            upload_pause_until_ = platform::monotonic_seconds() + 0.75;
            diag::pause();
        }
        slot.last_used = platform::monotonic_seconds();
        tiles_[item.token] = std::move(slot);
        if (platform::monotonic_seconds() - start >= budget_seconds) break;
    }
}

void EarthRenderer::trim_cache(double now) {
    diag::tiles(tiles_.size(), 0, last_tile_z_);
    if (tiles_.size() < 260) return;
    for (auto it = tiles_.begin(); it != tiles_.end();) {
        if (visible_set_.find(it->first) == visible_set_.end() &&
            now - it->second.last_used > 60.0) {
            it = tiles_.erase(it);
        } else {
            ++it;
        }
        if (tiles_.size() < 200) break;
    }
    for (auto it = failed_.begin(); it != failed_.end();) {
        if (it->second < now - 30.0) it = failed_.erase(it);
        else ++it;
    }
}

void EarthRenderer::draw_tiles(const Camera &camera, const SkyState &sky, double now) {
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
    tile_shader_.set_float("uSaturation", style_ == MapStyle::Satellite ? 1.08f
                                            : style_ == MapStyle::Globe     ? 0.90f
                                                                            : 1.0f);
    tile_shader_.set_float("uBrightness", style_ == MapStyle::Satellite ? 1.08f
                                            : style_ == MapStyle::Globe     ? 0.96f
                                                                            : 1.0f);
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

    // A tile that has not arrived yet is drawn from its nearest loaded
    // ancestor: the map keeps showing the previous level's imagery while the
    // next level streams in, instead of flashing to the bare globe.
    auto ancestor_uv = [&](uint64_t key, const TileNode &node, float &u0, float &v0,
                           float &du) -> uint64_t {
        const int layer = static_cast<int>((key >> 60) & 0xF);
        for (int k = 1; k <= 6 && node.z - k >= 3; ++k) {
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
        tile_shader_.set_float("uRadius",
                               static_cast<float>(kEarthRadius + offset + (overlay ? 1.2 : 0.0)));
        tile_shader_.set_float("uLon0", static_cast<float>(b.lon0));
        tile_shader_.set_float("uLon1", static_cast<float>(b.lon1));
        tile_shader_.set_float("uMerc0", static_cast<float>(b.merc0));
        tile_shader_.set_float("uMerc1", static_cast<float>(b.merc1));
        tile_shader_.set_float("uNightMix", night);
        tile_shader_.set_float("uNightLights", 0.0f);
        tile_shader_.set_float("uOverlayMode", overlay ? 1.0f : 0.0f);
        tile_shader_.set_vec2("uUVOrigin", u0, v0);
        tile_shader_.set_vec2("uUVScale", du, du);
        // One deep-ocean reference for every imagery tile.  Applied only to
        // dark water pixels, so the coast keeps its sediment and shelf detail.
        tile_shader_.set_vec3("uDeepColor", 0.05f, 0.16f, 0.30f);
        tile_shader_.set_float("uFlatMap", basemap_ == 1 ? 1.0f : 0.0f);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, found->second.texture.id);
        if (overlay) {
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        }
        tile_grid_.draw();
        if (overlay) glDisable(GL_BLEND);
        (void)layer;
    };

    // Levels change in one step, never tile by tile: while the new level is
    // still loading, the level we were already looking at stays on screen.
    // That is what makes a zoom read as a smooth optical zoom instead of a
    // patchwork of squares appearing at different times.
    const bool ready = stats_.visible == 0 ||
                       stats_.loaded >= static_cast<int>(stats_.visible * 0.8);
    for (const TileNode &node : prev_nodes_) {
        if (tiles_.find(node.key) != tiles_.end())
            draw_one(node.key, node.z, tile_bounds(node.z, node.x, node.y), false, 0.0f, 0.0f,
                     1.0f, -2.0);
    }
    if (!ready && !prev_nodes_.empty()) {
        glDepthMask(GL_TRUE);
        glEnable(GL_DEPTH_TEST);
        return;
    }
    for (const TileNode &node : visible_nodes_) {
        const TileBounds nb = tile_bounds(node.z, node.x, node.y);
        if (tiles_.find(node.key) != tiles_.end()) {
            draw_one(node.key, node.z, nb, false, 0.0f, 0.0f, 1.0f, 0.0);
        } else {
            float u0 = 0.0f, v0 = 0.0f, du = 1.0f;
            const uint64_t ancestor = ancestor_uv(node.key, node, u0, v0, du);
            if (ancestor) draw_one(ancestor, node.z, nb, false, u0, v0, du, 0.0);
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
        draw_one(tile_key(layer, node.z, node.x, node.y), node.z,
                 tile_bounds(node.z, node.x, node.y), true, 0.0f, 0.0f, 1.0f, 1.2);
    }
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
    (void)now;
}

void EarthRenderer::draw_weather(const Camera &camera, const SkyState &sky) {
    // With no weather layer selected but wind switched on, the wind speed is
    // the field: the same terrain heatmap, read from the texture's alpha.
    const int layer = (weather_layer_ < 0 && wind_visible_) ? 3 : weather_layer_;
    if (!weather_valid_ || layer < 0 || layer > 3) return;
    if (!weather_shader_.valid() &&
        !weather_shader_.build_from_files("weather", asset_dir_ + "/shaders/earth.vert",
                                          asset_dir_ + "/shaders/weather.frag"))
        return;
    const double offset = clamp(camera.height * 0.0018, 3000.0, 12000.0);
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
    // Absolute scale, not the field's own min/max: the colours then mean the
    // same thing everywhere and always match the legend.
    weather_shader_.set_float("uTempMin", -30.0f);
    weather_shader_.set_float("uTempMax", 50.0f);
    weather_shader_.set_float("uHumidityMin", weather_.humidity_min);
    weather_shader_.set_float("uHumidityMax", weather_.humidity_max);
    weather_shader_.set_float("uPressureMin", weather_.pressure_min);
    weather_shader_.set_float("uPressureMax", weather_.pressure_max);
    float layer_opacity = weather_opacity_;
    if (layer == 1) layer_opacity = std::min(0.28f, weather_opacity_ * 1.7f);
    else if (layer == 2) layer_opacity = std::min(0.22f, weather_opacity_ * 1.3f);
    else if (layer == 3) layer_opacity = std::min(0.94f, weather_opacity_ * 1.04f);
    weather_shader_.set_float("uOpacity", layer_opacity);
    weather_shader_.set_float("uContourStep", camera.height > 2000000.0 ? 8.0f : 4.0f);
    weather_shader_.set_float("uContourAlpha", camera.height > 2000000.0 ? 0.10f : 0.36f);
    weather_shader_.set_vec3("uSunDir", sky.sun_ecef.x, sky.sun_ecef.y, sky.sun_ecef.z);
    weather_shader_.set_float("uTime", static_cast<float>(sky.unix_time));
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, weather_tex_.id);
    glActiveTexture(GL_TEXTURE0 + 1);
    glBindTexture(GL_TEXTURE_2D, ocean_.id);
    sphere_.draw();
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
}

void EarthRenderer::draw_atmosphere(const Camera &camera, const SkyState &sky) {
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
    if ((!borders_visible_ && !coastlines_visible_) || !line_mesh_ready()) return;
    double line_alpha = 1.0;
    if (!camera.orbit_mode) {
        line_alpha = smoothstep(22000.0, 350000.0, camera.height);
    }
    if (line_alpha <= 0.01) return;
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
            dash_shader_.set_float("uRadius", static_cast<float>(kEarthRadius * 1.0018));
            const bool pale = basemap_ == 1;
            // On the pale terrain map a one-pixel dot disappears; the state
            // line gets a darker ink and two extra passes to carry it.
            dash_shader_.set_float("uColorMix", pale ? 1.0f : 0.0f);
            dash_shader_.set_vec3("uLineColor", pale ? 0.05f : 0.13f, pale ? 0.07f : 0.17f,
                                  pale ? 0.10f : 0.22f);
            // Dashes stay a constant size on screen as the camera moves.
            const float period = static_cast<float>(clamp(8.0e-8 * camera.height, 0.006, 2.0));
            dash_shader_.set_float("uPeriod", period);
            const float dash_px = pale ? 0.75f : 0.0f;
            const float dash_alpha = (pale ? 1.0f : 0.75f) * inner_fade;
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
constexpr float kWindGlowWidth = 6.0f;
constexpr float kWindGlowAlpha = 0.25f;
constexpr float kWindMinSpeed = 0.3f;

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

    // CSS space: a 1080-tall design canvas, so a streak is the same apparent
    // size on a 1080p panel and on a 4K one.
    const float css_scale = std::max(0.25f, camera.viewport_h / 1080.0f);
    const float css_w = camera.viewport_w / css_scale;
    const float css_h = 1080.0f;

    // Density follows the zoom a little: +10 % hard in, +30 % fully out.  The
    // allocation covers the widest case; only the active count moves.
    const float log_h = std::log(std::max(1.0f, static_cast<float>(camera.height)));
    const float t_in = std::clamp((std::log(24000000.0f) - log_h) /
                                      (std::log(24000000.0f) - std::log(1000000.0f)),
                                  0.0f, 1.0f);
    const float density_scale = 2.00f - 0.90f * t_in;
    const int capacity = std::min(
        kWindMax, static_cast<int>(std::lround(css_w * css_h / 3200.0f * 2.00f)));
    const int wanted = std::clamp(
        static_cast<int>(std::lround(css_w * css_h / 3200.0f * density_scale)), 16,
        std::max(16, capacity));

    if (static_cast<int>(particles_.size()) != capacity ||
        std::fabs(css_w - wind_css_w_) > 2.0f) {
        // Viewport changed: rebuild the population at its widest for this size.
        particles_.assign(static_cast<size_t>(capacity), Particle{});
        wind_css_w_ = css_w;
        wind_css_h_ = css_h;
        wind_active_ = 0;
        const int cols = std::max(1, static_cast<int>(std::ceil(std::sqrt(capacity))));
        const int rows = (capacity + cols - 1) / cols;
        for (int i = 0; i < capacity; ++i) {
            Particle &p = particles_[static_cast<size_t>(i)];
            p.x = ((i % cols) + wind_unit(wind_seed_)) / cols * css_w;
            p.y = ((i / cols) + wind_unit(wind_seed_)) / rows * css_h;
            p.age = wind_unit(wind_seed_) * 2.0f;
            p.life = 1.5f + wind_unit(wind_seed_) * 2.5f;
            p.gust = 0.9f + wind_unit(wind_seed_) * 0.2f;
            p.phase = wind_unit(wind_seed_) * 6.2831853f;
            for (int k = 0; k < kWindTrail; ++k) {
                p.trail[k * 2] = p.x;
                p.trail[k * 2 + 1] = p.y;
            }
        }
    }
    // Grow by switching dormant particles on (they fade in); shrink by giving
    // the surplus a short life so the layer thins out instead of popping.
    if (wanted > wind_active_) {
        for (int i = wind_active_; i < wanted; ++i) {
            Particle &p = particles_[static_cast<size_t>(i)];
            p.age = 0;
            p.life = 1.5f + wind_unit(wind_seed_) * 2.5f;
            for (int k = 0; k < kWindTrail; ++k) {
                p.trail[k * 2] = p.x;
                p.trail[k * 2 + 1] = p.y;
            }
        }
    } else if (wanted < wind_active_) {
        for (int i = wanted; i < wind_active_; ++i) {
            Particle &p = particles_[static_cast<size_t>(i)];
            p.life = std::min(p.life, p.age + 0.3f);
        }
    }
    wind_active_ = wanted;

    // Occupancy grid: keep convergence zones from piling particles up.
    constexpr int kCells = 24;
    std::array<uint16_t, kCells * kCells> occupied{};
    for (int i = 0; i < wind_active_; ++i) {
        const Particle &p = particles_[static_cast<size_t>(i)];
        const int cx = std::clamp(static_cast<int>(p.x / css_w * kCells), 0, kCells - 1);
        const int cy = std::clamp(static_cast<int>(p.y / css_h * kCells), 0, kCells - 1);
        ++occupied[static_cast<size_t>(cy * kCells + cx)];
    }
    const float mean = wind_active_ > 0 ? static_cast<float>(wind_active_) / (kCells * kCells) : 0.0f;

    // A newborn streak gets a full trail immediately, traced backwards along
    // the wind.  Without this, new particles are dots while old ones are full
    // comets, and the two populations read as a dense patch with a sparse
    // surround even when the counts are even.
    auto seed_trail = [&](Particle &p) {
        float cx = p.x;
        float cy = p.y;
        const float step = 20.0f / (kWindTrail - 1);
        for (int k = 0; k < kWindTrail; ++k) {
            p.trail[k * 2] = cx;
            p.trail[k * 2 + 1] = cy;
            if (k + 1 >= kWindTrail) break;
            double lat = 0, lon = 0;
            float su = 0, sv = 0;
            if (!ground_latlon(camera, cx, cy, css_w, css_h, lat, lon)) break;
            if (!weather_.wind_at(lat, lon, su, sv)) break;
            const float mag = std::sqrt(su * su + sv * sv);
            if (mag < 1e-3f) break;
            cx -= su / mag * step;
            cy -= sv / mag * step;
        }
        p.record = 0;
    };

    auto respawn = [&](Particle &p) {
        float x = wind_unit(wind_seed_) * css_w;
        float y = wind_unit(wind_seed_) * css_h;
        // Land on the globe, not in the black: a streak born over space is
        // invisible until it dies, which is the empty band that used to appear
        // around the field.
        for (int attempt = 0; attempt < 8; ++attempt) {
            double lat = 0, lon = 0;
            if (!ground_latlon(camera, x, y, css_w, css_h, lat, lon)) {
                x = wind_unit(wind_seed_) * css_w;
                y = wind_unit(wind_seed_) * css_h;
                continue;
            }
            const int cx = std::clamp(static_cast<int>(x / css_w * kCells), 0, kCells - 1);
            const int cy = std::clamp(static_cast<int>(y / css_h * kCells), 0, kCells - 1);
            if (occupied[static_cast<size_t>(cy * kCells + cx)] <= mean * 2.5f) break;
            x = wind_unit(wind_seed_) * css_w;
            y = wind_unit(wind_seed_) * css_h;
        }
        p.x = x;
        p.y = y;
        p.age = 0;
        p.life = 1.5f + wind_unit(wind_seed_) * 2.5f;
        p.gust = 0.9f + wind_unit(wind_seed_) * 0.2f;
        p.phase = wind_unit(wind_seed_) * 6.2831853f;
        seed_trail(p);
    };

    // Attach to the ground when the view rotates or slides, but not while the
    // zoom is changing: re-projecting through a wider camera pulls the whole
    // population toward the centre, which is the rectangle of stale streaks
    // that used to hang around after a quick zoom-out.
    // This camera zooms by moving in and out, not by changing the field of
    // view: the height is the only honest zoom signal (using tan_half_fov made
    // every ratio exactly 1.0, so the cross-fade below never ran).
    const double height_now = std::max(1.0, static_cast<double>(camera.height));
    const double zoom_ratio =
        wind_prev_height_ > 0.0 ? wind_prev_height_ / height_now : 1.0;
    const bool camera_moved =
        wind_prev_valid_ &&
        (std::fabs(camera.eye.x - wind_prev_camera_.eye.x) > 0.5f ||
         std::fabs(camera.eye.y - wind_prev_camera_.eye.y) > 0.5f ||
         std::fabs(camera.eye.z - wind_prev_camera_.eye.z) > 0.5f ||
         std::fabs(camera.forward.x - wind_prev_camera_.forward.x) > 1e-5f ||
         std::fabs(camera.forward.y - wind_prev_camera_.forward.y) > 1e-5f ||
         std::fabs(camera.forward.z - wind_prev_camera_.forward.z) > 1e-5f ||
         std::fabs(camera.true_up.x - wind_prev_camera_.true_up.x) > 1e-5f ||
         std::fabs(camera.true_up.y - wind_prev_camera_.true_up.y) > 1e-5f ||
         std::fabs(camera.true_up.z - wind_prev_camera_.true_up.z) > 1e-5f);
    // During a zoom the population stays in screen space, so it cannot pack.
    // The apparent drift comes from lifetime: a streak that lives four seconds
    // while the map scales twenty times visibly slides against the ground.  So
    // while zooming the streaks are short-lived and turn over quickly, which
    // costs a few percent of drift per streak instead of the whole gesture.
    const bool zooming = wind_prev_height_ > 0.0 && std::fabs(zoom_ratio - 1.0) > 0.002;
    wind_fade_in_ = zooming ? 0.12f : 0.25f;
    wind_fade_out_ = zooming ? 0.20f : 0.50f;
    if (camera_moved && !zooming) {
        auto reattach = [&](std::vector<Particle> &list, bool live) {
            for (Particle &p : list) {
                double lat = 0, lon = 0;
                const bool has_point =
                    ground_latlon(wind_prev_camera_, p.x, p.y, css_w, css_h, lat, lon);
                const Vec3 world = latlon_to_unit(lat, lon) * static_cast<float>(kEarthRadius);
                float sx = 0, sy = 0;
                if (!has_point || !camera.visible(world) || !camera.project(world, sx, sy)) {
                    if (live) {
                        respawn(p);
                    } else {
                        p.age = p.life;
                    }
                    continue;
                }
                const float nx = sx / css_scale;
                const float ny = sy / css_scale;
                const float dx = nx - p.x;
                const float dy = ny - p.y;
                p.x = nx;
                p.y = ny;
                for (int k = 0; k < kWindTrail; ++k) {
                    p.trail[k * 2] += dx;
                    p.trail[k * 2 + 1] += dy;
                }
            }
        };
        reattach(particles_, true);
    }
    if (zooming) {
        for (int i = 0; i < wind_active_; ++i) {
            Particle &p = particles_[static_cast<size_t>(i)];
            p.life = std::min(p.life, p.age + 0.50f);
        }
    }
    if (std::getenv("NIMBUS_WIND_DEBUG")) {
        static int tick = 0;
        if ((tick++ % 20) == 0) {
            int hist[9][16] = {{0}};
            for (int i = 0; i < wind_active_; ++i) {
                const Particle &p = particles_[static_cast<size_t>(i)];
                const int cx = std::clamp(static_cast<int>(p.x / css_w * 16.0f), 0, 15);
                const int cy = std::clamp(static_cast<int>(p.y / css_h * 9.0f), 0, 8);
                ++hist[cy][cx];
            }
            std::fprintf(stderr, "[wind] n=%d h=%.0f km ratio=%.3f\n", wind_active_,
                         camera.height / 1000.0, zoom_ratio);
            for (int cy = 0; cy < 9; ++cy) {
                std::fprintf(stderr, "[wind] ");
                for (int cx = 0; cx < 16; ++cx) std::fprintf(stderr, "%4d", hist[cy][cx]);
                std::fprintf(stderr, "\n");
            }
        }
    }

    wind_prev_camera_ = camera;
    wind_prev_valid_ = true;
    wind_prev_height_ = height_now;

    const float bearing = static_cast<float>(camera.heading);
    const float cos_b = std::cos(-bearing);
    const float sin_b = std::sin(-bearing);

    for (size_t index = 0; index < particles_.size(); ++index) {
        Particle &p = particles_[index];
        const bool live = static_cast<int>(index) < wind_active_;
        double lat = 0, lon = 0;
        float u = 0, v = 0;
        const bool has_ground = ground_latlon(camera, p.x, p.y, css_w, css_h, lat, lon);
        if (has_ground) weather_.wind_at(lat, lon, u, v);

        const float gust = p.gust * (1.0f + 0.1f * std::sin(wind_time_ * 0.7f + p.phase));
        const float su = u * gust;
        const float sv = v * gust;
        const float speed = std::sqrt(su * su + sv * sv);
        p.speed = speed;

        if (!has_ground || speed < kWindMinSpeed) {
            p.alpha = 0;
            p.age += dt;
        } else {
            // Screen-space advection.  Mercator is conformal, so no cos(lat).
            const float dx_raw = su * kWindPxPerMs * dt;
            const float dy_raw = -sv * kWindPxPerMs * dt;
            const float dx = dx_raw * cos_b - dy_raw * sin_b;
            const float dy = dx_raw * sin_b + dy_raw * cos_b;
            p.x += dx;
            p.y += dy;

            const float length = std::clamp(16.0f + 4.0f * speed, 14.0f, 48.0f);
            const float step = std::max(1.2f, length / (kWindTrail - 1));
            p.record += std::sqrt(dx * dx + dy * dy);
            if (p.record >= step) {
                p.record = 0;
                for (int k = kWindTrail - 1; k > 0; --k) {
                    p.trail[k * 2] = p.trail[(k - 1) * 2];
                    p.trail[k * 2 + 1] = p.trail[(k - 1) * 2 + 1];
                }
                p.trail[0] = p.x;
                p.trail[1] = p.y;
            }
            p.age += dt;
        }

        const float fade_in = std::clamp(p.age / wind_fade_in_, 0.0f, 1.0f);
        const float fade_out = std::min(1.0f, (p.life - p.age) / wind_fade_out_);
        const float fade = std::max(0.0f, std::min(fade_in, fade_out));
        const float bright = 0.55f + 0.45f * std::clamp(speed / 20.0f, 0.0f, 1.0f);
        p.alpha = (!has_ground || speed < kWindMinSpeed) ? 0.0f : fade * bright;

        if (p.age >= p.life) {
            if (live) {
                respawn(p);
            } else {
                p.alpha = 0;  // retired: wait here until the density grows again
            }
        } else if (live && (p.x < -24.0f || p.y < -24.0f || p.x > css_w + 24.0f ||
                            p.y > css_h + 24.0f)) {
            respawn(p);
        }
    }
}

void EarthRenderer::draw_wind(const Camera &camera, float dt) {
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
        if (p.alpha <= 0.01f) {
            // Keep the vertex slots so one index buffer serves every frame.
            for (int k = 0; k < kVertsPerStreak; ++k) {
                wind_vertices_.push_back(WindVertex{0, 0, 0, 0, 0, 0, 0, 0});
            }
            return;
        }
        // Point 0 is the live position, not the last recorded one, and the end
        // of the trail is clipped to exactly the speed-scaled length.  Without
        // the clip the tail jumped a whole recorded step each time a point was
        // added, which read as the tail blinking.
        const float speed = std::isfinite(p.speed) ? p.speed : 0.0f;
        const float target_len = std::clamp(16.0f + 4.0f * speed, 14.0f, 48.0f);
        float pts[kWindTrail * 2];
        pts[0] = p.x;
        pts[1] = p.y;
        int count = 1;
        float travelled = 0.0f;
        for (int k = 0; k < kWindTrail - 1 && count < kWindTrail; ++k) {
            const float ax = pts[(count - 1) * 2];
            const float ay = pts[(count - 1) * 2 + 1];
            const float bx = p.trail[k * 2];
            const float by = p.trail[k * 2 + 1];
            const float seg = std::sqrt((bx - ax) * (bx - ax) + (by - ay) * (by - ay));
            // A jump (respawn, or a re-projection across a big camera move)
            // must break the trail, not stretch it into a long smear.
            if (seg < 1e-3f || seg > 64.0f) break;
            if (travelled + seg >= target_len) {
                const float t = (target_len - travelled) / seg;
                pts[count * 2] = ax + (bx - ax) * t;
                pts[count * 2 + 1] = ay + (by - ay) * t;
                ++count;
                break;
            }
            pts[count * 2] = bx;
            pts[count * 2 + 1] = by;
            ++count;
            travelled += seg;
        }
        while (count < kWindTrail) {
            pts[count * 2] = pts[(count - 1) * 2];
            pts[count * 2 + 1] = pts[(count - 1) * 2 + 1];
            ++count;
        }
        float nx[kWindTrail] = {0};
        float ny[kWindTrail] = {0};
        for (int i = 0; i < kWindTrail; ++i) {
            const int prev = std::max(0, i - 1);
            const int next = std::min(kWindTrail - 1, i + 1);
            const float tx = pts[prev * 2] - pts[next * 2];
            const float ty = pts[prev * 2 + 1] - pts[next * 2 + 1];
            const float len = std::sqrt(tx * tx + ty * ty);
            if (len > 1e-3f) {
                nx[i] = -ty / len;
                ny[i] = tx / len;
            }
        }
        for (int i = 0; i < kWindTrail; ++i) {
            const float t = static_cast<float>(i) / (kWindTrail - 1);
            const float width = (kWindHeadWidth + (kWindTailWidth - kWindHeadWidth) * t) * 0.5f;
            const float a = (kWindHeadAlpha * (1.0f - t)) * p.alpha;
            const uint8_t r = static_cast<uint8_t>(kHeadColor[0] + (kTailColor[0] - kHeadColor[0]) * t);
            const uint8_t g = static_cast<uint8_t>(kHeadColor[1] + (kTailColor[1] - kHeadColor[1]) * t);
            const uint8_t b = static_cast<uint8_t>(kHeadColor[2] + (kTailColor[2] - kHeadColor[2]) * t);
            const uint8_t alpha = static_cast<uint8_t>(std::clamp(a, 0.0f, 1.0f) * 255.0f);
            wind_vertices_.push_back(WindVertex{pts[i * 2] + nx[i] * width,
                                                pts[i * 2 + 1] + ny[i] * width, nx[i], ny[i],
                                                r, g, b, alpha});
            wind_vertices_.push_back(WindVertex{pts[i * 2] - nx[i] * width,
                                                pts[i * 2 + 1] - ny[i] * width, -nx[i], -ny[i],
                                                r, g, b, alpha});
        }
        // Rounded head: a fan over the first half disc of the head width.
        const float head_radius = kWindHeadWidth * 0.5f;
        const float hx = p.x;
        const float hy = p.y;
        const float dxn = p.x - pts[2];
        const float dyn = p.y - pts[3];
        const float dlen = std::max(1e-3f, std::sqrt(dxn * dxn + dyn * dyn));
        const float dirx = dxn / dlen;
        const float diry = dyn / dlen;
        const uint8_t head_a = static_cast<uint8_t>(
            std::clamp(kWindHeadAlpha * p.alpha, 0.0f, 1.0f) * 255.0f);
        wind_vertices_.push_back(WindVertex{hx, hy, 0, 0, static_cast<uint8_t>(kHeadColor[0]),
                                            static_cast<uint8_t>(kHeadColor[1]),
                                            static_cast<uint8_t>(kHeadColor[2]), head_a});
        for (int i = 0; i <= 4; ++i) {
            const float ang = 3.14159265f * static_cast<float>(i) / 4.0f;
            const float ox = dirx * std::sin(ang) + nx[0] * std::cos(ang);
            const float oy = diry * std::sin(ang) + ny[0] * std::cos(ang);
            wind_vertices_.push_back(WindVertex{hx + ox * head_radius, hy + oy * head_radius, ox,
                                                oy, static_cast<uint8_t>(kHeadColor[0]),
                                                static_cast<uint8_t>(kHeadColor[1]),
                                                static_cast<uint8_t>(kHeadColor[2]),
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
