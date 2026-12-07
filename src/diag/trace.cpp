#if defined(__APPLE__) && !defined(_XOPEN_SOURCE)
#define _XOPEN_SOURCE 700
#endif

#include "diag/trace.hpp"

#include <atomic>
#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>
#include <mutex>
#include <thread>

#if defined(_WIN32)
#include <io.h>
#define NIMBUS_WRITE _write
#define NIMBUS_FILENO _fileno
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <ucontext.h>
#include <unistd.h>
#define NIMBUS_WRITE ::write
#define NIMBUS_FILENO ::fileno
#endif

#if defined(__APPLE__)
#include <mach/mach.h>
#elif !defined(_WIN32)
#include <sys/resource.h>
#endif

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
    std::size_t queue_max = 0, tiles_max = 0, spares_max = 0;
    int level = -1;
    int changes = 0;
    int holds = 0;
    int pauses = 0;
    double drain_max = 0, sched_max = 0, sats_max = 0, prep_max = 0;
};

const auto g_t0 = std::chrono::steady_clock::now();

double elapsed() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - g_t0).count();
}

std::mutex g_mutex;
std::mutex g_write_mutex;
Window g_window;
std::FILE *g_file = nullptr;
std::FILE *g_crash_file = nullptr;
std::FILE *g_stall_file = nullptr;
int g_trace_fd = -1;

// Stage breadcrumbs.  Written by the frame thread on every stage boundary,
// read by the recorder thread to describe a freeze that never returns.
std::atomic<const char *> g_stage{nullptr};
std::atomic<double> g_stage_since{0.0};
std::atomic<double> g_last_frame{0.0};
std::atomic<unsigned long long> g_stall_lines{0};
int g_crash_fd = -1;
std::atomic<bool> g_running{false};
std::atomic<bool> g_profiling{false};
std::FILE *g_profile_file = nullptr;
std::thread g_thread;

// Two slots so the signal handler always reads a fully written string.  The
// event thread fills the inactive slot and flips the index.
char g_last_event[2][192] = {};
std::atomic<unsigned> g_last_slot{0};

// The last few events, so a crash dump shows the sequence that led to it
// rather than only the final breadcrumb.
constexpr int kRingCount = 24;
char g_ring[kRingCount][160] = {};
std::atomic<unsigned> g_ring_head{0};

// Live app state.  Double buffered for the same reason as the event string: a
// signal can arrive while the frame thread is formatting the other slot.
char g_state[2][512] = {};
std::atomic<unsigned> g_state_slot{0};

// Renderer strings, set once after GL init.
char g_gl_info[3][192] = {};

// Previous-run detection / clean-exit marker.
char g_state_path[512] = {};
std::atomic<bool> g_clean_exit{false};
unsigned g_session_id = 0;


unsigned long long rss_kb() {
#if defined(__APPLE__)
    // getrusage's ru_maxrss is hidden by _XOPEN_SOURCE, which this file needs
    // for ucontext.  task_info gives the current resident size instead, which
    // is also the number that matters for a leak.
    mach_task_basic_info info {};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO,
                  reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS) {
        return static_cast<unsigned long long>(info.resident_size / 1024);
    }
#elif !defined(_WIN32)
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        return static_cast<unsigned long long>(usage.ru_maxrss);
    }
#endif
    return 0;
}

// Write helper for the signal path.  Every crash line goes through here so a
// half-written stdio buffer can never lose the report.
void crash_write(const char *text, std::size_t length) {
    if (g_crash_fd >= 0 && text && length) {
        NIMBUS_WRITE(g_crash_fd, text, static_cast<unsigned>(length));
    }
    if (g_trace_fd >= 0 && text && length) {
        NIMBUS_WRITE(g_trace_fd, text, static_cast<unsigned>(length));
    }
}

void crash_printf(const char *fmt, ...) {
    char line[512];
    va_list args;
    va_start(args, fmt);
    const int n = std::vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    if (n > 0) {
        const std::size_t length =
            std::min<std::size_t>(static_cast<std::size_t>(n), sizeof(line) - 1);
        crash_write(line, length);
    }
}

void crash_sync() {
#if !defined(_WIN32)
    if (g_crash_fd >= 0) fsync(g_crash_fd);
    if (g_trace_fd >= 0) fsync(g_trace_fd);
#else
    if (g_crash_fd >= 0) _commit(g_crash_fd);
    if (g_trace_fd >= 0) _commit(g_trace_fd);
#endif
}

Window take() {
    std::lock_guard<std::mutex> lock(g_mutex);
    Window copy = g_window;
    g_window = Window{};
    g_window.level = copy.level;  // carry the last seen level into the next window
    return copy;
}

void loop() {
    using namespace std::chrono_literals;
    int lines = 0;
    double last_hang_note = 0.0;
    while (g_running.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(200ms);
        // Freeze watchdog: the frame thread has not finished a frame for over
        // a second, so it is stuck inside whatever stage it last marked.
        {
            const double now = profile_now();
            const double last = g_last_frame.load(std::memory_order_relaxed);
            const double since = g_stage_since.load(std::memory_order_relaxed);
            if (last > 0.0 && now - last > 1.0 && now - last_hang_note > 0.6 && g_stall_file) {
                const char *stage = g_stage.load(std::memory_order_relaxed);
                last_hang_note = now;
                std::lock_guard<std::mutex> lock(g_write_mutex);
                std::fprintf(g_stall_file,
                             "t=%.1f hang  no frame for %.0f ms, stuck in %s for %.0f ms\n",
                             elapsed(), (now - last) * 1000.0, stage ? stage : "?",
                             (now - since) * 1000.0);
                std::fflush(g_stall_file);
            }
        }
        if (static_cast<int>(elapsed() * 5.0) % 5 != 0) continue;   // ~1 Hz summary
        // Heartbeat: the only evidence left when the process is killed without
        // a signal.  Kept small and rewritten in place.
        if (g_state_path[0]) {
            const unsigned sslot = g_state_slot.load(std::memory_order_acquire);
            std::FILE *state = std::fopen(g_state_path, "w");
            if (state) {
                std::fprintf(state, "clean=0\nsession=%u\nu=%.1f\n%s\n", g_session_id,
                             elapsed(), g_state[sslot]);
                std::fflush(state);
                std::fclose(state);
            }
        }
        const Window w = take();
        if (!g_file || w.frames == 0) continue;
        const double t = elapsed();
        std::lock_guard<std::mutex> lock(g_write_mutex);
        std::fprintf(g_file,
                     "t=%.1f frames=%llu upd=%.1f/%.0f rnd=%.1f/%.0f prs=%.1f/%.0f "
                     "poll=%.1f/%.0f uploads=%llu umax=%.0f queue=%zu tiles=%zu lvl=%d "
                     "dlevels=%d holds=%d pauses=%d hub=%.0f/%.0f/%.0f/%.0f "
                     "stage=%.0f/%.0f/%.0f/%.0f/%.0f\n",
                     t, w.frames,
                     w.frames ? w.upd_sum / static_cast<double>(w.frames) : 0.0, w.upd_max,
                     w.frames ? w.rnd_sum / static_cast<double>(w.frames) : 0.0, w.rnd_max,
                     w.frames ? w.prs_sum / static_cast<double>(w.frames) : 0.0, w.prs_max,
                     w.frames ? w.poll_sum / static_cast<double>(w.frames) : 0.0, w.poll_max,
                     w.uploads, w.upload_max, w.queue_max, w.tiles_max, w.level, w.changes,
                     w.holds, w.pauses, w.drain_max, w.sched_max, w.sats_max, w.prep_max,
                     w.post_max, w.sky_max, w.earth_max, w.comp_max, w.ui_max);
        std::fflush(g_file);
        if (g_profile_file) std::fflush(g_profile_file);
        if (++lines >= 1800) {  // half an hour at one line a second
            std::fprintf(g_file, "trace limit reached\n");
            std::fflush(g_file);
            break;
        }
    }
}

void crash_dump(const char *tag, int sig, int code, void *address, void *uctx) {
    static volatile sig_atomic_t in_crash = 0;
    if (in_crash) return;
    in_crash = 1;

    const unsigned slot = g_last_slot.load(std::memory_order_acquire);
    const unsigned sslot = g_state_slot.load(std::memory_order_acquire);
    const unsigned head = g_ring_head.load(std::memory_order_acquire);

    crash_printf("\n===== CRASH %s signal=%d code=%d addr=%p uptime=%.2fs =====\n",
                 tag ? tag : "", sig, code, address, elapsed());
    crash_printf("session=%u rss_kb=%llu\n", g_session_id, rss_kb());
    crash_printf("state: %s\n", g_state[sslot]);
    crash_printf("last : %s\n", g_last_event[slot]);
    crash_printf("gl   : vendor=%s renderer=%s version=%s\n", g_gl_info[0], g_gl_info[1],
                 g_gl_info[2]);
    // Newest first: the last thing the app did is at the top of the list.
    for (int i = 0; i < kRingCount; ++i) {
        const unsigned index = (head + kRingCount - 1 - static_cast<unsigned>(i)) % kRingCount;
        if (!g_ring[index][0]) continue;
        crash_printf("ev[%02d] %s\n", i, g_ring[index]);
    }

    uintptr_t rip = 0, rsp = 0, rbp = 0;
#if defined(NIMBUS_PS5)
    if (uctx) {
        // The console's FreeBSD-derived kernel does not populate the SDK's
        // mc_rsp at the offset the header names; dump the raw words so the
        // layout can be read off a real crash frame.
        const unsigned long long *words =
            reinterpret_cast<const unsigned long long *>(uctx);
        crash_printf("UCTX");
        for (int i = 0; i < 40; ++i) crash_printf(" %llx", words[i]);
        crash_printf("\n");
        // Find the saved trapframe by shape: [rip][cs][rflags][rsp][ss].
        // cs/ss are the console's user selectors and rsp is canonical; this
        // works for SIGILL (si_addr == rip) and SIGSEGV (si_addr is data).
        for (int i = 0; i + 4 < 40; ++i) {
            const unsigned long long cs = words[i + 1];
            const unsigned long long flags = words[i + 2];
            const unsigned long long sp = words[i + 3];
            const unsigned long long ss = words[i + 4];
            if ((cs == 0x33 || cs == 0x3b || cs == 0x43) &&
                (flags & 0x2ull) && sp > 0x10000ull &&
                (ss == 0x2b || ss == 0x3b)) {
                rip = words[i];
                rsp = sp;
                rbp = 0;
                break;
            }
        }
        if (rsp == 0) {
            auto *uc = static_cast<ucontext_t *>(uctx);
            rip = uc->uc_mcontext.mc_rip;
            rsp = uc->uc_mcontext.mc_rsp;
            rbp = uc->uc_mcontext.mc_rbp;
        }
    }
#elif defined(__APPLE__)
    if (uctx) {
        auto *uc = static_cast<ucontext_t *>(uctx);
#if defined(__arm64__) || defined(__aarch64__)
        rip = uc->uc_mcontext->__ss.__pc;
        rsp = uc->uc_mcontext->__ss.__sp;
        rbp = uc->uc_mcontext->__ss.__fp;
#else
        rip = uc->uc_mcontext->__ss.__rip;
        rsp = uc->uc_mcontext->__ss.__rsp;
        rbp = uc->uc_mcontext->__ss.__rbp;
#endif
    }
#else
    (void)uctx;
#endif
    crash_printf("REG rip=0x%llx rsp=0x%llx rbp=0x%llx\n",
                 static_cast<unsigned long long>(rip), static_cast<unsigned long long>(rsp),
                 static_cast<unsigned long long>(rbp));
    if (rsp == 0) {
        crash_printf("note: ucontext has no stack pointer; raw frame above\n");
        crash_printf("===== END CRASH =====\n");
        crash_sync();
        return;
    }

    // Frame-pointer chain.  The build keeps frame pointers, so this is the
    // closest thing to a real backtrace the stripped SELF can give.  Only walk
    // inside the plausible stack window; a corrupt rbp otherwise faults again
    // inside the handler.
    const uintptr_t stack_lo = rsp;
    const uintptr_t stack_hi = rsp + (64ull << 20);
    uintptr_t fp = rbp;
    int frame = 0;
    for (int i = 0; i < 24 && fp >= stack_lo && fp < stack_hi && (fp & 7) == 0; ++i) {
        const uintptr_t next = reinterpret_cast<const uintptr_t *>(fp)[0];
        const uintptr_t ret = reinterpret_cast<const uintptr_t *>(fp)[1];
        crash_printf("FP[%02d] ret=0x%llx frame=0x%llx\n", frame++, static_cast<unsigned long long>(ret),
                     static_cast<unsigned long long>(fp));
        if (next <= fp) break;
        fp = next;
    }

    // Raw stack scan.  The PS5 title text is based at 0x400000; a return
    // address in that range identifies the caller even with a stripped SELF.
    // On macOS the PIE text is at 0x100000000.  Print the first words too: a
    // corrupt pointer (0x4001a9 etc.) is often sitting right on the stack.
#if defined(NIMBUS_PS5)
    const uintptr_t lo = 0x400000ULL, hi = 0x4000000ULL;
#else
    const uintptr_t lo = 0x100000000ULL, hi = 0x200000000ULL;
#endif
    const uintptr_t *sp = reinterpret_cast<const uintptr_t *>(rsp);
    crash_printf("STACK");
    for (int i = 0; i < 12; ++i)
        crash_printf(" %llx", static_cast<unsigned long long>(sp[i]));
    crash_printf("\n");
    crash_printf("BT");
    int printed = 0;
    for (int i = 0; i < 256 && printed < 24; ++i) {
        const uintptr_t v = sp[i];
        if (v >= lo && v < hi) {
            crash_printf(" 0x%llx", static_cast<unsigned long long>(v));
            ++printed;
        }
    }
    crash_printf("\n===== END CRASH =====\n");
    crash_sync();

}

#if !defined(_WIN32)
void crash_handler_sig(int sig, siginfo_t *info, void *uctx) {
    crash_dump("signal", sig, info ? info->si_code : 0, info ? info->si_addr : nullptr, uctx);
    // Restore the default disposition and let the system record the crash.
    struct sigaction sa {};
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);
    sigaction(sig, &sa, nullptr);
    raise(sig);
}

void install_handlers() {
    // A stack overflow needs its own stack or the handler faults before it can
    // write anything.
    static char alt_stack[64 * 1024];
    stack_t ss {};
    ss.ss_sp = alt_stack;
    ss.ss_size = sizeof(alt_stack);
    ss.ss_flags = 0;
    sigaltstack(&ss, nullptr);

    struct sigaction sa {};
    sa.sa_sigaction = crash_handler_sig;
    sa.sa_flags = SA_SIGINFO | SA_RESETHAND | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    for (const int sig : {SIGSEGV, SIGABRT, SIGBUS, SIGILL, SIGFPE, SIGSYS, SIGTRAP})
        sigaction(sig, &sa, nullptr);
}
#else
void crash_handler_win(int sig) {
    crash_dump("win", sig, 0, nullptr, nullptr);
    signal(sig, SIG_DFL);
    raise(sig);
}

void install_handlers() {
    signal(SIGSEGV, crash_handler_win);
    signal(SIGABRT, crash_handler_win);
    signal(SIGILL, crash_handler_win);
    signal(SIGFPE, crash_handler_win);
}
#endif

}  // namespace

unsigned long long rss_kb_public() { return rss_kb(); }


void mark(const char *stage) {
    g_stage.store(stage, std::memory_order_relaxed);
    g_stage_since.store(profile_now(), std::memory_order_relaxed);
}

void stallf(const char *fmt, ...) {
    if (!g_stall_file) return;
    if (g_stall_lines.load(std::memory_order_relaxed) > 6000) return;
    g_stall_lines.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(g_write_mutex);
    std::fprintf(g_stall_file, "t=%.1f ", elapsed());
    va_list args;
    va_start(args, fmt);
    std::vfprintf(g_stall_file, fmt, args);
    va_end(args);
    std::fputc('\n', g_stall_file);
    std::fflush(g_stall_file);
}

void frame_report(const FrameReport &r) {
    g_last_frame.store(profile_now(), std::memory_order_relaxed);
    // Threshold: one frame at 60 Hz is 16.7 ms.  Anything over 24 ms is a
    // visible hitch; over 100 ms is a freeze.  The tile uploads of a normal
    // pan stay under 2 ms, so a line here is always real.
    const bool slow = r.total_ms >= 24.0 || r.present_ms >= 24.0 || r.earth_ms >= 24.0 ||
                      r.ui_ms >= 24.0 || r.hub_drain_ms >= 24.0 || r.tiles_upload_ms >= 24.0;
    if (!slow || !g_stall_file) return;
    if (g_stall_lines.load(std::memory_order_relaxed) > 6000) return;   // bound the file
    g_stall_lines.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(g_write_mutex);
    std::fprintf(g_stall_file,
                 "t=%.1f slow total=%.0f upd=%.1f hub=%.1f/%.1f/%.1f/%.1f tiles=%.1f/%.1f "
                 "rnd=%.1f pre=%.1f post=%.1f sky=%.1f earth=%.1f comp=%.1f ui=%.1f | tiles=%d/%d "
                 "up=%d umax=%.1f q=%zu lvl=%d tex=%d h=%.0fkm\n",
                 elapsed(), r.total_ms, r.update_ms, r.hub_drain_ms, r.hub_sched_ms, r.sats_ms,
                 r.hub_prepare_ms, r.tiles_prepare_ms, r.tiles_upload_ms, r.present_ms,
                 r.render_ms, r.pre_ms, r.post_ms, r.sky_ms, r.earth_ms, r.composite_ms, r.ui_ms,
                 r.tiles, r.visible, r.uploads,
                 r.upload_max_ms, r.queue, r.level, r.textures, r.height_km);
    std::fflush(g_stall_file);
}

void start(const std::string &path, const std::string &crash_path) {
    if (g_running.exchange(true)) return;
    g_file = std::fopen(path.c_str(), "w");
    {
        std::string stall = path;
        const std::size_t slash = stall.find_last_of('/');
        const std::string dir = slash == std::string::npos ? std::string() : stall.substr(0, slash + 1);
        g_stall_file = std::fopen((dir + "nimbus-stalls.log").c_str(), "w");
    }
    if (!g_file) {
        g_running.store(false);
        return;
    }
    std::setvbuf(g_file, nullptr, _IOFBF, 1u << 16);
    g_trace_fd = NIMBUS_FILENO(g_file);

    const std::size_t slash = path.find_last_of('/');
    const std::string dir = slash == std::string::npos ? std::string(".") : path.substr(0, slash);
    std::snprintf(g_state_path, sizeof(g_state_path), "%s/nimbus-state.txt", dir.c_str());

    // Append to the crash log: a previous report is evidence, not scratch.
    g_crash_file = std::fopen(crash_path.c_str(), "a");
    if (g_crash_file) {
        std::setvbuf(g_crash_file, nullptr, _IOFBF, 1u << 14);
        g_crash_fd = NIMBUS_FILENO(g_crash_file);
    }

    g_session_id = static_cast<unsigned>(std::time(nullptr));
    char stamp[64] = {};
    const std::time_t wall = std::time(nullptr);
    std::tm tm {};
#if defined(_WIN32)
    localtime_s(&tm, &wall);
#elif defined(NIMBUS_PS5)
    // The payload SDK's libc does not export localtime_r; start() runs once
    // before any other thread touches the time functions.
    if (const std::tm *local = std::localtime(&wall)) tm = *local;
#else
    localtime_r(&wall, &tm);
#endif
    std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &tm);
    if (g_crash_fd >= 0) {
        char header[256];
        const int n = std::snprintf(header, sizeof(header),
                                    "\n===== NIMBUS SESSION %u start %s =====\n", g_session_id,
                                    stamp);
        if (n > 0) NIMBUS_WRITE(g_crash_fd, header, static_cast<unsigned>(n));
        crash_sync();
    }

    // Previous-run detector.  The console can terminate a title without
    // delivering any signal (CE-108255-1 / watchdog); in that case the signal
    // handler above never runs.  The once-a-second state file is the only
    // record, so promote it into the crash log before starting a new one.
    {
        std::FILE *previous = std::fopen(g_state_path, "r");
        if (previous) {
            char buffer[2048] = {};
            const std::size_t got = std::fread(buffer, 1, sizeof(buffer) - 1, previous);
            buffer[got] = 0;
            std::fclose(previous);
            if (std::strstr(buffer, "clean=0")) {
                std::FILE *report = std::fopen(crash_path.c_str(), "a");
                if (report) {
                    std::fprintf(report,
                                 "\n===== PREVIOUS RUN DID NOT EXIT CLEANLY (%s) =====\n%s\n",
                                 stamp, buffer);
                    std::fflush(report);
                    std::fclose(report);
                }
                event("previous run ended without a clean exit (see crash.log)");
            }
        }
    }
    {
        std::FILE *state = std::fopen(g_state_path, "w");
        if (state) {
            std::fprintf(state, "clean=0\nsession=%u\nstart=%s\nu=0.0\nstate: boot\n",
                         g_session_id, stamp);
            std::fflush(state);
            std::fclose(state);
        }
    }

    // Profiling is opt-in: NIMBUS_PROFILE=1 on desktop, or a profile.on file
    // beside the trace on the console.  The file is truncated per run.
    const char *env = std::getenv("NIMBUS_PROFILE");
    const bool env_on = env && env[0] && std::strcmp(env, "0") != 0;
    std::FILE *flag = std::fopen((dir + "/profile.on").c_str(), "r");
    const bool flag_on = flag != nullptr;
    if (flag) std::fclose(flag);
    g_profiling.store(env_on || flag_on);
    if (g_profiling.load()) {
        g_profile_file = std::fopen((dir + "/profile.log").c_str(), "w");
        if (g_profile_file) std::setvbuf(g_profile_file, nullptr, _IOFBF, 1u << 20);
    }
    install_handlers();
    g_thread = std::thread(loop);
}

void stop() {
    if (!g_running.exchange(false)) return;
    if (g_thread.joinable()) g_thread.join();
    {
        std::lock_guard<std::mutex> lock(g_write_mutex);
        if (g_crash_file) {
            std::fclose(g_crash_file);
            g_crash_file = nullptr;
            g_crash_fd = -1;
        }
        if (g_profile_file) {
            std::fflush(g_profile_file);
            std::fclose(g_profile_file);
            g_profile_file = nullptr;
        }
        g_profiling.store(false);
        if (g_file) {
            std::fclose(g_file);
            g_file = nullptr;
            g_trace_fd = -1;
        }
    }
    clean_exit();
}

void clean_exit() {
    g_clean_exit.store(true, std::memory_order_relaxed);
    if (!g_state_path[0]) return;
    std::FILE *state = std::fopen(g_state_path, "w");
    if (!state) return;
    std::fprintf(state, "clean=1\nsession=%u\n", g_session_id);
    std::fflush(state);
    std::fclose(state);
}

void statef(const char *fmt, ...) {
    const unsigned slot = 1 - g_state_slot.load(std::memory_order_relaxed);
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(g_state[slot], sizeof(g_state[slot]), fmt, args);
    va_end(args);
    g_state_slot.store(slot, std::memory_order_release);
}

void set_gl_info(const char *vendor, const char *renderer, const char *version) {
    std::snprintf(g_gl_info[0], sizeof(g_gl_info[0]), "%s", vendor ? vendor : "?");
    std::snprintf(g_gl_info[1], sizeof(g_gl_info[1]), "%s", renderer ? renderer : "?");
    std::snprintf(g_gl_info[2], sizeof(g_gl_info[2]), "%s", version ? version : "?");
}

bool profiling() { return g_profiling.load(std::memory_order_relaxed); }
double profile_now() { return elapsed(); }

ProfileScope::ProfileScope(const char *name, const char *detail)
    : name_(name), active_(profiling()) {
    if (detail) std::snprintf(detail_, sizeof(detail_), "%s", detail);
    if (active_) start_ = profile_now();
}

ProfileScope::~ProfileScope() {
    if (!active_) return;
    const double end = profile_now();
    const auto tid = std::hash<std::thread::id>{}(std::this_thread::get_id());
    std::lock_guard<std::mutex> lock(g_write_mutex);
    if (!g_profile_file) return;
    std::fprintf(g_profile_file,
                 "t=%.3f thread=%llu task=%s start=%.3f dur_ms=%.2f detail=%s\n", end,
                 static_cast<unsigned long long>(tid), name_ ? name_ : "?", start_,
                 (end - start_) * 1000.0, detail_);
}

void ProfileScope::set_detail(const char *fmt, ...) {
    if (!active_ || !fmt) return;
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(detail_, sizeof(detail_), fmt, args);
    va_end(args);
}

void event(const char *text) {
    if (!text) return;
    const unsigned slot = 1 - g_last_slot.load(std::memory_order_relaxed);
    std::snprintf(g_last_event[slot], sizeof(g_last_event[slot]), "%s", text);
    g_last_slot.store(slot, std::memory_order_release);
    const double t = elapsed();
    const unsigned head = g_ring_head.load(std::memory_order_relaxed);
    std::snprintf(g_ring[head], sizeof(g_ring[head]), "t=%.1f %s", t, text);
    g_ring_head.store((head + 1) % kRingCount, std::memory_order_release);
    std::lock_guard<std::mutex> lock(g_write_mutex);
    if (g_file) {
        std::fprintf(g_file, "t=%.1f ev %s\n", t, text);
        std::fflush(g_file);
    }
    if (g_crash_file) {
        std::fprintf(g_crash_file, "t=%.1f ev %s\n", t, text);
        std::fflush(g_crash_file);
    }
}

void eventf(const char *fmt, ...) {
    char buffer[192];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);
    event(buffer);
}

void frame(double update_ms, double render_ms, double present_ms, double poll_ms) {
    g_last_frame.store(profile_now(), std::memory_order_relaxed);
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

void upload(double ms, std::size_t queue_depth) {
    std::lock_guard<std::mutex> lock(g_mutex);
    ++g_window.uploads;
    if (ms > g_window.upload_max) g_window.upload_max = ms;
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

void pause() {
    std::lock_guard<std::mutex> lock(g_mutex);
    ++g_window.pauses;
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
