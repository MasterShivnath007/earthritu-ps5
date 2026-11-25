#include "gfx/flare.hpp"

namespace nimbus::gfx {

bool FlareRenderer::init(const std::string &asset_dir) {
    // Compiled on the first frame that actually needs it: a shader program
    // costs about a second on the console's driver, and a launch under an
    // overcast sky should not pay for a flare it will not show.
    asset_dir_ = asset_dir;
    quad_ = make_quad();
    ready_ = true;
    return true;
}

void FlareRenderer::render(int width, int height, float sun_x, float sun_y, float intensity) {
    if (!ready_ || intensity <= 0.002f || width <= 0 || height <= 0) return;
    if (!shader_.valid() && attempts_ < 2) {
        ++attempts_;
        shader_.build_from_files("flare", asset_dir_ + "/shaders/flare.vert",
                                 asset_dir_ + "/shaders/flare.frag");
        if (!shader_.valid()) return;
    }
    if (!shader_.valid()) return;
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE);
    shader_.use();
    shader_.set_vec2("uSun", sun_x, sun_y);
    shader_.set_float("uAspect", static_cast<float>(width) / static_cast<float>(height));
    shader_.set_float("uIntensity", intensity);
    quad_.draw();
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
}

void FlareRenderer::release() { ready_ = false; }

}  // namespace nimbus::gfx
