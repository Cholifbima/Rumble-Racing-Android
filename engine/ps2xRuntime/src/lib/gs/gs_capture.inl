// local: opt-in GS command capture for offline replay/analysis (tools/gsreplay).
// PS2_GS_CAPTURE=prefix PS2_GS_CAPTURE_EVERY=presents PS2_GS_CAPTURE_FRAMES=n PS2_GS_CAPTURE_FILES=n
#include <cstdio>
#include "rr_touch.h"
#include "rr_path.h"
// Android: always wrapped, recording only on demand: the bug form asks (rr_touch::captureWanted) and two frames go to
// report.gscap (rr_touch::captureDone); Visual reports send it (android_report.inl).
namespace
{
class GSCaptureBackend final : public GSRasterBackend
{
    std::unique_ptr<GSRasterBackend> inner;
    std::string prefix;
    uint64_t presents = 0, every = 600, frames = 2, files = 6, written = 0, left = 0; bool demand = false;
    FILE *out = nullptr;
    static uint64_t Env(const char *n, uint64_t d) { const char *p = std::getenv(n); return p ? std::strtoull(p, nullptr, 0) : d; }
    void Put(uint32_t kind, const void *data, size_t size)
    {
        if (!out) return;
        const uint32_t head[2]{kind, uint32_t(size)};
        std::fwrite(head, 1, 8, out); if (size) std::fwrite(data, 1, size, out);
    }
    template<class T> void Put(uint32_t kind, const T &v) { Put(kind, &v, sizeof v); }
public:
    GSCaptureBackend(std::unique_ptr<GSRasterBackend> b, const char *p) : inner(std::move(b)), prefix(p),
        every(Env("PS2_GS_CAPTURE_EVERY", 600)), frames(Env("PS2_GS_CAPTURE_FRAMES", 2)), files(Env("PS2_GS_CAPTURE_FILES", 6)) {}
    explicit GSCaptureBackend(std::unique_ptr<GSRasterBackend> b) : inner(std::move(b)), files(0), demand(true) {}
    ~GSCaptureBackend() override { if (out) std::fclose(out); }
    void Initialize(uint8_t *v, uint32_t n) override { inner->Initialize(v, n); }
    void Reset() override { inner->Reset(); }
    void Submit(const GSPrimitiveBatch &b) override { Put(1, b); inner->Submit(b); }
    // While recording the runs go as batches (the replay knows those); else the backend's own fast way.
    bool SubmitVertexRun(const GSPrimitiveBatch &f, const VertexRun &r) override { return out ? false : inner->SubmitVertexRun(f, r); }
    bool SupportsBatchedSubmit() const override { return inner->SupportsBatchedSubmit(); }
    void SubmitBatch(std::span<const GSPrimitiveBatch> b) override { Put(1, b.data(), b.size_bytes()); inner->SubmitBatch(b); }
    void BeginTransfer(const GSTransferCommand &c) override { Put(2, c); inner->BeginTransfer(c); }
    void UploadImage(const uint8_t *d, uint32_t n) override { Put(3, d, n); inner->UploadImage(d, n); }
    void Flush() override { Put(4, nullptr, 0); inner->Flush(); }
    void TextureFlush() override { Put(5, nullptr, 0); inner->TextureFlush(); }
    void Sync(GSSyncReason r) override { Put(6, r); inner->Sync(r); }
    PresentationFrame Present(const GSPresentationRequest &r) override
    {
        Put(7, r);
        auto frame = inner->Present(r);
        ++presents;
        if (out && --left == 0) { std::fclose(out); out = nullptr; ++written; if (demand) rr_touch::captureDone = true; }
        else if (!out && demand && rr_touch::captureWanted.exchange(false))
        {
            rr_touch::captureDone = false;
            out = std::fopen(rr_path::file("report.gscap").c_str(), "wb");
            if (out) { std::vector<uint8_t> v; inner->SnapshotVram(v); left = 2; Put(0, v.data(), v.size()); }
        }
        else if (!out && written < files && presents % every == 0)
        {
            out = std::fopen((prefix + std::to_string(written)).c_str(), "wb");
            if (out)
            {
                std::vector<uint8_t> v; inner->SnapshotVram(v);
                left = frames; Put(0, v.data(), v.size());
            }
        }
        return frame;
    }
    void RecyclePresentation(std::vector<uint8_t> &p) override { inner->RecyclePresentation(p); }
    bool ClearFramebuffer(const GSContext &c, uint32_t rgba) override
    { struct { GSContext c; uint32_t rgba; } v{c, rgba}; Put(8, v); return inner->ClearFramebuffer(c, rgba); }
    uint32_t ConsumeLocalToHostBytes(uint8_t *d, uint32_t n) override { Put(9, n); return inner->ConsumeLocalToHostBytes(d, n); }
    uint32_t ReadVram(uint32_t p, uint32_t b, uint32_t w, uint32_t x, uint32_t y) const override { return inner->ReadVram(p, b, w, x, y); }
    void WriteVram(uint32_t p, uint32_t b, uint32_t w, uint32_t x, uint32_t y, uint32_t v) override
    { const uint32_t a[6]{p, b, w, x, y, v}; Put(11, a); inner->WriteVram(p, b, w, x, y, v); }
    void SnapshotVram(std::vector<uint8_t> &o) const override { inner->SnapshotVram(o); }
    GSTransferSnapshot GetTransferSnapshot() const override { return inner->GetTransferSnapshot(); }
    GSBackendStats GetBackendStats() const override { return inner->GetBackendStats(); }
};
std::unique_ptr<GSRasterBackend> WrapCapture(std::unique_ptr<GSRasterBackend> b)
{
    const char *p = std::getenv("PS2_GS_CAPTURE");
    if (p && *p) return std::make_unique<GSCaptureBackend>(std::move(b), p);
#if defined(__ANDROID__)
    return std::make_unique<GSCaptureBackend>(std::move(b));
#else
    if (std::getenv("PS2_GS_CAPTURE_DEMAND")) return std::make_unique<GSCaptureBackend>(std::move(b)); // a test on the PC
    return std::move(b);
#endif
}
}
