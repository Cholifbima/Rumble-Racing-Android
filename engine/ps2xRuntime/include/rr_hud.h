#pragma once
// local: where every race HUD piece and touch button sits. Shared by the window (editor), GS (moves the flat HUD) and guest (map).
#include <atomic>
namespace rr_hud
{
    enum Element { eTimes, eLaps, ePosition, eGap, eGauge, eMap, eSteer, eDrift, eBrake, eStunt, eSkill1, eSkill2, ePause, eGas, eRear, eEffects, eReset, eCamera, eHorn, eCount };
    struct Base { const char *name; float x, y, s; float w, h; }; // default centre (part of the screen), scale; size in screen heights
    inline constexpr Base kBase[eCount] = {
        {"Times", 0.112f, 0.110f, 1, 0.36f, 0.12f}, {"Laps", 0.050f, 0.215f, 1, 0.12f, 0.07f}, {"Position", 0.880f, 0.095f, 1, 0.15f, 0.09f},
        {"Gap", 0.500f, 0.915f, 1, 0.40f, 0.07f}, {"Speedometer", 0.660f, 0.825f, 1, 0.27f, 0.24f}, {"Map", 0.095f, 0.420f, 1.15f, 0.33f, 0.25f},
        {"Steering", 0.122f, 0.800f, 1, 0.44f, 0.21f}, {"Drift", 0.795f, 0.830f, 1, 0.18f, 0.18f}, {"Brake", 0.868f, 0.530f, 1, 0.19f, 0.19f},
        {"Stunt", 0.270f, 0.440f, 1, 0.36f, 0.36f}, {"Skill 1", 0.952f, 0.320f, 1, 0.17f, 0.17f}, {"Skill 2", 0.868f, 0.320f, 1, 0.17f, 0.17f},
        {"Pause", 0.955f, 0.095f, 1, 0.11f, 0.11f}, {"Gas", 0.908f, 0.800f, 1, 0.28f, 0.28f},
        {"Rear view", 0.795f, 0.625f, 1, 0.13f, 0.13f}, {"Active effects", 0.500f, 0.135f, 1, 0.12f, 0.12f},
        {"Reset car", 0.463f, 0.810f, 1, 0.12f, 0.12f}, {"Change camera", 0.537f, 0.810f, 1, 0.12f, 0.12f}, {"Horn", 0.955f, 0.530f, 1, 0.14f, 0.14f}};
    struct Place { std::atomic<float> x{0}, y{0}, s{1}, a{1}; }; // a = opacity
    inline Place place[eCount];
    inline void reset(int e) { place[e].x = kBase[e].x; place[e].y = kBase[e].y; place[e].s = kBase[e].s; place[e].a = 1; }
    inline const bool ready = [] { for (int e = 0; e < eCount; ++e) reset(e); return true; }();
    inline std::atomic<bool> racing{false};
    // Original middle of each flat piece, in parts of the 4:3 frame.
    struct Middle { float x, y; };
    inline constexpr Middle kMiddle[5] = {{0.172f, 0.112f}, {0.082f, 0.908f}, {0.918f, 0.094f}, {0.5f, 0.910f}, {0.850f, 0.810f}};
}
