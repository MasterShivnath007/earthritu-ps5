#include "gfx/sky.hpp"

#include <cmath>
#include <cstdio>
#include <vector>

#include "gfx/math.hpp"

namespace nimbus::gfx {

namespace {
struct StarVertex {
    float dir[3];
    float size;
    float color[3];
};

uint32_t lcg(uint32_t &state) {
    state = state * 1664525u + 1013904223u;
    return state;
}
float rnd(uint32_t &state) { return (lcg(state) & 0xFFFFFF) / 16777216.0f; }
}  // namespace

bool SkyRenderer::init(const std::string &asset_dir) {
    if (!sky_shader_.build_from_files("sky", asset_dir + "/shaders/sky.vert",
                                      asset_dir + "/shaders/sky.frag"))
        return false;
    if (!star_shader_.build_from_files("stars", asset_dir + "/shaders/stars.vert",
                                       asset_dir + "/shaders/stars.frag"))
        return false;
    quad_ = make_quad();
    moon_ = load_texture(asset_dir + "/moon_disc.png", true, false);
    // 3000x1500 (17 MB) instead of 6000x3000 (69 MB): a dim background band at
    // TV distance, and the console driver traps on the runtime resize path, so
    // the smaller size is baked into the asset.
    milky_way_ = load_texture(asset_dir + "/milkyway.jpg", false, false);
    const uint8_t white[4] = {255, 255, 255, 255};
    white_.create_rgba(1, 1, white, false);

    // Real sky: the HYG catalogue down to magnitude 6.6, coloured by B-V.
    std::vector<StarVertex> vertices;
    if (std::FILE *catalogue = std::fopen((asset_dir + "/stars.bin").c_str(), "rb")) {
        uint32_t count = 0;
        if (std::fread(&count, 4, 1, catalogue) == 1 && count < 200000) {
            vertices.reserve(count);
            for (uint32_t i = 0; i < count; ++i) {
                float ra = 0, dec = 0, mag = 0, bv = 0;
                if (std::fread(&ra, 4, 1, catalogue) != 1 ||
                    std::fread(&dec, 4, 1, catalogue) != 1 ||
                    std::fread(&mag, 4, 1, catalogue) != 1 ||
                    std::fread(&bv, 4, 1, catalogue) != 1)
                    break;
                StarVertex v;
                const double a = ra * kDeg, d = dec * kDeg;
                v.dir[0] = static_cast<float>(std::cos(d) * std::cos(a));
                v.dir[1] = static_cast<float>(std::cos(d) * std::sin(a));
                v.dir[2] = static_cast<float>(std::sin(d));
                const float bright = std::max(0.0f, 6.6f - mag);
                v.size = 2.0f + bright * 1.45f;
                float r = 1.0f, g = 0.98f, b = 0.94f;
                if (bv < 0.0f) { r = 0.72f; g = 0.82f; b = 1.0f; }
                else if (bv < 0.35f) { r = 0.86f; g = 0.90f; b = 1.0f; }
                else if (bv < 0.75f) { r = 1.0f; g = 0.98f; b = 0.94f; }
                else if (bv < 1.2f) { r = 1.0f; g = 0.90f; b = 0.78f; }
                else { r = 1.0f; g = 0.76f; b = 0.60f; }
                const float level = 0.55f + 0.45f * std::pow(bright / 6.6f, 0.5f);
                v.color[0] = r * level;
                v.color[1] = g * level;
                v.color[2] = b * level;
                vertices.push_back(v);
            }
        }
        std::fclose(catalogue);
    }
    stars_.upload(vertices.data(), vertices.size() * sizeof(StarVertex),
                  static_cast<int>(vertices.size()), GL_POINTS, {3, 1, 3});
    if (!constellation_shader_.build_from_files("constellation", asset_dir + "/shaders/constellation.vert",
                                                 asset_dir + "/shaders/constellation.frag"))
        return false;
    if (std::FILE *figures = std::fopen((asset_dir + "/constellations.bin").c_str(), "rb")) {
        char magic[4];
        uint32_t version = 0, polylines = 0;
        std::vector<float> lines;
        if (std::fread(magic, 1, 4, figures) == 4 && std::memcmp(magic, "NIML", 4) == 0 &&
            std::fread(&version, 4, 1, figures) == 1 &&
            std::fread(&polylines, 4, 1, figures) == 1) {
            for (uint32_t i = 0; i < polylines; ++i) {
                uint32_t points = 0;
                if (std::fread(&points, 4, 1, figures) != 1) break;
                Vec3 previous;
                bool have = false;
                for (uint32_t j = 0; j < points; ++j) {
                    float ra = 0, dec = 0;
                    if (std::fread(&ra, 4, 1, figures) != 1 ||
                        std::fread(&dec, 4, 1, figures) != 1)
                        break;
                    const double a = ra * kDeg, d = dec * kDeg;
                    const Vec3 point(static_cast<float>(std::cos(d) * std::cos(a)),
                                     static_cast<float>(std::cos(d) * std::sin(a)),
                                     static_cast<float>(std::sin(d)));
                    if (have) {
                        const float values[] = {previous.x, previous.y, previous.z,
                                                point.x, point.y, point.z};
                        lines.insert(lines.end(), values, values + 6);
                    }
                    previous = point;
                    have = true;
                }
            }
        }
        std::fclose(figures);
        if (!lines.empty())
            constellation_mesh_.upload(lines.data(), lines.size() * sizeof(float),
                                       static_cast<int>(lines.size() / 3), GL_LINES, {3});
    }

    ready_ = true;
    return true;
}

void SkyRenderer::render(const Camera &camera, const SkyState &sky, float star_alpha,
                         float surface_mix, double wall_time) {
    if (!ready_) return;
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);

    const Vec3 focus = latlon_to_unit(camera.lat, camera.lon);
    sky_shader_.use();
    sky_shader_.set_vec3("uCameraPos", camera.eye.x, camera.eye.y, camera.eye.z);
    sky_shader_.set_vec3("uLocalUp", focus.x, focus.y, focus.z);
    sky_shader_.set_vec3("uForward", camera.forward.x, camera.forward.y, camera.forward.z);
    sky_shader_.set_vec3("uRight", camera.right.x, camera.right.y, camera.right.z);
    sky_shader_.set_vec3("uUp", camera.true_up.x, camera.true_up.y, camera.true_up.z);
    sky_shader_.set_float("uTanHalfFov", camera.tan_half_fov);
    sky_shader_.set_float("uAspect", camera.aspect);
    sky_shader_.set_vec3("uSunEci", sky.sun_eci.x, sky.sun_eci.y, sky.sun_eci.z);
    sky_shader_.set_vec3("uMoonEci", sky.moon_eci.x, sky.moon_eci.y, sky.moon_eci.z);
    sky_shader_.set_vec3("uSunEcef", sky.sun_ecef.x, sky.sun_ecef.y, sky.sun_ecef.z);
    sky_shader_.set_float("uGmst", static_cast<float>(sky.gmst));
    sky_shader_.set_float("uSurface", surface_mix);
    sky_shader_.set_float("uStarAlpha", star_alpha);
    // Set every frame: an unset sampler-style uniform would read back as 0 and
    // black out the sun.
    sky_shader_.set_float("uSunGain", sun_gain_);
    sky_shader_.set_float("uHaloGain", halo_gain_);
    sky_shader_.set_float("uTime", static_cast<float>(wall_time));
    sky_shader_.set_int("uMoonTex", 1);
    glActiveTexture(GL_TEXTURE0 + 1);
    glBindTexture(GL_TEXTURE_2D, moon_.id);
    sky_shader_.set_int("uMilkyWay", 3);
    glActiveTexture(GL_TEXTURE0 + 3);
    glBindTexture(GL_TEXTURE_2D, milky_way_.id);
    glActiveTexture(GL_TEXTURE0);
    quad_.draw();

    // Stars live at infinity.  Additive blending keeps their faint dust soft.
    if (star_alpha > 0.01f) {
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE);
        glEnable(GL_PROGRAM_POINT_SIZE);
        star_shader_.use();
        // Stars sit at infinity.  The scene projection now has an altitude-
        // scaled near plane, so the star sphere gets its own wide one.
        const Mat4 star_proj = mat4_perspective(camera.fov, camera.aspect, 1.0f, 2.0e9f);
        const Mat4 star_view = mat4_look_at(camera.eye, camera.target, camera.up);
        const Mat4 star_vp = star_proj * star_view;
        star_shader_.set_mat4("uViewProj", star_vp.m);
        star_shader_.set_vec3("uCameraPos", camera.eye.x, camera.eye.y, camera.eye.z);
        star_shader_.set_float("uPixelScale", std::max(1.0f, camera.viewport_h / 1080.0f));
        star_shader_.set_float("uAlpha", star_alpha);
        star_shader_.set_float("uGmst", static_cast<float>(sky.gmst));
        stars_.draw();
        if (constellation_mesh_.vertex_count > 0 && constellation_shader_.valid()) {
            constellation_shader_.use();
            constellation_shader_.set_mat4("uViewProj", star_vp.m);
            constellation_shader_.set_vec3("uCameraPos", camera.eye.x, camera.eye.y,
                                           camera.eye.z);
            constellation_shader_.set_float("uGmst", static_cast<float>(sky.gmst));
            constellation_shader_.set_float("uAlpha", 0.085f * star_alpha);
            constellation_mesh_.draw();
        }
        glDisable(GL_PROGRAM_POINT_SIZE);
        glDisable(GL_BLEND);
    }
    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
}

void SkyRenderer::release() { ready_ = false; }

}  // namespace nimbus::gfx
