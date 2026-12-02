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
void render_breakdown(double post_ms, double sky_ms, double earth_ms, double composite_ms,
                      double ui_ms);
void upload(double ms, std::size_t queue_depth);
void tiles(std::size_t resident, std::size_t spares, int level);
void level_change(bool hold);
void pause();
void hub(double drain_ms, double schedule_ms, double satellites_ms, double prepare_ms);

}  // namespace nimbus::diag
