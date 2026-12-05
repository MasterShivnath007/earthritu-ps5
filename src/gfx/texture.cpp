#include "gfx/texture.hpp"

#include <atomic>
#include <cstdio>
#include <utility>
#include <vector>

#include "diag/trace.hpp"

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

namespace nimbus::gfx {

namespace {
struct DeferredTexture {
    GLuint id = 0;
    int frames = 0;
};
// Main thread only, which is where every texture is created and released.
std::vector<DeferredTexture> g_deferred;
// How many texture names this session has asked the driver for.  The tile pool
// means this should flatten out once the pool is full; if it keeps climbing,
// something is creating textures behind our back.
std::atomic<int> g_textures_created{0};
std::atomic<std::size_t> g_texture_bytes{0};
std::atomic<int> g_texture_count{0};
std::atomic<int> g_framebuffer_count{0};
}  // namespace

std::size_t texture_bytes() { return g_texture_bytes.load(std::memory_order_relaxed); }
int texture_count() { return g_texture_count.load(std::memory_order_relaxed); }
int framebuffer_count() { return g_framebuffer_count.load(std::memory_order_relaxed); }

int textures_created() { return g_textures_created.load(std::memory_order_relaxed); }

void defer_delete(GLuint id) {
    if (id) g_deferred.push_back({id, 3});
}

void flush_deferred_deletes() {
    for (size_t i = 0; i < g_deferred.size();) {
        if (--g_deferred[i].frames <= 0) {
            GLuint id = g_deferred[i].id;
            glDeleteTextures(1, &id);
            g_deferred[i] = g_deferred.back();
            g_deferred.pop_back();
        } else {
            ++i;
        }
    }
}

Texture2D::~Texture2D() { release(); }

Texture2D::Texture2D(Texture2D &&other) noexcept
    : id(other.id), width(other.width), height(other.height), format(other.format) {
    other.id = 0;
    other.width = other.height = 0;
}

Texture2D &Texture2D::operator=(Texture2D &&other) noexcept {
    if (this != &other) {
        release();
        id = other.id;
        width = other.width;
        height = other.height;
        format = other.format;
        other.id = 0;
        other.width = other.height = 0;
    }
    return *this;
}

void Texture2D::release() {
    if (id) {
        g_texture_bytes.fetch_sub(bytes, std::memory_order_relaxed);
        g_texture_count.fetch_sub(1, std::memory_order_relaxed);
        bytes = 0;
        diag::ProfileScope scope("tex_release");
        scope.set_detail("id=%u %dx%d", id, width, height);
        // Defer: the console's GL layer did not survive deleting a texture the
        // GPU still had queued (that is what the glFinish calls around the
        // cloud/rain swaps were guarding), and a glFinish on every reload cost
        // half a second.  Three frames is the depth of the swap chain, so the
        // id is unreferenced by the time it is deleted.
        defer_delete(id);
    }
    id = 0;
    width = height = 0;
}


bool Texture2D::create_rgba(int w, int h, const void *pixels, bool mipmaps) {
    g_texture_bytes.fetch_add(static_cast<std::size_t>(w) * h * 4, std::memory_order_relaxed);
    g_texture_count.fetch_add(1, std::memory_order_relaxed);
    bytes = static_cast<std::size_t>(w) * h * 4;
    if (std::getenv("NIMBUS_TEX_LOG")) std::fprintf(stderr, "[tex] %dx%d rgba %.1fMB\n", w, h, bytes / 1048576.0);
    diag::ProfileScope scope("tex_create_rgba");
    g_textures_created.fetch_add(1, std::memory_order_relaxed);
    // Drop anything left over from earlier calls: an error read after this one
    // has to belong to this upload, or the log points at the wrong texture.
    while (glGetError() != GL_NO_ERROR) {
    }
    scope.set_detail("w=%d h=%d mips=%d", w, h, mipmaps ? 1 : 0);
    release();
    width = w;
    height = h;
    format = GL_RGBA;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    {
        const GLenum create_err = glGetError();
        if (create_err != GL_NO_ERROR) {
            diag::eventf("tex create FAILED %dx%d err=%u id=%u", w, h, create_err, id);
            glBindTexture(GL_TEXTURE_2D, 0);
            release();      // drop the id: a texture with no storage is unusable
            return false;
        }
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    if (mipmaps) {
        glGenerateMipmap(GL_TEXTURE_2D);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    } else {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    return id != 0;
}

bool Texture2D::create_r8(int w, int h, const void *pixels, bool mipmaps) {
    g_texture_bytes.fetch_add(static_cast<std::size_t>(w) * h * 1, std::memory_order_relaxed);
    g_texture_count.fetch_add(1, std::memory_order_relaxed);
    bytes = static_cast<std::size_t>(w) * h * 1;
    if (std::getenv("NIMBUS_TEX_LOG")) std::fprintf(stderr, "[tex] %dx%d r8 %.1fMB\n", w, h, bytes / 1048576.0);
    diag::ProfileScope scope("tex_create_r8");
    g_textures_created.fetch_add(1, std::memory_order_relaxed);
    scope.set_detail("w=%d h=%d mips=%d", w, h, mipmaps ? 1 : 0);
    release();
    width = w;
    height = h;
    format = GL_RED;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, w, h, 0, GL_RED, GL_UNSIGNED_BYTE, pixels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    if (mipmaps) {
        glGenerateMipmap(GL_TEXTURE_2D);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    } else {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    return id != 0;
}

bool Texture2D::create_r16(int w, int h, const void *pixels, bool mipmaps) {
    g_texture_bytes.fetch_add(static_cast<std::size_t>(w) * h * 2, std::memory_order_relaxed);
    g_texture_count.fetch_add(1, std::memory_order_relaxed);
    bytes = static_cast<std::size_t>(w) * h * 2;
    diag::ProfileScope scope("tex_create_r16");
    g_textures_created.fetch_add(1, std::memory_order_relaxed);
    scope.set_detail("w=%d h=%d mips=%d", w, h, mipmaps ? 1 : 0);
    release();
    width = w;
    height = h;
    format = GL_RED;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R16, w, h, 0, GL_RED, GL_UNSIGNED_SHORT, pixels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    if (mipmaps) {
        glGenerateMipmap(GL_TEXTURE_2D);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    } else {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    return id != 0;
}

bool Texture2D::create_rg16(int w, int h, const void *pixels, bool mipmaps) {
    g_texture_bytes.fetch_add(static_cast<std::size_t>(w) * h * 4, std::memory_order_relaxed);
    g_texture_count.fetch_add(1, std::memory_order_relaxed);
    bytes = static_cast<std::size_t>(w) * h * 4;
    if (std::getenv("NIMBUS_TEX_LOG")) std::fprintf(stderr, "[tex] %dx%d rgba %.1fMB\n", w, h, bytes / 1048576.0);
    diag::ProfileScope scope("tex_create_rg16");
    g_textures_created.fetch_add(1, std::memory_order_relaxed);
    scope.set_detail("w=%d h=%d mips=%d", w, h, mipmaps ? 1 : 0);
    release();
    width = w;
    height = h;
    format = GL_RG;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RG16, w, h, 0, GL_RG, GL_UNSIGNED_SHORT, pixels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    if (mipmaps) {
        glGenerateMipmap(GL_TEXTURE_2D);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    } else {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    return id != 0;
}

void Texture2D::update_rgba(int w, int h, const void *pixels) {
    diag::ProfileScope scope("tex_update_rgba");
    scope.set_detail("w=%d h=%d id=%u", w, h, id);
    if (!id || width != w || height != h) {
        // Never allocate a new surface here: a mid-session glTexImage2D trapped
        // the console driver.  All surfaces that take per-frame data are
        // pre-created in init(); a size mismatch is a bug, reported not hidden.
        diag::eventf("update_rgba size mismatch %dx%d vs %dx%d id=%u", w, h, width, height, id);
        return;
    }
    glBindTexture(GL_TEXTURE_2D, id);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void Texture2D::update_r8(int x, int y, int w, int h, const void *pixels) {
    if (!id) return;
    glBindTexture(GL_TEXTURE_2D, id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, GL_RED, GL_UNSIGNED_BYTE, pixels);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void Texture2D::update_r8_image(int w, int h, const void *pixels) {
    diag::ProfileScope scope("tex_update_r8");
    scope.set_detail("w=%d h=%d id=%u", w, h, id);
    if (!id || width != w || height != h) {
        diag::eventf("update_r8 size mismatch %dx%d vs %dx%d id=%u", w, h, width, height, id);
        return;
    }
    glBindTexture(GL_TEXTURE_2D, id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RED, GL_UNSIGNED_BYTE, pixels);
    // No mip chain.  The 1440x720 field is NPOT and generating mips for it is
    // what the console driver did not survive; linear minification is enough
    // for a smooth meteorological field.
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glBindTexture(GL_TEXTURE_2D, 0);
}

// 16-bit single-channel pressure field.  An 8-bit channel quantises the field
// to 0.7 hPa, and the drawn isobar jumps by quantisation/|grad p| pixels: ~5 px
// at city zoom, which is what read as a wavy contour.  16 bits puts that error
// under a tenth of a pixel.  Both the unorm and the half-float form sample as
// .r in 0..1 with hardware linear filtering, so the shader does not care which
// one the driver accepted.
bool Texture2D::create_r16f(int w, int h, const void *pixels, bool mipmaps) {
    g_texture_bytes.fetch_add(static_cast<std::size_t>(w) * h * 2, std::memory_order_relaxed);
    g_texture_count.fetch_add(1, std::memory_order_relaxed);
    bytes = static_cast<std::size_t>(w) * h * 2;
    diag::ProfileScope scope("tex_create_r16f");
    g_textures_created.fetch_add(1, std::memory_order_relaxed);
    scope.set_detail("w=%d h=%d mips=%d", w, h, mipmaps ? 1 : 0);
    release();
    width = w;
    height = h;
    format = GL_RED;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R16F, w, h, 0, GL_RED, GL_HALF_FLOAT, pixels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glBindTexture(GL_TEXTURE_2D, 0);
    return id != 0;
}

bool Texture2D::update_r16_image(int w, int h, const void *pixels) {
    diag::ProfileScope scope("tex_update_r16");
    scope.set_detail("w=%d h=%d id=%u", w, h, id);
    if (!id || width != w || height != h) {
        diag::eventf("update_r16 size mismatch %dx%d vs %dx%d id=%u", w, h, width, height, id);
        return false;
    }
    // Drain any earlier error so the returned flag describes this upload only;
    // a stale error here used to make the pressure layer fall back to 8-bit and
    // then write 8-bit data into the R16 texture on every later call.
    while (glGetError() != GL_NO_ERROR) {}
    glBindTexture(GL_TEXTURE_2D, id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RED, GL_UNSIGNED_SHORT, pixels);
    glBindTexture(GL_TEXTURE_2D, 0);
    return glGetError() == GL_NO_ERROR;
}

bool Texture2D::update_r16f_image(int w, int h, const void *pixels) {
    diag::ProfileScope scope("tex_update_r16f");
    scope.set_detail("w=%d h=%d id=%u", w, h, id);
    if (!id || width != w || height != h) {
        diag::eventf("update_r16f size mismatch %dx%d vs %dx%d id=%u", w, h, width, height, id);
        return false;
    }
    while (glGetError() != GL_NO_ERROR) {}
    glBindTexture(GL_TEXTURE_2D, id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RED, GL_HALF_FLOAT, pixels);
    glBindTexture(GL_TEXTURE_2D, 0);
    return glGetError() == GL_NO_ERROR;
}

void Texture2D::set_filter(bool linear, bool mipmaps) {
    diag::ProfileScope scope("tex_set_filter");
    scope.set_detail("id=%u linear=%d mips=%d", id, linear ? 1 : 0, mipmaps ? 1 : 0);
    if (!id) return;
    glBindTexture(GL_TEXTURE_2D, id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, linear ? GL_LINEAR : GL_NEAREST);
    if (mipmaps) {
        glGenerateMipmap(GL_TEXTURE_2D);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                        linear ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST);
    } else {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, linear ? GL_LINEAR : GL_NEAREST);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
}

void Texture2D::bind(int unit) const {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, id);
}

Framebuffer::~Framebuffer() { release(); }

bool Framebuffer::create(int w, int h, bool hdr_color) {
    if (fbo != 0 || color.id != 0) g_framebuffer_count.fetch_sub(1, std::memory_order_relaxed);
    g_framebuffer_count.fetch_add(1, std::memory_order_relaxed);
    diag::ProfileScope scope("fb_create");
    scope.set_detail("w=%d h=%d hdr=%d", w, h, hdr_color ? 1 : 0);
    release();
    width = w;
    height = h;
    hdr = hdr_color;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);

    glGenTextures(1, &color.id);
    color.width = w;
    color.height = h;
    glBindTexture(GL_TEXTURE_2D, color.id);
    glTexImage2D(GL_TEXTURE_2D, 0, hdr ? GL_RGBA16F : GL_RGBA8, w, h, 0, GL_RGBA,
                 hdr ? GL_FLOAT : GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color.id, 0);

    glGenRenderbuffers(1, &depth);
    glBindRenderbuffer(GL_RENDERBUFFER, depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, w, h);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);

    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        std::fprintf(stderr, "[gl] framebuffer incomplete: 0x%04x\n", status);
        release();
        return false;
    }
    return true;
}

void Framebuffer::bind() const {
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, width, height);
}

void Framebuffer::unbind(int viewport_w, int viewport_h) const {
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, viewport_w, viewport_h);
}

void Framebuffer::release() {
    diag::ProfileScope scope("fb_release");
    if (depth) glDeleteRenderbuffers(1, &depth);
    depth = 0;
    color.release();
    if (fbo) glDeleteFramebuffers(1, &fbo);
    fbo = 0;
    width = height = 0;
}

namespace {
void shrink_rgba(std::vector<unsigned char> &px, int &w, int &h) {
    std::vector<unsigned char> out(static_cast<size_t>(w / 2) * (h / 2) * 4);
    const int nw = w / 2;
    for (int y = 0; y < h / 2; ++y) {
        for (int x = 0; x < nw; ++x) {
            const size_t o = (static_cast<size_t>(y) * nw + x) * 4;
            for (int c = 0; c < 4; ++c) {
                const size_t i = (static_cast<size_t>(y * 2) * w + x * 2) * 4 + c;
                out[o + c] = static_cast<unsigned char>(
                    (px[i] + px[i + 4] + px[i + static_cast<size_t>(w) * 4] +
                     px[i + static_cast<size_t>(w) * 4 + 4] + 2) / 4);
            }
        }
    }
    px.swap(out);
    w /= 2;
    h /= 2;
}
}  // namespace

Texture2D load_texture(const std::string &path, bool mipmaps, bool srgb, int max_dim) {
    diag::ProfileScope scope("load_texture");
    scope.set_detail("%s mips=%d", path.c_str(), mipmaps ? 1 : 0);
    int width = 0, height = 0, channels = 0;
    stbi_set_flip_vertically_on_load(0);
    unsigned char *pixels = stbi_load(path.c_str(), &width, &height, &channels, 4);
    Texture2D texture;
    if (!pixels) {
        std::fprintf(stderr, "[texture] cannot load %s: %s\n", path.c_str(), stbi_failure_reason());
        return texture;
    }
    (void)srgb;
    if (max_dim > 0 && (width > max_dim || height > max_dim)) {
        std::vector<unsigned char> scaled(pixels, pixels + static_cast<size_t>(width) * height * 4);
        while (width > max_dim || height > max_dim) shrink_rgba(scaled, width, height);
        texture.create_rgba(width, height, scaled.data(), mipmaps);
    } else {
        texture.create_rgba(width, height, pixels, mipmaps);
    }
    stbi_image_free(pixels);
    return texture;
}

bool write_png(const std::string &path, int width, int height, const void *rgba) {
    stbi_flip_vertically_on_write(1);
    return stbi_write_png(path.c_str(), width, height, 4, rgba, width * 4) != 0;
}

}  // namespace nimbus::gfx
