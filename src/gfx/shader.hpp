#pragma once

#include <string>
#include <vector>
#include <unordered_map>

#include "gfx/gl.hpp"

namespace nimbus::gfx {

class Shader {
public:
    Shader() = default;
    ~Shader();
    Shader(const Shader &) = delete;
    Shader &operator=(const Shader &) = delete;

    bool build(const char *name, const char *vertex_source, const char *fragment_source);
    bool build_from_files(const char *name, const std::string &vertex_path,
                          const std::string &fragment_path);
    void use() const;
    GLint uniform(const char *name);
    // Resolve a location once and opt out of the value cache for it, so a hot
    // per-draw loop can call glUniform*() straight through the handle.  The
    // name->location and location->value map lookups are ~2 hashed probes per
    // write; the tile pass writes 9 uniforms per tile, which at 132 tiles was
    // ~2,400 lookups a frame.
    GLint external(const char *name);
    void set_int(const char *name, int value);
    void set_float(const char *name, float value);
    void set_vec2(const char *name, float x, float y);
    void set_vec3(const char *name, float x, float y, float z);
    void set_vec4(const char *name, float x, float y, float z, float w);
    void set_mat4(const char *name, const float *matrix);
    void set_vec2_array(const char *name, const float *values, int count);
    void set_vec4_array(const char *name, const float *values, int count);
    GLuint id() const { return program_; }
    bool valid() const { return program_ != 0; }

private:
    GLuint program_ = 0;
    std::string name_;
    mutable bool used_ = false;
    std::unordered_map<std::string, GLint> uniforms_;
    // Last value written per uniform.  The tile pass sets ~14 uniforms for each
    // of ~180 tiles and most of them never change between tiles; with no cache
    // that was 2,500 driver calls a frame, which is most of the 12 ms the earth
    // pass costs at rest.
    struct Cached {
        int count = 0;
        float v[16] = {};
    };
    std::unordered_map<GLint, Cached> values_;
};

std::string read_text_file(const std::string &path);

}  // namespace nimbus::gfx
