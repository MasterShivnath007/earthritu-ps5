#pragma once

#include <string>

#include "gfx/gl.hpp"
#include "gfx/mesh.hpp"
#include "gfx/shader.hpp"

namespace nimbus::gfx {

// A screen-space lens flare: the sun's core, its star rays, the aperture
// ghosts strung along the optical axis, and the faint ring that a real lens
// throws around a bright source.  Drawn after the scene, additively, so it
// never occludes the map.
class FlareRenderer {
public:
    bool init(const std::string &asset_dir);
    void render(int width, int height, float sun_x, float sun_y, float intensity);
    void release();

private:
    Shader shader_;
    Mesh quad_;
    std::string asset_dir_;
    int attempts_ = 0;
    bool ready_ = false;
};

}  // namespace nimbus::gfx
