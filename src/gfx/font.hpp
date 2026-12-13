#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "gfx/gl.hpp"
#include "gfx/math.hpp"
#include "gfx/texture.hpp"

namespace nimbus::gfx {

struct Glyph {
    float u0 = 0, v0 = 0, u1 = 0, v1 = 0;  // v0 = bottom, v1 = top
    int width = 0, height = 0;
    int bearing_x = 0;
    int bearing_y = 0;  // from baseline to top, negative above
    float advance = 0;
    bool valid = false;
};

class FontAtlas {
public:
    FontAtlas() = default;
    ~FontAtlas();
    bool init(int size = 4096);
    int add_font(const std::string &path);
    // Faces consulted when the requested font has no glyph for a codepoint.
    // This is how a Devanagari or Cyrillic city name renders in the Latin UI
    // faces without every caller knowing about script coverage.
    int add_fallback_font(const std::string &path);
    Glyph glyph(int font_index, int pixel_size, char32_t codepoint);
    float measure(int font_index, int pixel_size, std::string_view utf8);
    float line_height(int font_index, int pixel_size) const;
    float ascent(int font_index, int pixel_size) const;
    float kerning(int font_index, int pixel_size, char32_t a, char32_t b);
    GLuint texture() const { return texture_.id; }
    bool ready() const { return texture_.id != 0; }
    // Bake a codepoint range across a pixel-size range in one batch.  The
    // atlas keeps a CPU mirror and uploads only the dirty rectangle; a full
    // 16 MB surface upload during rendering costs seconds on the console.
    void prebake(int font_index, int first_px, int last_px, char32_t first_cp,
                 char32_t last_cp);
    void flush();
    int glyph_count() const { return static_cast<int>(glyphs_.size()); }
    int high_water() const { return shelf_y_ + shelf_height_; }

private:
    struct FontData {
        std::vector<uint8_t> bytes;
        void *info = nullptr;  // stbtt_fontinfo*
        float scale_for_pixel_height = 0;
    };
    bool pack(int width, int height, int &out_x, int &out_y);
    const Glyph &bake(int font_index, int pixel_size, char32_t codepoint);

    Texture2D texture_;
    std::vector<uint8_t> pixels_;
    bool dirty_ = false;
    bool batch_ = false;
    int dirty_x0_ = 0, dirty_y0_ = 0, dirty_x1_ = 0, dirty_y1_ = 0;
    std::vector<FontData> fonts_;
    std::vector<int> fallbacks_;
    std::unordered_map<uint64_t, Glyph> glyphs_;
    int atlas_size_ = 0;
    int shelf_x_ = 1;
    int shelf_y_ = 1;
    int shelf_height_ = 0;
    // New-glyph budget outside a prebake: at most kMaxNewGlyphsPerWindow per
    // 16 ms window, so a screen of fresh text cannot flush the atlas once per
    // glyph in a single frame.
    int bakes_in_window_ = 0;
    double bake_window_start_ = 0.0;
};

void decode_utf8(std::string_view text, std::vector<char32_t> &out);

}  // namespace nimbus::gfx
