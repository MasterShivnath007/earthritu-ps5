#pragma once

#include <string>

#include "gfx/gl.hpp"
#include "gfx/mesh.hpp"
#include "gfx/shader.hpp"
#include "gfx/texture.hpp"

namespace nimbus::gfx {

// tvOS-style frosted glass for the screensaver panel.
//
// The live scene is downsampled to 1/6 of the screen and blurred with two
// separable passes (10 taps for a ~40 px radius).  The panel then samples that
// small texture, so the cost is a few hundred textels per frame and the panel
// itself is one draw call.  No readbacks, no GL queries, no per-frame
// allocations.  If the blur targets cannot be created the panel falls back to
// a flat translucent fill (the caller checks available()).
class SceneGlass {
public:
    bool init(const std::string &asset_dir);
    bool available() const { return ready_; }
    void ensure(int screen_w, int screen_h);
    // Runs the blur from the composed scene texture.  Leaves the default
    // framebuffer bound with the screen viewport restored.
    void capture(GLuint scene_texture, int screen_w, int screen_h);
    GLuint texture() const { return blur_b_.color.id; }
    // Draws the panel: soft shadow, frosted fill, adaptive tint, inner rim.
    void draw(float x, float y, float w, float h, float radius, float alpha, int screen_w,
              int screen_h);
    void release();

private:
    Shader blur_;
    Shader glass_;
    Mesh quad_;
    Framebuffer blur_a_;
    Framebuffer blur_b_;
    int screen_w_ = 0;
    int screen_h_ = 0;
    bool ready_ = false;
};

}  // namespace nimbus::gfx
