#pragma once

#include "runtime/gs/gs_types.h"

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

struct GSBackendStats
{
    const char *name = "cpu";
    uint64_t gpuDraws = 0, cpuDraws = 0, roundingFallbacks = 0;
    uint64_t uploads = 0, readbacks = 0, queuePeak = 0;
};

class GSRasterBackend
{
public:
    virtual ~GSRasterBackend() = default;

    virtual void Initialize(uint8_t *vram, uint32_t vramSize) = 0;
    virtual void Reset() = 0;

    virtual void Submit(const GSPrimitiveBatch &batch) = 0;
    // Ordered Submit equivalents; implementations must own any data they
    // retain after return. Opt in only when grouping can amortize setup.
    virtual bool SupportsBatchedSubmit() const { return false; }
    virtual void SubmitBatch(std::span<const GSPrimitiveBatch> batches)
    { for (const auto &batch : batches) Submit(batch); }

    // local: a whole PACKED ST/RGBAQ/XYZ(F)2 run drawn with one state. `first` is its first drawn
    // triangle. False: nothing was drawn, submit the triangles one by one.
    struct VertexRun { const uint8_t *data; uint32_t count; bool strip, fogInPosition; uint8_t fog; };
    virtual bool SubmitVertexRun(const GSPrimitiveBatch &, const VertexRun &) { return false; }

    virtual void BeginTransfer(const GSTransferCommand &command) = 0;
    virtual void UploadImage(const uint8_t *data, uint32_t sizeBytes) = 0;

    virtual void Flush() = 0;
    virtual void TextureFlush() = 0;
    virtual void Sync(GSSyncReason reason) = 0;
    // Observes all preceding submissions itself; callers need not first Sync
    // host VRAM. GPU presentation can leave the host VRAM mirror stale.
    virtual PresentationFrame Present(const GSPresentationRequest &request) = 0;
    // The caller no longer exposes these pixels to readers. Backends may take
    // ownership for bounded reuse; the default preserves existing backends.
    virtual void RecyclePresentation(std::vector<uint8_t> &pixels) { (void)pixels; }


    virtual bool ClearFramebuffer(const GSContext &context, uint32_t rgba) = 0;
    virtual uint32_t ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes) = 0;

    virtual uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const = 0;
    virtual void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value) = 0;
    virtual void SnapshotVram(std::vector<uint8_t> &out) const = 0;
    virtual GSTransferSnapshot GetTransferSnapshot() const = 0;
    virtual GSBackendStats GetBackendStats() const { return {}; }
};

// Opt-in CPU raster worker. Draw packets are owned copies in a bounded FIFO;
// all memory-changing operations and readbacks wait for prior draws.
std::unique_ptr<GSRasterBackend> CreateThreadedCpuGSBackend();

#ifdef PS2X_HAS_DILIGENT_GS
// Experimental offscreen GPU worker, ordered CPU fallback and coherent VRAM.
// d3d11/d3d12/vulkan; OpenGL context integration remains separate.
std::unique_ptr<GSRasterBackend> CreateDiligentGSBackend(const char *api);
#endif
