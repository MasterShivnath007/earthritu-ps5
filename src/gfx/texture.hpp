#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "gfx/gl.hpp"

namespace nimbus::gfx {

struct Texture2D {
    GLuint id = 0;
    int width = 0;
    int height = 0;
    GLenum format = GL_RGBA;
    std::size_t bytes = 0;   // live GPU bytes for this texture (diagnostics)

    Texture2D() = default;
    ~Texture2D();
    Texture2D(const Texture2D &) = delete;
    Texture2D &operator=(const Texture2D &) = delete;
    Texture2D(Texture2D &&other) noexcept;
    Texture2D &operator=(Texture2D &&other) noexcept;

    bool create_rgba(int w, int h, const void *pixels, bool mipmaps = true);
    bool create_r8(int w, int h, const void *pixels, bool mipmaps = false);
    bool create_r16(int w, int h, const void *pixels, bool mipmaps = false);
    bool create_rg16(int w, int h, const void *pixels, bool mipmaps = false);
    void update_rgba(int w, int h, const void *pixels);
    void update_r8(int x, int y, int w, int h, const void *pixels);
    void update_r8_image(int w, int h, const void *pixels);
    bool create_r16f(int w, int h, const void *pixels, bool mipmaps = false);
    bool update_r16_image(int w, int h, const void *pixels);
    bool update_r16f_image(int w, int h, const void *pixels);
    void set_filter(bool linear, bool mipmaps);
    void bind(int unit) const;
    void release();
};

struct Framebuffer {
    GLuint fbo = 0;
    Texture2D color;
    GLuint depth = 0;
    int width = 0;
    int height = 0;
    bool hdr = false;

    Framebuffer() = default;
    ~Framebuffer();
    Framebuffer(const Framebuffer &) = delete;
    Framebuffer &operator=(const Framebuffer &) = delete;

    bool create(int w, int h, bool hdr_color);
    void bind() const;
    void unbind(int viewport_w, int viewport_h) const;
    void release();
};

// Frees the textures release() put aside, once the frames that could still
// reference them have been drawn.  Call once per frame.
void flush_deferred_deletes();
// Live GPU texture bytes/count and framebuffer count.  Printed by the watch
// line so a leak shows up as a number that keeps climbing.
std::size_t texture_bytes();
int texture_count();
int framebuffer_count();
// Put a raw texture id on the same deferred list (used by the tile pool).
void defer_delete(GLuint id);
// Texture names requested this session (diagnostics).
int textures_created();

// max_dim > 0 halves the image (box filtered) until it fits, so a huge
// background plate does not cost 70 MB of GPU memory for detail nobody sees.
Texture2D load_texture(const std::string &path, bool mipmaps, bool srgb = false,
                       int max_dim = 0);
bool write_png(const std::string &path, int width, int height, const void *rgba);

}  // namespace nimbus::gfx
