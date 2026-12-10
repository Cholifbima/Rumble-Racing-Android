// local: PS2_PACE=FILE records when pictures are made and shown (tools/pace.py).
#pragma once
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
namespace pace
{
    // Notes go to memory; only a thread of its own touches the file, so slow storage cannot stall the game.
    struct Note { char kind; double time; long long value; float view[16]; };
    inline std::atomic<size_t> used{0};
    inline std::vector<Note> notes;
    inline double now() { const auto t = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); return double(t / 1000000000 % 100000) * 1000 + double(t % 1000000000) * 1e-6; }
    inline bool on()
    {
        static const bool yes = [] {
            const char *v = std::getenv("PS2_PACE");
            FILE *f = v && *v ? std::fopen(v, "w") : nullptr;
            if (!f) return false;
            notes.resize(60000);
            std::thread([f] {
                for (size_t done = 0;;)
                {
                    std::this_thread::sleep_for(std::chrono::seconds(2)); // the newest notes may still be half written
                    const size_t end = std::min(used.load(), notes.size());
                    for (; done + 60 < end; ++done)
                    {
                        const Note &n = notes[done];
                        if (!n.kind) continue;
                        std::fprintf(f, "%c %.3f %lld", n.kind, n.time, n.value);
                        if (n.kind == 'm') for (float x : n.view) std::fprintf(f, " %.6g", x);
                        std::fputc(10, f);
                    }
                    std::fflush(f);
                }
            }).detach();
            return true;
        }();
        return yes;
    }
    inline Note *add(char kind, long long value)
    {
        if (!on()) return nullptr;
        const size_t at = used.fetch_add(1);
        if (at >= notes.size()) return nullptr;
        notes[at].time = now(); notes[at].value = value; notes[at].kind = kind;
        return &notes[at];
    }
    inline void note(char kind, long long value) { add(kind, value); }
    inline float view[16];
    inline int seen; // VU thread: view matrix of this frame's first world packet
    inline void noteView()
    {
        if (!seen) return;
        if (Note *n = add('m', 1)) for (int i = 0; i < 16; ++i) n->view[i] = view[i];
        seen = 0;
    }
}
