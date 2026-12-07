#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <cstdlib>
#include <cstring>
#include <string>

#include "app/app.hpp"
#include "app/app_version.hpp"
#include "diag/trace.hpp"
#include "gfx/mesh.hpp"
#include "gfx/shader.hpp"
#include "gfx/texture.hpp"
#include "platform/platform.hpp"

#if defined(NIMBUS_PS5)
// ps5-opengl's native app allocator (native-app/app_heap.c) defines this weak
// const at 128 MiB and then routes every malloc/calloc/realloc/free through a
// libc mspace of that size.  Nimbus holds six 4096-wide satellite frames, the
// 0.25 degree GFS fields and the tile deck at once; 128 MiB ran out and the
// allocations silently continued on the libc heap, which is the memory the
// console reported as exhausted.  384 MiB is taken from CPU-cached direct
// memory (see ps5_heap_ready), so it does not compete with the GPU.  The extern
// declaration is what gives this const object external linkage; it must stay
// outside the anonymous namespace below or it would never override the weak
// definition, and the strong definition here replaces it at link time.
extern "C" {
extern const size_t ps5_opengl_heap_size;
const size_t ps5_opengl_heap_size = 384u * 1024u * 1024u;
}
#endif

namespace {

// The console's SELF -> ELF converter skips a write when the input SELF has
// the same length as the one it converted last.  Successive builds of this app
// link to the same length, so the auth-wrapped eboot would silently remain the
// previous build.  build_ps5.sh sets NIMBUS_BUILD_PAD to a per-build size so
// the input length always changes; the bytes are never read.
#ifndef NIMBUS_BUILD_PAD
#define NIMBUS_BUILD_PAD 4096
#endif
[[gnu::used]] const unsigned char kInstallPad[NIMBUS_BUILD_PAD] = {0x4e, 0x49, 0x4d, 0x42};

nimbus::AppOptions parse_args(int argc, char **argv) {
    nimbus::AppOptions options;
    options.platform.width = 1600;
    options.platform.height = 900;
    options.start_altitude_km = 12000.0;
    bool start_override = false;
    for (int i = 1; i < argc; ++i) {
        const std::string key = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : std::string(); };
        if (key == "--width") options.platform.width = std::max(320, std::atoi(next().c_str()));
        else if (key == "--height") options.platform.height = std::max(240, std::atoi(next().c_str()));
        else if (key == "--screenshot") {
            options.platform.screenshot = true;
            options.platform.screenshot_path = next();
        } else if (key == "--screen") {
            const std::string screen = next();
            options.screen = screen == "flights" ? 1 : screen == "satellites" ? 2 : screen == "settings" ? 3 : 0;
        } else if (key == "--modal") {
            options.modal = next();
        } else if (key == "--offline") options.offline = true;
        else if (key == "--demo") options.demo = true;
        else if (key == "--hidden") options.platform.hidden = true;
        else if (key == "--fullscreen") options.platform.fullscreen = true;
        else if (key == "--assets") options.platform.assets_dir = next();
        else if (key == "--data") options.platform.data_dir = next();
        else if (key == "--utc") options.utc = next();
        else if (key == "--style") {
            options.style = next();
        } else if (key == "--layer") {
            const std::string layer = next();
            options.layer_override = layer == "temp"     ? 0
                                     : (layer == "rain" || layer == "humidity") ? 1
                                     : layer == "pressure" ? 2
                                                           : -1;
        } else if (key == "--basemap") {
            if (++i < argc) options.basemap_override = std::atoi(argv[i]);
        } else if (key == "--wind") {
            options.wind_override = next() == "on" ? 1 : 0;
        } else if (key == "--lat") {
            options.start_lat = std::atof(next().c_str());
            start_override = true;
        } else if (key == "--lon") {
            options.start_lon = std::atof(next().c_str());
            start_override = true;
        } else if (key == "--alt") {
            options.start_altitude_km = std::atof(next().c_str());
            start_override = true;
        } else if (key == "--tilt") {
            options.start_tilt_degrees = std::atof(next().c_str());
            start_override = true;
        } else if (key == "--heading") {
            options.start_heading_degrees = std::atof(next().c_str());
            start_override = true;
        } else if (key == "--wait") {
            options.screenshot_wait = std::atof(next().c_str());
        } else if (key == "--skip-boot") options.skip_boot = true;
        else if (key == "--help") {
            std::printf(
                "Nimbus — live Earth for PS5 homebrew\n"
                "  --screenshot PATH   render a PNG and exit\n"
                "  --screen NAME       globe | flights | satellites\n"
                "  --style NAME        satellite | atlas | streets\n"
                "  --layer NAME        temp | humidity | pressure | off\n"
                "  --wind on|off       toggle wind streamlines\n"
                "  --lat / --lon       starting latitude / longitude\n"
                "  --alt KM            starting altitude above the surface\n"
                "  --tilt DEG          camera tilt (0 = top-down, 82 = horizon)\n"
                "  --utc ISO8601       freeze the sky clock\n"
                "  --offline           use only cached tiles and settings\n"
                "  --width / --height  window or screenshot size\n");
            std::exit(0);
        }
    }
    if (const char *zoom = std::getenv("NIMBUS_TEST_ZOOM")) {
        double from = 0, to = 0, seconds = 0, delay = 0;
        const int values = std::sscanf(zoom, "%lf,%lf,%lf,%lf", &from, &to, &seconds, &delay);
        if (values >= 3 && seconds > 0.0) {
            options.test_zoom_from = from * 1000.0;
            options.test_zoom_to = to * 1000.0;
            options.test_zoom_seconds = seconds;
            options.test_zoom_delay = std::max(0.0, delay);
        }
    }
    if (options.platform.screenshot) {
        options.platform.hidden = true;
        options.platform.width = std::max(1920, options.platform.width);
        options.platform.height = std::max(1080, options.platform.height);
        options.platform.vsync = false;
        options.skip_boot = true;
    }
    options.start_override = start_override;
    if (start_override) options.start_altitude_km = std::max(0.05, options.start_altitude_km);
    return options;
}

}  // namespace

int main(int argc, char **argv) {
    // Keep the build-length marker in the linked image; it is never used.
    volatile unsigned char install_pad_probe = kInstallPad[0];
    (void)install_pad_probe;
#if !defined(__APPLE__) && !defined(_WIN32)
    // Shader compilation costs about a second per program on this driver, and
    // a launch builds a dozen of them.  Point Mesa's disk cache at the app's
    // own data directory so the second launch onward is served from disk.
    ::setenv("MESA_SHADER_CACHE_DIR", "/data/nimbus/glcache", 1);
    ::setenv("MESA_SHADER_CACHE_MAX_SIZE", "64M", 1);
#endif
    const double boot_t0 = nimbus::platform::monotonic_seconds();
    nimbus::AppOptions options = parse_args(argc, argv);
    std::string error;
    nimbus::platform::Options platform_options = options.platform;
    if (!nimbus::platform::init(platform_options, error)) {
        std::fprintf(stderr, "nimbus: %s\n", error.c_str());
        return 1;
    }
    options.platform.width = platform_options.width;
    options.platform.height = platform_options.height;


    std::fprintf(stderr, "[boot] platform %.0f ms\n",
                 (nimbus::platform::monotonic_seconds() - boot_t0) * 1000.0);
    // Put the loading artwork on screen before the heavy asset work starts, so
    // the engine's init time is not a black screen.  The animated bar follows
    // once the app's own boot screen is alive.
    {
        nimbus::gfx::Shader shader;
        const std::string assets = nimbus::platform::asset_dir();
        if (shader.build_from_files("splash", assets + "/shaders/image.vert",
                                    assets + "/shaders/image.frag")) {
            nimbus::gfx::Texture2D art = nimbus::gfx::load_texture(
                assets + "/earthritu_loading.jpg", false, false);
            if (art.id) {
                const float quad[24] = {0, 0, 0, 0, 1, 0, 1, 0, 0, 1, 0, 1,
                                        1, 0, 1, 0, 1, 1, 1, 1, 0, 1, 0, 1};
                nimbus::gfx::Mesh mesh;
                mesh.upload(quad, sizeof(quad), 6, GL_TRIANGLES, {2, 2});
                glDisable(GL_DEPTH_TEST);
                glDisable(GL_SCISSOR_TEST);
                glEnable(GL_BLEND);
                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                shader.use();
                // Cover-fit exactly like the boot screen, so the artwork does
                // not stretch when the animated loader takes over.
                const float vw = static_cast<float>(std::max(1, options.platform.width));
                const float vh = static_cast<float>(std::max(1, options.platform.height));
                const float scale = std::max(vw / 3840.0f, vh / 2325.0f);
                const float iw = 3840.0f * scale, ih = 2325.0f * scale;
                const float x0 = (vw - iw) * 0.5f, y0 = (vh - ih) * 0.5f;
                shader.set_vec4("uRect", x0 / vw * 2.0f - 1.0f,
                                1.0f - (y0 + ih) / vh * 2.0f, iw / vw * 2.0f, ih / vh * 2.0f);
                shader.set_int("uTex", 0);
                shader.set_float("uAlpha", 1.0f);
                shader.set_float("uRadius", 0.0f);
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, art.id);
                mesh.draw();
                glDisable(GL_BLEND);
                glEnable(GL_DEPTH_TEST);
                nimbus::platform::present();
            }
        }
    }
    // The app owns the planet-sized weather grids and the renderer's caches:
    // several megabytes that must not live on the main thread stack.
    const std::string trace_dir = nimbus::platform::data_dir();
    nimbus::diag::start(trace_dir + "/nimbus-trace.log", trace_dir + "/crash.log");
    nimbus::diag::event((std::string("app init begin ") + nimbus::kAppVersion).c_str());
    auto app = std::make_unique<nimbus::App>();
    const double app_t0 = nimbus::platform::monotonic_seconds();
    if (!app->init(options)) {
        nimbus::diag::event("app init failed");
        nimbus::platform::shutdown();
        return 1;
    }
    nimbus::diag::event("app init done");
    std::fprintf(stderr, "[app] EarthRitu %s\n", nimbus::kAppVersion);

    double previous = nimbus::platform::monotonic_seconds();
    double poll_start = previous;
    while (!app->wants_quit()) {
        nimbus::diag::ProfileScope frame_scope("frame");
        nimbus::platform::Input input;
        nimbus::platform::poll(input);
        if (input.quit) break;
        const double now = nimbus::platform::monotonic_seconds();
        const double dt = std::min(0.1, std::max(0.0, now - previous));
        previous = now;
        const double frame_start = nimbus::platform::monotonic_seconds();
        nimbus::diag::mark("update");
        {
            nimbus::diag::ProfileScope update_scope("app_update");
            app->update(input, dt);
        }
        const double update_done = nimbus::platform::monotonic_seconds();
        frame_scope.set_detail("h=%.0f", app->camera_height());
        {
            nimbus::diag::ProfileScope render_scope("app_render");
            app->render();
        }
        const double render_done = nimbus::platform::monotonic_seconds();
        nimbus::diag::mark("present");
        {
            nimbus::diag::ProfileScope present_scope("present");
            nimbus::platform::present();
        }
        const double present_done = nimbus::platform::monotonic_seconds();
        // Numbers only; the recorder thread writes one line a second to its own
        // file.  Nothing is written to stderr from the frame loop: on this
        // driver stderr is a slow sink and per-frame lines turned an 80 ms tile
        // upload into a 700 ms stall.
        nimbus::diag::frame((update_done - frame_start) * 1000.0,
                            (render_done - update_done) * 1000.0,
                            (present_done - render_done) * 1000.0,
                            (frame_start - poll_start) * 1000.0);
        // Full breakdown of this frame.  The recorder writes it out only when
        // the frame was slow, so the stall log names the stage that ate the
        // 500-2000 ms the user sees as a freeze.
        {
            const auto &fs = app->frame_stats();
            const double total_ms = (present_done - frame_start) * 1000.0;
            // Only when the frame was slow: a normal pan never writes a line.
            if (total_ms >= 24.0 || (present_done - render_done) * 1000.0 >= 24.0 ||
                fs.earth_ms >= 24.0 || fs.ui_ms >= 24.0 || fs.tiles_upload_ms >= 24.0) {
                nimbus::diag::stallf(
                    "slow total=%.0f upd=%.0f rnd=%.0f pres=%.0f pre=%.1f post=%.1f sky=%.1f "
                    "earth=%.1f comp=%.1f ui=%.1f hub=%.1f/%.1f/%.1f/%.1f tiles=%.1f/%.1f "
                    "| tiles=%d/%d up=%d umax=%.1f q=%zu lvl=%d tex=%d h=%.0fkm",
                    total_ms, (update_done - frame_start) * 1000.0,
                    (render_done - update_done) * 1000.0, (present_done - render_done) * 1000.0,
                    fs.pre_ms, fs.post_ms, fs.sky_ms, fs.earth_ms, fs.composite_ms, fs.ui_ms,
                    fs.hub_drain_ms, fs.hub_sched_ms, fs.sats_ms, fs.hub_prepare_ms,
                    fs.tiles_prepare_ms, fs.tiles_upload_ms, fs.tiles, fs.visible, fs.uploads,
                    fs.upload_max_ms, fs.queue, fs.level, nimbus::gfx::textures_created(),
                    app->camera_height() / 1000.0);
            }
        }
        poll_start = present_done;
    }
    nimbus::diag::stop();

    app->shutdown();
    nimbus::platform::shutdown();
    return 0;
}
