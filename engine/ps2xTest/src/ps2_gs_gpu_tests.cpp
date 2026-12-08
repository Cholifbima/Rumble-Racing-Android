#include "MiniTest.h"
#ifdef PS2X_HAS_DILIGENT_GS
#include "runtime/gs/gs_diligent_device.h"
#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/gs/ps2_gs_memory.h"
#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cfenv>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#endif

namespace gs_prefetch_diagnostics { extern std::atomic<uint64_t> mismatched, earlyFenceWaitReturns; }

namespace
{
template<size_t N> void CheckRegisterKey(TestCase &test)
{
    std::array<uint32_t, N> a{}, b{};
    for (size_t i = 0; i < N; ++i) a[i] = b[i] = uint32_t(i * 0x9e3779b9u);
    test.IsTrue(gs_detail::EqualRegisterKey(a, b), "Identical register keys match");
    for (size_t word = 0; word < N; ++word)
        for (unsigned bit = 0; bit < 32; ++bit)
        {
            b[word] ^= 1u << bit;
            test.IsTrue(!gs_detail::EqualRegisterKey(a, b), "Every register bit invalidates the cache key");
            b[word] ^= 1u << bit;
        }
    b[0] ^= 1; b[N - 1] ^= 1;
    test.IsTrue(!gs_detail::EqualRegisterKey(a, b), "Multiple differences cannot cancel");
    if (!std::getenv("PS2_GS_KEY_BENCH")) return;
    std::array<std::array<uint32_t, N>, 256> left{}, right{};
    uint32_t seed = 0x91832u;
    for (size_t i = 0; i < left.size(); ++i)
    {
        for (auto &word : left[i]) { seed = seed * 1664525u + 1013904223u; word = seed; }
        right[i] = left[i];
        if ((i & 31) == 0) right[i][i % N] ^= 0x80000000u;
    }
    for (bool reduced : {false, true, true, false})
    {
        uint32_t matches = 0;
        const auto start = std::chrono::steady_clock::now();
        for (uint32_t i = 0; i < 2000000; ++i)
        {
            std::atomic_signal_fence(std::memory_order_seq_cst);
            const auto index = i & 255;
            matches += reduced ? gs_detail::EqualRegisterKey(left[index], right[index]) : left[index] == right[index];
        }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        test.Equals(matches, 1937500u, "Timed register comparisons retain exact results");
        std::cout << "Register key benchmark words=" << N << " reduced=" << reduced << " ms=" << ms << '\n';
    }
}

#ifdef _WIN32
// Test-only hidden context. It never shows a window or changes the game's
// context; production GL ownership/presentation is still a separate task.
struct HiddenGLContext
{
    HWND window = nullptr;
    HDC dc = nullptr;
    HGLRC gl = nullptr;
    HDC previousDC = wglGetCurrentDC();
    HGLRC previousGL = wglGetCurrentContext();
    ATOM windowClass = 0;
    bool Initialize()
    {
        WNDCLASSA wc{};
        wc.style = CS_OWNDC;
        wc.lpfnWndProc = DefWindowProcA;
        wc.hInstance = GetModuleHandle(nullptr);
        wc.lpszClassName = "PS2GSSharedShaderTest";
        windowClass = RegisterClassA(&wc);
        if (!windowClass) return false;
        window = CreateWindowExA(0, wc.lpszClassName, "", WS_POPUP,
            0, 0, 32, 32, nullptr, nullptr, wc.hInstance, nullptr);
        if (!window) return false;
        dc = GetDC(window);
        PIXELFORMATDESCRIPTOR format{};
        format.nSize = sizeof(format);
        format.nVersion = 1;
        format.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
        format.iPixelType = PFD_TYPE_RGBA;
        format.cColorBits = 32;
        const int index = ChoosePixelFormat(dc, &format);
        if (!index || !SetPixelFormat(dc, index, &format)) return false;
        gl = wglCreateContext(dc);
        return gl && wglMakeCurrent(dc, gl);
    }
    ~HiddenGLContext()
    {
        if (gl) { wglMakeCurrent(previousDC, previousGL); wglDeleteContext(gl); }
        if (dc) ReleaseDC(window, dc);
        if (window) DestroyWindow(window);
        if (windowClass) UnregisterClassA("PS2GSSharedShaderTest", GetModuleHandle(nullptr));
    }
};
#endif

// Exercise the actual game adapter, including GPU/CPU ownership transitions.
void CheckBackend(TestCase &test, const char *api)
{
    const auto prefetchMismatches = gs_prefetch_diagnostics::mismatched.load();
    const auto earlyFenceWaits = gs_prefetch_diagnostics::earlyFenceWaitReturns.load();
    struct RestoreRounding { int mode = std::fegetround(); ~RestoreRounding() { std::fesetround(mode); } } restore;
    std::fesetround(FE_TONEAREST);
    std::vector<uint8_t> reference(4u * 1024u * 1024u, 0), memory(reference.size(), 0);
    GSCpuBackend cpu;
    auto gpu = CreateDiligentGSBackend(api);
    cpu.Initialize(reference.data(), uint32_t(reference.size()));
    gpu->Initialize(memory.data(), uint32_t(memory.size()));
    GSPrimitiveBatch batch;
    batch.vertexCount = 3;
    batch.state.prim.type = GS_PRIM_TRIANGLE;
    auto &ctx = batch.state.context;
    ctx.frame = {0, 1, GS_PSM_CT32, 0};
    ctx.scissor = {0, 63, 0, 63};
    ctx.zbuf = {224, GS_PSM_Z32, true};
    ctx.test = 3ull << 16;
    batch.vertices[0].x = 1.3f; batch.vertices[0].y = 0.7f;
    batch.vertices[1].x = 63.1f; batch.vertices[1].y = 1.3f;
    batch.vertices[2].x = 7.9f; batch.vertices[2].y = 63.7f;
    for (auto &v : batch.vertices) { v.r = 128; v.g = 92; v.b = 41; v.a = 128; v.z = 100; }
    auto submit = [&](const GSPrimitiveBatch &draw) { cpu.Submit(draw); gpu->Submit(draw); };
    auto compare = [&](const char *label)
    {
        std::vector<uint8_t> snapshot;
        gpu->SnapshotVram(snapshot);
        test.IsTrue(snapshot == reference, label);
    };
    auto cpuOnly = batch;
    cpuOnly.state.prim.type = GS_PRIM_LINE; cpuOnly.vertexCount = 2;
    submit(cpuOnly);
    test.Equals(gpu->GetBackendStats().uploads, uint64_t(0), "Rejected CPU-owner draw does not upload VRAM");
    compare("CPU-owner rejection retains current host memory before first GPU draw");
    cpu.ClearFramebuffer(ctx, 0x80112233); gpu->ClearFramebuffer(ctx, 0x80112233);
    submit(batch);
    auto sprite = batch;
    sprite.vertexCount = 2; sprite.state.prim.type = GS_PRIM_SPRITE; sprite.state.prim.aa1 = true;
    sprite.vertices[0].x = 8; sprite.vertices[0].y = 8;
    sprite.vertices[1].x = 22; sprite.vertices[1].y = 22;
    sprite.vertices[1].r = 230;
    const auto spriteBefore = gpu->GetBackendStats().cpuDraws;
    submit(sprite); // AA1 coverage applies to lines/triangles, not sprites.
    compare("AA1 sprite retains ordinary sprite output");
    test.Equals(gpu->GetBackendStats().cpuDraws, spriteBefore, "AA1 sprite stays on GPU");
    auto line = sprite; line.state.prim.type = GS_PRIM_LINE;
    submit(line); // GPU -> CPU -> GPU without an intervening readback request.
    batch.state.prim.abe = true; ctx.alpha = 0x44;
    submit(batch);
    compare("Ordered GPU sprite, CPU line, GPU blended triangle");
    test.Equals(gpu->ReadVram(GS_PSM_CT32, 0, 1, 9, 9), cpu.ReadVram(GS_PSM_CT32, 0, 1, 9, 9), "ReadVram observes pending draws");
    cpu.WriteVram(GS_PSM_CT32, 0, 1, 9, 9, 0x80443322);
    gpu->WriteVram(GS_PSM_CT32, 0, 1, 9, 9, 0x80443322);
    submit(batch);
    compare("Host pixel write is uploaded before the next GPU blend");

    GSTransferCommand upload;
    upload.direction = 0; upload.bitbltbuf.dbp = 2048; upload.bitbltbuf.dbw = 1;
    upload.bitbltbuf.dpsm = GS_PSM_CT32; upload.trxreg = {2, 2};
    uint32_t colors[] = {0x80123456, 0x40fedcba, 0x80010203, 0x40705030};
    for (GSRasterBackend *backend : {static_cast<GSRasterBackend *>(&cpu), gpu.get()})
    {
        backend->BeginTransfer(upload);
        backend->UploadImage(reinterpret_cast<const uint8_t *>(colors), sizeof(colors));
        backend->TextureFlush();
    }
    batch.state.prim.tme = true; batch.state.prim.fst = true;
    batch.state.textureWidth = batch.state.textureHeight = 2;
    ctx.tex0.tbp0 = 2048; ctx.tex0.tbw = 1; ctx.tex0.psm = GS_PSM_CT32;
    ctx.tex0.tcc = 1; ctx.tex0.tfx = 0;
    batch.vertices[1].u = 32; batch.vertices[2].v = 32;
    submit(batch);
    compare("GPU texture draw observes CPU image transfer");
    test.Equals(gpu->GetTransferSnapshot().copiedPixels, cpu.GetTransferSnapshot().copiedPixels, "Transfer cursor is coherent");
    GSTransferCommand copy;
    copy.direction = 2; copy.bitbltbuf = {0, 1, GS_PSM_CT32, 3072, 1, GS_PSM_CT32}; copy.trxreg = {16, 16};
    submit(batch);
    const auto copyReads = gpu->GetBackendStats().readbacks;
    cpu.BeginTransfer(copy); gpu->BeginTransfer(copy);
    const auto copyState = gpu->GetTransferSnapshot();
    const auto cpuCopyState = cpu.GetTransferSnapshot();
    test.Equals(copyState.x, cpuCopyState.x, "GPU copy preserves transfer X");
    test.Equals(copyState.y, cpuCopyState.y, "GPU copy preserves transfer Y");
    test.Equals(copyState.direction, cpuCopyState.direction, "GPU copy marks transfer complete");
    test.Equals(copyState.totalPixels, cpuCopyState.totalPixels, "GPU copy retains total pixel metadata");
    test.Equals(copyState.copiedPixels, cpuCopyState.copiedPixels, "GPU copy records copied pixels");
    test.Equals(gpu->GetBackendStats().readbacks, copyReads, "Local GPU copy requires no host readback");
    copy.direction = 1; copy.bitbltbuf.sbp = 3072;
    const auto hostBeforeRead = memory;
    const auto beforeSmallRead = gpu->GetBackendStats();
    cpu.BeginTransfer(copy); gpu->BeginTransfer(copy);
    test.IsTrue(std::equal(memory.begin(), memory.begin() + 96 * 8192, hostBeforeRead.begin()) &&
        std::equal(memory.begin() + 104 * 8192, memory.end(), hostBeforeRead.begin() + 104 * 8192),
        "Small readback does not overwrite unrelated stale host VRAM");
    test.Equals(gpu->GetBackendStats().readbacks, beforeSmallRead.readbacks + 1, "Small readback is counted once");
    const auto hostReadState = gpu->GetTransferSnapshot(), expectedHostReadState = cpu.GetTransferSnapshot();
    test.Equals(hostReadState.localToHostPendingBytes, expectedHostReadState.localToHostPendingBytes, "Packed host read retains pending byte count");
    test.Equals(hostReadState.direction, expectedHostReadState.direction, "Packed host read retains transfer direction");
    test.Equals(hostReadState.copiedPixels, expectedHostReadState.copiedPixels, "Packed host read retains copied pixel count");
    cpu.BeginTransfer(copy); gpu->BeginTransfer(copy);
    test.Equals(gpu->GetBackendStats().readbacks, beforeSmallRead.readbacks + 1, "Repeated host read reuses coherent pages without another GPU wait");
    GSContext overwrite = ctx; overwrite.frame.fbp = 96;
    cpu.ClearFramebuffer(overwrite, 0x80552211); gpu->ClearFramebuffer(overwrite, 0x80552211);
    std::vector<uint8_t> expectedBytes(16 * 16 * 4), actualBytes(expectedBytes.size());
    for (uint32_t offset = 0; offset < actualBytes.size();)
    {
        const auto count = std::min<uint32_t>(7, uint32_t(actualBytes.size()) - offset);
        test.Equals(gpu->ConsumeLocalToHostBytes(actualBytes.data() + offset, count),
            cpu.ConsumeLocalToHostBytes(expectedBytes.data() + offset, count), "Local copy readback partial byte count");
        offset += count;
    }
    test.IsTrue(expectedBytes == actualBytes, "Local copy consumes preceding GPU output");
    test.Equals(gpu->GetBackendStats().readbacks, beforeSmallRead.readbacks + 1, "Consumption never downloads full VRAM or recaptures newer pixels");
    test.Equals(gpu->ConsumeLocalToHostBytes(actualBytes.data(), 1), 0u, "Consumed small transfer is empty");
    // Repeatedly overwrite one render-to-texture texel, then sample it into
    // distinct output pixels. Every result stays observable, so a reordered
    // TEXFLUSH/draw cannot hide behind the last iteration's final contents.
    // More than one bounded queue of commands, with no per-iteration readback.
    auto source = sprite;
    source.state.prim.aa1 = false;
    source.vertices[0].x = 4; source.vertices[0].y = 4;
    source.vertices[1].x = 5; source.vertices[1].y = 5;
    auto target = source;
    target.state.context.frame.fbp = 64;
    target.state.prim.tme = true; target.state.prim.fst = true;
    target.state.textureWidth = target.state.textureHeight = 64;
    target.state.context.tex0 = {};
    target.state.context.tex0.tbw = 1;
    target.state.context.tex0.psm = GS_PSM_CT32;
    target.state.context.tex0.tfx = 1; target.state.context.tex0.tcc = 1;
    target.vertices[0].u = target.vertices[0].v = 4 * 16;
    target.vertices[1].u = target.vertices[1].v = 5 * 16;
    gpu->Sync(GSSyncReason::Finish);
    const auto textureBenchmarkStart = std::chrono::steady_clock::now();
    for (unsigned i = 0; i < 320; ++i)
    {
        source.vertices[1].r = uint8_t(i); source.vertices[1].g = uint8_t(i >> 1);
        source.vertices[1].b = uint8_t(i * 17);
        submit(source);
        cpu.TextureFlush(); gpu->TextureFlush();
        target.vertices[0].x = float((i % 32) * 2); target.vertices[0].y = float((i / 32) * 2);
        target.vertices[1].x = target.vertices[0].x + 1; target.vertices[1].y = target.vertices[0].y + 1;
        submit(target);
        cpu.TextureFlush(); gpu->TextureFlush();
    }
    gpu->Sync(GSSyncReason::Finish);
    const auto textureBenchmarkUs = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - textureBenchmarkStart).count();
    compare("Render-to-texture TEXFLUSH ordering preserves every overwritten source sample");
    if (const char *bench = std::getenv("PS2_GS_TEXFLUSH_BENCH"); bench && std::strcmp(bench, "1") == 0)
        std::cout << "ordered texture flushes api=" << api << " count=640 us=" << textureBenchmarkUs << '\n';
    batch.state.prim.tme = false;
    batch.state.prim.iip = true;
    batch.vertices[1].r = 237; batch.vertices[2].b = 153;
    for (int mode : {FE_TOWARDZERO, FE_UPWARD, FE_DOWNWARD, FE_TONEAREST})
    {
        std::fesetround(mode); submit(batch);
        std::fesetround(FE_TONEAREST);
    }
    compare("Mixed host rounding modes preserved through fallback and GPU resumption");
    for (unsigned i = 0; i < 600; ++i)
    {
        batch.vertices[2].r = uint8_t(i); submit(batch);
        batch.vertices[2].r = 0; // Queue must own its packet.
    }
    const auto hostBeforeFinish = memory;
    const auto readsBeforeFinish = gpu->GetBackendStats().readbacks;
    gpu->Flush(); gpu->Sync(GSSyncReason::Finish);
    test.IsTrue(memory == hostBeforeFinish, "FINISH waits without overwriting host VRAM");
    test.Equals(gpu->GetBackendStats().readbacks, readsBeforeFinish, "FINISH requires no VRAM readback");
    compare("Bounded GPU queue owns packets and drains in order");
    for (unsigned length : {1u, 15u, 16u, 17u, 255u, 256u, 257u})
    {
        std::vector<GSPrimitiveBatch> burst(length, batch);
        for (unsigned i=0;i<length;++i)
        {
            burst[i].vertices[2].r=uint8_t(i+length);
            if(i==length/2) burst[i].state.context.frame.fbmsk=0xff0000u;
            cpu.Submit(burst[i]);
        }
        gpu->SubmitBatch(burst);
        for (auto &draw : burst) draw.vertices[2].r=0;
        gpu->TextureFlush();
        compare("Batch spans own every draw and preserve state/order across queue wraparound");
    }
    // Dependent copies interleaved with draws cross the bounded queue more
    // than once. Mutating the caller's command must never alter queued work.
    GSTransferCommand queuedCopy;
    queuedCopy.direction = 2;
    queuedCopy.bitbltbuf = {0, 1, GS_PSM_CT32, 3072, 1, GS_PSM_CT32};
    queuedCopy.trxreg = {16, 16};
    const auto copyBenchmarkStart = std::chrono::steady_clock::now();
    for (unsigned i = 0; i < 320; ++i)
    {
        batch.vertices[2].r = uint8_t(i); submit(batch);
        queuedCopy.bitbltbuf.sbp = 0; queuedCopy.bitbltbuf.dbp = 3072;
        cpu.BeginTransfer(queuedCopy); gpu->BeginTransfer(queuedCopy);
        queuedCopy.bitbltbuf.sbp = 3072; queuedCopy.bitbltbuf.dbp = 0;
        cpu.BeginTransfer(queuedCopy); gpu->BeginTransfer(queuedCopy);
        queuedCopy.direction = 3; queuedCopy.bitbltbuf.dbp = 4096;
        // Restore only the caller's object; the backend must own both copies.
        queuedCopy.direction = 2;
    }
    gpu->Sync(GSSyncReason::Finish);
    const auto copyBenchmarkUs = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - copyBenchmarkStart).count();
    compare("Interleaved draw/copy bursts own commands and preserve dependent VRAM contents");
    if (const char *bench = std::getenv("PS2_GS_TRANSFER_BENCH"); bench && std::strcmp(bench, "1") == 0)
        std::cout << "ordered local copies api=" << api << " count=640 us=" << copyBenchmarkUs << '\n';
    submit(batch);
    GSPresentationRequest request;
    request.pmode = 1; request.dispfb1 = 1ull << 9;
    request.display1 = (63ull << 32) | (63ull << 44);
    const auto expectedFrame = cpu.Present(request), actualFrame = gpu->Present(request);
    test.IsTrue(bool(actualFrame), "Adapter produces a presentation frame");
    test.IsTrue(actualFrame.pixels == expectedFrame.pixels && actualFrame.width == expectedFrame.width && actualFrame.height == expectedFrame.height,
        "Presentation contains pending GPU output");
    submit(batch); cpu.Reset(); gpu->Reset();
    compare("Reset synchronizes without erasing VRAM");
    // Host palette evidence is valid across unrelated GPU writes, but must
    // never survive a queued GPU write to the CLUT itself.
    GSPrimitiveBatch feedback;
    feedback.vertexCount = 3; feedback.state.prim.type = GS_PRIM_TRIANGLE;
    feedback.state.prim.tme = true;
    auto &fc = feedback.state.context;
    fc.frame = {0, 1, GS_PSM_CT32, 0x7f000000u}; fc.scissor = {0, 31, 0, 31};
    fc.test = 1ull << 17; fc.zbuf = {224, GS_PSM_Z24, true}; fc.fba = 1;
    fc.tex0.tbp0 = 0; fc.tex0.tbw = 1; fc.tex0.psm = GS_PSM_T8H;
    fc.tex0.cbp = 300 * 32; fc.tex0.cpsm = GS_PSM_CT32; fc.tex0.tfx = 1; fc.tex0.tcc = 1;
    feedback.state.textureWidth = feedback.state.textureHeight = 32;
    for (uint32_t i = 0; i < 256; ++i)
        for (GSRasterBackend *backend : {static_cast<GSRasterBackend *>(&cpu), gpu.get()})
            backend->WriteVram(GS_PSM_CT32, fc.tex0.cbp, 1, i & 15, i >> 4, (i & 64) ? 0x80808080u : 0u);
    feedback.vertices[0].x = 0; feedback.vertices[0].y = 0;
    feedback.vertices[1].x = 32; feedback.vertices[1].y = 0; feedback.vertices[1].s = 1;
    feedback.vertices[2].x = 0; feedback.vertices[2].y = 32; feedback.vertices[2].t = 1;
    const auto cleanCount = gpu->GetBackendStats().cpuDraws;
    submit(feedback); submit(feedback);
    compare("Unchanged CLUT remains valid across framebuffer feedback draws");
    test.Equals(gpu->GetBackendStats().cpuDraws, cleanCount, "Verified invariant palette avoids CPU fallback");
    const auto beforePageRefresh = memory;
    GSContext neighbor;
    neighbor.frame = {300, 1, GS_PSM_CT32, 0}; neighbor.scissor = {40, 40, 20, 20};
    cpu.ClearFramebuffer(neighbor, 0x80563412); gpu->ClearFramebuffer(neighbor, 0x80563412);
    neighbor.frame.fbp = 200;
    cpu.ClearFramebuffer(neighbor, 0x80765432); gpu->ClearFramebuffer(neighbor, 0x80765432);
    const auto refreshStats = gpu->GetBackendStats();
    submit(feedback); gpu->Sync(GSSyncReason::Finish);
    test.Equals(gpu->GetBackendStats().cpuDraws, cleanCount, "Unchanged palette in a dirty page stays on GPU after page refresh");
    test.Equals(gpu->GetBackendStats().uploads, refreshStats.uploads, "Palette page refresh requires no full re-upload");
    test.Equals(gpu->GetBackendStats().readbacks, refreshStats.readbacks + 1, "Dirty palette pages are captured in one readback");
    test.IsTrue(std::equal(memory.begin() + 300 * 8192, memory.begin() + 301 * 8192, reference.begin() + 300 * 8192),
        "Palette page matches current GPU bytes");
    test.IsTrue(std::equal(memory.begin() + 200 * 8192, memory.begin() + 201 * 8192, beforePageRefresh.begin() + 200 * 8192),
        "Unrelated dirty page is not falsely made coherent");
    compare("Partial palette coherence preserves GPU framebuffer writes");
    GSContext clutWrite;
    clutWrite.frame = {300, 1, GS_PSM_CT32, 0}; clutWrite.scissor = {0, 0, 8, 8};
    cpu.ClearFramebuffer(clutWrite, 0x12345678); gpu->ClearFramebuffer(clutWrite, 0x12345678);
    submit(feedback);
    compare("Pending GPU palette write invalidates host evidence before feedback");
    test.Equals(gpu->GetBackendStats().cpuDraws, cleanCount + 1, "Stale CLUT cannot authorize GPU feedback");
    for (GSRasterBackend *backend : {static_cast<GSRasterBackend *>(&cpu), gpu.get()})
        backend->WriteVram(GS_PSM_CT32, fc.tex0.cbp, 1, 0, 8, 0);
    submit(feedback);
    compare("CPU palette repair is rechecked after stale-page reset");
    test.Equals(gpu->GetBackendStats().cpuDraws, cleanCount + 1, "Fresh repaired palette restores GPU path");
    // A GPU local copy into CLUT memory must invalidate the host proof too.
    cpu.WriteVram(GS_PSM_CT32, 16000, 1, 0, 0, 0x11223344u);
    gpu->WriteVram(GS_PSM_CT32, 16000, 1, 0, 0, 0x11223344u);
    GSTransferCommand paletteCopy;
    paletteCopy.direction = 2;
    paletteCopy.bitbltbuf = {16000, 1, GS_PSM_CT32, fc.tex0.cbp, 1, GS_PSM_CT32};
    paletteCopy.trxpos.dsay = 8; paletteCopy.trxreg = {1, 1};
    cpu.BeginTransfer(paletteCopy); gpu->BeginTransfer(paletteCopy);
    submit(feedback);
    compare("GPU copy invalidates stale host palette proof");
    test.Equals(gpu->GetBackendStats().cpuDraws, cleanCount + 2, "Copied CLUT change restores safe CPU fallback");
    const auto stats = gpu->GetBackendStats();
    test.IsTrue(stats.gpuDraws >= 600 && stats.cpuDraws >= 4, "Both renderers actually exercised");
    test.Equals(stats.roundingFallbacks, uint64_t(3), "Only non-nearest draws counted as rounding fallbacks");
    test.IsTrue(stats.uploads > 1 && stats.readbacks > 1 && stats.queuePeak <= 256, "Coherent transfers and bounded queue measured");
    // Exercise both sides of worker-burst and FIFO boundaries with a rounding
    // fallback and a synchronous host write interleaved with pending draws.
    // Compare complete VRAM so an early completion ticket cannot hide behind
    // the next frame's drawing.
    for (unsigned length : {15u, 16u, 17u, 255u, 256u, 257u})
    {
        for (unsigned i = 0; i < length; ++i)
        {
            std::fesetround(i == length / 2 ? FE_TOWARDZERO : FE_TONEAREST);
            batch.vertices[2].r = uint8_t(i + length); submit(batch);
            batch.vertices[2].r = 0;
            std::fesetround(FE_TONEAREST);
            if (i == length / 2)
            {
                const uint32_t marker = 0x80110000u | length;
                cpu.WriteVram(GS_PSM_CT32, 0, 1, 9, 9, marker);
                gpu->WriteVram(GS_PSM_CT32, 0, 1, 9, 9, marker);
            }
        }
        gpu->Flush();
        compare("Burst and FIFO boundary preserve rounding, host writes and ticket completion");
    }
    if (const char *bench = std::getenv("PS2_GS_QUEUE_BENCH"); bench && std::strcmp(bench, "1") == 0)
    {
        // Small visible triangles stress submission with owned, changing
        // snapshots. Keep CPU rendering outside the measured producer time.
        GSPrimitiveBatch draw{};
        draw.vertexCount = 3; draw.state.prim.type = GS_PRIM_TRIANGLE;
        draw.state.context.frame = {0, 1, GS_PSM_CT32, 0};
        draw.state.context.scissor = {0, 63, 0, 63};
        draw.state.context.zbuf = {224, GS_PSM_Z32, true};
        draw.state.context.test = 3ull << 16; // ALWAYS, not the default NEVER no-op.
        const auto at = [&](unsigned i) {
            auto value = draw;
            const float x = float((i % 32) * 2), y = float(((i / 32) % 32) * 2);
            value.vertices[0].x = x; value.vertices[0].y = y;
            value.vertices[1].x = x + 2; value.vertices[1].y = y;
            value.vertices[2].x = x; value.vertices[2].y = y + 2;
            for (auto &v : value.vertices) { v.r = uint8_t(i); v.g = uint8_t(i >> 8); v.b = uint8_t(i * 17); v.a = 128; }
            return value;
        };
        for (unsigned pass = 0; pass < 4; ++pass)
        {
            gpu->Sync(GSSyncReason::Finish);
            const auto begin = std::chrono::steady_clock::now();
            std::array<GSPrimitiveBatch,16> burst;
            for (unsigned i = 0; i < 20000; i+=16)
            {
                for(unsigned j=0;j<16;++j) burst[j]=at(i+j);
                if(pass&1) gpu->SubmitBatch(burst);
                else for(const auto &draw:burst) gpu->Submit(draw);
            }
            const auto submitted = std::chrono::steady_clock::now();
            gpu->Sync(GSSyncReason::Finish);
            const auto finished = std::chrono::steady_clock::now();
            std::cout << "queue benchmark api=" << api << " pass=" << pass << " batch=" << (pass&1) << " draws=20000 submit_us="
                << std::chrono::duration_cast<std::chrono::microseconds>(submitted - begin).count()
                << " finish_us=" << std::chrono::duration_cast<std::chrono::microseconds>(finished - begin).count() << '\n';
            for (unsigned i = 0; i < 20000; ++i) cpu.Submit(at(i));
            compare("Queue benchmark preserves changing snapshots through repeated wraparound");
        }
    }
    // Display extraction must not make the host VRAM mirror falsely coherent.
    GSContext displayContext;
    displayContext.frame = {0, 1, GS_PSM_CT32, 0}; displayContext.scissor = {0, 63, 0, 63};
    cpu.ClearFramebuffer(displayContext, 0); gpu->ClearFramebuffer(displayContext, 0);
    displayContext.frame.fbp = 4;
    cpu.ClearFramebuffer(displayContext, 0x80715329); gpu->ClearFramebuffer(displayContext, 0x80715329);
    request.contextFrames[0] = displayContext.frame;
    const auto hostBeforeDisplay = memory;
    const auto fallbackExpected = cpu.Present(request), fallbackActual = gpu->Present(request);
    test.IsTrue(fallbackActual.pixels == fallbackExpected.pixels && fallbackActual.sourceFbp == 4,
        "GPU presentation preserves black-display context fallback");
    test.IsTrue(memory == hostBeforeDisplay, "Display extraction does not overwrite stale host VRAM");
    displayContext.frame.fbmsk = 0xff00ff00u;
    cpu.ClearFramebuffer(displayContext, 0x12873456); gpu->ClearFramebuffer(displayContext, 0x12873456);
    compare("GPU drawing resumes after presentation scratch reuse");
    // Early depth snapshots must never outlive writes to their coherence region.
    for (unsigned sequence = 0; sequence < 24; ++sequence)
    {
        // Reuse the same fence and staging buffer with changing contents;
        // a first successful wait must not make later copies appear ready.
        const unsigned scenario = sequence % 6;
        cpu.WriteVram(GS_PSM_Z24, 16000, 1, 0, 0, 0x123450 + sequence);
        gpu->WriteVram(GS_PSM_Z24, 16000, 1, 0, 0, 0x123450 + sequence);
        GSTransferCommand copy;
        copy.direction = 2;
        copy.bitbltbuf = {16000, 1, GS_PSM_Z24, 8001, 1, GS_PSM_Z24};
        copy.trxpos = {0, 0, 32, 16, 0}; copy.trxreg = {8, 5};
        cpu.BeginTransfer(copy); gpu->BeginTransfer(copy);
        GSContext change;
        change.frame = {scenario == 1 ? 250u : 40u, 1, GS_PSM_CT32, 0};
        change.scissor = {0, 63, 0, 31};
        cpu.ClearFramebuffer(change, 0x80987654); gpu->ClearFramebuffer(change, 0x80987654);
        if (scenario == 2)
        {
            auto overwrite = copy; overwrite.bitbltbuf.dpsm = GS_PSM_CT32;
            cpu.BeginTransfer(overwrite); gpu->BeginTransfer(overwrite);
        }
        if (scenario == 3)
        {
            cpu.WriteVram(GS_PSM_Z24, 8001, 1, 32, 16, 0xabcdef);
            gpu->WriteVram(GS_PSM_Z24, 8001, 1, 32, 16, 0xabcdef);
        }
        if (scenario == 4) { cpu.BeginTransfer(copy); gpu->BeginTransfer(copy); }
        if (scenario == 5) { cpu.Reset(); gpu->Reset(); }
        auto read = copy; read.direction = 1;
        read.bitbltbuf.sbp = 8001; read.bitbltbuf.spsm = GS_PSM_Z32;
        read.trxpos.ssax = 32; read.trxpos.ssay = 16;
        cpu.BeginTransfer(read); gpu->BeginTransfer(read);
        std::array<uint8_t, 160> expectedDepth{}, actualDepth{};
        test.Equals(cpu.ConsumeLocalToHostBytes(expectedDepth.data(), 160), 160u, "Expected depth byte count");
        test.Equals(gpu->ConsumeLocalToHostBytes(actualDepth.data(), 160), 160u, "Prefetched depth byte count");
        test.IsTrue(actualDepth == expectedDepth, "Depth prefetch respects unrelated, framebuffer, local and CPU writes, replacement and reset");
        test.Equals(gs_prefetch_diagnostics::mismatched.load(), prefetchMismatches,
            "Repeated depth copies must complete before prefetched bytes are mapped");
        compare("Depth prefetch never changes guest VRAM");
    }
    // Shadow preparation writes one alpha bit in CT32, then ordinary drawing
    // restores CT24 before an alpha-only clear. Exercise the actual queued
    // adapter without an intermediate readback hiding a state/ownership bug.
    for (uint32_t page : {0u, 56u})
    {
        GSPrimitiveBatch shadow{};
        shadow.vertexCount = 2; shadow.state.prim.type = GS_PRIM_SPRITE;
        auto &c = shadow.state.context;
        c.frame = {page, 8, GS_PSM_CT32, 0};
        c.scissor = {0, 511, 0, 224};
        c.zbuf = {224, GS_PSM_Z24, true};
        c.test = 0x3180b;
        cpu.ClearFramebuffer(c, 0x893b719du); gpu->ClearFramebuffer(c, 0x893b719du);
        c.scissor.y1 = 223; c.frame.fbmsk = 0xbfffffffu;
        shadow.vertices[1].x = 512; shadow.vertices[1].y = 225;
        for (auto &v : shadow.vertices) { v.r = 17; v.g = 34; v.b = 51; v.a = 64; v.z = 0x100000; }
        const auto beforeShadow = gpu->GetBackendStats();
        submit(shadow);

        auto paint = shadow;
        paint.state.context.frame.psm = GS_PSM_CT24;
        paint.state.context.frame.fbmsk = 0xff000000u;
        paint.vertices[0].x = 16; paint.vertices[0].y = 184;
        paint.vertices[1].x = 144; paint.vertices[1].y = 216;
        for (auto &v : paint.vertices) { v.r = 71; v.g = 103; v.b = 157; v.a = 128; }
        submit(paint);

        auto alphaClear = shadow;
        alphaClear.state.context.frame.fbmsk = 0x00ffffffu;
        alphaClear.state.context.alpha = 0xaa;
        alphaClear.state.prim.abe = true;
        for (auto &v : alphaClear.vertices) v.r = v.g = v.b = v.a = 0;
        submit(alphaClear);
        compare("Queued shadow-bit/CT24/alpha-clear transitions preserve RGB");
        test.Equals(gpu->GetBackendStats().cpuDraws, beforeShadow.cpuDraws,
            "Shadow transition regression actually exercises GPU drawing");
        test.Equals(gpu->ReadVram(GS_PSM_CT32, page * 32, 8, 20, 190), 0x009d6747u,
            "Alpha-only clear preserves painted ground RGB");
        test.Equals(gpu->ReadVram(GS_PSM_CT32, page * 32, 8, 200, 190), 0x003b719du,
            "Shadow preparation preserves unpainted ground RGB");
        test.Equals(gpu->ReadVram(GS_PSM_CT32, page * 32, 8, 20, 224), 0x893b719du,
            "Shadow/clear scissor excludes the guard row");
    }
    submit(batch); gpu.reset();
    test.IsTrue(memory == reference, "Destruction drains queued GPU work into caller VRAM");
    test.Equals(gs_prefetch_diagnostics::mismatched.load(), prefetchMismatches, "Prefetch comparisons must not silently disable the optimization");
    if (const auto early = gs_prefetch_diagnostics::earlyFenceWaitReturns.load() - earlyFenceWaits)
        std::cout << "depth early fence waits corrected=" << early << " api=" << api << '\n';
}

void CheckApi(TestCase &test, GSDiligentDevice::Api api)
{
    GSDiligentDevice gpu(api);
    std::cout << "GPU adapter: " << gpu.AdapterName() << '\n';
    const auto memory = gpu.GetBufferMemory();
    test.Equals(memory.indices, uint64_t(512 * 1024), "Packed bounded tile indices reserve 512 KiB instead of 8 MiB");
    test.Equals(memory.headers, uint64_t(128 * 1024), "Packed tile headers reserve 128 KiB instead of 256 KiB");
    test.Equals(memory.lookup, uint64_t(68 * 1024), "Packed swizzle tables reserve 68 KiB instead of 136 KiB");
    test.Equals(memory.vram, uint64_t(4 * 1024 * 1024), "Preserve full 4 MiB GS VRAM");
    std::cout << "GPU buffer payload bytes=" << memory.vram + memory.readback + memory.lookup + memory.commands + memory.headers + memory.indices
        << " tile_bytes=" << memory.headers + memory.indices << " swizzle_bytes=" << memory.lookup << '\n';
    std::vector<uint8_t> expected(4u * 1024u * 1024u), actual(expected.size());
    uint32_t seed = 0x984bc142u;
    for (auto &byte : expected)
    {
        seed = seed * 1664525u + 1013904223u;
        byte = uint8_t(seed >> 24);
    }
    GSCpuBackend cpu;
    cpu.Initialize(expected.data(), uint32_t(expected.size()));
    gpu.UploadVram(expected);
    gpu.DownloadVram(actual);
    test.IsTrue(actual == expected, "Initial 4 MiB upload/readback must preserve every byte");
    {
        gpu.PrefetchVramRegion(504);
        test.Equals(gpu.GetBufferMemory().readback - memory.readback, uint64_t(65536), "Only one 64 KiB prefetch buffer allocated");
        std::vector<uint8_t> changed(expected.size(), 0x5a);
        gpu.UploadVram(changed);
        gpu.WaitForCompletion();
        gpu.DownloadVram(actual); // Other staging users cannot replace this snapshot.
        actual.assign(actual.size(), 0xa5);
        const std::array<uint16_t, 3> pages{511, 504, 511};
        test.IsTrue(gpu.ReadPrefetchedVramPages(actual, pages), "Snapshot survives later writes and full readback");
        for (uint32_t page = 0; page < 512; ++page)
            test.IsTrue(page == 504 || page == 511
                ? std::equal(actual.begin() + page * 8192, actual.begin() + (page + 1) * 8192, expected.begin() + page * 8192)
                : std::all_of(actual.begin() + page * 8192, actual.begin() + (page + 1) * 8192, [](uint8_t b) { return b == 0xa5; }),
                "Only requested pages receive captured bytes");
        gpu.PrefetchVramRegion(0);
        test.IsFalse(gpu.ReadPrefetchedVramPages(actual, pages), "Replaced region rejects old requests");
        const std::array<uint16_t, 1> first{0};
        test.IsTrue(gpu.ReadPrefetchedVramPages(actual, first), "Reused snapshot captures newer bytes");
        test.IsTrue(std::all_of(actual.begin(), actual.begin() + 8192, [](uint8_t b) { return b == 0x5a; }), "New snapshot content");
        test.Equals(gpu.GetBufferMemory().readback - memory.readback, uint64_t(65536), "Replacement never grows staging");
        gpu.UploadVram(expected);
    }
    auto compare = [&](const std::string &label)
    {
        gpu.DownloadVram(actual);
        const auto mismatch = std::mismatch(expected.begin(), expected.end(), actual.begin());
        if (mismatch.first != expected.end())
        {
            test.Fail(label + ": VRAM differs at byte " + std::to_string(mismatch.first - expected.begin()) +
                " CPU=" + std::to_string(*mismatch.first) + " GPU=" + std::to_string(*mismatch.second));
            return false;
        }
        return true;
    };

    // Compare GPU display decoding against the CPU across formats, base units,
    // wrapping origins, >512 KiB chunk boundaries, fields and two-CRT blending.
    const auto drainDisplay = [&](std::vector<uint8_t> *recycled = nullptr)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        auto frame = gpu.PollPresentation(recycled);
        while (frame.pending && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            frame = gpu.PollPresentation(recycled);
        }
        test.IsFalse(frame.pending, "Deferred display completes without a blocking map");
        return frame;
    };
    const auto sameDisplay = [](const PresentationFrame &a, const PresentationFrame &b)
    {
        return !a.pending && a.pixels == b.pixels && a.width == b.width && a.height == b.height &&
            a.displayFbp == b.displayFbp && a.sourceFbp == b.sourceFbp && a.usedPreferred == b.usedPreferred;
    };
    std::vector<uint8_t> recycledDisplay(640u * 512u * 4u, 0xa5);
    for (uint8_t format : {GS_PSM_CT32, GS_PSM_CT24, GS_PSM_CT16, GS_PSM_CT16S})
        for (unsigned scenario = 0; scenario < 11; ++scenario)
        {
            GSPresentationRequest request;
            const uint32_t width = scenario & 1 ? 639 : 512, height = scenario & 1 ? 511 : 224;
            request.pmode = 1;
            request.dispfb1 = 511ull | (3ull << 9) | (uint64_t(format) << 15) | (2039ull << 32) | (2031ull << 43);
            request.display1 = (uint64_t(width * 2 - 1) << 32) | (1ull << 23) | (uint64_t(height - 1) << 44);
            request.smode2 = 1; request.vsyncTick = scenario & 1;
            request.progressiveFieldPresentation = scenario == 2;
            if (scenario == 3 || scenario == 4)
            {
                request.hasPreferredSource = true; request.preferredDestFbp = 511;
                request.preferredSource = {16379, uint32_t(scenario == 3 ? 0 : 7), format, 0};
            }
            if (scenario >= 5)
            {
                request.pmode = 3 | (uint64_t(scenario & 1) << 5) | (uint64_t(scenario & 2) << 5) |
                    (uint64_t(scenario & 4) << 5) | (173ull << 8);
                request.bgcolor = 0x936512;
                request.dispfb2 = 53ull | (6ull << 9) | (uint64_t(format) << 15) | (61ull << 32) | (125ull << 43);
                request.display2 = (uint64_t(width - 4) << 32) | (uint64_t(height - 8) << 44);
            }
            const auto reference = cpu.Present(request);
            if (scenario == 10)
            {
                request.dispfb2 = request.dispfb1; request.display2 = request.display1;
                request.pmode = 3 | (173ull << 8);
                auto single = request; single.pmode = 1;
                const auto singleFrame = cpu.Present(single), doubleFrame = cpu.Present(request);
                test.IsTrue(singleFrame.pixels == doubleFrame.pixels, "Identical display circuits preserve single-source output");
            }
            const auto displayReference = scenario == 10 ? cpu.Present(request) : reference;
            const auto result = ComposeGSPresentation(request, [&](const GSFrameReg &frame, uint32_t w, uint32_t h,
                std::vector<uint8_t> &pixels, bool alpha, bool pages, uint32_t x, uint32_t y)
            { return gpu.ReadDisplay(frame, w, h, pixels, alpha, pages, x, y); });
            test.IsTrue(result.pixels == displayReference.pixels && result.width == displayReference.width && result.height == displayReference.height &&
                result.displayFbp == displayReference.displayFbp && result.sourceFbp == displayReference.sourceFbp && result.usedPreferred == displayReference.usedPreferred,
                "GPU display matches CPU pixels and metadata for format/scenario " + std::to_string(format) + "/" + std::to_string(scenario));
            const auto *allocation = recycledDisplay.data();
            auto composed = gpu.Present(request, false, &recycledDisplay);
            test.IsTrue(composed.pixels.data() == allocation && recycledDisplay.empty(),
                "Synchronous presentation reuses the retired allocation");
            test.IsTrue(composed.pixels == displayReference.pixels && composed.width == displayReference.width && composed.height == displayReference.height &&
                composed.displayFbp == displayReference.displayFbp && composed.sourceFbp == displayReference.sourceFbp && composed.usedPreferred == displayReference.usedPreferred,
                "GPU composition matches CPU pixels and metadata for format/scenario " + std::to_string(format) + "/" + std::to_string(scenario));
            recycledDisplay.swap(composed.pixels);
            std::fill(recycledDisplay.begin(), recycledDisplay.end(), uint8_t(0xa5));
            const auto queued = gpu.Present(request, true, &recycledDisplay);
            test.IsTrue(recycledDisplay.data() == allocation && recycledDisplay.front() == 0xa5,
                "Pending submission leaves the caller's spare untouched");
            test.IsTrue(queued.pending && !queued, "First deferred submission returns pending, not a blank replacement");
            // Guest FINISH and full VRAM reads use different staging storage.
            gpu.WaitForCompletion();
            GSTransferCommand smallRead;
            smallRead.direction = 1; smallRead.bitbltbuf = {5417, 1, GS_PSM_Z32, 0, 1, GS_PSM_CT32};
            smallRead.trxpos = {32, 16, 0, 0, 0}; smallRead.trxreg = {8, 5};
            std::vector<uint8_t> depthBytes;
            test.IsTrue(gpu.ReadLocalToHost(smallRead, depthBytes), "Guest depth read can occur during deferred display");
            gpu.DownloadVram(actual);
            auto drained = drainDisplay(&recycledDisplay);
            test.IsTrue(drained.pixels.data() == allocation && recycledDisplay.empty(),
                "Deferred completion reuses the retired allocation");
            test.IsTrue(sameDisplay(drained, displayReference),
                "Deferred capture survives FINISH/VRAM read and preserves fields, blend and source metadata");
            recycledDisplay.swap(drained.pixels);
            test.IsFalse(gpu.PollPresentation(&recycledDisplay).pending, "Completed display is consumed once");
            test.IsTrue(recycledDisplay.data() == allocation, "Empty poll leaves the spare available");
        }
    {
        std::vector<uint8_t> pixels{1, 2, 3};
        GSFrameReg frame{0, 1, GS_PSM_T8, 0};
        test.IsFalse(gpu.ReadDisplay(frame, 64, 64, pixels, false, true, 0, 0), "Indexed display retains CPU rejection");
        test.IsTrue(pixels.empty(), "Rejected display leaves no stale output");
        frame.psm = GS_PSM_CT32;
        test.IsFalse(gpu.ReadDisplay(frame, 641, 512, pixels, false, true, 0, 0), "Display bounds checked before scratch access");
        if (!compare("Display extraction never changes a VRAM byte")) return;
    }

    // Sparse/black sources exercise GPU selection rather than just decoding.
    std::fill(expected.begin(), expected.end(), uint8_t(0));
    cpu.WriteVram(GS_PSM_CT32, 8 * 32, 1, 17, 61, 0x402c7183u);
    gpu.UploadVram(expected);
    for (unsigned scenario = 0; scenario < 8; ++scenario)
    {
        GSPresentationRequest request;
        request.pmode = 1; request.dispfb1 = 1ull << 9;
        request.display1 = (63ull << 32) | (63ull << 44);
        request.contextFrames[0] = {7, 1, GS_PSM_CT32, 0};
        request.contextFrames[1] = {8, 1, GS_PSM_CT32, 0};
        if (scenario == 1)
        {
            request.pmode = 3 | (73ull << 8);
            request.dispfb2 = (1ull << 9) | (1ull << 32);
            request.display2 = (63ull << 32) | (95ull << 44);
        }
        if (scenario >= 2 && scenario <= 4)
        {
            request.hasPreferredSource = true; request.preferredDestFbp = 0;
            request.preferredSource = {7 * 32, 1, uint8_t(scenario == 3 ? GS_PSM_T8 : GS_PSM_CT32), 0};
            if (scenario == 4)
            {
                request.dispfb1 |= uint64_t(GS_PSM_T8) << 15;
                request.pmode = 3; request.dispfb2 = 1ull << 9; request.display2 = request.display1;
            }
        }
        if (scenario == 5)
        {
            request.pmode = 2; request.dispfb2 = request.dispfb1; request.display2 = request.display1;
        }
        if (scenario == 6) request.pmode = 0;
        if (scenario == 7) request.dispfb1 |= uint64_t(GS_PSM_T8) << 15;
        const auto reference = cpu.Present(request), composed = gpu.Present(request);
        test.IsTrue(composed.pixels == reference.pixels && composed.width == reference.width && composed.height == reference.height &&
            composed.displayFbp == reference.displayFbp && composed.sourceFbp == reference.sourceFbp && composed.usedPreferred == reference.usedPreferred,
            "GPU sparse/black/invalid display selection scenario " + std::to_string(scenario));
        auto queued = gpu.Present(request, true);
        if (reference)
        {
            test.IsTrue(queued.pending, "Sparse display uses deferred copy");
            // New guest contents must not change the captured image or source selection.
            const auto saved = expected;
            std::fill(expected.begin(), expected.end(), uint8_t(0x37));
            gpu.UploadVram(expected);
            test.IsTrue(sameDisplay(drainDisplay(), reference), "Deferred source selection belongs to captured VRAM");
            expected = saved; gpu.UploadVram(expected);
            gpu.Present(request, true);
            auto disabled = request; disabled.pmode = 0;
            const auto blank = gpu.Present(disabled, true);
            test.IsTrue(!blank && !blank.pending && !gpu.PollPresentation().pending,
                "Disabled display cancels queued image instead of resurfacing stale output");
            gpu.Present(request, true);
            gpu.DiscardPendingPresentation();
            test.IsFalse(gpu.PollPresentation().pending, "CPU takeover discards pending output without waiting");
            gpu.Present(request, true);
            test.IsTrue(sameDisplay(drainDisplay(), reference), "Buffer reuse after cancellation keeps current output");
        }
        else test.IsTrue(!queued && !queued.pending, "Invalid deferred request produces explicit empty output");
    }
    {
        GSPresentationRequest first;
        first.pmode = 1; first.dispfb1 = 8 | (1ull << 9);
        first.display1 = (63ull << 32) | (63ull << 44);
        auto next = first; next.display1 = (127ull << 32) | (95ull << 44);
        next.smode2 = 1; next.vsyncTick = 1;
        next.hasPreferredSource = true; next.preferredDestFbp = 8;
        next.preferredSource = {7 * 32, 1, GS_PSM_CT32, 0};
        const auto referenceFirst = cpu.Present(first), referenceNext = cpu.Present(next);
        gpu.Present(first, true); gpu.WaitForCompletion();
        // The fence is known complete, so this returns first and submits next.
        const auto completed = gpu.Present(next, true);
        test.IsTrue(sameDisplay(completed, referenceFirst), "Pipelined result keeps prior request metadata");
        test.IsTrue(sameDisplay(drainDisplay(), referenceNext), "Next pipelined result carries its own field, source and dimensions");
        test.IsTrue(gpu.GetBufferMemory().readback == 4u * 1024u * 1024u + 640u * 512u * 4u + 48 + 65536,
            "One pending display and one bounded depth region are included in readback memory");
    }
    if (!compare("GPU display selection never changes VRAM")) return;
    seed = 0x984bc142u;
    for (auto &byte : expected) { seed = seed * 1664525u + 1013904223u; byte = uint8_t(seed >> 24); }
    gpu.UploadVram(expected);

    // Raw host reads preserve GS packing, not display color/alpha conversion.
    for (uint8_t format : {GS_PSM_CT32, GS_PSM_CT24, GS_PSM_CT16, GS_PSM_CT16S,
        GS_PSM_Z32, GS_PSM_Z24, GS_PSM_Z16, GS_PSM_Z16S,
        GS_PSM_T8, GS_PSM_T4, GS_PSM_T8H, GS_PSM_T4HL, GS_PSM_T4HH})
        for (unsigned scenario = 0; scenario < 6; ++scenario)
        {
            GSTransferCommand request;
            request.direction = 1; request.bitbltbuf = {16379, uint8_t(scenario & 1 ? 0 : 3), format, 0, 1, GS_PSM_CT32};
            request.trxpos = {2039, 2031, 0, 0, uint8_t(scenario & 3)};
            request.trxreg = scenario == 0 ? GSTrxReg{1, 1} : scenario == 1 ? GSTrxReg{19, 9} :
                scenario == 2 ? GSTrxReg{8, 5} : scenario == 3 ? GSTrxReg{64, 64} :
                scenario == 4 ? GSTrxReg{4095, 1} : GSTrxReg{0, 8};
            if (scenario == 2) { request.bitbltbuf.sbp = 5417; request.bitbltbuf.sbw = 1; request.trxpos = {32, 16, 0, 0, 0}; }
            std::vector<uint8_t> result{1, 2, 3};
            test.IsTrue(gpu.ReadLocalToHost(request, result, true), "Small raw read validates");
            test.IsTrue(result == std::vector<uint8_t>({1, 2, 3}), "Read validation leaves destination untouched");
            test.IsTrue(gpu.ReadLocalToHost(request, result), "Small raw read executes");
            cpu.BeginTransfer(request);
            std::vector<uint8_t> reference(16384);
            reference.resize(cpu.ConsumeLocalToHostBytes(reference.data(), uint32_t(reference.size())));
            test.IsTrue(result == reference, "Raw packed read matches CPU format/scenario " + std::to_string(format) + "/" + std::to_string(scenario));
        }
    {
        GSTransferCommand request;
        request.direction = 1; request.bitbltbuf = {0, 1, GS_PSM_CT32, 0, 1, GS_PSM_CT32}; request.trxreg = {65, 64};
        std::vector<uint8_t> result{42};
        test.IsFalse(gpu.ReadLocalToHost(request, result), "Large guest reads retain existing fallback");
        request.trxreg = {8, 5}; request.bitbltbuf.spsm = 63;
        test.IsFalse(gpu.ReadLocalToHost(request, result), "Unknown read formats retain fallback");
        test.IsTrue(result == std::vector<uint8_t>({42}), "Rejected read leaves output unchanged");
    }
    if (!compare("Raw host extraction never changes VRAM")) return;
    {
        std::vector<uint8_t> partial(expected.size(), 0x5a);
        const std::array<uint16_t, 4> pages{511, 0, 168, 168};
        gpu.DownloadVramPages(partial, pages);
        for (uint32_t page = 0; page < 512; ++page)
        {
            const auto begin = partial.begin() + page * 8192;
            const bool selected = page == 511 || page == 0 || page == 168;
            test.IsTrue(selected ? std::equal(begin, begin + 8192, expected.begin() + page * 8192) :
                std::all_of(begin, begin + 8192, [](uint8_t value) { return value == 0x5a; }),
                "Page readback updates only selected pages");
        }
    }
    for (uint8_t format : {GS_PSM_T8, GS_PSM_T4})
        for (uint8_t direction = 0; direction < 4; ++direction)
        {
            GSTransferCommand narrow;
            narrow.direction = 2; narrow.bitbltbuf = {16379, 0, format, 17, 1, format};
            narrow.trxpos = {2039, 2031, 17, 81, direction}; narrow.trxreg = {19, 9};
            test.IsTrue(gpu.CopyLocal(narrow), "Narrow indexed raw copy accepted"); cpu.BeginTransfer(narrow);
            if (!compare("Narrow indexed stride matches host addressing across page boundaries")) return;
        }

    // All raw format pairs, unaligned/wrapping bases and sequential overlap.
    {
        constexpr uint8_t formats[] = {GS_PSM_CT32, GS_PSM_CT24, GS_PSM_CT16, GS_PSM_CT16S,
            GS_PSM_Z32, GS_PSM_Z24, GS_PSM_Z16, GS_PSM_Z16S,
            GS_PSM_T8, GS_PSM_T4, GS_PSM_T8H, GS_PSM_T4HL, GS_PSM_T4HH};
        GSTransferCommand c;
        c.direction = 2; c.trxreg = {19, 9};
        for (auto src : formats) for (auto dst : formats)
        {
            c.bitbltbuf = {16379, 3, src, 123, 5, dst};
            for (uint8_t dir = 0; dir < 4; ++dir)
            {
                c.trxpos = {125, 61, uint16_t(59 + dir * 130), 125, dir};
                test.IsTrue(gpu.CopyLocal(c, true), "Raw format copy validates");
                test.IsTrue(gpu.CopyLocal(c), "Raw format copy enqueues"); cpu.BeginTransfer(c);
            }
            if (!compare("Local copy formats " + std::to_string(src) + " -> " + std::to_string(dst))) return;
        }
        for (auto format : formats) for (uint8_t dir = 0; dir < 4; ++dir)
        {
            c.bitbltbuf = {16379, 0, format, 16379, 0, format};
            c.trxpos = {61, 31, 62, 32, dir};
            test.IsTrue(gpu.CopyLocal(c), "Overlapping zero-stride copy accepted"); cpu.BeginTransfer(c);
            if (!compare("Sequential overlap format=" + std::to_string(format) + " direction=" + std::to_string(dir))) return;
        }
        c.bitbltbuf = {5417, 1, GS_PSM_Z32, 0, 1, GS_PSM_CT32};
        c.trxpos = {32, 16, 0, 0, 0}; c.trxreg = {8, 5};
        test.IsTrue(gpu.CopyLocal(c), "Small depth-to-color copy accepted"); cpu.BeginTransfer(c);
        if (!compare("8x5 depth-to-color local copy")) return;
        c.trxreg = {64, 64};
        test.IsTrue(gpu.CopyLocal(c), "4096-pixel copy accepted"); cpu.BeginTransfer(c);
        if (!compare("Maximum serial GPU local copy")) return;
        c.trxreg = {65, 64}; test.IsFalse(gpu.CopyLocal(c), "Large serial copy retains fallback");
        c.trxreg = {8, 5}; c.direction = 0;
        test.IsFalse(gpu.CopyLocal(c), "Host transfer is not a local copy");
        c.direction = 2; c.bitbltbuf.dpsm = 63;
        test.IsFalse(gpu.CopyLocal(c), "Unsupported copy format rejects untouched");
        c.bitbltbuf.dpsm = GS_PSM_CT32; c.trxreg = {0, 5};
        test.IsTrue(gpu.CopyLocal(c), "Empty local copy is a no-op");
        if (!compare("Rejected/empty local copies preserve VRAM")) return;

        GSContext producer;
        producer.frame = {3, 1, GS_PSM_CT32, 0}; producer.scissor = {0, 31, 0, 15};
        cpu.ClearFramebuffer(producer, 0x87654321); gpu.ClearFramebuffer(producer, 0x87654321);
        c.bitbltbuf = {96, 1, GS_PSM_CT32, 0, 1, GS_PSM_CT32};
        c.trxpos = {}; c.trxreg = {32, 16};
        test.IsTrue(gpu.CopyLocal(c), "Copy flushes pending source producer"); cpu.BeginTransfer(c);
        producer.frame.fbp = 0; producer.frame.fbmsk = 0xff00ff00u;
        cpu.ClearFramebuffer(producer, 0xabcdef01); gpu.ClearFramebuffer(producer, 0xabcdef01);
        if (!compare("GPU draw -> local copy -> masked draw ordering")) return;
    }

    GSContext ctx;
    ctx.frame.fbw = 3;
    ctx.scissor = {7, 151, 3, 95};
    for (uint32_t psm : {uint32_t(GS_PSM_CT32), uint32_t(GS_PSM_CT24)})
        for (uint32_t base : {3u, 511u})
            for (uint32_t mask : {0u, 0xff00f00fu, 0xffffffffu})
            {
                ctx.frame.psm = uint8_t(psm);
                ctx.frame.fbp = base;
                ctx.frame.fbmsk = mask;
                ctx.fba = (mask != 0);
                test.IsTrue(cpu.ClearFramebuffer(ctx, 0x372ab41fu), "CPU clear accepted");
                test.IsTrue(gpu.ClearFramebuffer(ctx, 0x372ab41fu), "GPU clear accepted");
                // Overlap before readback checks device-side command ordering.
                test.IsTrue(cpu.ClearFramebuffer(ctx, 0x698352cdu), "Second CPU clear accepted");
                test.IsTrue(gpu.ClearFramebuffer(ctx, 0x698352cdu), "Second GPU clear accepted");
                compare("Clear psm=" + std::to_string(psm) + " base=" + std::to_string(base) + " mask=" + std::to_string(mask));
            }

    // Clears with repeated physical addresses must retain the atomic path;
    // a register cache is only valid when each pixel has one owning thread.
    {
        GSContext alias = ctx;
        alias.frame = {511, 1, GS_PSM_CT32, 0xf0000ff0u};
        alias.scissor = {0, 127, 0, 95};
        alias.fba = 0;
        cpu.ClearFramebuffer(alias, 0x54321abcu);
        test.IsTrue(gpu.ClearFramebuffer(alias, 0x54321abcu), "Aliasing clear accepted in isolated atomic path");
        if (!compare("Aliasing masked clear across VRAM end")) return;
    }

    // Maximum non-aliasing CT32 footprint: every VRAM page and all 128
    // command slots. This fills the packed index buffer exactly to capacity.
    {
        GSContext full = ctx;
        full.frame = {0, 16, GS_PSM_CT32, 0};
        full.scissor = {0, 1023, 0, 1023}; full.fba = 0;
        const auto before = gpu.GetBatchStats();
        for (uint32_t i = 0; i < 128; ++i)
            test.IsTrue(gpu.ClearFramebuffer(full, 0x80112200u | i), "Maximum footprint command accepted");
        cpu.ClearFramebuffer(full, 0x8011227fu); // Last full unmasked clear replaces all preceding clears.
        if (!compare("Packed index capacity: 4096 tiles times 128 commands")) return;
        const auto after = gpu.GetBatchStats();
        test.Equals(after.references - before.references, uint64_t(512 * 1024), "Exact packed reference capacity exercised");
        test.Equals(after.dispatches - before.dispatches, uint64_t(1), "Maximum footprint remains one batch");
    }

    GSPrimitiveBatch batch;
    batch.vertexCount = 3;
    batch.state.prim.type = GS_PRIM_TRIANGLE;
    batch.state.context = ctx;
    batch.state.context.xyoffset = {32000, 32000};
    batch.state.context.test = 1u << 17; // Always depth test, writes disabled.
    batch.state.context.zbuf.zmask = true;
    batch.vertices[0].x = 2001.25f; batch.vertices[0].y = 2002.5f;
    batch.vertices[1].x = 2142.5f; batch.vertices[1].y = 2024.25f;
    batch.vertices[2].x = 2065.75f; batch.vertices[2].y = 2102.5f;
    for (auto &v : batch.vertices) { v.r = 39; v.g = 120; v.b = 250; v.a = 90; }
    for (uint32_t psm : {uint32_t(GS_PSM_CT32), uint32_t(GS_PSM_CT24)})
        for (uint32_t winding = 0; winding < 2; ++winding)
        {
            batch.state.context.frame.psm = uint8_t(psm);
            batch.state.context.frame.fbmsk = winding ? 0xf0ff00ffu : 0u;
            cpu.Submit(batch);
            test.IsTrue(gpu.DrawPrimitive(batch), "GPU flat triangle accepted");
            compare("Triangle psm=" + std::to_string(psm) + " winding=" + std::to_string(winding));
            std::swap(batch.vertices[0], batch.vertices[1]);
        }
    batch.state.prim.tme = true;
    test.IsFalse(gpu.DrawPrimitive(batch), "Invalid texture layout must explicitly reject");
    ctx.frame.psm = GS_PSM_CT16;
    test.IsFalse(gpu.ClearFramebuffer(ctx, 0), "Unsupported framebuffer format must reject");
    compare("Rejected operations must leave VRAM untouched");

    auto &s = batch.state;
    auto &tex = s.context.tex0;
    s.context.frame = {32, 3, GS_PSM_CT32, 0};
    s.context.fba = 0;
    tex.tbp0 = 8005; // Deliberately unaligned texture block base.
    tex.tbw = 4;
    tex.tw = 7; tex.th = 6;
    s.textureWidth = 128; s.textureHeight = 64;
    s.texa.ta0 = 91; s.texa.aem = true;
    for (uint32_t y = 0; y < 128; ++y)
        for (uint32_t x = 0; x < 256; ++x)
        {
            const uint32_t color = ((x + y) % 7 == 0) ? 0u :
                ((x * 13 + y * 3) & 255) | (((x * 7 + y * 17) & 255) << 8) |
                (((x * 31 + y * 11) & 255) << 16) | (((x * 5 + y * 23) & 255) << 24);
            cpu.WriteVram(GS_PSM_CT32, tex.tbp0, tex.tbw, x, y, color);
        }
    gpu.UploadVram(expected);
    batch.vertices[0].u = 13; batch.vertices[0].v = 25;
    batch.vertices[1].u = 2301; batch.vertices[1].v = 100;
    batch.vertices[2].u = 50; batch.vertices[2].v = 1122;
    batch.vertices[0].q = 0.5f; batch.vertices[1].q = 2.0f; batch.vertices[2].q = 1.0f;
    for (auto &v : batch.vertices)
    {
        v.s = float(v.u) / (16 * 128) * v.q;
        v.t = float(v.v) / (16 * 64) * v.q;
    }
    uint32_t caseId = 0;
    for (uint32_t psm : {uint32_t(GS_PSM_CT32), uint32_t(GS_PSM_CT24)})
        for (uint32_t linear = 0; linear < 2; ++linear)
            for (uint32_t fst = 0; fst < 2; ++fst)
                for (uint32_t tfx = 0; tfx < 4; ++tfx)
                    for (uint32_t tcc = 0; tcc < 2; ++tcc, ++caseId)
                    {
                        tex.psm = uint8_t(psm); tex.tfx = uint8_t(tfx); tex.tcc = uint8_t(tcc);
                        s.linearFilter = linear != 0; s.prim.fst = fst != 0;
                        const uint64_t wrapU = caseId & 3, wrapV = (caseId + 1) & 3;
                        s.context.clamp = wrapU | (wrapV << 2) | (31ull << 4) | (149ull << 14) |
                            (15ull << 24) | (70ull << 34);
                        s.context.fba = caseId & 1;
                        s.context.frame.psm = caseId & 8 ? GS_PSM_CT24 : GS_PSM_CT32;
                        s.context.frame.fbmsk = caseId & 2 ? 0xff00000fu : 0u;
                        test.IsTrue(gpu.DrawPrimitive(batch), "Textured GPU triangle accepted");
                        cpu.Submit(batch);
                        if (!compare("Textured triangle case=" + std::to_string(caseId))) return;
                    }
    s.prim.fst = false;
    for (float scale : {0.00025f, 0.0005f, 0.001f, 0.002f})
        for (float sign : {1.0f, -1.0f})
            for (bool linear : {false, true})
            {
                auto distant = batch;
                distant.state.linearFilter = linear;
                for (auto &v : distant.vertices) { v.q *= scale * sign; v.s *= scale * sign; v.t *= scale * sign; }
                test.IsTrue(gpu.DrawPrimitive(distant), "Distant same-sign perspective stays on GPU");
                cpu.Submit(distant);
                if (!compare("Small-Q perspective sign/scale/filter")) return;
            }
    for (float sign : {1.0f, -1.0f})
        for (bool linear : {false, true})
        {
            auto distant = batch;
            distant.state.prim.type = GS_PRIM_SPRITE; distant.vertexCount = 2;
            distant.state.context.xyoffset = {}; distant.state.linearFilter = linear;
            distant.vertices[0].x = 10.25f; distant.vertices[0].y = 10.75f;
            distant.vertices[1].x = 55.5f; distant.vertices[1].y = 39.25f;
            for (auto &v : distant.vertices) { v.q *= 0.00025f * sign; v.s *= 0.00025f * sign; v.t *= 0.00025f * sign; }
            test.IsTrue(gpu.DrawPrimitive(distant), "Small-Q sprite remains supported");
            cpu.Submit(distant);
            if (!compare("Small-Q sprite sign/filter")) return;
        }
    {
        auto boundary = batch;
        for (auto &v : boundary.vertices) { v.q = 1.01e-4f; v.s = 64; v.t = -64; }
        boundary.state.context.clamp = 0;
        test.IsTrue(gpu.DrawPrimitive(boundary), "Bounded large projected UV remains supported");
        cpu.Submit(boundary);
        if (!compare("Small-Q maximum ST and signed wrapped sampling")) return;
        for (auto &v : boundary.vertices) v.q = std::nextafter(1e-4f, 0.0f);
        test.IsFalse(gpu.DrawPrimitive(boundary), "Below the conservative Q domain remains rejected");
        for (auto &v : boundary.vertices) v.q = 1.01e-4f;
        boundary.vertices[1].q = 1.0f;
        test.IsFalse(gpu.DrawPrimitive(boundary), "Edge extrapolation approaching a Q pole remains rejected");
        if (!compare("Rejected small-Q cases never modify VRAM")) return;
    }
    for (auto &v : batch.vertices) { v.q = -v.q; v.s = -v.s; v.t = -v.t; }
    test.IsTrue(gpu.DrawPrimitive(batch), "Same-sign negative Q triangle accepted");
    cpu.Submit(batch);
    if (!compare("Negative Q perspective texture")) return;
    for (auto &v : batch.vertices) { v.q = -v.q; v.s = -v.s; v.t = -v.t; }
    tex.tbp0 = 16380; // Texture footprint crosses the end of 4 MiB VRAM.
    test.IsTrue(gpu.DrawPrimitive(batch), "Wrapped texture storage accepted");
    cpu.Submit(batch);
    if (!compare("Texture storage wrap")) return;
    const auto validBase = tex.tbp0;
    tex.tbp0 = s.context.frame.fbp * 32;
    test.IsFalse(gpu.DrawPrimitive(batch), "Framebuffer texture feedback must reject before dispatch");
    tex.tbp0 = validBase;
    tex.psm = GS_PSM_Z16;
    test.IsFalse(gpu.DrawPrimitive(batch), "Unimplemented depth texture sampling must reject");
    tex.psm = GS_PSM_CT32;
    s.prim.fst = false;
    batch.vertices[0].q = -1;
    test.IsFalse(gpu.DrawPrimitive(batch), "Q pole crossing must reject");
    compare("Rejected texture hazards leave VRAM untouched");

    // A bilinear value just BELOW 0.5 must round to zero. Float + 0.5 would
    // incorrectly round it to one; this is an independent known output check.
    tex.tbp0 = 8005; tex.tfx = 1; tex.tcc = 1;
    s.context.frame = {32, 3, GS_PSM_CT32, 0};
    s.context.scissor = {0, 1, 0, 1};
    s.context.xyoffset = {};
    s.context.fba = 0; s.context.clamp = 0;
    cpu.WriteVram(GS_PSM_CT32, tex.tbp0, tex.tbw, 0, 0, 0);
    cpu.WriteVram(GS_PSM_CT32, tex.tbp0, tex.tbw, 1, 0, 1);
    cpu.WriteVram(GS_PSM_CT32, tex.tbp0, tex.tbw, 0, 1, 0);
    cpu.WriteVram(GS_PSM_CT32, tex.tbp0, tex.tbw, 1, 1, 0);
    gpu.UploadVram(expected);
    batch.vertices = {};
    for (auto &v : batch.vertices) v.q = 1;
    batch.vertices[1].x = 2; batch.vertices[2].y = 2;
    batch.vertices[0].s = 2 * 1.25f / 128;
    batch.vertices[0].t = 2 * std::bit_cast<float>(0x3f555556u) / 64;
    test.IsTrue(gpu.DrawPrimitive(batch), "Bilinear rounding boundary draw accepted");
    cpu.Submit(batch);
    test.Equals(cpu.ReadVram(GS_PSM_CT32, 32 * 32, 3, 0, 0) & 255u, 0u,
        "Known bilinear red value 0.4999999701976776 rounds to zero");
    compare("Bilinear below-half rounding boundary");

    s.context.scissor = {7, 151, 3, 95};
    s.context.frame = {32, 3, GS_PSM_CT32, 0};
    s.prim.fst = true;
    tex.tfx = 0; tex.tcc = 1;
    const auto statsBefore = gpu.GetBatchStats();
    for (uint32_t i = 0; i < 260; ++i)
    {
        const float x = float(8 + (i * 17) % 112), y = float(8 + (i * 11) % 64);
        batch.vertices[0].x = x; batch.vertices[0].y = y;
        batch.vertices[1].x = x + 20; batch.vertices[1].y = y + 1;
        batch.vertices[2].x = x + 3; batch.vertices[2].y = y + 12;
        for (auto &v : batch.vertices)
        {
            v.r = uint8_t(i * 11); v.g = uint8_t(i * 17); v.b = uint8_t(i * 31); v.a = 128;
            v.u = uint16_t(256 + (i % 16) * 16); v.v = uint16_t(256 + (i % 8) * 16);
        }
        s.prim.tme = i % 3 != 0;
        s.linearFilter = (i & 2) != 0;
        s.context.frame.fbmsk = i & 1 ? 0xff00ff00u : 0x00ff00ffu;
        test.IsTrue(gpu.DrawPrimitive(batch), "Owned batched triangle accepted");
        cpu.Submit(batch);
    }
    if (!compare("260 ordered overlapping mixed textured/untextured draws")) return;
    const auto statsAfter = gpu.GetBatchStats();
    test.Equals(statsAfter.submitted - statsBefore.submitted, uint64_t(260), "All submitted draws retained");
    test.Equals(statsAfter.dispatches - statsBefore.dispatches, uint64_t(3), "128-draw bound produces exactly three dispatches");
    test.Equals(statsAfter.peakQueued, uint32_t(128), "Queue stays bounded to 128 owned commands");
    test.IsTrue(statsAfter.references - statsBefore.references < 260 * 60,
        "Tile lists exclude irrelevant draws rather than testing every draw at every pixel");

    // Highest packed tile coordinates (127,127), with all 128 command indices.
    {
        GSPrimitiveBatch edge = batch;
        edge.state.prim.tme = false;
        edge.state.context.frame = {511, 63, GS_PSM_CT32, 0};
        edge.state.context.scissor = {2032, 2047, 2032, 2047};
        edge.state.context.xyoffset = {};
        edge.vertices[0].x = 2030; edge.vertices[0].y = 2030;
        edge.vertices[1].x = 2050; edge.vertices[1].y = 2030;
        edge.vertices[2].x = 2030; edge.vertices[2].y = 2050;
        for (uint32_t i = 0; i < 128; ++i)
        {
            edge.vertices[2].r = uint8_t(i * 37);
            edge.state.context.frame.fbmsk = i & 1 ? 0xff00ff00u : 0x00ff00ffu;
            test.IsTrue(gpu.DrawPrimitive(edge), "Packed edge-coordinate draw accepted");
            cpu.Submit(edge);
        }
        if (!compare("Packed maximum tile coordinates and draw count")) return;
    }

    // A framebuffer becomes a texture after changing render targets. The old
    // target's pending writes must become visible before the new target samples.
    s.context.frame.fbmsk = 0;
    cpu.ClearFramebuffer(s.context, 0x80504030);
    gpu.ClearFramebuffer(s.context, 0x80504030);
    tex.tbp0 = s.context.frame.fbp * 32; tex.tbw = 3; tex.tfx = 1;
    s.textureWidth = 64; s.textureHeight = 32;
    s.context.frame.fbp = 80;
    s.prim.tme = true;
    for (auto &v : batch.vertices) { v.u = 128; v.v = 128; }
    test.IsTrue(gpu.DrawPrimitive(batch), "Previous framebuffer sampled after target transition");
    cpu.Submit(batch);
    if (!compare("Render target transition preserves texture visibility")) return;

    // Full host upload must replace earlier queued GPU writes in order.
    gpu.ClearFramebuffer(s.context, 0xffffffffu);
    gpu.UploadVram(expected);
    if (!compare("Upload follows queued drawing")) return;

    // Alternate supported and hazardous register layouts on the same device.
    // Repeated calls exercise memoized hits as well as invalidation; validation
    // alone must not submit drawing or change any VRAM byte.
    {
        GSPrimitiveBatch base{};
        base.vertexCount = 3; base.state.prim.type = GS_PRIM_TRIANGLE;
        base.state.prim.tme = base.state.prim.fst = true;
        auto &c = base.state.context;
        c.frame = {0, 8, GS_PSM_CT32, 0}; c.scissor = {0, 63, 0, 31};
        c.test = 1ull << 17; c.zbuf = {200, GS_PSM_Z32, true};
        c.tex0.psm = GS_PSM_CT32; c.tex0.tbp0 = 32; c.tex0.tbw = 1;
        base.state.textureWidth = 64; base.state.textureHeight = 32;
        base.vertices[1].x = 32; base.vertices[2].y = 32;
        for (auto &v : base.vertices) v.z = 100;
        auto pair = [&](GSPrimitiveBatch safe, GSPrimitiveBatch hazard, const char *label)
        {
            for (unsigned repeat = 0; repeat < 2; ++repeat)
            {
                test.IsTrue(gpu.DrawPrimitive(safe, true), label);
                test.IsTrue(gpu.DrawPrimitive(safe, true), "Repeated safe footprint");
                test.IsFalse(gpu.DrawPrimitive(hazard, true), label);
                test.IsFalse(gpu.DrawPrimitive(hazard, true), "Repeated hazardous footprint");
            }
        };
        auto safe = base, hazard = base;
        hazard.state.context.tex0.tbp0 = 0; pair(safe, hazard, "Texture base changes feedback");
        hazard = base; hazard.state.context.frame.fbp = 1; pair(safe, hazard, "Framebuffer base changes feedback");
        hazard = base; hazard.state.context.scissor.x1 = 127; pair(safe, hazard, "Scissor extent changes feedback");
        safe.state.context.scissor = {128, 191, 0, 31};
        hazard.state.context.scissor = {64, 191, 0, 31}; pair(safe, hazard, "Scissor origin changes feedback");
        safe = base; safe.state.context.scissor = {0, 63, 32, 63};
        hazard = safe; hazard.state.context.frame.fbw = 1; pair(safe, hazard, "Framebuffer stride changes feedback");
        safe = base; safe.state.context.frame.fbp = 1; safe.state.context.tex0.tbp0 = 0;
        hazard = safe; hazard.state.textureWidth = 128; pair(safe, hazard, "Texture width changes feedback");
        hazard = safe; hazard.state.textureHeight = 64; pair(safe, hazard, "Texture height changes feedback");
        safe = hazard; safe.state.context.tex0.tbw = 8; pair(safe, hazard, "Texture stride changes feedback");
        safe = hazard; safe.state.context.tex0.psm = GS_PSM_CT16; pair(safe, hazard, "Texture page format changes feedback");
        safe = base; safe.state.context.frame.fbp = 1; safe.state.context.tex0.tbp0 = 0;
        safe.state.context.clamp = 2ull | (63ull << 14);
        hazard = safe; hazard.state.context.clamp = 2ull | (64ull << 14);
        pair(safe, hazard, "U region clamp changes feedback");
        safe.state.context.clamp = (2ull << 2) | (31ull << 34);
        hazard = safe; hazard.state.context.clamp = (2ull << 2) | (32ull << 34);
        pair(safe, hazard, "High clamp bits change V feedback");
        safe = base; safe.state.context.tex0.psm = GS_PSM_T8;
        safe.state.context.tex0.cbp = 64; safe.state.context.tex0.cpsm = GS_PSM_CT32;
        hazard = safe; hazard.state.context.tex0.cbp = 0;
        pair(safe, hazard, "Palette base changes feedback");
        if (gpu.SupportsDepth())
        {
            safe = base; safe.state.context.zbuf.zbp = 1;
            hazard = safe; hazard.state.context.zbuf.zmask = false;
            pair(safe, hazard, "Activating depth changes texture feedback");
            safe = base; safe.state.prim.tme = false; safe.state.context.zbuf.zmask = false;
            hazard = safe; hazard.state.context.zbuf.zbp = 0;
            pair(safe, hazard, "Depth target changes color aliasing");
            safe.state.context.frame.fbp = 1; safe.state.context.frame.fbw = 1;
            safe.state.context.scissor = {0, 63, 0, 63};
            safe.state.context.zbuf = {0, GS_PSM_Z16, false};
            hazard = safe; hazard.state.context.zbuf.psm = GS_PSM_Z32;
            pair(safe, hazard, "Depth format changes page footprint");
        }
        if (!compare("Memoized validation never changes VRAM")) return;
    }

    // Depth shares GS VRAM with color/texture storage. Compare the entire
    // allocation, including Z24's preserved upper byte and rejected hazards.
    {
        GSPrimitiveBatch depthDraw = batch;
        auto &state = depthDraw.state;
        auto &context = state.context;
        state.prim.tme = false;
        context.frame = {80, 3, GS_PSM_CT32, 0};
        context.scissor = {0, 63, 0, 63};
        context.xyoffset = {}; context.fba = 0;
        context.zbuf = {200, GS_PSM_Z32, false};
        context.test = 1u << 17;
        depthDraw.vertices[0].x = 0.25f; depthDraw.vertices[0].y = 0.5f;
        depthDraw.vertices[1].x = 63.5f; depthDraw.vertices[1].y = 3.25f;
        depthDraw.vertices[2].x = 5.75f; depthDraw.vertices[2].y = 63.25f;
        for (auto &v : depthDraw.vertices) { v.r = 33; v.g = 77; v.b = 121; v.a = 63; v.z = 100; }
        std::cout << "GPU exact depth support=" << gpu.SupportsDepth() << '\n';
        if (std::getenv("PS2_GPU_DISABLE_FLOAT64"))
            test.IsFalse(gpu.SupportsDepth(), "Forced capability check must compile without float64 on every API");
        if (!gpu.SupportsDepth())
        {
            test.IsFalse(gpu.DrawPrimitive(depthDraw), "Depth must reject without shader float64 support");
            if (!compare("Unavailable exact depth leaves VRAM untouched")) return;
        }
        else
        {
            for (uint32_t psm : {uint32_t(GS_PSM_Z32), uint32_t(GS_PSM_Z24),
                uint32_t(GS_PSM_Z16), uint32_t(GS_PSM_Z16S)})
                for (uint32_t base : {200u, 511u})
                    for (uint32_t method = 0; method < 4; ++method)
                        for (uint32_t masked = 0; masked < 2; ++masked)
                            for (uint32_t variant = 0; variant < 3; ++variant)
                            {
                                context.zbuf = {base, uint8_t(psm), masked != 0};
                                context.test = uint64_t(method) << 17;
                                const bool shortDepth = psm == GS_PSM_Z16 || psm == GS_PSM_Z16S;
                                const double value = variant == 0 ? 100.499999999 : variant == 1 ?
                                    (shortDepth ? 0x8000 : 0x00800000) : 0x80000000;
                                for (uint32_t j = 0; j < 3; ++j) depthDraw.vertices[j].z = value + j * 401.25;
                                for (uint32_t y = 0; y < 64; ++y)
                                    for (uint32_t x = 0; x < 64; ++x)
                                        cpu.WriteVram(shortDepth ? uint8_t(psm) : GS_PSM_Z32, base * 32, 3, x, y,
                                            psm == GS_PSM_Z24 ? 0xa5800000u + x * 17 + y * 11 : uint32_t(value) + x * 17 + y * 11);
                                gpu.UploadVram(expected);
                                test.IsTrue(gpu.DrawPrimitive(depthDraw), "Depth compare/write draw accepted");
                                cpu.Submit(depthDraw);
                                if (!compare("Depth psm=" + std::to_string(psm) + " base=" + std::to_string(base) +
                                    " method=" + std::to_string(method) + " mask=" + std::to_string(masked) +
                                    " variant=" + std::to_string(variant))) return;
                            }
            context.zbuf = {200, GS_PSM_Z24, false};
            // Alpha-failure policies, destination-alpha and framebuffer masks
            // must independently control color and depth writes.
            for (uint32_t failure = 0; failure < 4; ++failure)
                for (uint32_t date = 0; date < 3; ++date)
                    for (uint32_t method : {1u, 2u, 3u})
                    {
                        context.test = (uint64_t(method) << 17) | 1u | (uint64_t(failure) << 12) |
                            (date ? (1u << 14) | ((date - 1) << 15) : 0u); // Alpha NEVER.
                        context.frame.fbmsk = failure & 1 ? 0xf00000ffu : 0;
                        context.fba = 1;
                        for (auto &v : depthDraw.vertices) v.z = 0x800100;
                        gpu.UploadVram(expected);
                        test.IsTrue(gpu.DrawPrimitive(depthDraw), "Depth/alpha-policy draw accepted");
                        cpu.Submit(depthDraw);
                        if (!compare("Depth alpha failure=" + std::to_string(failure) + " date=" +
                            std::to_string(date) + " method=" + std::to_string(method))) return;
                    }
            context.frame.fbmsk = 0; context.fba = 0;
            context.scissor = {0, 0, 0, 0};
            depthDraw.vertices[0].x = 0; depthDraw.vertices[0].y = 0; depthDraw.vertices[0].z = 100;
            depthDraw.vertices[1].x = 2; depthDraw.vertices[1].y = 0; depthDraw.vertices[1].z = 102;
            depthDraw.vertices[2].x = 0; depthDraw.vertices[2].y = 2; depthDraw.vertices[2].z = 104;
            context.test = (1u << 17) | 1u | (2u << 12); // Alpha NEVER, ZB_ONLY.
            cpu.WriteVram(GS_PSM_Z32, 200 * 32, 3, 0, 0, 0xa5000000u);
            cpu.WriteVram(GS_PSM_CT32, 80 * 32, 3, 0, 0, 0x12345678u);
            gpu.UploadVram(expected);
            test.IsTrue(gpu.DrawPrimitive(depthDraw), "Independent depth rounding case accepted");
            cpu.Submit(depthDraw);
            test.Equals(cpu.ReadVram(GS_PSM_Z32, 200 * 32, 3, 0, 0), 0xa5000066u,
                "Depth101.5 rounds to102 while Z24 preserves the upper byte");
            test.Equals(cpu.ReadVram(GS_PSM_CT32, 80 * 32, 3, 0, 0), 0x12345678u,
                "ZB_ONLY leaves color unchanged");
            if (!compare("Independent Z24 rounding and ZB_ONLY")) return;
            // Equal depth passes GEQUAL, but fails GREATER.
            for (uint32_t method : {2u, 3u})
            {
                context.test = uint64_t(method) << 17;
                cpu.WriteVram(GS_PSM_CT32, 80 * 32, 3, 0, 0, 0x12345678u);
                gpu.UploadVram(expected);
                test.IsTrue(gpu.DrawPrimitive(depthDraw), "Equal-depth comparison accepted");
                cpu.Submit(depthDraw);
                test.Equals(cpu.ReadVram(GS_PSM_CT32, 80 * 32, 3, 0, 0), method == 2 ? 0x3f794d21u : 0x12345678u,
                    "Equal depth distinguishes GEQUAL and GREATER");
                if (!compare("Independent equal depth")) return;
            }
            // Ordering when the same tile alternates writing and read-only Z,
            // and when the depth target changes between overlapping draws.
            context.scissor = {0, 63, 0, 63};
            depthDraw.vertices[1].x = 64; depthDraw.vertices[2].y = 64;
            for (uint32_t i = 0; i < 260; ++i)
            {
                context.zbuf.zbp = i < 129 ? 200 : 210;
                context.zbuf.zmask = i % 3 == 0;
                context.test = (i % 5 == 0 ? 1ull : 2ull) << 17;
                for (uint32_t j = 0; j < 3; ++j) depthDraw.vertices[j].z = 10000 + ((i * 71 + j * 503) % 3000);
                depthDraw.vertices[2].r = uint8_t(i * 13);
                test.IsTrue(gpu.DrawPrimitive(depthDraw), "Ordered depth draw accepted");
                cpu.Submit(depthDraw);
            }
            if (!compare("260 dependent depth operations and target changes")) return;
            state.prim.tme = state.prim.iip = state.prim.fge = state.prim.abe = true;
            state.prim.fst = false; state.linearFilter = true;
            state.textureWidth = state.textureHeight = 128;
            state.texa = {37, true, 193}; state.texclut = {};
            state.fogR = 31; state.fogG = 117; state.fogB = 211;
            context.alpha = 0x44; context.zbuf = {200, GS_PSM_Z32, false};
            context.tex0 = {};
            context.tex0.tbp0 = 8005; context.tex0.tbw = 4;
            context.tex0.cbp = 12005; context.tex0.cpsm = GS_PSM_CT16;
            context.tex0.csa = 31; context.tex0.tcc = 1;
            for (uint32_t i = 0; i < 24; ++i)
            {
                context.test = ((i % 3 == 0 ? 1ull : 2ull) << 17) | 1u | (5u << 1) |
                    (127u << 4) | (uint64_t(i & 3) << 12);
                context.tex0.psm = i % 3 == 0 ? GS_PSM_CT32 : i % 3 == 1 ? GS_PSM_T8 : GS_PSM_CT16S;
                context.tex0.tfx = uint8_t(i & 3);
                for (uint32_t j = 0; j < 3; ++j)
                {
                    auto &v = depthDraw.vertices[j];
                    v.z = 10000 + ((i * 197 + j * 503) % 3000);
                    v.q = j == 0 ? 0.5f : j == 1 ? 1.0f : 2.0f;
                    v.s = float(13 + j * 41) / 128 * v.q;
                    v.t = float(7 + j * 31) / 128 * v.q;
                    v.r = uint8_t(i * 13 + j * 71); v.g = uint8_t(i * 31 + j * 19);
                    v.b = uint8_t(i * 17 + j * 43); v.a = uint8_t(31 + j * 97);
                    v.fog = uint8_t(15 + j * 113);
                }
                test.IsTrue(gpu.DrawPrimitive(depthDraw), "Combined textured depth/fragment pipeline accepted");
                cpu.Submit(depthDraw);
            }
            if (!compare("Combined depth with palettes, STQ, fog, blending and alpha policies")) return;
            state.prim.tme = false;

            context.zbuf = {80, GS_PSM_Z32, false};
            test.IsFalse(gpu.DrawPrimitive(depthDraw), "Overlapping color/depth pages reject");
            context.zbuf = {200, GS_PSM_CT16, false};
            test.IsFalse(gpu.DrawPrimitive(depthDraw), "Invalid depth format rejects");
            context.zbuf.psm = GS_PSM_Z32;
            depthDraw.vertices[0].z = std::numeric_limits<double>::quiet_NaN();
            test.IsFalse(gpu.DrawPrimitive(depthDraw), "Nonfinite depth rejects");
            depthDraw.vertices[0].z = 0; depthDraw.vertices[1].z = 4294967295.0;
            test.IsFalse(gpu.DrawPrimitive(depthDraw), "Unsafe depth extrapolation rejects before conversion");
            for (auto &v : depthDraw.vertices) v.z = 100;
            state.prim.tme = true; state.prim.fst = true;
            state.textureWidth = state.textureHeight = 64;
            context.tex0 = {};
            context.tex0.psm = GS_PSM_CT32; context.tex0.tbp0 = 200 * 32; context.tex0.tbw = 3;
            test.IsFalse(gpu.DrawPrimitive(depthDraw), "Texture feedback through depth pages rejects");
            context.tex0.psm = GS_PSM_T8; context.tex0.tbp0 = 8005; context.tex0.cbp = 200 * 32;
            context.tex0.cpsm = GS_PSM_CT32; state.texclut = {};
            test.IsFalse(gpu.DrawPrimitive(depthDraw), "Palette feedback through depth pages rejects");
            if (!compare("Rejected depth hazards leave VRAM untouched")) return;
        }
    }

    // High indexed texture bits share Z24 pages without sharing written bits.
    // Exercise real depth writes, filtering, wrapped/unaligned sources and
    // mixed queued depth masks. Every byte is checked, not only visible color.
    if (gpu.SupportsDepth())
    {
        GSPrimitiveBatch high;
        high.vertexCount = 3;
        auto &s = high.state;
        auto &c = s.context;
        s.prim.type = GS_PRIM_TRIANGLE;
        s.prim.tme = s.prim.abe = true;
        s.textureWidth = 128; s.textureHeight = 64;
        c.frame = {56, 8, GS_PSM_CT24, 0};
        c.scissor = {0, 127, 0, 63};
        c.alpha = 0x44; c.clamp = 5;
        c.test = 2ull << 17; // GEQUAL, also keeps masked depth active.
        c.tex0.tbw = 2; c.tex0.cbp = 300 * 32;
        c.tex0.cpsm = GS_PSM_CT32; c.tex0.tcc = 1; c.tex0.tfx = 1;
        for (uint32_t i = 0; i < 256; ++i)
            cpu.WriteVram(GS_PSM_CT32, c.tex0.cbp, 1, i & 15, i >> 4,
                0x80000000u | (i * 37u & 255) | ((i * 71u & 255) << 8) | ((i * 19u & 255) << 16));
        high.vertices[0].x = 0.25f; high.vertices[0].y = 0.75f;
        high.vertices[1].x = 127.5f; high.vertices[1].y = 3.25f;
        high.vertices[2].x = 4.75f; high.vertices[2].y = 63.5f;
        for (uint32_t j = 0; j < 3; ++j)
        {
            auto &v = high.vertices[j];
            v.q = j == 0 ? 0.5f : j == 1 ? 1.0f : 2.0f;
            v.s = float(7 + j * 47) / 128 * v.q;
            v.t = float(3 + j * 19) / 64 * v.q;
            v.u = uint16_t((7 + j * 47) * 16); v.v = uint16_t((3 + j * 19) * 16);
            v.r = 128; v.g = 97; v.b = 63; v.a = 128;
        }
        for (uint32_t psm : {uint32_t(GS_PSM_T8H), uint32_t(GS_PSM_T4HL), uint32_t(GS_PSM_T4HH)})
            for (uint32_t base : {112u, 511u})
                for (uint32_t offset : {0u, 31u})
                    for (bool fixed : {false, true})
                    {
                        c.zbuf = {base, GS_PSM_Z24, false};
                        c.tex0.psm = uint8_t(psm); c.tex0.tbp0 = base * 32 + offset;
                        s.prim.fst = fixed; s.linearFilter = !fixed;
                        for (uint32_t y = 0; y < 64; ++y)
                            for (uint32_t x = 0; x < 128; ++x)
                                cpu.WriteVram(GS_PSM_Z32, base * 32, 8, x, y, ((x * 17 + y * 29) & 255) << 24);
                        gpu.UploadVram(expected);
                        for (uint32_t n = 0; n < 8; ++n)
                        {
                            c.zbuf.zmask = (n & 1) != 0;
                            c.frame.psm = n & 2 ? GS_PSM_CT32 : GS_PSM_CT24;
                            c.frame.fbmsk = n & 4 ? 0x7f000000u : 0;
                            for (uint32_t j = 0; j < 3; ++j) high.vertices[j].z = 1000 + n * 100 + j * 7;
                            if (n == 0 || n == 4)
                            {
                                auto prefix = high;
                                prefix.state.prim.tme = false;
                                // Different tiles start with different commands;
                                // a later texture read still shares their Z24 words.
                                prefix.vertices[1].x = 39;
                                prefix.vertices[2].y = 29;
                                test.IsTrue(gpu.DrawPrimitive(prefix), "Untextured Z24 prefix accepted");
                                cpu.Submit(prefix);
                            }
                            test.IsTrue(gpu.DrawPrimitive(high, true), "Z24/high-index validation accepts independent bits");
                            test.IsTrue(gpu.DrawPrimitive(high), "Z24/high-index draw stays on GPU");
                            cpu.Submit(high);
                        }
                        if (!compare("Z24/high-index shared pages psm=" + std::to_string(psm) +
                            " base=" + std::to_string(base) + " offset=" + std::to_string(offset))) return;
                        const auto saved = high;
                        c.zbuf.zmask = false;
                        for (uint8_t depthPsm : {uint8_t(GS_PSM_Z32), uint8_t(GS_PSM_Z16), uint8_t(GS_PSM_Z16S)})
                        {
                            c.zbuf.psm = depthPsm;
                            test.IsFalse(gpu.DrawPrimitive(high), "Writable high depth bits still reject indexed feedback");
                        }
                        high = saved; c.tex0.psm = GS_PSM_CT32;
                        test.IsFalse(gpu.DrawPrimitive(high), "Z24 still conflicts with full-word texture reads");
                        high = saved; c.tex0.cbp = base * 32;
                        test.IsFalse(gpu.DrawPrimitive(high), "Z24 still conflicts with full-color palette reads");
                        high = saved; c.tex0.tbp0 = c.frame.fbp * 32;
                        test.IsFalse(gpu.DrawPrimitive(high), "Framebuffer feedback is not relaxed by the Z24 rule");
                        high = saved;
                        if (!compare("Rejected bit-plane hazards do not alter VRAM")) return;
                        // A preceding Z32 draw CAN change the index byte; the
                        // depth-format change must flush it before sampling.
                        auto writeHigh = high;
                        writeHigh.state.prim.tme = false;
                        writeHigh.state.context.zbuf.psm = GS_PSM_Z32;
                        writeHigh.state.context.zbuf.zmask = false;
                        writeHigh.state.context.test = 1ull << 17;
                        for (auto &v : writeHigh.vertices) v.z = 0x94000500u;
                        test.IsTrue(gpu.DrawPrimitive(writeHigh), "Z32 producer accepted"); cpu.Submit(writeHigh);
                        test.IsTrue(gpu.DrawPrimitive(high), "Z24 consumer follows Z32 producer"); cpu.Submit(high);
                        if (!compare("Depth format transition preserves indexed texture ordering")) return;
                    }
    }

    // Palette invariance can make T8H bit31 framebuffer writes unobservable.
    // Keep the proof dynamic and test bit-sensitive palettes/masks separately.
    {
        GSPrimitiveBatch f;
        f.vertexCount = 3; auto &s = f.state; auto &c = s.context;
        s.prim.type = GS_PRIM_TRIANGLE; s.prim.tme = s.prim.abe = true;
        s.textureWidth = s.textureHeight = 64;
        c.frame = {80, 3, GS_PSM_CT32, 0x7f000000u}; c.scissor = {0, 63, 0, 63};
        c.zbuf = {200, GS_PSM_Z24, true}; c.test = 1ull << 17; c.alpha = 0x46; c.clamp = 5;
        c.tex0.tbp0 = 80 * 32; c.tex0.tbw = 3; c.tex0.psm = GS_PSM_T8H;
        c.tex0.cbp = 300 * 32; c.tex0.cpsm = GS_PSM_CT32; c.tex0.tcc = 1;
        for (uint32_t i = 0; i < 256; ++i)
            cpu.WriteVram(GS_PSM_CT32, c.tex0.cbp, 1, i & 15, i >> 4, (i & 64) ? 0x80808080u : 0u);
        gpu.UploadVram(expected);
        f.vertices[0].x = 0.25f; f.vertices[0].y = 0.75f;
        f.vertices[1].x = 63.75f; f.vertices[1].y = 2.25f;
        f.vertices[2].x = 4.5f; f.vertices[2].y = 63.75f;
        for (uint32_t j = 0; j < 3; ++j)
        {
            auto &v = f.vertices[j]; v.q = 0.5f + j * 0.75f;
            v.s = (0.031f + j * 0.43f) * v.q; v.t = (0.013f + j * 0.33f) * v.q;
            v.u = uint16_t((3 + j * 27) * 16); v.v = uint16_t((1 + j * 19) * 16);
            v.r = 63; v.g = 97; v.b = 128; v.a = 128; v.z = 1200 + j * 97;
        }
        test.IsFalse(gpu.DrawPrimitive(f), "No host palette evidence retains feedback fallback");
        for (uint32_t i = 0; i < 260; ++i)
        {
            s.prim.fst = (i & 1) != 0; s.linearFilter = (i & 2) != 0;
            c.tex0.csa = uint8_t(i % 16); c.tex0.tfx = uint8_t(i % 4);
            c.fba = (i & 4) != 0; c.frame.fbmsk = 0x7f000000u | (i & 8 ? 0xffu : 0u);
            if (i % 17 == 0)
            {
                auto before = f; before.state.prim.tme = false;
                before.state.context.frame.fbmsk = 0; // Must end the protected-bit batch.
                before.vertices[2].a = uint8_t(i * 13);
                test.IsTrue(gpu.DrawPrimitive(before), "Changing the framebuffer write mask flushes prior proof batch");
                cpu.Submit(before);
            }
            test.IsTrue(gpu.DrawPrimitive(f, true, nullptr, expected), "Invariant RGBA pairs validate GPU feedback");
            test.IsTrue(gpu.DrawPrimitive(f, false, nullptr, expected), "Invariant T8H feedback accepted"); cpu.Submit(f);
            // A disjoint T8H draw can use bit7-sensitive palette entries. The
            // batch atomic flag must not propagate the per-draw index mask.
            auto other = f; other.state.context.tex0.tbp0 = 350 * 32;
            other.state.context.tex0.cbp = 400 * 32;
            test.IsTrue(gpu.DrawPrimitive(other), "Unrelated T8H palette shares batch without index masking"); cpu.Submit(other);
        }
        if (!compare("260 invariant-feedback draws with CSA/filter/blend/mask transitions")) return;
        const auto saved = f;
        c.frame.fbmsk &= ~(1u << 30);
        test.IsFalse(gpu.DrawPrimitive(f, false, nullptr, expected), "Writable relevant index bit remains feedback");
        f = saved; c.tex0.cbp = c.frame.fbp * 32;
        test.IsFalse(gpu.DrawPrimitive(f, false, nullptr, expected), "Palette itself cannot overlap framebuffer writes");
        f = saved; c.tex0.csm = 1;
        test.IsFalse(gpu.DrawPrimitive(f, false, nullptr, expected), "Unproven palette layout retains fallback");
        f = saved;
        cpu.WriteVram(GS_PSM_CT32, c.tex0.cbp, 1, 0, 8, 0x12345678u);
        gpu.UploadVram(expected);
        test.IsFalse(gpu.DrawPrimitive(f, false, nullptr, expected), "One changed RGBA pair revokes the invariant");
        if (!compare("Rejected feedback proofs leave VRAM untouched")) return;
    }

    // Indexed formats must resolve colors before filtering, respecting CSA,
    // CSM1 bit swaps, CSM2 TEXCLUT coordinates, TEXA and wrapped block storage.
    {
        GSPrimitiveBatch indexed = batch;
        auto &state = indexed.state;
        auto &context = state.context;
        auto &texture = context.tex0;
        context.frame = {80, 3, GS_PSM_CT32, 0};
        context.scissor = {0, 31, 0, 31};
        context.xyoffset = {};
        context.fba = 0;
        state.textureWidth = state.textureHeight = 256;
        state.prim.tme = true;
        texture.tbp0 = 8005; texture.tbw = 5;
        texture.cbp = 12005; texture.tfx = 1; texture.tcc = 1;
        state.texclut = {3, 47, 29};
        state.texa = {37, true, 193};
        indexed.vertices[0].x = -0.25f; indexed.vertices[0].y = 0.25f;
        indexed.vertices[1].x = 32.5f; indexed.vertices[1].y = 3.25f;
        indexed.vertices[2].x = 5.75f; indexed.vertices[2].y = 31.5f;
        indexed.vertices[0].u = 13; indexed.vertices[0].v = 25;
        indexed.vertices[1].u = 5101; indexed.vertices[1].v = 91;
        indexed.vertices[2].u = 99; indexed.vertices[2].v = 5077;
        indexed.vertices[0].q = 0.5f; indexed.vertices[1].q = 2; indexed.vertices[2].q = 1;
        for (auto &v : indexed.vertices)
        {
            v.s = float(v.u) / (16 * 256) * v.q;
            v.t = float(v.v) / (16 * 256) * v.q;
        }
        for (uint32_t storage : {uint32_t(GS_PSM_T8), uint32_t(GS_PSM_T4), uint32_t(GS_PSM_T8H),
            uint32_t(GS_PSM_T4HL), uint32_t(GS_PSM_T4HH), uint32_t(GS_PSM_CT16), uint32_t(GS_PSM_CT16S)})
        {
            const bool direct = storage == GS_PSM_CT16 || storage == GS_PSM_CT16S;
            texture.psm = uint8_t(storage);
            for (uint32_t y = 0; y < 320; ++y)
                for (uint32_t x = 0; x < 320; ++x)
                {
                    uint32_t raw = (x * 13 + y * 31 + (x >> 4) * 7) & (direct ? 65535u : 255u);
                    if ((x + y) % 11 == 0) raw = 0;
                    cpu.WriteVram(texture.psm, texture.tbp0, texture.tbw, x, y, raw);
                }
            for (uint32_t palettePsm : {uint32_t(GS_PSM_CT32), uint32_t(GS_PSM_CT24),
                uint32_t(GS_PSM_CT16), uint32_t(GS_PSM_CT16S)})
            {
                if (direct && palettePsm != GS_PSM_CT32) continue;
                texture.cpsm = uint8_t(palettePsm);
                for (uint32_t i = 0; i < 512; ++i)
                {
                    const uint32_t raw = i % 11 == 0 ? 0 :
                        (palettePsm == GS_PSM_CT16 || palettePsm == GS_PSM_CT16S) ?
                            ((i * 71) & 32767) | ((i & 1) << 15) :
                            ((i * 17) & 255) | (((i * 29) & 255) << 8) |
                            (((i * 43) & 255) << 16) | (((i * 59) & 255) << 24);
                    cpu.WriteVram(texture.cpsm, texture.cbp, state.texclut.cbw,
                        state.texclut.cou + (i & 15), state.texclut.cov + (i >> 4), raw);
                }
                gpu.UploadVram(expected);
                for (uint32_t csm = 0; csm < 2; ++csm)
                    for (uint32_t bank : {0u, 15u, 31u})
                        for (uint32_t filtering = 0; filtering < 2; ++filtering)
                        {
                            texture.csm = uint8_t(csm); texture.csa = uint8_t(bank);
                            state.linearFilter = filtering != 0;
                            state.prim.fst = ((bank + csm) & 1) != 0;
                            state.texa.aem = ((bank + filtering) & 1) != 0;
                            const uint64_t mode = (csm * 2 + filtering);
                            context.clamp = mode | (((mode + 1) & 3) << 2) |
                                (127ull << 4) | (299ull << 14) | (63ull << 24) | (301ull << 34);
                            test.IsTrue(gpu.DrawPrimitive(indexed), "Indexed/direct16 GPU triangle accepted");
                            cpu.Submit(indexed);
                            if (!compare("Palette storage=" + std::to_string(storage) + " cpsm=" +
                                std::to_string(palettePsm) + " csm=" + std::to_string(csm) +
                                " bank=" + std::to_string(bank) + " filter=" + std::to_string(filtering))) return;
                        }
            }
        }
        // Known CSM1 T4 index8 swaps into entry16, not entry8. This also
        // checks that a 16-bit palette's high alpha bit chooses TEXA.TA1.
        texture.psm = GS_PSM_T4; texture.cpsm = GS_PSM_CT16;
        texture.csm = 0; texture.csa = 0;
        state.texclut = {};
        state.prim.fst = true; state.linearFilter = false;
        context.clamp = 0; context.scissor = {0, 0, 0, 0};
        indexed.vertices = {};
        indexed.vertices[1].x = 2; indexed.vertices[2].y = 2;
        cpu.WriteVram(GS_PSM_T4, texture.tbp0, texture.tbw, 0, 0, 8);
        cpu.WriteVram(GS_PSM_CT16, texture.cbp, 1, 0, 1, 0x801f);
        cpu.WriteVram(GS_PSM_CT16, texture.cbp, 1, 8, 0, 0x03e0);
        gpu.UploadVram(expected);
        test.IsTrue(gpu.DrawPrimitive(indexed), "Known CSM1 palette draw accepted");
        cpu.Submit(indexed);
        test.Equals(cpu.ReadVram(GS_PSM_CT32, 80 * 32, 3, 0, 0), 0xc10000f8u,
            "CSM1 index8 reads entry16 red31 and TA1=193");
        if (!compare("Independent CSM1/16-bit TEXA result")) return;
        // Storage wrap at 4 MiB must also apply to indices and palette words.
        texture.tbp0 = 16383; texture.cbp = 16381;
        state.texclut = {1, 47, 29};
        context.scissor = {0, 31, 0, 31};
        indexed.vertices[1].x = 32; indexed.vertices[2].y = 32;
        for (auto &v : indexed.vertices) { v.u = 2017; v.v = 2041; }
        gpu.UploadVram(expected);
        test.IsTrue(gpu.DrawPrimitive(indexed), "Wrapped indexed texture/palette accepted");
        cpu.Submit(indexed);
        if (!compare("Index and palette VRAM wrap")) return;
        // Detect feedback through the palette as well as through index storage.
        texture.tbp0 = 8005; texture.cbp = context.frame.fbp * 32;
        texture.cpsm = GS_PSM_CT32; state.texclut = {};
        test.IsFalse(gpu.DrawPrimitive(indexed), "Palette framebuffer feedback rejects before mutation");
        texture.cbp = 12005; texture.cpsm = GS_PSM_Z16;
        test.IsFalse(gpu.DrawPrimitive(indexed), "Unsupported CLUT format rejects before mutation");
        if (!compare("Rejected palette hazards leave VRAM untouched")) return;
        texture.cpsm = GS_PSM_CT32; texture.cbp = 12000;
        GSContext paletteTarget = context;
        paletteTarget.frame = {375, 1, GS_PSM_CT32, 0};
        paletteTarget.scissor = {0, 63, 0, 31};
        cpu.ClearFramebuffer(paletteTarget, 0x91735231u);
        gpu.ClearFramebuffer(paletteTarget, 0x91735231u);
        test.IsTrue(gpu.DrawPrimitive(indexed), "Queued render target reused as a palette");
        cpu.Submit(indexed);
        if (!compare("Palette sees preceding render-target writes")) return;
        texture.cbp = context.frame.fbp * 32 - 1; // Unaligned previous page spills into target.
        test.IsFalse(gpu.DrawPrimitive(indexed), "Unaligned palette spill into framebuffer rejects");
        if (!compare("Rejected palette spill leaves VRAM untouched")) return;
    }

    // The shared fragment pipeline must preserve blend/alpha ordering and
    // per-vertex interpolation on every API, including overlapping commands.
    {
        GSPrimitiveBatch fragment = batch;
        auto &state = fragment.state;
        auto &context = state.context;
        context.frame = {80, 3, GS_PSM_CT32, 0};
        context.scissor = {0, 31, 0, 31};
        context.test = 1u << 17;
        context.fba = 0;
        state.prim.tme = false;
        fragment.vertices[0].x = -0.25f; fragment.vertices[0].y = 0.25f;
        fragment.vertices[1].x = 32.5f; fragment.vertices[1].y = 3.25f;
        fragment.vertices[2].x = 5.75f; fragment.vertices[2].y = 31.5f;
        auto background = [&](uint32_t value)
        {
            // Seed all four destination bytes independently of the draw's
            // FBA, FBMSK and CT24 settings, especially for alpha-bit tests.
            GSContext clearContext = context;
            clearContext.frame.psm = GS_PSM_CT32;
            clearContext.frame.fbmsk = 0;
            clearContext.fba = 0;
            cpu.ClearFramebuffer(clearContext, value);
            test.IsTrue(gpu.ClearFramebuffer(clearContext, value), "Fragment background clear accepted");
        };
        auto submit = [&]()
        {
            test.IsTrue(gpu.DrawPrimitive(fragment), "Fragment pipeline triangle accepted");
            cpu.Submit(fragment);
        };
        for (uint32_t framePsm : {uint32_t(GS_PSM_CT32), uint32_t(GS_PSM_CT24)})
            for (uint32_t method = 0; method < 8; ++method)
                for (uint32_t failure = 0; failure < 4; ++failure)
                    for (uint32_t alpha : {127u, 128u, 129u})
                    {
                        context.frame.psm = uint8_t(framePsm);
                        context.test = (1u << 17) | 1u | (method << 1) | (128u << 4) | (failure << 12);
                        context.fba = 1;
                        for (auto &v : fragment.vertices) { v.r = 230; v.g = 40; v.b = 90; v.a = uint8_t(alpha); }
                        background(0x2560b0e0u);
                        submit();
                        if (!compare("Alpha test psm=" + std::to_string(framePsm) + " method=" +
                            std::to_string(method) + " failure=" + std::to_string(failure) +
                            " alpha=" + std::to_string(alpha))) return;
                    }
        context.test = 1u << 17;
        context.fba = 0;
        state.prim.abe = true;
        // Every ALPHA selector combination. Negative subtraction must be
        // arithmetic-shifted before saturation; FIX includes values above 128.
        for (uint32_t selectors = 0; selectors < 256; ++selectors)
        {
            context.frame.psm = selectors & 1 ? GS_PSM_CT24 : GS_PSM_CT32;
            context.frame.fbmsk = selectors & 2 ? 0x00f00ff0u : 0;
            context.alpha = selectors | (uint64_t((selectors * 37) & 255) << 32);
            state.pabe = (selectors & 4) != 0;
            for (auto &v : fragment.vertices) v.a = selectors & 8 ? 127 : 201;
            background(0xa560b0e0u);
            submit();
            if (!compare("Blend selectors=" + std::to_string(selectors))) return;
        }
        // Destination-alpha tests use the original alpha bit (before FBA),
        // and always pass on CT24 even if its preserved fourth byte disagrees.
        context.frame.fbmsk = 0;
        state.prim.abe = false;
        for (uint32_t psm : {uint32_t(GS_PSM_CT32), uint32_t(GS_PSM_CT24)})
            for (uint32_t datm = 0; datm < 2; ++datm)
                for (uint32_t high = 0; high < 2; ++high)
                {
                    context.frame.psm = uint8_t(psm);
                    context.test = (1u << 17) | (1u << 14) | (datm << 15);
                    context.fba = 1;
                    background((high << 31) | 0x12654321u);
                    submit();
                    if (!compare("Destination alpha psm=" + std::to_string(psm) +
                        " match=" + std::to_string(datm) + " bit=" + std::to_string(high))) return;
                }
        context.test = 1u << 17;
        context.fba = 0;
        context.frame.psm = GS_PSM_CT32;
        state.fogR = 17; state.fogG = 101; state.fogB = 239;
        for (uint32_t variant = 0; variant < 16; ++variant)
        {
            state.prim.iip = (variant & 1) != 0;
            state.prim.fge = (variant & 2) != 0;
            state.prim.tme = (variant & 4) != 0;
            state.prim.abe = (variant & 8) != 0;
            state.pabe = true;
            context.alpha = 0x44; // (source - destination) * sourceAlpha / 128 + destination.
            context.tex0.tfx = uint8_t((variant >> 1) & 3);
            for (uint32_t j = 0; j < 3; ++j)
            {
                auto &v = fragment.vertices[j];
                v.r = uint8_t(j * 97); v.g = uint8_t(240 - j * 69);
                v.b = uint8_t(20 + j * 51); v.a = uint8_t(15 + j * 113);
                v.fog = uint8_t(j * 127);
            }
            background(0x60403020);
            submit();
            if (!compare("Gouraud/fog/texture/blend variant=" + std::to_string(variant))) return;
            std::swap(fragment.vertices[0], fragment.vertices[1]);
        }
        // Independent single-pixel blend oracle: (20-200)*64/128+200=110.
        state.prim.iip = state.prim.fge = state.prim.tme = false;
        state.prim.abe = true;
        state.pabe = false;
        context.scissor = {0, 0, 0, 0};
        context.alpha = 0x44;
        fragment.vertices = {};
        fragment.vertices[1].x = 2; fragment.vertices[2].y = 2;
        for (auto &v : fragment.vertices) { v.r = 20; v.g = 20; v.b = 20; v.a = 64; }
        background(0x25c8c8c8u);
        submit();
        test.Equals(cpu.ReadVram(GS_PSM_CT32, 80 * 32, 3, 0, 0), 0x406e6e6eu,
            "Known signed blend result is RGB110 and source alpha64");
        if (!compare("Independent signed blend result")) return;
        // RGB_ONLY must preserve the old alpha even when FBA is set, but
        // blending must still use source alpha, not the preserved destination.
        context.test = (1u << 17) | 1u | (3u << 12); // NEVER + RGB_ONLY.
        context.fba = 1;
        background(0x25c8c8c8u);
        submit();
        test.Equals(cpu.ReadVram(GS_PSM_CT32, 80 * 32, 3, 0, 0), 0x256e6e6eu,
            "RGB_ONLY preserves alpha before FBA and uses source blend factor");
        if (!compare("Independent RGB_ONLY/FBA ordering")) return;
        context.test = 1u << 17;
        context.fba = 0;
        // A long dependency chain crosses the 128-command limit: each blend
        // must observe the preceding draw, including draws in the same tile.
        context.scissor = {0, 31, 0, 31};
        fragment.vertices[1].x = 32; fragment.vertices[2].y = 32;
        background(0x25402010u);
        for (uint32_t i = 0; i < 260; ++i)
        {
            context.alpha = 0x44 | (uint64_t(i & 255) << 32);
            for (auto &v : fragment.vertices)
            {
                v.r = uint8_t(i * 37); v.g = uint8_t(i * 59); v.b = uint8_t(i * 11); v.a = 31;
            }
            submit();
        }
        if (!compare("260 dependent blends across queue boundaries")) return;
    }

    if (api == GSDiligentDevice::Api::D3D11 && std::getenv("PS2_GPU_FRAGMENT_BENCHMARK"))
    {
        constexpr uint32_t count = 2048;
        for (uint32_t workload = 0; workload < 3; ++workload)
        {
            GSPrimitiveBatch draw = batch;
            auto &state = draw.state;
            auto &context = state.context;
            context.frame = {80, 8, GS_PSM_CT32, 0};
            context.scissor = {0, 511, 0, 255};
            context.xyoffset = {};
            context.test = (1u << 17) | 1u | (5u << 1) | (16u << 4) | (3u << 12);
            context.alpha = 0x44; context.fba = 0; context.clamp = 0;
            context.tex0 = {};
            context.tex0.psm = workload == 1 ? GS_PSM_T8 : GS_PSM_CT32;
            context.tex0.tbp0 = 8005; context.tex0.tbw = 4;
            context.tex0.cbp = 12005; context.tex0.cpsm = GS_PSM_CT16;
            context.tex0.csa = 31; context.tex0.tfx = 0; context.tex0.tcc = 1;
            state.textureWidth = state.textureHeight = 128;
            state.texclut = {1, 0, 0}; state.texa = {63, true, 193};
            state.prim.tme = workload != 2;
            state.prim.fst = false; state.prim.iip = true;
            state.prim.fge = true; state.prim.abe = true;
            state.pabe = false; state.linearFilter = true;
            state.fogR = 31; state.fogG = 113; state.fogB = 207;
            const std::vector<uint8_t> initial = expected;
            auto at = [&](uint32_t i)
            {
                GSPrimitiveBatch out = draw;
                const float x = float((i * 17) % 400), y = float((i * 11) % 184);
                out.vertices[0].x = x; out.vertices[0].y = y;
                out.vertices[1].x = x + 96; out.vertices[1].y = y + 1;
                out.vertices[2].x = x + 3; out.vertices[2].y = y + 64;
                for (uint32_t j = 0; j < 3; ++j)
                {
                    auto &v = out.vertices[j];
                    v.r = uint8_t(i * 11 + j * 97); v.g = uint8_t(i * 17 + j * 61);
                    v.b = uint8_t(i * 31 + j * 43); v.a = uint8_t(63 + j * 71);
                    v.fog = uint8_t(31 + j * 97); v.q = j == 0 ? 0.5f : j == 1 ? 2.0f : 1.0f;
                    v.s = float((i * 7 + j * 57) % 128) / 128 * v.q;
                    v.t = float((i * 13 + j * 31) % 128) / 128 * v.q;
                }
                return out;
            };
            for (uint32_t i = 0; i < count; ++i) cpu.Submit(at(i));
            for (uint32_t run = 0; run < 4; ++run)
            {
                gpu.UploadVram(initial); gpu.DownloadVram(actual);
                const auto start = std::chrono::steady_clock::now();
                for (uint32_t i = 0; i < count; ++i)
                    if (!gpu.DrawPrimitive(at(i))) { test.Fail("Fragment benchmark rejected"); return; }
                const auto submitted = std::chrono::steady_clock::now();
                gpu.DownloadVram(actual);
                const double total = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
                const double submit = std::chrono::duration<double, std::milli>(submitted - start).count();
                test.IsTrue(actual == expected, "Timed fragment pipeline must exactly match CPU VRAM");
                std::cout << "Fragment benchmark workload=" << workload << " run=" << run
                    << " draws=" << count << " ms=" << total << " submit_ms=" << submit
                    << " completion_readback_ms=" << total - submit << '\n';
            }
        }
    }

    // Sprites use integer rectangle coverage, terminal color/Z/fog, and
    // different UV interpolation from triangles. Compare every VRAM byte.
    {
        GSPrimitiveBatch sprite;
        sprite.vertexCount = 2; sprite.state.prim.type = GS_PRIM_SPRITE;
        auto &state = sprite.state; auto &c = state.context;
        c.frame = {5, 3, GS_PSM_CT32, 0}; c.scissor = {7, 151, 3, 95};
        c.zbuf = {224, GS_PSM_Z32, true}; c.test = 3ull << 16;
        c.tex0.tbp0 = 12288; c.tex0.tbw = 1; c.tex0.psm = GS_PSM_CT32;
        c.tex0.tcc = 1; c.tex0.tfx = 0; state.textureWidth = state.textureHeight = 32;
        for (uint32_t y = 0; y < 32; ++y) for (uint32_t x = 0; x < 32; ++x)
            cpu.WriteVram(GS_PSM_CT32, 12288, 1, x, y,
                ((x * 7 + y * 3) & 255) | (((x * 3 + y * 11) & 255) << 8) |
                (((x * 17 + y) & 255) << 16) | (((x + y) & 1 ? 128u : 64u) << 24));
        gpu.UploadVram(expected);
        for (uint32_t i = 0; i < 192; ++i)
        {
            c.frame.psm = i & 1 ? GS_PSM_CT24 : GS_PSM_CT32;
            c.frame.fbmsk = i % 7 == 0 ? 0xff00f00fu : 0;
            c.fba = (i >> 1) & 1;
            c.alpha = (i & 3) | (((i >> 2) & 3) << 2) | (((i >> 4) & 3) << 4) | (1u << 6) | (63ull << 32);
            c.test = (3ull << 16) | ((i % 3 == 0) ? 1u | (5u << 1) | (96u << 4) | (((i >> 1) & 3) << 12) : 0u);
            c.clamp = uint64_t(i & 3) | (uint64_t((i >> 2) & 3) << 2) | (3ull << 4) | (23ull << 14) | (3ull << 24) | (23ull << 34);
            state.prim.tme = i % 3 != 0;
            state.prim.fst = (i & 4) != 0; state.linearFilter = (i & 8) != 0;
            state.prim.abe = (i & 16) != 0; state.prim.fge = (i & 32) != 0;
            state.prim.iip = true; // Sprites must still use the terminal vertex.
            state.fogR = 71; state.fogG = 31; state.fogB = 161;
            sprite.vertices[0].x = float(int(i % 19) - 8) + 0.75f;
            sprite.vertices[0].y = float(int(i % 17) - 5) + 0.25f;
            sprite.vertices[1].x = 29.25f + float(i % 97);
            sprite.vertices[1].y = 18.75f + float(i % 59);
            if (i % 11 == 0) sprite.vertices[1].x = sprite.vertices[0].x;
            if (i % 13 == 0) std::swap(sprite.vertices[0].y, sprite.vertices[1].y);
            for (unsigned j = 0; j < 2; ++j)
            {
                auto &v = sprite.vertices[j];
                v.r = uint8_t(37 + i * 5 + j * 19); v.g = 97; v.b = uint8_t(211 - i); v.a = uint8_t(64 + j * 64);
                v.fog = uint8_t(i + j * 31); v.z = 100.75 + j * 200;
                v.u = uint16_t(j ? 527 + i : i); v.v = uint16_t(j ? 489 + i : i * 2);
                v.s = j ? 0.973f : -0.137f; v.t = j ? 0.867f : 0.013f;
                v.q = i & 64 ? -1.37f : 1.37f;
            }
            cpu.Submit(sprite);
            test.IsTrue(gpu.DrawPrimitive(sprite), "Supported sprite accepted");
            if (!compare("Sprite coverage/filter/blend/fog case=" + std::to_string(i))) return;
        }
        if (gpu.SupportsDepth())
        {
            for (uint32_t format : {GS_PSM_CT16, GS_PSM_CT16S, GS_PSM_T8, GS_PSM_T4, GS_PSM_T8H, GS_PSM_T4HL, GS_PSM_T4HH})
                for (uint32_t variant = 0; variant < 4; ++variant)
                {
                    state.prim.tme = true; state.prim.fst = (variant & 1) != 0; state.linearFilter = (variant & 2) != 0;
                    c.tex0.psm = uint8_t(format); c.tex0.cbp = 8192;
                    c.tex0.cpsm = variant & 1 ? GS_PSM_CT16 : GS_PSM_CT32;
                    c.tex0.csa = variant * 7; c.tex0.csm = variant & 1;
                    state.texclut = {1, 4, 3}; state.texa = {35, false, 181};
                    cpu.Submit(sprite);
                    test.IsTrue(gpu.DrawPrimitive(sprite), "Indexed/direct16 textured sprite accepted");
                    if (!compare("Sprite indexed/direct16 filter case")) return;
                }
            state.prim.tme = false; state.prim.abe = false; state.prim.fge = false;
            c.frame = {5, 3, GS_PSM_CT32, 0}; c.fba = 0;
            sprite.vertices[0].x = 12; sprite.vertices[0].y = 10;
            sprite.vertices[1].x = 15; sprite.vertices[1].y = 13;
            for (uint32_t format : {GS_PSM_Z32, GS_PSM_Z24, GS_PSM_Z16, GS_PSM_Z16S})
                for (uint32_t method : {1u, 2u, 3u})
                {
                    c.zbuf = {224, uint8_t(format), false}; c.test = uint64_t(method) << 17;
                    for (uint32_t y = 10; y < 13; ++y) for (uint32_t x = 12; x < 15; ++x)
                        cpu.WriteVram(format, 224 * 32, 3, x, y, 300);
                    gpu.UploadVram(expected);
                    sprite.vertices[1].z = 300.75; // Sprite truncates to300; triangle rounds to301.
                    cpu.Submit(sprite);
                    test.IsTrue(gpu.DrawPrimitive(sprite), "Depth-tested sprite accepted");
                    if (!compare("Sprite constant depth format/method")) return;
                }
        }
        state.prim.tme = true; c.tex0.tbp0 = c.frame.fbp * 32; c.zbuf.zmask = true;
        test.IsFalse(gpu.DrawPrimitive(sprite), "Self-texturing sprite retains CPU fallback");
    }

    // Adjacent render targets can share the nominal texture's page range while
    // the sprite actually samples only the preceding rows. A zero-weight
    // bilinear neighbor must not force feedback or change the rendered bytes.
    {
        GSPrimitiveBatch copy{};
        copy.vertexCount=2; copy.state.prim.type=GS_PRIM_SPRITE;
        auto &s=copy.state; auto &c=s.context;
        s.prim.tme=s.prim.abe=true; s.textureWidth=512; s.textureHeight=256;
        c.frame={56,8,GS_PSM_CT32,0xff000000}; c.scissor={0,511,0,223};
        c.xyoffset={28672,30976}; c.zbuf={112,GS_PSM_Z24,true};
        c.test=1ull<<17; c.alpha=0x44; c.clamp=5;
        c.tex0.tbp0=0; c.tex0.tbw=8; c.tex0.psm=GS_PSM_CT32; c.tex0.tfx=1;
        copy.vertices[0].x=1792.75f; copy.vertices[0].y=1936.6875f;
        copy.vertices[1].x=2304.75f; copy.vertices[1].y=2160.6875f;
        copy.vertices[1].r=copy.vertices[1].g=copy.vertices[1].b=128;
        copy.vertices[1].a=96; copy.vertices[1].z=100;
        for (uint32_t y=0;y<224;++y) for (uint32_t x=0;x<512;++x)
            cpu.WriteVram(GS_PSM_CT32,0,8,x,y,0x80000000u | ((x*17+y*29)&0xffffffu));
        gpu.UploadVram(expected);
        for (unsigned variant=0;variant<16;++variant)
        {
            s.prim.fst=(variant&1)!=0; s.linearFilter=(variant&2)!=0;
            const bool reversed=(variant&4)!=0;
            c.clamp=(variant&8) ? 0 : 5;
            for (unsigned j=0;j<2;++j)
            {
                const bool end=(j!=0)!=reversed;
                auto &v=copy.vertices[j]; v.q=2;
                v.s=end ? 2.0f : 0.0f; v.t=end ? 1.75f : 0.0f;
                v.u=end ? 8192 : 0; v.v=end ? 3584 : 0;
            }
            test.IsTrue(gpu.DrawPrimitive(copy,true),"Adjacent target sprite validates without nominal-texture false hazard");
            test.IsTrue(gpu.DrawPrimitive(copy),"Adjacent target sprite accepted");
            cpu.Submit(copy);
            if (!compare("Adjacent target exact filtered copy variant="+std::to_string(variant))) return;
        }
        s.prim.fst=false; s.linearFilter=true; c.clamp=5;
        copy.vertices[0].s=copy.vertices[0].t=0; copy.vertices[0].q=1;
        copy.vertices[1].s=1; copy.vertices[1].q=1;
        copy.vertices[1].t=(224.0f+1.0f/1024)/256;
        test.IsFalse(gpu.DrawPrimitive(copy),"Nonzero bilinear neighbor in destination retains fallback");
        copy.vertices[1].t=0.875f; c.frame.fbp=0;
        test.IsFalse(gpu.DrawPrimitive(copy),"Actual self-texturing still rejects");
        c.frame.fbp=56; c.clamp=0; copy.vertices[0].t=-1.0f/256;
        test.IsFalse(gpu.DrawPrimitive(copy),"Repeat crossing retains conservative fallback");
        copy.vertices[0].t=0; c.clamp=5;
        if (gpu.SupportsDepth())
        {
            c.zbuf={0,GS_PSM_Z32,false};
            test.IsFalse(gpu.DrawPrimitive(copy),"Refined source still checks depth feedback");
        }
        if (!compare("Rejected refined sprite hazards leave all VRAM unchanged")) return;
    }

    // Optional bounded benchmark, using the SAME device, shader and draw stream.
    // It measures synthetic raster/submit work, never claims game FPS.
    if (api == GSDiligentDevice::Api::D3D11 && std::getenv("PS2_GPU_BENCHMARK"))
    {
        constexpr uint32_t draws = 4096;
        const std::vector<uint8_t> initial = expected;
        const GSPrimitiveBatch prototype = batch;
        auto drawAt = [&](uint32_t i)
        {
            GSPrimitiveBatch draw = prototype;
            const float x = float(8 + (i * 17) % 112), y = float(8 + (i * 11) % 64);
            draw.vertices[0].x = x; draw.vertices[0].y = y;
            draw.vertices[1].x = x + 20; draw.vertices[1].y = y + 1;
            draw.vertices[2].x = x + 3; draw.vertices[2].y = y + 12;
            draw.state.context.tex0.tfx = uint8_t(i & 3);
            draw.vertices[2].r = uint8_t(i * 11); draw.vertices[2].g = uint8_t(i * 17);
            return draw;
        };
        const auto cpuStart = std::chrono::steady_clock::now();
        for (uint32_t i = 0; i < draws; ++i) cpu.Submit(drawAt(i));
        const double cpuMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - cpuStart).count();
        std::cout << "GPU benchmark CPU reference ms=" << cpuMs << '\n';
        for (bool immediate : {false, true, true, false})
        {
            gpu.UploadVram(initial);
            gpu.DownloadVram(actual); // Settle upload outside the timed region.
            const auto before = gpu.GetBatchStats();
            const auto start = std::chrono::steady_clock::now();
            for (uint32_t i = 0; i < draws; ++i)
            {
                if (!gpu.DrawPrimitive(drawAt(i))) { test.Fail("Benchmark draw rejected"); return; }
                if (immediate) gpu.Flush();
            }
            const auto submitted = std::chrono::steady_clock::now();
            gpu.DownloadVram(actual); // Includes GPU completion and full readback.
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            const double submitMs = std::chrono::duration<double, std::milli>(submitted - start).count();
            test.IsTrue(actual == expected, "Timed GPU result must still equal CPU VRAM");
            const auto after = gpu.GetBatchStats();
            std::cout << "GPU benchmark " << (immediate ? "immediate" : "batched") << " draws=" << draws
                << " ms=" << ms << " submit_ms=" << submitMs << " completion_readback_ms=" << ms - submitMs
                << " dispatches=" << after.dispatches - before.dispatches << '\n';
        }
    }
}
}
#endif

void register_ps2_gs_gpu_tests()
{
#ifdef PS2X_HAS_DILIGENT_GS
    MiniTest::Case("PS2GPUKeys", [](TestCase &tc)
    {
        tc.Run("exact register cache keys", [](TestCase &t)
        { CheckRegisterKey<8>(t); CheckRegisterKey<9>(t); CheckRegisterKey<22>(t); });
    });
    // Explicit research pipe: bounded local inputs, no stored game packets or
    // output images. Raw batch layout must match this exact build.
    if (const char *pipe = std::getenv("PS2_GS_REFERENCE_PIPE"); pipe && std::strcmp(pipe, "1") == 0)
    MiniTest::Case("PS2GPUReference", [](TestCase &tc)
    {
        tc.Run("streamed shadow draws match CPU reference", [](TestCase &t)
        {
#ifdef _WIN32
            _setmode(_fileno(stdin), _O_BINARY);
#endif
            uint32_t header[4]{};
            std::cin.read(reinterpret_cast<char *>(header), sizeof(header));
            if (!std::cin || header[0] != 0x47535231 || header[1] != sizeof(GSPrimitiveBatch) ||
                !header[2] || header[2] > 32 || header[3] != 4u * 1024u * 1024u)
            { t.Fail("Invalid bounded draw stream"); return; }
            std::vector<uint8_t> initial(header[3]), expected(header[3]), actual(header[3]);
            std::vector<GSPrimitiveBatch> draws(header[2]);
            std::cin.read(reinterpret_cast<char *>(initial.data()), initial.size());
            std::cin.read(reinterpret_cast<char *>(draws.data()), draws.size() * sizeof(GSPrimitiveBatch));
            if (!std::cin) { t.Fail("Incomplete draw stream"); return; }
            struct RestoreRounding { int mode = std::fegetround(); ~RestoreRounding() { std::fesetround(mode); } } restore;
            std::fesetround(FE_TONEAREST);
            GSDiligentDevice gpu(GSDiligentDevice::Api::D3D11);
            uint64_t touched[2]{};
            for (unsigned isolated = 0; isolated < 2; ++isolated)
            for (size_t i = 0; i < draws.size(); ++i)
            {
                auto draw = draws[i];
                expected = initial;
                if (isolated)
                {
                    // Reveal the shadow independently of stale scene depth or
                    // destination colors, while preserving captured STQ/blend.
                    draw.state.context.frame = {0, 8, GS_PSM_CT32, 0};
                    draw.state.context.scissor = {0, 511, 0, 223};
                    draw.state.context.zbuf.zmask = true;
                    draw.state.context.test = 3ull << 16; // ZTE, ALWAYS.
                    for (uint32_t y = 0; y < 224; ++y)
                        for (uint32_t x = 0; x < 512; ++x)
                            GSMem::WriteCT32(expected.data(), 0, 8, x, y, 0x80808080);
                }
                GSCpuBackend cpu;
                cpu.Initialize(expected.data(), uint32_t(expected.size()));
                gpu.UploadVram(expected);
                actual = expected;
                cpu.Submit(draw);
                uint64_t changed = 0;
                for (size_t j = 0; j < actual.size(); ++j) changed += actual[j] != expected[j];
                const char *reason = nullptr;
                if (!gpu.DrawPrimitive(draw, false, &reason))
                { t.Fail(std::string("Captured draw rejected: ") + (reason ? reason : "unknown")); return; }
                gpu.DownloadVram(actual);
                const auto mismatch = std::mismatch(expected.begin(), expected.end(), actual.begin());
                if (mismatch.first != expected.end())
                {
                    const size_t offset = size_t(mismatch.first - expected.begin());
                    std::cout << "GS reference case=" << i << " isolated=" << isolated << " offset=" << offset
                        << " cpu=" << unsigned(expected[offset]) << " gpu=" << unsigned(actual[offset]) << '\n';
                    t.Fail("Captured draw differs from CPU reference"); return;
                }
                touched[isolated] += changed;
                std::cout << "GS reference case=" << i << " isolated=" << isolated << " changed_bytes=" << changed << '\n';
            }
            t.IsTrue(touched[0] > 0, "Captured stream must exercise visible writes");
            t.IsTrue(touched[1] > 0, "Isolated stream must exercise visible writes");
        });
    });
    // GPU tests are explicit: normal CPU test runs must not require a GPU/driver.
    const char *selected = std::getenv("PS2_GPU_TEST_APIS");
    if (!selected) return;
    const std::string apis = selected;
    MiniTest::Case("PS2GPU", [apis](TestCase &tc)
    {
        for (const char *api : {"d3d11", "d3d12", "vulkan"})
            if (apis.find(api) != std::string::npos)
                tc.Run(std::string(api) + " ordered game backend", [api](TestCase &t) { CheckBackend(t, api); });
        if (apis.find("d3d11") != std::string::npos)
            tc.Run("D3D11 shared GS shader", [](TestCase &t) { CheckApi(t, GSDiligentDevice::Api::D3D11); });
        if (apis.find("d3d12") != std::string::npos)
            tc.Run("D3D12 shared GS shader", [](TestCase &t) { CheckApi(t, GSDiligentDevice::Api::D3D12); });
        if (apis.find("vulkan") != std::string::npos)
            tc.Run("Vulkan shared GS shader", [](TestCase &t) { CheckApi(t, GSDiligentDevice::Api::Vulkan); });
#ifdef _WIN32
        if (apis.find("opengl") != std::string::npos)
            tc.Run("OpenGL shared GS shader", [](TestCase &t)
            {
                HiddenGLContext context;
                if (!context.Initialize()) { t.Fail("Could not create hidden test GL context"); return; }
                CheckApi(t, GSDiligentDevice::Api::OpenGL);
            });
#endif
    });
#endif
}
