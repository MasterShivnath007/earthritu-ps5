#pragma once

#include <string>

#include "gfx/gl.hpp"
#include "gfx/mesh.hpp"
#include "gfx/shader.hpp"
#include "gfx/texture.hpp"

namespace nimbus::gfx {

class PostProcessor {
public:
    bool init(const std::string &asset_dir);
    void warm_up(int viewport_width, int viewport_height, float render_scale);
    void begin(int viewport_width, int viewport_height, float render_scale);
    void end(bool bloom, float exposure, float bloom_strength);
    // Strength of the filmic grade in the composite pass (contrast curve and
    // 1.06 saturation, 1 = the look used everywhere, 0 = untouched).  It is a
    // look for the orbital map; at city zoom it tints the imagery, so the app
    // ramps it out below 300 km.
    void set_grade(float grade) { grade_ = grade; }
    void release();
    int scene_width() const { return scene_w_; }
    int scene_height() const { return scene_h_; }
    // The composed scene, still resident after end(): the screensaver glass
    // samples it for the frosted panel.
    GLuint scene_texture() const { return scene_.color.id; }
    bool ready() const { return ready_; }

private:
    Shader bright_;
    Shader blur_;
    Shader composite_;
    Mesh quad_;
    Texture2D black_;
    Framebuffer scene_;
    Framebuffer bloom_a_;
    Framebuffer bloom_b_;
    int screen_w_ = 0;
    int screen_h_ = 0;
    int scene_w_ = 0;
    int scene_h_ = 0;
    float grade_ = 1.0f;
    bool ready_ = false;
};

}  // namespace nimbus::gfx
