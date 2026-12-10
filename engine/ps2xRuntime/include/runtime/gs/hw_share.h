#pragma once
// local: finished frames go from the Vulkan GS renderer to the GL display as shared GPU memory (Android).
#include <atomic>
#include <cstdint>
#include <functional>
struct AHardwareBuffer;
namespace hw_share
{
    constexpr int Slots = 6;
    inline std::atomic<bool> wantGpu{false};      // display thread: measure GPU time per frame
    inline std::atomic<int> gpuStep{-1};
    inline std::atomic<bool> testRunning{false};  // the GPU test is going on: the opening screen goes on by itself
    inline std::atomic<int> ladderNext{-1};       // PowerVR: set when the GPU stopped: the step the next start uses, 4 when none is left          // PowerVR: the depth step in use (gpu.cfg depth=), shown with the full counter
    inline std::atomic<uint32_t> gpuMicros{0};    // GS thread: smoothed GPU time of a frame
    struct Frame { AHardwareBuffer *buffer = nullptr; uint32_t width = 0, height = 0, generation = 0; int slot = -1; };
    inline std::atomic<uint64_t> shown{0};        // pictures that reached the screen
    void submit(const Frame &frame, uint64_t serial); // GS thread: complete once done() reaches serial
    void setDone(std::function<uint64_t()> done);     // GS thread: last finished serial; null stops the display's use
    void withdraw();                    // GS thread: the CPU path shows the picture instead
    bool writable(int slot);            // GS thread: neither on screen nor about to be
    bool latest(Frame &frame);          // display thread, once per refresh: the next picture in order
}
