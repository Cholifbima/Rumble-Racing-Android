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
    // The game's vsync follows the display's: the next moment the display loop takes a picture, how far apart those are, and how long
    // before it the game has to hand its picture over (the GPU's time, measured). 0 = not known. PS2_LAG_PHASE=0: each its own clock.
    inline std::atomic<int64_t> pickAt{0}, pickEvery{0}, needed{0};
    inline std::atomic<int64_t> vblankAt{0}; // when the game's newest vsync was
    inline int64_t handed = 0;               // GS thread: the vsync of the picture being handed over
    // The second longest of the last 128: one slow frame alone does not make every picture after it older.
    struct Usual
    {
        int64_t last[128]{}; uint32_t count = 0;
        int64_t add(int64_t v)
        {
            last[count++ % 128] = v; int64_t a = 0, b = 0;
            for (uint32_t i = 0; i < 128 && i < count; ++i) { if (last[i] > a) { b = a; a = last[i]; } else if (last[i] > b) b = last[i]; }
            return count < 8 ? a : b;
        }
    };
    // Room to spare that fits the phone: more at every miss, and slowly less again while none comes.
    struct Room
    {
        int64_t now = 0, most; int quiet = 0, misses = 0, age = 0; // age: refreshes of this race; the first 5 s still load and say nothing
        explicit Room(int64_t m) : most(m) {}
        void turn(bool missed)
        {
            if (++age < 300) return;
            if (missed) { ++misses; quiet = 0; now = now + 700000 < most ? now + 700000 : most; }
            else if (++quiet >= 1200) { quiet = 600; now = now > 100000 ? now - 100000 : 0; } // 20 s without one, then 0.1 ms every 10 s
        }
    };
    inline std::atomic<int64_t> room{0}; // display thread: added to needed
    inline bool setting(const char *name) { const char *v = std::getenv(name); return quick() && !(v && *v == '0'); }
    // How much later (or earlier) the next vsync should come, at most 0.15 ms a time.
    inline int64_t phase(int64_t next, int64_t period)
    {
        static const bool on = setting("PS2_LAG_PHASE");
        const int64_t at = pickAt.load(), every = pickEvery.load(), lead = needed.load() + room.load();
        if (!on || at <= 0 || every <= 0 || lead <= 0 || next - at > 200000000 || at - next > 200000000) return 0;
        const int64_t unit = every < period ? every : period, times = (every > period ? every : period) / unit, off = (every > period ? every : period) - times * unit;
        if (off > unit / 30 && unit - off > unit / 30) return 0; // 90 vsyncs on a 60 Hz screen: no common beat
        int64_t error = (at - lead - next) % unit; if (error > unit / 2) error -= unit; else if (error < -unit / 2) error += unit;
        return error > 150000 ? 150000 : error < -150000 ? -150000 : error;
    }
    inline std::mutex guard;
    inline std::atomic<int64_t> event{0};  // the newest input event handled
    inline Mark published, guest, drawing; // the state given to the game; what the game read; GS thread: the frame being drawn
    inline void publish() { if (!on()) return; const int64_t e = event.load(); std::lock_guard lock(guard); if (published.event != e) { published = {}; published.event = e; published.publish = now(); } }
    inline void read() { if (!on()) return; std::lock_guard lock(guard); if (guest.event != published.event) { guest = published; guest.read = now(); } }
    inline Mark step() { std::lock_guard lock(guard); Mark m = guest; m.step = now(); return m; }
}
