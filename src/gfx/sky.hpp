#pragma once

#include <string>

#include "app/astro.hpp"
#include "app/camera.hpp"
#include "gfx/gl.hpp"
#include "gfx/mesh.hpp"
#include "gfx/shader.hpp"
#include "gfx/texture.hpp"

namespace nimbus::gfx {

class SkyRenderer {
public:
    bool init(const std::string &asset_dir);
    void render(const Camera &camera, const SkyState &sky, float star_alpha, float surface_mix,
                double wall_time);
    // Motion dimming of the sun.  Both default to 1.0, which leaves the sky
    // exactly as it renders without them.
    void set_sun_gain(float gain) { sun_gain_ = gain; }
    void set_halo_gain(float gain) { halo_gain_ = gain; }
    void release();

private:
    Shader sky_shader_;
    Shader star_shader_;
    Shader constellation_shader_;
    Mesh constellation_mesh_;
    Mesh quad_;
    Mesh stars_;
    Texture2D moon_;
    Texture2D milky_way_;
    Texture2D white_;
    bool ready_ = false;
    float sun_gain_ = 1.0f;
    float halo_gain_ = 1.0f;
};

}  // namespace nimbus::gfx
