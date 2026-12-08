#pragma once

#include "runtime/gs/gs_types.h"
#include <memory>
#include <span>
#include <string>

namespace gs_detail
{
// Fixed register keys contain words only, with no padding or ignored bits.
// Avoid an out-of-line byte comparator for every submitted primitive. The
// reduction permits vectorization while retaining exact equality (no hash).
template<size_t N>
inline bool EqualRegisterKey(const std::array<uint32_t, N> &a, const std::array<uint32_t, N> &b)
{
    uint32_t different = 0;
    for (size_t i = 0; i < N; ++i) different |= a[i] ^ b[i];
    return different == 0;
}
}

// GPU building block used by the experimental ordered game backend. Unsupported
// draws return false before touching VRAM; the adapter preserves CPU/GPU ordering.
// One owning thread, as required by the graphics device's immediate context.
class GSDiligentDevice
{
public:
    enum class Api { D3D11, D3D12, Vulkan, OpenGL };
    explicit GSDiligentDevice(Api api); // OpenGL requires an active GL context.
    ~GSDiligentDevice();
    GSDiligentDevice(const GSDiligentDevice &) = delete;
    GSDiligentDevice &operator=(const GSDiligentDevice &) = delete;

    const std::string &AdapterName() const;
    bool SupportsDepth() const; // Current exact interpolation path requires shader float64.
    // Requested buffer payload sizes; excludes driver heaps, pipelines and caches.
    struct BufferMemory
    {
        uint64_t vram, readback, lookup, commands, headers, indices;
    };
    BufferMemory GetBufferMemory() const;
    struct BatchStats
    {
        uint64_t submitted = 0, dispatches = 0, tiles = 0, references = 0;
        uint32_t peakQueued = 0;
    };
    BatchStats GetBatchStats() const;
    void Flush(); // Submit queued draws; readback explicitly waits for completion.
    void WaitForCompletion(); // FINISH without copying the VRAM mirror to CPU.
    void UploadVram(std::span<const uint8_t> bytes);
    void DownloadVram(std::span<uint8_t> bytes);
    void DownloadVramPages(std::span<uint8_t> bytes, std::span<const uint16_t> pages);
    // One immutable 64 KiB snapshot, submitted early without a CPU wait. The
    // adapter must prove its pages have not been written since this capture.
    void PrefetchVramRegion(uint16_t firstPage);
    bool ReadPrefetchedVramPages(std::span<uint8_t> bytes, std::span<const uint16_t> pages);
    // Decode only displayed pixels on GPU. Reuses tile-index scratch after
    // flushing draws and the existing staging buffer; never modifies GS VRAM.
    bool ReadDisplay(const GSFrameReg &frame, uint32_t width, uint32_t height,
        std::vector<uint8_t> &pixels, bool preserveAlpha, bool frameBaseIsPages,
        uint32_t originX, uint32_t originY);
    // Optional caller-owned spare is consumed only for a completed image.
    PresentationFrame Present(const GSPresentationRequest &request, bool deferred = false,
        std::vector<uint8_t> *recycled = nullptr);
    // One bounded GPU copy in flight. Poll never waits; completed metadata is
    // from the captured request, even if GS state/VRAM have since changed.
    PresentationFrame PollPresentation(std::vector<uint8_t> *recycled = nullptr);
    void DiscardPendingPresentation();
    // Small raw guest readbacks, packed exactly like GS local-to-host transfers.
    // Uses existing scratch/staging; unsupported/large transfers fall back.
    bool ReadLocalToHost(const GSTransferCommand &command, std::vector<uint8_t> &bytes, bool validateOnly = false);
    // Ordered, bounded local copies, including overlapping/subword formats.
    // Reuses existing buffers; unsupported/large copies return false untouched.
    bool CopyLocal(const GSTransferCommand &command, bool validateOnly = false);
    bool ClearFramebuffer(const GSContext &context, uint32_t rgba, bool validateOnly = false);
    // Optional bounded diagnostic: points to a static reason string on rejection.
    // Optional host memory is borrowed only during this call. Its CLUT pages
    // must match current GPU contents, including pending draws; the ordered
    // backend proves this using dirty-page tracking. Empty keeps old fallback.
    bool DrawPrimitive(const GSPrimitiveBatch &batch, bool validateOnly = false, const char **rejection = nullptr,
        std::span<const uint8_t> coherentPaletteVram = {});

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
