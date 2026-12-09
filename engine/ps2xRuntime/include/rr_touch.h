#pragma once
// local: touch input handed from the window thread to the guest.
#include <atomic>
#include "rr_gfx.h"
#include <chrono>
#include <cstdint>
#include <vector>
namespace rr_touch
{
    // bits 0-15 pressed (the game's masks: d-pad/start/select in the high byte), 16-23 lx, 24-31 ly, 32-39 rx, 40-47 ry
    constexpr uint64_t kIdle = 0x808080800000ull;
    inline std::atomic<uint64_t> state{kIdle}, second{kIdle}; // second: player 2's gamepad

    inline uint32_t now() { return uint32_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); }
    // What the game's own menu code is showing (written on the guest thread, see rumble_touch.inl).
    struct Menu
    {
        std::atomic<uint32_t> list{0}, count{0}, listTime{0};       // entries of 0x20 bytes
        std::atomic<uint32_t> values{0}, valueBase{0};              // rows with a left/right value
        std::atomic<uint32_t> popup{0}, popupTime{0};               // x | y << 16 | yes/no << 31
        std::atomic<uint32_t> popupText{0}, helpText{0}, helpTime{0}, frontTime{0}, resultTime{0};
        char valueText[16][40]{};                                   // copied at once: the game builds some on its stack
        std::atomic<uint32_t> pauseRows{0}, pauseTime{0};
        // Request: 0 none, else kind << 24 | row << 16 | button mask. kind 1 list, 2 popup (row 1 = yes), 3 pause (row | answer << 4), 5 results
        std::atomic<uint32_t> request{0};
        std::atomic<int> volume[4]{-1, -1, -1, -1};                 // wanted loudness 0..127
        std::atomic<int32_t> slider{-1};                            // row << 8 | wanted value
    };
    inline Menu menu;
    inline std::atomic<int> front{0}; // the menus: 0 none, 1 shown over the whole screen, 2 and drawn by us
    // The player's wide versions of the menu pictures (files/menu, made by tools/widebg.py): finds the one for a decoded texture.
    using MenuPicture = bool (*)(const std::vector<uint32_t> &pixels, uint32_t w, uint32_t h, std::vector<uint32_t> &out, uint32_t &outW, uint32_t &outH);
    inline std::atomic<MenuPicture> menuPicture{nullptr};
    inline std::atomic<bool> menuFiles{false}; // the wide pictures come from files (their painted words taken out)
    inline std::atomic<uint32_t> introTime{0}; inline std::atomic<bool> introGo{false}; // the opening screen: on now; left by the player
    inline std::atomic<uint32_t> wideShown{0}; // when one was last drawn
    inline std::atomic<uint32_t> busy{0}; // the player did something, or one of our own pages is open: no demo race now
    inline std::atomic<bool> away{false}; // the app is not on the screen: everything stands still
    inline std::atomic<float> wide{1}; // picture width compared with 4:3, for the race camera
    inline std::atomic<float> hud{1};  // while a race fills the screen: how much wider than 4:3 its picture is, so the flat HUD can be narrowed
    inline std::atomic<float> lookYaw{0}, lookPitch{0}; // free camera, radians
    inline std::atomic<uint32_t> stunt{0}; // 0 = none, else 0x100 | (roll + 1) << 4 | (pitch + 1); roll 1 = right, pitch 1 = up
    inline std::atomic<uint32_t> throwFront{0}; // the same, forwards even while looking back
    inline std::atomic<uint32_t> throwBack{0}; // until this time (now()) the player's power-up goes backwards
    inline bool fresh(const std::atomic<uint32_t> &time) { const uint32_t t = time.load(); return t && now() - t < 120; }
}
