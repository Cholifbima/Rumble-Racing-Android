#pragma once
// local: finished frames go from the Vulkan GS renderer to the GL display as shared GPU memory (Android).
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include "rr_lag.h"
struct AHardwareBuffer;
namespace hw_share
{
    constexpr int Slots = 6;
    inline std::atomic<bool> wantGpu{false};      // display thread: measure GPU time per frame
    inline std::atomic<int> gpuStep{-1};
    inline std::atomic<bool> testRunning{false};  // the GPU test is going on: the opening screen goes on by itself
    inline std::atomic<int> ladderNext{-1};       // PowerVR: set when the GPU stopped: the step the next start uses, 4 when none is left          // PowerVR: the depth step in use (gpu.cfg depth=), shown with the full counter
    inline std::atomic<long> pssKB{0}, pssAnonKB{0}; // the last reading of what the game really takes (PSS), and the own memory (anon) at that moment
    inline std::atomic<uint32_t> gpuMicros{0};    // GS thread: smoothed GPU time of a frame
    // The GPU driver's memory (android_leak.inl): gpuKB reads it, leakTest measures the renderer's side and returns the film way:
    // 0 a new texture for each film frame, 1 the same few textures written again, 2 new ones drawn with points.
    inline std::function<long()> gpuKB;
    inline std::function<int(const std::function<void(const std::string &)> &)> leakTest;
    inline std::atomic<int> filmWay{0};
    struct Frame { AHardwareBuffer *buffer = nullptr; uint32_t width = 0, height = 0, generation = 0; int slot = -1; rr_lag::Mark mark; int64_t vsync = 0, ready = 0; }; // the game's vsync it was handed over at; when the GPU was seen to have finished it
    inline std::atomic<bool> inUse{false};        // pictures go to the display this way
    inline std::atomic<uint64_t> shown{0};        // pictures that reached the screen
    void submit(const Frame &frame, uint64_t serial); // GS thread: complete once done() reaches serial
    void setDone(std::function<uint64_t()> done);     // GS thread: last finished serial; null stops the display's use
    void withdraw();                    // GS thread: the CPU path shows the picture instead
    bool writable(int slot);            // GS thread: neither on screen nor about to be
    bool stalled();                     // any thread: the GPU has not finished a picture it was given
    bool look();                        // display thread, every ms or two: notes when waiting pictures are finished (rr_lag::needed); true: one can be taken
    bool expected();                    // display thread: a picture was handed over that is not finished
    bool latest(Frame &frame);          // display thread, once per refresh: the next picture in order
}
