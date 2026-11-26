#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "app/app.hpp"
#include "platform/platform.hpp"

namespace {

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
            options.layer_override = layer == "temp" ? 0 : layer == "humidity" ? 1
                                    : layer == "pressure" ? 2 : -1;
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
        double from = 0, to = 0, seconds = 0;
        if (std::sscanf(zoom, "%lf,%lf,%lf", &from, &to, &seconds) == 3 && seconds > 0.0) {
            options.test_zoom_from = from * 1000.0;
            options.test_zoom_to = to * 1000.0;
            options.test_zoom_seconds = seconds;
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
    nimbus::App app;
    const double app_t0 = nimbus::platform::monotonic_seconds();
    if (!app.init(options)) {
        nimbus::platform::shutdown();
        return 1;
    }

    double previous = nimbus::platform::monotonic_seconds();
    const double diag_start = previous;
    // One heartbeat a second, with the worst frame in it, so a stall that only
    // lasts a few seconds can still be placed on a timeline after the fact.
    struct Beat {
        double update_sum = 0, render_sum = 0, present_sum = 0, poll_sum = 0;
        double update_max = 0, render_max = 0, present_max = 0;
        int frames = 0;
    } beat;
    double next_beat = previous + 1.0;
    double poll_start = previous;
    while (!app.wants_quit()) {
        nimbus::platform::Input input;
        nimbus::platform::poll(input);
        if (input.quit) break;
        const double now = nimbus::platform::monotonic_seconds();
        const double dt = std::min(0.1, std::max(0.0, now - previous));
        previous = now;
        const double frame_start = nimbus::platform::monotonic_seconds();
        app.update(input, dt);
        const double update_done = nimbus::platform::monotonic_seconds();
        app.render();
        const double render_done = nimbus::platform::monotonic_seconds();
        nimbus::platform::present();
        const double present_done = nimbus::platform::monotonic_seconds();
        // Any frame that takes a noticeable time is written out with its
        // breakdown, so a stall on the console can be attributed to update,
        // render or the presentation wait instead of guessed at.
        const double total_ms = (present_done - frame_start) * 1000.0;
        const double update_ms = (update_done - frame_start) * 1000.0;
        const double render_ms = (render_done - update_done) * 1000.0;
        const double present_ms = (present_done - render_done) * 1000.0;
        const double poll_ms = (frame_start - poll_start) * 1000.0;
        if (total_ms > 60.0 || poll_ms > 60.0) {
            std::fprintf(stderr,
                         "[perf] t=%.1fs frame=%.0fms poll=%.0f update=%.0f render=%.0f present=%.0f\n",
                         frame_start - diag_start, total_ms, poll_ms, update_ms, render_ms,
                         present_ms);
        }
        beat.update_sum += update_ms;
        beat.render_sum += render_ms;
        beat.present_sum += present_ms;
        beat.poll_sum += poll_ms;
        beat.update_max = std::max(beat.update_max, update_ms);
        beat.render_max = std::max(beat.render_max, render_ms);
        beat.present_max = std::max(beat.present_max, present_ms);
        ++beat.frames;
        if (present_done >= next_beat) {
            std::fprintf(stderr,
                         "[beat] t=%.1fs frames=%d upd=%.1f/%.0f rnd=%.1f/%.0f prs=%.1f/%.0f "
                         "poll=%.1f\n",
                         present_done - diag_start, beat.frames,
                         beat.update_sum / beat.frames, beat.update_max,
                         beat.render_sum / beat.frames, beat.render_max,
                         beat.present_sum / beat.frames, beat.present_max,
                         beat.poll_sum / beat.frames);
            beat = Beat{};
            next_beat = present_done + 1.0;
        }
        poll_start = present_done;
    }

    app.shutdown();
    nimbus::platform::shutdown();
    return 0;
}
