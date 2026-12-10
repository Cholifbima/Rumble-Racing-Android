#pragma once
// local: where every race HUD piece and touch button sits. Shared by the window (editor), GS (moves the flat HUD) and guest (map).
#include <atomic>
namespace rr_hud
{
    enum Element { eTimes, eLaps, ePosition, eGap, eGauge, eMap, eSteer, eDrift, eBrake, eStunt, eSkill1, eSkill2, ePause, eGas, eRear, eEffects, eReset, eCamera, eHorn, eAuto, eNitro, eKept, eCount }; // eNitro: the Nitro slot (picked-up Nitros, or the cheat)
    struct Base { const char *name; float x, y, s; float w, h; }; // default centre (part of the screen), scale; size in screen heights
    // The owner's own layout (open test 0.4, with the Nitro slot), opacity 0.82.
    inline constexpr Base kBase[eCount] = {
        {"Times", 0.1413f, 0.0931f, 1, 0.36f, 0.12f}, {"Laps", 0.0745f, 0.2192f, 1, 0.12f, 0.07f}, {"Position", 0.8621f, 0.0976f, 1, 0.15f, 0.09f},
        {"Gap", 0.5000f, 0.9150f, 1, 0.40f, 0.07f}, {"Speedometer", 0.6600f, 0.8250f, 1, 0.27f, 0.24f}, {"Map", 0.3311f, 0.1915f, 1.15f, 0.33f, 0.25f},
        {"Steering", 0.1614f, 0.7915f, 1, 0.44f, 0.21f}, {"Drift", 0.7797f, 0.8022f, 1, 0.18f, 0.18f}, {"Brake", 0.8456f, 0.5295f, 1, 0.19f, 0.19f},
        {"Stunt", 0.7146f, 0.4982f, 0.80f, 0.36f, 0.36f}, {"Skill 1", 0.9268f, 0.2994f, 1, 0.17f, 0.17f}, {"Skill 2", 0.8163f, 0.2975f, 1, 0.17f, 0.17f},
        {"Pause", 0.9538f, 0.0894f, 1, 0.11f, 0.11f}, {"Gas", 0.9172f, 0.8389f, 1, 0.28f, 0.28f}, {"Rear view", 0.0968f, 0.4268f, 1, 0.13f, 0.13f},
        {"Active effects", 0.7751f, 0.1126f, 1, 0.12f, 0.12f}, {"Reset car", 0.4630f, 0.8100f, 1, 0.12f, 0.12f}, {"Change camera", 0.5370f, 0.8100f, 1, 0.12f, 0.12f},
        {"Horn", 0.1891f, 0.4354f, 1, 0.14f, 0.14f}, {"Auto steer", 0.0968f, 0.5750f, 1, 0.13f, 0.13f},
        {"Nitro", 0.9512f, 0.5343f, 1.11f, 0.17f, 0.17f},
        {"Power-up list", 0.7380f, 0.2975f, 1, 0.13f, 0.13f}}; // eKept: power-ups kept past the two slots (cheat), a row to the left; horn on the left, the Nitro slot where it was
    struct Place { std::atomic<float> x{0}, y{0}, s{1}, a{1}; std::atomic<bool> off{false}; }; // a = opacity, off = hidden by the player
    inline Place place[eCount];
    inline void reset(int e) { place[e].x = kBase[e].x; place[e].y = kBase[e].y; place[e].s = kBase[e].s; place[e].a = 0.82f; place[e].off = false; }
    inline bool hideable(int e) { return e >= eSteer; } // the touch controls; times, map and the rest are the game's own
    inline const bool ready = [] { for (int e = 0; e < eCount; ++e) reset(e); return true; }();
    inline std::atomic<bool> racing{false};
    inline std::atomic<bool> stuntEvent{false}; // a stunt challenge: its map ignores the box at 1EDC04 and sits at the 4:3 default
    // Original middle of each flat piece, in parts of the 4:3 frame.
    struct Middle { float x, y; };
    inline constexpr Middle kMiddle[5] = {{0.172f, 0.112f}, {0.082f, 0.908f}, {0.918f, 0.094f}, {0.5f, 0.910f}, {0.850f, 0.810f}};
}
