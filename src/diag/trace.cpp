#include "diag/trace.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>

namespace nimbus::diag {
namespace {

struct Window {
    unsigned long long frames = 0;
    double upd_sum = 0, upd_max = 0;
    double rnd_sum = 0, rnd_max = 0;
    double prs_sum = 0, prs_max = 0;
    double poll_sum = 0, poll_max = 0;
    double post_max = 0, sky_max = 0, earth_max = 0, comp_max = 0, ui_max = 0;
    unsigned long long uploads = 0;
    double upload_max = 0;
    double create_max = 0;
    double reuse_max = 0;
    std::size_t queue_max = 0, tiles_max = 0, spares_max = 0;
    int level = -1;
    int changes = 0;
    int holds = 0;
    double drain_max = 0, sched_max = 0, sats_max = 0, prep_max = 0;
};

std::mutex g_mutex;
Window g_window;
std::FILE *g_file = nullptr;
std::atomic<bool> g_running{false};
std::thread g_thread;

Window take() {
    std::lock_guard<std::mutex> lock(g_mutex);
    Window copy = g_window;
    g_window = Window{};
    g_window.level = copy.level;  // carry the last seen level into the next window
    return copy;
}

void loop() {
    using namespace std::chrono_literals;
    const auto t0 = std::chrono::steady_clock::now();
    int lines = 0;
    while (g_running.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(1000ms);
        const Window w = take();
        if (!g_file || w.frames == 0) continue;
        const double t =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::fprintf(g_file,
                     "t=%.1f frames=%llu upd=%.1f/%.0f rnd=%.1f/%.0f prs=%.1f/%.0f "
                     "poll=%.1f/%.0f uploads=%llu umax=%.0f cmax=%.0f rmax=%.0f queue=%zu tiles=%zu lvl=%d "
                     "dlevels=%d holds=%d hub=%.0f/%.0f/%.0f/%.0f "
                     "stage=%.0f/%.0f/%.0f/%.0f/%.0f\n",
                     t, w.frames,
                     w.frames ? w.upd_sum / static_cast<double>(w.frames) : 0.0, w.upd_max,
                     w.frames ? w.rnd_sum / static_cast<double>(w.frames) : 0.0, w.rnd_max,
                     w.frames ? w.prs_sum / static_cast<double>(w.frames) : 0.0, w.prs_max,
                     w.frames ? w.poll_sum / static_cast<double>(w.frames) : 0.0, w.poll_max,
                     w.uploads, w.upload_max, w.create_max, w.reuse_max, w.queue_max, w.tiles_max, w.level, w.changes,
                     w.holds, w.drain_max, w.sched_max, w.sats_max, w.prep_max,
                     w.post_max, w.sky_max, w.earth_max, w.comp_max, w.ui_max);
        std::fflush(g_file);
        if (++lines >= 1800) {  // half an hour at one line a second
            std::fprintf(g_file, "trace limit reached\n");
            std::fflush(g_file);
            break;
        }
    }
}

}  // namespace

void start(const std::string &path) {
    if (g_running.exchange(true)) return;
    g_file = std::fopen(path.c_str(), "w");
    if (!g_file) {
        g_running.store(false);
        return;
    }
    std::setvbuf(g_file, nullptr, _IOFBF, 1u << 16);
    g_thread = std::thread(loop);
}

void stop() {
    if (!g_running.exchange(false)) return;
    if (g_thread.joinable()) g_thread.join();
    if (g_file) {
        std::fclose(g_file);
        g_file = nullptr;
    }
}

void frame(double update_ms, double render_ms, double present_ms, double poll_ms) {
    std::lock_guard<std::mutex> lock(g_mutex);
    ++g_window.frames;
    g_window.upd_sum += update_ms;
    g_window.rnd_sum += render_ms;
    g_window.prs_sum += present_ms;
    g_window.poll_sum += poll_ms;
    if (update_ms > g_window.upd_max) g_window.upd_max = update_ms;
    if (render_ms > g_window.rnd_max) g_window.rnd_max = render_ms;
    if (present_ms > g_window.prs_max) g_window.prs_max = present_ms;
    if (poll_ms > g_window.poll_max) g_window.poll_max = poll_ms;
}

void upload(double ms, std::size_t queue_depth, bool recycled) {
    std::lock_guard<std::mutex> lock(g_mutex);
    ++g_window.uploads;
    if (ms > g_window.upload_max) g_window.upload_max = ms;
    if (recycled) {
        if (ms > g_window.reuse_max) g_window.reuse_max = ms;
    } else if (ms > g_window.create_max) {
        g_window.create_max = ms;
    }
    if (queue_depth > g_window.queue_max) g_window.queue_max = queue_depth;
}

void render_breakdown(double post_ms, double sky_ms, double earth_ms, double composite_ms,
                      double ui_ms) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (post_ms > g_window.post_max) g_window.post_max = post_ms;
    if (sky_ms > g_window.sky_max) g_window.sky_max = sky_ms;
    if (earth_ms > g_window.earth_max) g_window.earth_max = earth_ms;
    if (composite_ms > g_window.comp_max) g_window.comp_max = composite_ms;
    if (ui_ms > g_window.ui_max) g_window.ui_max = ui_ms;
}

void tiles(std::size_t resident, std::size_t spares, int level) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (resident > g_window.tiles_max) g_window.tiles_max = resident;
    if (spares > g_window.spares_max) g_window.spares_max = spares;
    g_window.level = level;
}

void level_change(bool hold) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (hold) ++g_window.holds;
    else ++g_window.changes;
}

void hub(double drain_ms, double schedule_ms, double satellites_ms, double prepare_ms) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (drain_ms > g_window.drain_max) g_window.drain_max = drain_ms;
    if (schedule_ms > g_window.sched_max) g_window.sched_max = schedule_ms;
    if (satellites_ms > g_window.sats_max) g_window.sats_max = satellites_ms;
    if (prepare_ms > g_window.prep_max) g_window.prep_max = prepare_ms;
}

}  // namespace nimbus::diag
