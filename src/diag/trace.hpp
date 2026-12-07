#pragma once

#include <cstddef>
#include <string>

// Black-box recorder.
//
// The first diagnostic build wrote its lines to stderr from the frame loop and
// the console stalled: on that driver stderr is a slow shared sink, and one
// line per frame turned an 80 ms upload into a 700 ms one.  This recorder is
// the opposite: the frame loop only adds numbers to an in-memory window under
// a short lock, and a separate thread writes one summary line per second to a
// private file.  No rendering, tile or upload code changes because of it.
namespace nimbus::diag {

void start(const std::string &path, const std::string &crash_path);
void stop();
// Records that the app reached the end of its main loop normally.  The
// previous-run detector uses this marker to tell a crash from a clean exit
// even when the process was killed without a signal (the console's own
// watchdog / CE-108255-1 path).
void clean_exit();

// The live state snapshot written by both the crash handler and the
// once-a-second session file: screen, ui mode, weather layer, saver size,
// camera, texture/memory counters.  Cheap enough to call every frame; it
// copies into a double buffer and flips an atomic index.
void statef(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// Renderer identity captured once at init (vendor/renderer/version).  Written
// into every crash dump; a driver bug is often only visible from these.
void set_gl_info(const char *vendor, const char *renderer, const char *version);

// Resident set size in KiB (macOS task_info, getrusage elsewhere).  Used by
// the once-a-second state line so a slow leak is visible before it crashes.
unsigned long long rss_kb_public();

// Event breadcrumbs.  Each call appends a line to the trace and to the crash
// file, and keeps the text as the "last event" a signal handler can write.
// Call these from the render/update thread only; they are not hot.
void event(const char *text);
void eventf(const char *fmt, ...);

// High-resolution task timing, enabled by NIMBUS_PROFILE=1 or a profile.on
// file next to the trace.  Inactive scopes cost one branch.
bool profiling();
double profile_now();

class ProfileScope {
public:
    explicit ProfileScope(const char *name, const char *detail = nullptr);
    ~ProfileScope();
    ProfileScope(const ProfileScope &) = delete;
    ProfileScope &operator=(const ProfileScope &) = delete;
    void set_detail(const char *fmt, ...);

private:
    const char *name_ = nullptr;
    char detail_[192] = {};
    double start_ = 0.0;
    bool active_ = false;
};

void frame(double update_ms, double render_ms, double present_ms, double poll_ms);

// Where the frame is right now.  Cheap (two relaxed stores); the watchdog in
// the recorder thread uses it to name the stage a freeze is stuck in, which is
// the only way to see inside a frame that never returns.
void mark(const char *stage);

// Everything about one frame.  Written to the stall log when the frame is slow,
// so a freeze leaves a line naming the stage that ate the time.
struct FrameReport {
    double total_ms = 0, update_ms = 0, render_ms = 0, present_ms = 0, poll_ms = 0;
    double hub_drain_ms = 0, hub_sched_ms = 0, sats_ms = 0, hub_prepare_ms = 0;
    double tiles_prepare_ms = 0, tiles_upload_ms = 0, upload_max_ms = 0;
    double pre_ms = 0, post_ms = 0, sky_ms = 0, earth_ms = 0, composite_ms = 0, ui_ms = 0;
    int tiles = 0, visible = 0, uploads = 0, level = 0, textures = 0;
    std::size_t queue = 0;
    double height_km = 0;
};
void frame_report(const FrameReport &report);
// A stall line written straight from the frame loop; the compiler checks the
// format against the arguments, so the fields can never drift.
void stallf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void render_breakdown(double post_ms, double sky_ms, double earth_ms, double composite_ms,
                      double ui_ms);
void upload(double ms, std::size_t queue_depth);
void tiles(std::size_t resident, std::size_t spares, int level);
void level_change(bool hold);
void pause();
void hub(double drain_ms, double schedule_ms, double satellites_ms, double prepare_ms);

}  // namespace nimbus::diag
