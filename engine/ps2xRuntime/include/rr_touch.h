#pragma once
// local: touch input handed from the window thread to the guest.
#include <atomic>
#include "rr_gfx.h"
#include <chrono>
#include <cstdint>
#include <vector>
#include <deque>
#include <mutex>
#include <string>
#include <functional>
namespace rr_touch
{
    // The renderer's own lines ([gs] [gpu] [mem] [pso]), kept for bug reports: on some phones (MediaTek, report #96/#99)
    // system lines push them out of logcat before the report is sent.
    inline std::atomic<bool> testRaceOver{false}; // PS2_TEST_REPLAY: the race has ended, its replay comes next
    inline std::mutex gameLogMutex;
    inline std::deque<std::string> gameLog;
    inline void keepGameLine(const char *line)
    {
        for (const char *tag : {"[gs]", "[gpu]", "[mem]", "[pso]", "[race]", "[watch]", "[app]", "[pad]", "rubbish", "[drawlist]", "[emitter]", "[smoke]", "[stall]", "[icon]", "[lag]", "[touch]", "[gfx]", "[update]", "[draw]"})
            if (std::strstr(line, tag)) { std::lock_guard lock(gameLogMutex); gameLog.emplace_back(line); if (gameLog.size() > 200) gameLog.erase(gameLog.begin() + 40); return; } // the first 40 (start, display) and the newest
    }
    inline std::string gameLines() { std::lock_guard lock(gameLogMutex); std::string s; for (const auto &l : gameLog) { s += l; s += char(10); } return s; }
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
        std::atomic<int> sound{0};                                  // one of the menus' own sounds for our pages: 48 chosen, 5C back (no), 46 moved, 47 a value changed (the ids the game gives 1AB7D0)
    };
    inline Menu menu;
    // Fun cheats (pause menu, Cheat tab; PS2_TEST_CHEAT=bits on the PC): see rumble_dev.cpp cheatUpdate. used: one was on in a race.
    enum Cheat : uint32_t { cNitro = 1, cPowerUps = 2, cSpeed = 4, cStunt = 8, cInvincible = 16, cGrip = 32 };
    inline std::atomic<bool> pausedOnline{false}; // the pause menu is open over a race that goes on (1F2145 reads -1 for part of each frame)
    inline std::atomic<uint16_t> testButtons{0}; // a test (PS2_TEST_FEKEYS): pad buttons held now, bits as pad bytes 2 (high) and 3 (low)
    inline std::atomic<bool> online{false};
    // Online picks (rumble_touch.inl nativePick): buttons kept from the game (port 0, bits as testButtons) and which of them were
    // pressed (the picker reads and clears it); then buttons the picker itself presses, which nothing keeps back.
    inline std::atomic<uint16_t> padBlock{0}, padBlocked{0}, padInject{0}; // an online race is set up (rumble_net.inl): no cheats then
    inline std::atomic<uint32_t> cheats{0}; inline std::atomic<bool> cheatUsed{false}; inline std::atomic<int> nitroTaps{0}; // taps of the Nitro button
    // Endless Power-Ups cheat: power-ups picked up are kept past the game's two slots, in pick-up order (the first is the next used).
    // Count in bits 0-3, then 4 bits a kind (0-11); at most 15. kept: written by the game thread; keptUse: 1 + the place to use (touch).
    inline std::atomic<uint64_t> kept{0}; inline std::atomic<int> keptUse{0};
    inline int keptCount(uint64_t v) { return int(v & 15); }
    inline uint8_t keptAt(uint64_t v, int i) { return uint8_t(v >> (4 + 4 * i) & 15); }
    // PS2_SHOW_AI_INPUT=1 with PS2_RUMBLE_DEV_AI (filming only): what the game's own AI drives, so the buttons light up with it.
    inline std::atomic<float> aiSteer{0}, aiAmount{0}; inline std::atomic<int> aiMode{-1}; inline std::atomic<uint32_t> aiClock{0};
    // Auto steer by the game's own driver (No Mercy AI): the touch layer asks for it while the hands are off; the hook in
    // rumble_dev.cpp then takes only the AI's steering, the player's gas, brake and power-ups stay. broken: it gave up.
    inline std::atomic<bool> aiSteerWanted{false}, aiSteerBroken{false}, aiSteerLive{false};
    // The slow frame log in the menus (ps2_runtime.cpp): disc sectors read, textures made, GS presents, so far.
    inline std::atomic<uint32_t> cdSectors{0}, texMade{0}, gsPresents{0};
    inline double slowSub[10]{}; // inside android_touch::draw, ms (the slow frame log)
    inline double slowPart[6]{}; // the drawing thread's last frame, ms: rest, the upload, the game's picture, our drawing, EndDrawing, the wait
    inline std::atomic<bool> twoChosen{false}; // 2 Players picked in the Multiplayer page: the gamepad is player 2 from the car screen on
    inline std::atomic<int> nitros{0}; inline std::atomic<bool> nitroSlot{false}; // Nitros kept in the Nitro slot (picked up); the slot shown (touch controls)
    inline std::atomic<int> front{0}; // the menus: 0 none, 1 shown over the whole screen, 2 and drawn by us
    // The player's wide versions of the menu pictures (files/menu, made by tools/widebg.py): finds the one for a decoded texture.
    using MenuPicture = bool (*)(const std::vector<uint32_t> &pixels, uint32_t w, uint32_t h, std::vector<uint32_t> &out, uint32_t &outW, uint32_t &outH);
    inline std::atomic<MenuPicture> menuPicture{nullptr};
    inline std::atomic<bool> menuFiles{false}; // the wide pictures come from files (their painted words taken out)
    inline std::atomic<uint32_t> introTime{0}; inline std::atomic<bool> introGo{false}; // the opening screen: on now; left by the player
    inline std::atomic<uint32_t> wideShown{0}; // when one was last drawn
    inline std::atomic<bool> skipFilm{false}; // the film on screen stands still (gs_hw_backend.inl): pressed away by the touch controls
    inline std::atomic<uint32_t> filmTime{0}, filmOpened{0}; // when a film frame was last drawn; when the game last opened a .FLM file
    inline std::function<std::string()> eeState; // freeze reports: the game's threads (pc, what each waits for), set by PS2Runtime::run
    inline std::atomic<uint64_t> gpuFrames{0}, gpuWaits{0}; // frames paced, and those that had to wait for the GPU (auto resolution)
    inline std::atomic<int> hwTestMode{0}; // a test report's picture (round 3, #172): 1-5 leave out or change draws by blending, stencil, depth
    inline std::atomic<bool> hwNoSpec{false}, hwNoRuns{false}; // a test report's pictures (PS2_REPORT_MODES): shader variants / vertex runs left off for a moment
    inline std::atomic<bool> captureWanted{false}, captureDone{false}; // a GS capture of two frames for a Visual report (gs_capture.inl)
    inline std::atomic<uint32_t> fullShown{0}; // a whole-screen picture was last drawn
    inline std::atomic<uint32_t> coverShown{0}, coverAlpha{0}; // the game's black fade sheet: when last drawn, its alpha (128 = black)
    inline std::atomic<uint32_t> busy{0}; // the player did something, or one of our own pages is open: no demo race now
    inline std::atomic<uint32_t> gameShown{0}; // now() when the GPU last gave a new game picture
    inline std::atomic<uint64_t> gpuDone{0}, gpuSent{0}; // the picture fence: reached, asked for
    // Pictures handed to GL through a shared buffer: on, or turned off after the GPU stalled (gpuSafe: 1 off for this run and the
    // next ones, 2 stalled for good: the player is asked to start the game again). The choice is kept in gpu.cfg.
    inline std::atomic<bool> sharedOn{false};
    inline std::atomic<int> raceFrames{0}, raceSteps{0}; // race frames the game ran and their steps (1200 a second), for bug reports
    inline std::atomic<int> gpuSafe{0};
    inline const char *kGpuFile = "gpu.cfg";
    // Guest vsyncs a second: 60, or 90/120 while racing with that frame rate chosen (Interrupt.cpp WaitVSyncTick, EeScheduler).
    // The game measures its steps from the guest clock (164D80, 10..40 in 1/1200 s), so 120 a second is its shortest step, 10.
    inline std::atomic<int> vsyncHz{60};
    inline std::atomic<bool> away{false}, windowless{false}; // the app is not on the screen: everything stands still
    inline std::atomic<bool> covered{false}; // something over the game has the focus (notification shade, a popup, a side panel): raylib draws nothing until it is back
    inline std::atomic<uint32_t> backAt{0}; // now() when the app last came back on the screen
    inline bool settling() { return away || covered || (backAt && now() - backAt < 20000); } // pictures may stand still for a while
    inline std::atomic<float> wide{1}; // picture width compared with 4:3, for the race camera
    inline std::atomic<float> hud{1};  // while a race fills the screen: how much wider than 4:3 its picture is, so the flat HUD can be narrowed
    inline std::atomic<float> lookYaw{0}, lookPitch{0}; // free camera, radians
    inline std::atomic<uint32_t> stunt{0}; // 0 = none, else 0x100 | (roll + 1) << 4 | (pitch + 1); roll 1 = right, pitch 1 = up
    inline std::atomic<uint32_t> throwFront{0}; // the same, forwards even while looking back
    inline std::atomic<uint32_t> throwBack{0}; // until this time (now()) the player's power-up goes backwards
    inline bool fresh(const std::atomic<uint32_t> &time) { const uint32_t t = time.load(); return t && now() - t < 120; }
}
