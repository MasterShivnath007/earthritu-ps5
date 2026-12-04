#include "gfx/glass.hpp"

#include <cstdio>

namespace nimbus::gfx {

bool SceneGlass::init(const std::string &asset_dir) {
    if (!blur_.build_from_files("saver_blur", asset_dir + "/shaders/post.vert",
                                asset_dir + "/shaders/blur.frag"))
        return false;
    if (!glass_.build_from_files("saver_glass", asset_dir + "/shaders/glass.vert",
                                 asset_dir + "/shaders/glass.frag"))
        return false;
    quad_ = make_quad();
    ready_ = true;
    return true;
}

void SceneGlass::ensure(int screen_w, int screen_h) {
    if (!ready_) return;
    screen_w_ = screen_w;
    screen_h_ = screen_h;
    // 1/6 of the screen: 320x180 at 1080p.  Two separable passes on this size
    // cost far less than a single full-resolution tap, and linear sampling
    // gives the 40 px radius for free.
    const int w = std::max(32, screen_w / 6);
    const int h = std::max(18, screen_h / 6);
    if (blur_a_.width != w || blur_a_.height != h || !blur_a_.fbo) {
        if (!blur_a_.create(w, h, false) || !blur_b_.create(w, h, false)) {
            ready_ = false;
            return;
        }
    }
}

void SceneGlass::capture(GLuint scene_texture, int screen_w, int screen_h) {
    ensure(screen_w, screen_h);
    if (!ready_ || !blur_a_.fbo || !blur_b_.fbo) return;

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    blur_.use();
    blur_.set_int("uImage", 0);
    glActiveTexture(GL_TEXTURE0);

    // Horizontal pass: scene -> A (this also performs the downsample).
    blur_a_.bind();
    blur_.set_vec2("uTexel", 1.0f / static_cast<float>(blur_a_.width),
                   1.0f / static_cast<float>(blur_a_.height));
    blur_.set_vec2("uDirection", 1.0f, 0.0f);
    glBindTexture(GL_TEXTURE_2D, scene_texture);
    quad_.draw();

    // Vertical pass: A -> B.
    blur_b_.bind();
    blur_.set_vec2("uTexel", 1.0f / static_cast<float>(blur_b_.width),
                   1.0f / static_cast<float>(blur_b_.height));
    blur_.set_vec2("uDirection", 0.0f, 1.0f);
    glBindTexture(GL_TEXTURE_2D, blur_a_.color.id);
    quad_.draw();

    // A second, wider pair on the same 1/6 targets: two extra taps at double
    // the offset take the effective radius to ~40 px on a 1080p screen, for
    // ~65k textels per pass.
    blur_a_.bind();
    blur_.set_vec2("uDirection", 1.0f, 0.0f);
    blur_.set_vec2("uTexel", 1.6f / static_cast<float>(blur_a_.width),
                   1.6f / static_cast<float>(blur_a_.height));
    glBindTexture(GL_TEXTURE_2D, blur_b_.color.id);
    quad_.draw();
    blur_b_.bind();
    blur_.set_vec2("uDirection", 0.0f, 1.0f);
    glBindTexture(GL_TEXTURE_2D, blur_a_.color.id);
    quad_.draw();

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, screen_w, screen_h);
    glDisable(GL_DEPTH_TEST);
}

void SceneGlass::draw(float x, float y, float w, float h, float radius, float alpha, int screen_w,
                      int screen_h) {
    if (!ready_ || !blur_b_.color.id || alpha <= 0.002f) return;
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glass_.use();
    glass_.set_int("uGlass", 0);
    glass_.set_vec4("uRect", x, y, w, h);
    glass_.set_vec2("uResolution", static_cast<float>(screen_w), static_cast<float>(screen_h));
    glass_.set_float("uRadius", radius);
    glass_.set_float("uAlpha", alpha);
    glass_.set_float("uSat", 1.20f);
    glass_.set_float("uPad", 26.0f);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, blur_b_.color.id);
    quad_.draw();
    glDisable(GL_BLEND);
}

void SceneGlass::release() {
    blur_a_.release();
    blur_b_.release();
    quad_.release();
    ready_ = false;
}

}  // namespace nimbus::gfx
