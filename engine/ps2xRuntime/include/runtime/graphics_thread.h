// local: runs VIF1/VU1 and the GS frontend on their own threads, in guest order.
// EE code that observes their results must call sync() first.
#pragma once
#include <cstdint>
#include <functional>
#include <vector>

namespace graphics_thread
{
    using Job = std::function<void()>;
    bool enabled();
    bool onWorker();               // VU or GS worker
    void queue(Job job);           // EE -> VU worker
    void sync();                   // EE waits for both workers; no-op on a worker
    void stop();
    // VU worker -> GS worker. Returns false when the caller is not the VU worker.
    bool forwardGif(const uint8_t *data, uint32_t size);
    bool forwardGs(Job job);
    void orderedGs(Job job);       // EE: runs on the GS worker in guest order, or inline
    void beginFrame();             // EE at VBlank: at most one unfinished frame
    void endFrame();               // after that frame's presentation
    void setFbrstCapture(std::function<uint32_t()> capture);
    uint32_t jobFbrst();           // VU worker: FBRST when the job was queued
    void setGifConsumer(std::function<void(const uint8_t *, uint32_t)> consumer);
    void releaseBuffer(std::vector<uint8_t> &&bytes);
    bool acquireBuffer(std::vector<uint8_t> &bytes);
}
