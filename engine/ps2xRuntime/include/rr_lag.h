// local: how long from a touch or a gamepad to the panel. PS2_TEST_LAG=1 (rumble.cfg): each picture carries the newest input it was
// made from, and "[lag]" lines say where the time goes, every 3 seconds of a race.
#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <mutex>
namespace rr_lag
{
    struct Mark { int64_t event = 0, publish = 0, read = 0, step = 0, latch = 0, ready = 0, pick = 0; }; // ns, CLOCK_MONOTONIC
    inline bool on() { static const bool yes = [] { const char *v = std::getenv("PS2_TEST_LAG"); return v && *v != '0'; }(); return yes; }
    inline int64_t now() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
    // The short way from a touch to the panel (measured on the owner phone: 190-207 ms at 30-60 FPS before). PS2_LAG_OLD=1 = the old way.
    inline bool quick() { static const bool yes = [] { const char *v = std::getenv("PS2_LAG_OLD"); return !v || *v == '0'; }(); return yes; }
    inline std::atomic<uint32_t> inputs{0};     // input events handled
    inline std::atomic<uint32_t> unread{0};     // buttons pressed since the game last read the pad: a tap shorter than a frame still counts
    inline bool flipShown = false;              // EE thread: this vsync's picture was already handed over when the game swapped buffers
    inline std::mutex guard;
    inline std::atomic<int64_t> event{0};  // the newest input event handled
    inline Mark published, guest, drawing; // the state given to the game; what the game read; GS thread: the frame being drawn
    inline void publish() { if (!on()) return; const int64_t e = event.load(); std::lock_guard lock(guard); if (published.event != e) { published = {}; published.event = e; published.publish = now(); } }
    inline void read() { if (!on()) return; std::lock_guard lock(guard); if (guest.event != published.event) { guest = published; guest.read = now(); } }
    inline Mark step() { std::lock_guard lock(guard); Mark m = guest; m.step = now(); return m; }
}
