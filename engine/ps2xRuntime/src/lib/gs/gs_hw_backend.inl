// local: hardware-rasterised GS renderer for Rumble Racing (PS2_GS_HW=1).
// Host VRAM stays the source for textures and uploads; the colour buffers and
// depth live as GPU render targets. Included by gs_diligent_device.cpp.
#include "runtime/gs/gs_backend.h"
#include "rr_gfx.h"
#include "rr_lag.h"
#include "rr_touch.h"
#include "rr_path.h"
#include "runtime/gs/gs_cpu_backend.h"
#include "Graphics/GraphicsEngine/interface/Texture.h"
#include "Graphics/GraphicsEngine/interface/Sampler.h"
#include "Graphics/GraphicsEngine/interface/PipelineResourceSignature.h"
#include <cstdarg>
#include <deque>
#include <map>
#include <set>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <thread>
#include <cstdio>
#include <string>
#include <algorithm>
#if defined(__ANDROID__)
#include <unistd.h>
#include <dirent.h>
#include <android/log.h>
#include "hw_share.inl"
#else
namespace hw_share { inline void withdraw() {} }
#endif

namespace
{
constexpr char HwShader[] = R"hlsl(
struct VSIn
{
    float3 pos : ATTRIB0;
    float4 col : ATTRIB1;
    float3 stq : ATTRIB2;
    uint flags : ATTRIB3;
    float4 extra : ATTRIB4;
};
struct PSIn
{
    float4 pos : SV_POSITION;
    float4 col : COLOR0;
    float3 stq : TEXCOORD0;
    nointerpolation uint flags : FLAGS;
    float4 extra : COLOR1;
};
#ifdef VERTEX
void main(in VSIn i, out PSIn o)
{
    o.pos = float4(i.pos, 1.0); o.col = i.col; o.stq = i.stq; o.flags = i.flags; o.extra = i.extra;
}
#else
Texture2D g_Tex;
SamplerState g_Tex_sampler;
#ifndef SHADER_TEST
#define SHADER_TEST 0
#endif
// SHADER_TEST (PS2_HW_SHADERTEST, Adreno 8xx black car, a test): 1 vertex colour only, 2 texture only, 3 no fog,
// 4 no alpha scaling, 5 fog factor as grey, 6 fog colour,
// 7 texture coordinates as red/green, 8 texture at mip 0, 9 texel loaded without the sampler.
float4 main(in PSIn i) : SV_Target
{
    const float K = 255.0 / 128.0;
    uint f = i.flags;
#ifdef SPEC
    const uint S = SPEC; // what this pipeline always draws; the compiler drops the rest
#else
    uint S = f;
#endif
    float4 c = i.col;
#if SHADER_TEST == 1
    return float4(saturate(i.col.rgb * K), 1.0);
#elif SHADER_TEST == 5
    return float4(i.extra.aaa, 1.0);
#elif SHADER_TEST == 6
    return float4(i.extra.rgb, 1.0);
#endif
#if !defined(SPEC) || (SPEC & 1)
#ifdef SAFE_UV
    // PowerVR GE8320 (OPPO CPH2269, #105/#113): the GPU stops at the first 3D frame with every depth format. A q of 0 gives
    // texture coordinates of inf or NaN; kept finite here (a guess under test).
    const float q = abs(i.stq.z) > 1e-6 ? i.stq.z : 1.0;
    float2 uv = i.stq.xy / q;
    uv = clamp(any(isnan(uv)) ? float2(0.0, 0.0) : uv, -4096.0, 4096.0);
    float4 t = g_Tex.Sample(g_Tex_sampler, uv);
#else
    float4 t = g_Tex.Sample(g_Tex_sampler, i.stq.xy / i.stq.z);
#endif
#if SHADER_TEST == 2
    if ((S & 1u) != 0u) return float4(t.rgb, 1.0);
#elif SHADER_TEST == 7
    if ((S & 1u) != 0u) return float4(frac(i.stq.xy / i.stq.z), 0.0, 1.0);
#elif SHADER_TEST == 8
    if ((S & 1u) != 0u) return float4(g_Tex.SampleLevel(g_Tex_sampler, i.stq.xy / i.stq.z, 0.0).rgb, 1.0);
#elif SHADER_TEST == 9
    if ((S & 1u) != 0u)
    {
        uint tw, th; g_Tex.GetDimensions(tw, th);
        const float2 uv = frac(i.stq.xy / i.stq.z);
        return float4(g_Tex.Load(int3(int(uv.x * tw), int(uv.y * th), 0)).rgb, 1.0);
    }
#endif
    if ((S & 1u) != 0u)
    {
        if ((S & (1u << 18)) != 0u) t = float4(0.5, 0.5, 0.5, lerp(i.extra.r, i.extra.g, t.r));
        uint tfx = (S >> 1) & 3u;
        bool tcc = (S & 8u) != 0u;
        if (tfx == 0u) { t.rgb = saturate(t.rgb * c.rgb * K); t.a = tcc ? saturate(t.a * c.a * K) : c.a; }
        else if (tfx == 1u) { t.a = tcc ? t.a : c.a; }
        else
        {
            t.rgb = saturate(t.rgb * c.rgb * K + c.a);
            t.a = !tcc ? c.a : tfx == 2u ? saturate(t.a + c.a) : t.a;
        }
        c = t;
    }
#endif
#if SHADER_TEST != 3
    if ((S & (1u << 17)) != 0u) c.rgb = lerp(i.extra.rgb, c.rgb, i.extra.a);
#endif
#ifdef ATE
    uint method = (S >> 4) & 7u, a8 = uint(c.a * 255.0 + 0.5), ref = (f >> 7) & 255u;
    bool ok = method == 1u || (method == 2u && a8 < ref) || (method == 3u && a8 <= ref) ||
        (method == 4u && a8 == ref) || (method == 5u && a8 >= ref) || (method == 6u && a8 > ref) ||
        (method == 7u && a8 != ref);
    if (!ok) discard;
#endif
#if SHADER_TEST == 4
    return float4(c.rgb, 1.0);
#endif
    uint mode = (S >> 28) & 7u;
    float af = ((S & (1u << 19)) != 0u ? float((f >> 20) & 255u) / 128.0 : c.a * K);
    if (mode == 1u) c.rgb *= af;
    else if (mode == 2u) c.rgb *= saturate(1.0 - af);
    else if (mode == 3u) c.rgb = float3(af, af, af);
    else if (mode == 4u) c.rgb *= 1.0 + af;
    else if (mode == 5u) c.rgb = float3(0.0, 0.0, 0.0);
    return float4(c.rgb, saturate(af));
}
#endif
)hlsl";

// Texels drawn as points, one per texel: the upload for PowerVR GE8320 phones whose GPU stops at a buffer-to-image copy.
constexpr char PointShader[] = R"hlsl(
struct VSIn { float2 pos : ATTRIB0; float4 col : ATTRIB1; };
struct PSIn { float4 pos : SV_POSITION; float4 col : COLOR0; float size : PSIZE; };
#ifdef VERTEX
void main(in VSIn i, out PSIn o) { o.pos = float4(i.pos, 0.0, 1.0); o.col = i.col; o.size = 1.0; }
#else
float4 main(in PSIn i) : SV_Target { return i.col; }
#endif
)hlsl";

// The shader text, with #define SHADER_TEST n first when PS2_HW_SHADERTEST=n (a test).
inline const char *HwSource()
{
    static const std::string text = [] {
        const char *v = std::getenv("PS2_HW_SHADERTEST");
        const int n = v && *v ? std::atoi(v) : 0;
        if (n) std::fprintf(stderr, "[gs] shader test %d%c", n, 10);
        return (n ? "#define SHADER_TEST " + std::to_string(n) + "\n" : std::string()) + HwShader;
    }();
    return text.c_str();
}

class GSHwBackend final : public GSRasterBackend
{
    static constexpr uint32_t VramSize = 4u << 20;
    struct Vertex { float x, y, z; uint32_t rgba; float s, t, q; uint32_t flags, extra; };
    struct Target
    {
        RefCntAutoPtr<ITexture> tex;
        std::array<RefCntAutoPtr<IShaderResourceBinding>, 8> srb;
        uint32_t fbp = 0, fbw = 0, w = 0, h = 0; // logical size
        uint64_t drawn = 0, synced = 0;
        rr_lag::Mark mark; // PS2_TEST_LAG
        bool fresh = true;
    };
    struct Texture
    {
        RefCntAutoPtr<ITexture> tex;
        std::array<RefCntAutoPtr<IShaderResourceBinding>, 8> srb;
        uint64_t used = 0, bytes = 0, born = 0; // born: the present it was made in
        uint8_t amin = 0, amax = 255;
        bool wide = false, filmed = false; // a menu picture made for wide screens; left 4:3 because a film was on
        std::array<uint64_t, 3> hash{}; // of the VRAM picture it was made from
    };
    // One guest texture register setting; several may show the same picture.
    struct TextureEntry
    {
        std::shared_ptr<Texture> image;
        std::vector<uint16_t> pages;
        uint64_t checked = 0, stamp = 0, used = 0, verified = 0; // verified: the frame VRAM last matched the picture
    };
    struct Item
    {
        uint32_t pso = 0, first = 0, count = 0, stencil = 0;
        IShaderResourceBinding *srb = nullptr;
        uint16_t sc[4]{};
    };
    struct Pass { Target *target = nullptr; bool mask = false; std::vector<Item> items; };
    // Resolved state of the current run of primitives.
    struct Resolved
    {
        bool skip = true, sprite = false, twoPass = false, ate = false;
        uint32_t psoColor = 0, flags = 0, extra = 0, afail = 0;
        IShaderResourceBinding *srb = nullptr;
        Target *target = nullptr;
        bool mask = false;
        uint8_t amin = 0, amax = 255;
        bool textured = false, tcc = false, zwrite = false, colorOn = true;
        uint32_t stencil = 0, stencilRef = 0;
        uint32_t zfunc = 0, blend = 0;
        float su = 1.f, sv = 1.f; // texture size relative to a sampled target
    };

    GSCpuBackend cpu;
    uint8_t *vram = nullptr;
    mutable std::mutex mutex;
    RefCntAutoPtr<IRenderDevice> device;
    RefCntAutoPtr<IDeviceContext> ctx;
    RefCntAutoPtr<IPipelineResourceSignature> signature;
    RefCntAutoPtr<IShader> vs, ps[2];
    std::array<RefCntAutoPtr<ISampler>, 16> samplers;
    std::unordered_map<uint32_t, RefCntAutoPtr<IPipelineState>> psos;
    TEXTURE_FORMAT depthFormat = TEX_FORMAT_D24_UNORM_S8_UINT;
    // Adreno 8xx (report #52, iQOO Neo 10): with car shadows, screen tiles of the road lost their depth. Guess: a pass
    // without depth (the shadow mask) between the main passes. There the mask pass keeps the depth bound, unused.
    bool maskDepth = false, noMasks = false, maskFlush = false;
    uint32_t sx = 1, sy = 1;
    bool mips = true;
    int aniso = 0, hd = 0; // in use; the player's settings are in rr_gfx

    std::map<uint32_t, std::unique_ptr<Target>> targets;            // by fbp | fbw << 16
    std::map<uint32_t, RefCntAutoPtr<ITexture>> depths;             // by w | h << 16
    std::vector<std::unique_ptr<Target>> maskPool;
    std::vector<bool> maskBusy;
    std::map<uint32_t, Target *> lastMask;                          // by fbp | fbw << 16
    std::map<std::array<uint64_t, 4>, TextureEntry> textures;
    std::map<std::array<uint64_t, 3>, std::shared_ptr<Texture>> images; // by content hash, so animation frames come back for free
    std::vector<uint32_t> decoded;
    std::vector<std::shared_ptr<Texture>> keepAlive;                // referenced by pending items
    Texture white;
    template <class T> struct Raw : std::allocator<T> // resize() leaves new elements uninitialised
    {
        template <class U> struct rebind { using other = Raw<U>; };
        template <class U> void construct(U *p) { ::new (static_cast<void *>(p)) U; }
        template <class U, class... A> void construct(U *p, A &&...a) { ::new (static_cast<void *>(p)) U{std::forward<A>(a)...}; }
    };
    std::vector<Vertex, Raw<Vertex>> verts;
    std::vector<uint32_t, Raw<uint32_t>> indices;                                  // everything is drawn indexed
    std::vector<uint8_t> outside;                                   // per vertex of a run: edges it lies beyond
    std::vector<Pass> masks, mains;
    struct Vb { RefCntAutoPtr<IBuffer> buf, idx; uint32_t size = 0, idxSize = 0; };
    std::array<Vb, 4> vbs;
    uint32_t vbIndex = 0;

    std::array<uint64_t, 512> pageStamp{};
    std::array<uint64_t, 512> colorStamp{};                         // uploads that replace frame RGB
    uint64_t stamp = 1, presents = 0, drawCounter = 0;
    GSTransferCommand transfer{};

    GSDrawState lastState{};
    bool lastValid = false;
    Resolved run;
    uint32_t runFirst = 0, runVertex = 0;
    void MarkRun() { runFirst = uint32_t(indices.size()); runVertex = uint32_t(verts.size()); }
    void Push(const Vertex &v) { indices.push_back(uint32_t(verts.size())); verts.push_back(v); }
    uint8_t runAmin = 255, runAmax = 0;
    uint16_t runSc[4]{};
    GSContext runContext{};

    struct Shot { RefCntAutoPtr<ITexture> tex; uint64_t serial = 0; uint32_t w = 0, h = 0, fbp = 0; bool pending = false; };
    std::array<Shot, 3> shots;
    bool sharing = false; // Android only: pictures handed to the UI without a copy
#if defined(__ANDROID__)
    struct Shared { RefCntAutoPtr<ITexture> tex; hw_share::Frame frame; uint64_t serial = 0; VkImage image = VK_NULL_HANDLE; VkDeviceMemory memory = VK_NULL_HANDLE; };
    // Replaced shared images wait here until the GPU finished the work that used them (fence) and Diligent let go of its views.
    struct Retired { VkImage image; VkDeviceMemory memory; uint64_t serial; uint64_t presents; };
    std::vector<Retired> retiredShared;
    uint64_t sharedFreed = 0;
    std::array<Shared, hw_share::Slots> shared;
    uint32_t sharedGeneration = 0;
    std::array<RefCntAutoPtr<IQuery>, 8> gpuQueries; // frame durations for the overlay
    uint32_t gpuNext = 0, gpuRead = 0;
    bool gpuOpen = false;
    double gpuAverage = 0, gpuSum = 0;
    uint32_t gpuCount = 0;
#endif
    RefCntAutoPtr<IFence> fence;
    // At most a few frames queued for the GPU: a weak one (PowerVR GE8320) fell behind the game without limit, each queued frame
    // holding its upload memory, until Android ended the game (0.4 report: Vulkan host memory 4 MB per 65 ms up to 712 MB).
    RefCntAutoPtr<IFence> paced; uint64_t paceSerial = 0, behindMost = 0, paceWaits = 0;
    // Texture self-check (GetTexture): pictures found stale, and this frame's share of texels read again.
    const bool staleCheck = [] { const char *v = std::getenv("PS2_HW_STALECHECK"); return !v || *v != '0'; }();
    uint64_t staleSeen = 0, checkAt = ~0ull; uint32_t checkLeft = 0;
    bool fenceStuck = false; uint32_t idleTick = 0; uint64_t idleSeen = ~0ull;
    // What each of the last frames gave the GPU (targets, pipelines, uploads): printed when its fence stops, to name the work
    // a driver never finishes.
    std::string frameNote; std::deque<std::pair<uint64_t, std::string>> frameNotes; uint64_t notedUploads = 0;
    void Note(const char *format, ...)
    {
        if (frameNote.size() > 1500) return; // room for the probes (step 9)
        char line[160]; va_list a; va_start(a, format); std::vsnprintf(line, sizeof line, format, a); va_end(a); frameNote += line;
    }
    // Step 9 (PowerVR, #168 #171: step 4 stopped with nothing new drawn: no pipeline 1a0/1c0/1ac, no new texture) or
    // PS2_GPU_PROBE=1: the GPU signals a number of its own after each pass, after the screen copy and before the frame's
    // timer query, each submitted at once; a frame that never finishes then names the last piece the GPU did finish.
    RefCntAutoPtr<IFence> probe; uint64_t probeSerial = 0;
    // #186 (OPPO, step 9): no GPU stop, the menu came; then Android closed it for low memory (pss 1.3 GB). Steps 10 and 11 take
    // step 9 apart: 10 each piece submitted at once with no probe, 11 the probes with no extra submit.
    bool Probing() const { static const bool env = [] { const char *e = std::getenv("PS2_GPU_PROBE"); return e && *e == '1'; }(); return env || stage >= 9; }
    void Probe(const char *what)
    {
        if (fenceStuck || !Probing()) return;
        // Not during a film (#473, #559, #530, all GE8320 at step 9 or 10: a minute and a half of black, taken for a freeze; at
        // step 1 the same GPU shows it). Its frames hold none of the passes these steps are for.
        static const bool filmOld = [] { const char *e = std::getenv("PS2_TEST_FILMSUBMIT"); return e && *e == '1'; }();
        if (!filmOld && Filming()) return;
        if (stage == 10) { ctx->Flush(); return; }
        if (!probe) return;
        ctx->EnqueueSignal(probe, ++probeSerial);
        if (stage != 11) ctx->Flush();
        if (probeSerial % 64 == 0) probe->GetCompletedValue(); // lets the fence drop its finished points
        Note(" %s#%llu", what, (unsigned long long)probeSerial);
    }
    void SignalPace()
    {
        if (!paced || fenceStuck) return;
        ctx->EnqueueSignal(paced, ++paceSerial);
        Note(" up%llu", (unsigned long long)(uploads - notedUploads)); notedUploads = uploads;
        frameNotes.emplace_back(paceSerial, std::move(frameNote)); frameNote.clear(); notedSet.clear();
        if (frameNotes.size() > 8) frameNotes.pop_front();
    }
    void StuckNotes(uint64_t done)
    {
        for (auto &[n, text] : frameNotes) if (n > done) std::fprintf(stderr, "[gpu] frame %llu never finished: %s%c", (unsigned long long)n, text.c_str(), 10);
        if (probe && Probing()) std::fprintf(stderr, "[gpu] last piece finished: #%llu of %llu%c", (unsigned long long)probe->GetCompletedValue(), (unsigned long long)probeSerial, 10);
        // PowerVR GE8320 (OPPO CPH2269, Android 11): the GPU stops for good about 2.5 s after the boot picture (#61-#86).
        // Leaving out the pipelines of that frame did not help (#86: same stop with them left out), so each stop climbs one
        // step, kept in gpu.cfg (stage=): 1 textures uploaded in the main command list instead of their own queue submits,
        // 2 also no redraw of frame memory the game wrote itself (the frames of #85/#86 that never finished look like the
        // video after the boot picture: one item a frame, no texture upload, both display buffers in turn). The CPU renderer
        // was tried as a step and draws right on Android but at a few frames a second. Delete gpu.cfg to start from 0 again.
        // PowerVR10: #88 (pipelines left out, so nothing was drawn with it) stopped right after the 512x448 boot picture was
        // uploaded, and #91 (stage 2) at frame 1, whose only texture work was the 1x1 white texture put in with UpdateTexture.
        // The common part is a copy from a buffer into an image, so from stage 1 the texels are drawn into the texture as
        // points instead (DrawnUpload). Older gpu.cfg files (stage=, drop=) start at stage 1 (ladder= is the new key).
        // PowerVR11: #95 (PowerVR10, stage 1) still stopped at frame 1 with no buffer-to-image copy left. What the frames
        // that never finished share (#85, #91, #95) are pipelines 1a0/1c0/1ac, the first ones that test and write depth
        // (D24S8); #88 left them out and ran 266 frames on pipeline 100 (no depth test or write). So the steps now change the
        // depth (gpu.cfg depth=, from 1): 1 32-bit float depth with stencil, 2 16-bit depth without stencil, 3 no depth at all
        // (wrong order of what is drawn, only to see if the game then runs).
        // PowerVR12: #96/#99 (PowerVR11, step 1 or more) were black from the start (no new picture any second), while #97
        // (after a reinstall: step 0, usual uploads, 24-bit depth) ran 358 frames and stopped at frame 359, the first with
        // the depth pipelines 1a0/1c0/1ac. So uploads inside a frame (UpdateTexture #91, points #95/#96/#99) stop this GPU at
        // once; the usual upload (own queue submit) does not. Textures go the usual way at every step now; points only with
        // PS2_HW_POINTS=1 (a test). gpu.cfg depth= stays.
        // 0.6 (#156, OPPO CPH2269): steps 1-3 stopped with vertex runs off too, at the first frame with 1a0/1c0/1ac. Steps
        // 4-7 (32-bit float depth again) leave out the draws of those pipelines: 4 all three, 5 only 1a0, 6 only 1c0, 7 only
        // 1ac. The step that runs names the draw that stops this GPU.
        // #168 (step 7, and so 4-6 before it): every frame that never finished reads a target as a texture (read38/read0),
        // also with all three pipelines left out. Step 8: no target is read as a texture (the VRAM copy is drawn instead).
        // #171 (step 8): stopped the same way; "read38" was the screen copy to the CPU of every frame, not a target sampled.
        // Step 9: the usual drawing (24-bit depth, nothing left out) with probes (Probe) after each piece of the frame.
        if (!ladder) return;
        const int was = stage;
        // Only the steps that draw everything: 2 to 8 have no shadows, no depth or missing pieces, and stopped wherever 1 did, while
        // 10 ran on every GE8320 that got there (#309, #393, #530). 0, 1, 10, 9, 11; then 10 again, and the app does not reopen.
        const int next = was == 0 ? 1 : was < 9 ? 10 : was == 10 ? 9 : was == 9 ? 11 : -1;
        stage = next < 0 ? 10 : next;
#if defined(__ANDROID__)
        hw_share::ladderNext = next < 0 ? kLastStep + 1 : next; // the app opens itself again at the next step (android_report.inl)
#endif
        WriteGpuFile(!sharing); if (!rr_touch::gpuSafe) rr_touch::gpuSafe = 1; // the still picture then asks for a new start
        std::fprintf(stderr, "[gs] the GPU stopped: from the next start, step %d (%s)%c", stage, kStep[stage], 10);
    }
    bool noDepth = false, depthStencil = true, noReads = false; // set from the step (noReads: step 8, targets never sampled)
    static constexpr int kLastStep = 11;
    static constexpr const char *kStep[] = {"", "32-bit float depth", "16-bit depth, no stencil", "no depth", "without 1a0 1c0 1ac",
        "without 1a0", "without 1c0", "without 1ac", "no picture reads", "probes", "each pass submitted", "probe signals only"};
    static int depthStep(int s) { return s <= 3 ? s : s >= 9 ? 0 : 1; }
    bool ladder = false; static inline int stage = 0; static inline bool safeUv = false; // safeUv: PowerVR, texture coordinates kept finite
    // runs: strips drawn as one indexed run (DrawRun). Off on PowerVR: on the Galaxy Tab A7 Lite (GE8320, RTL 12-11) the night
    // track showed giant triangles, a black sky and no HUD with runs and was clean for 30 s of race without them (each draw
    // on its own, as the GS capture does). PS2_HW_RUNS=0/1 forces it.
    static inline bool runs = true;
    static void WriteGpuFile(bool sharedOff)
    {
        if (FILE *f = std::fopen(rr_path::file(rr_touch::kGpuFile).c_str(), "w"))
        {
            std::fputs(sharedOff ? "shared=0\nsure=2\n" : "shared=1\n", f);
            if (stage) std::fprintf(f, "depth=%d\n", stage);
            if (safeUv) std::fputs("uv=1\n", f);
            if (!runs) std::fputs("runs=0\n", f);
            std::fputs("film=1\n", f);
            std::fputs("real=1\n", f); // written after a stop of seconds, not of 0.3 s (Pace)
            if (stage >= 4) std::fputs("drops=1\n", f);
            std::fclose(f);
        }
    }
    // A GPU that stood still for some 3 s and then went on (GE8320 on Android 11 at step 10, always at the end of the EA film: the
    // driver threw the work away and started again) drew nothing into the old pictures any more: the whole opening film stayed black
    // or stood still, until the menu's size made new ones (#727, #950, #981, #1131; #1139 came through). So all are made anew.
    bool anew = false;
    void Pace()
    {
        // PS2_TEST_ANEW=seconds (a test): as if that had just happened, once.
        static const double anewAt = [] { const char *e = std::getenv("PS2_TEST_ANEW"); return e && *e ? std::atof(e) : 0.0; }(); static bool anewDone = false;
        static const auto anewFrom = std::chrono::steady_clock::now();
        if (anewAt > 0 && !anewDone && std::chrono::duration<double>(std::chrono::steady_clock::now() - anewFrom).count() > anewAt) { anewDone = anew = true; std::fputs("[mem] gpu goes on (test): its pictures made anew\n", stderr); }
        // Fences that never move also keep the upload memory from being freed (it waits on them): there the GPU is idled
        // every 30 frames (vkDeviceWaitIdle) and everything stale released, a little slower but no growth.
        // Never on a GPU that stopped for good (PowerVR GE8320, reports #56/#58): vkDeviceWaitIdle would wait forever and stop
        // the whole game, sound too. Only while its fence still moves now and then.
        if (fenceStuck)
        {
            if (++idleTick % 30 == 0 && paced)
            {
                const uint64_t now = paced->GetCompletedValue();
                static int told = 0; // after a stop: does the GPU still finish work, only late? (a slow one, or a dead one)
                if (now != idleSeen && told < 6) { ++told; std::fprintf(stderr, "[mem] gpu fence moves again: completed %llu of %llu%c", (unsigned long long)now, (unsigned long long)paceSerial, 10); }
                if (now != idleSeen) { idleSeen = now; device->IdleGPU(); }
            }
            return;
        }
        if (!paced) return;
        rr_touch::gpuFrames.fetch_add(1, std::memory_order_relaxed);
        static const uint64_t ahead = [] { const char *e = std::getenv("PS2_GPU_AHEAD"); return uint64_t(e && *e ? std::max(1, std::atoi(e)) : 2); }();
        const uint64_t behind = paceSerial - std::min(paceSerial, paced->GetCompletedValue());
        behindMost = std::max(behindMost, behind);
        // PS2_TEST_STALL=seconds (rumble.cfg): act as if the fence stopped then, to try the fallback on a phone without the bug.
        // PS2_TEST_STALL_BELOW=n: only at steps under n, so the GPU test can be tried to its end (a step that runs).
        static const double stallAt = [] { const char *e = std::getenv("PS2_TEST_STALL"), *b = std::getenv("PS2_TEST_STALL_BELOW");
            return e && *e && !(b && *b && stage >= std::atoi(b)) ? std::atof(e) : 0.0; }();
        static const auto born = std::chrono::steady_clock::now();
        if (stallAt > 0 && std::chrono::duration<double>(std::chrono::steady_clock::now() - born).count() > stallAt)
        {
            static int fake = 0; if (++fake >= 3) { std::fprintf(stderr, "[mem] gpu fence does not move (test)%c", 10); if (std::getenv("PS2_TEST_LADDER")) ladder = true; StuckNotes(paced->GetCompletedValue() - 3); fenceStuck = true; if (sharing) { sharing = false; hw_share::withdraw(); SafeFromNowOn("PS2_TEST_STALL"); } }
            return;
        }
        static uint64_t doneSeen = 0; static auto doneAt = std::chrono::steady_clock::now();
        if (const uint64_t done = paced->GetCompletedValue(); done != doneSeen || behind <= ahead || std::exchange(paceRest, false) || rr_touch::settling()) { doneSeen = done; doneAt = std::chrono::steady_clock::now(); }
        if (behind <= ahead) return;
        // Waited for by polling, at most 100 ms: a driver whose fence never moves (0.4 on PowerVR GE8320: stuck at the first
        // screen) must not hang the game. A fence that has stood still for 4 s turns the pacing off for the run. Until 1.0.4 three
        // misses did, 0.3 s: a Galaxy A12 (#596) that had drawn 55227 frames was late once, and its fence moved again at once, but
        // the GPU counted as stopped and the next starts went down to the step without depth, everything drawn in the wrong order.
        static int misses = 0; const uint64_t want = paceSerial - ahead;
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
        while (paced->GetCompletedValue() < want && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::microseconds(500));
        ++paceWaits; rr_touch::gpuWaits.fetch_add(1, std::memory_order_relaxed);
        if (paced->GetCompletedValue() >= want || rr_touch::settling())
        {
            if (misses >= 10) { anew = true; std::fprintf(stderr, "[mem] gpu goes on after %d ms (completed %llu of %llu): its pictures made anew%c", misses * 100, (unsigned long long)paced->GetCompletedValue(), (unsigned long long)paceSerial, 10); }
            misses = 0; return;
        }
        if (++misses == 3) std::fprintf(stderr, "[mem] gpu late: completed %llu of %llu%c", (unsigned long long)paced->GetCompletedValue(), (unsigned long long)paceSerial, 10);
        // PowerVR: 12 s. In 1.0.8 reports the GE8320's fence went on again soon after the 4 s ("gpu fence moves again: completed 466 of
        // 507"), but the app had opened itself again and stayed at step 10 for good.
        if (misses >= 3 && std::chrono::steady_clock::now() - doneAt > std::chrono::seconds(ladder ? 12 : 4))
        {
            std::fprintf(stderr, "[mem] gpu fence does not move (completed %llu of %llu): pacing off, GPU idled every 30 frames%c", (unsigned long long)paced->GetCompletedValue(), (unsigned long long)paceSerial, 10);
            StuckNotes(paced->GetCompletedValue()); fenceStuck = true; // kept: releasing it waits for the GPU
            if (sharing) { sharing = false; hw_share::withdraw(); SafeFromNowOn("the fence does not move"); }
        }
    }
    // Pictures shared with GL are where drivers disagree (PowerVR: a sync wait fails and the queue stops). After a stall they
    // are copied through the CPU instead, now and in every later run (gpu.cfg; delete it to try sharing again).
    static void SafeFromNowOn(const char *why)
    {
        rr_touch::sharedOn = false; if (!rr_touch::gpuSafe) rr_touch::gpuSafe = 1;
        WriteGpuFile(true);
        std::fprintf(stderr, "[gs] shared pictures off from now on: %s%c", why, 10);
    }
    uint64_t serial = 0, lastShown = 0, lastDrawn = 0;
    uint32_t lastFbp = ~0u;
    std::vector<uint8_t> spare;
    uint64_t gpuDraws = 0, skipped = 0, uploads = 0, readbacks = 0;
    std::map<std::string, uint32_t> warned;

    void Warn(const char *what, uint64_t value = 0)
    {
        auto &n = warned[what];
        if (n++) return;
        std::fprintf(stderr, "[GS HW] unhandled: %s %llx\n", what, (unsigned long long)value);
#if defined(__ANDROID__)
        __android_log_print(ANDROID_LOG_WARN, "RumbleHW", "unhandled: %s %llx", what, (unsigned long long)value);
#endif
    }

    // ---- device -------------------------------------------------------
    void CreateDevice(const char *api)
    {
#if PS2X_GPU_D3D11
        if (std::strcmp(api, "d3d11") == 0)
        {
            auto *factory = GetEngineFactoryD3D11();
            EngineD3D11CreateInfo ci; ChooseAdapter(factory, ci);
            factory->CreateDeviceAndContextsD3D11(ci, &device, &ctx);
        }
#endif
#if PS2X_GPU_Vk
        if (std::strcmp(api, "vulkan") == 0)
        {
            auto *factory = GetEngineFactoryVk();
            EngineVkCreateInfo ci; ChooseAdapter(factory, ci);
#if defined(__ANDROID__)
            const char *share = std::getenv("PS2_HW_SHARE");
            sharing = !(share && *share == '0');
            ci.Features.DurationQueries = DEVICE_FEATURE_STATE_OPTIONAL;
            ci.Features.TimestampQueries = DEVICE_FEATURE_STATE_OPTIONAL;
            if (rr_gfx::smallRam())
            {
                // Diligent keeps up to 256 MB of each memory kind after use; small phones get it back sooner.
                ci.DeviceLocalMemoryPageSize = ci.HostVisibleMemoryPageSize = 4u << 20;
                ci.DeviceLocalMemoryReserveSize = ci.HostVisibleMemoryReserveSize = 32u << 20;
                __android_log_print(ANDROID_LOG_INFO, "ps2x", "[mem] small RAM: Vulkan pages 4 MB, kept 32 MB");
            }
            static const char *const extensions[] = {"VK_EXT_queue_family_foreign", "VK_ANDROID_external_memory_android_hardware_buffer"};
            if (sharing) { ci.ppDeviceExtensionNames = extensions; ci.DeviceExtensionCount = 2; }
            factory->CreateDeviceAndContextsVk(ci, &device, &ctx);
            if (!device && sharing) { sharing = false; ci.ppDeviceExtensionNames = nullptr; ci.DeviceExtensionCount = 0; }
            if (!device)
#endif
            factory->CreateDeviceAndContextsVk(ci, &device, &ctx);
        }
#endif
        if (!device || !ctx) throw std::runtime_error("HW GS: device creation failed");
        if (!(device->GetTextureFormatInfoExt(depthFormat).BindFlags & BIND_DEPTH_STENCIL)) depthFormat = TEX_FORMAT_D32_FLOAT_S8X24_UINT;
        {
            const char *name = device->GetAdapterInfo().Description; const char *a = std::strstr(name, "Adreno");
            const char *digit = a ? std::strpbrk(a, "0123456789") : nullptr;
            maskDepth = digit && *digit == '8' && std::isdigit(uint8_t(digit[1])) && std::isdigit(uint8_t(digit[2]));
            if (const char *v = std::getenv("PS2_MASK_DEPTH")) maskDepth = *v == '1'; // to try it on other phones
            // Adreno 8xx (reports #52/#54, iQOO Neo 10, still there with the depth kept in the mask pass): whole screen tiles lose
            // their depth between passes, far ground drawn over the road. Guess: the driver's packed 24-bit depth across render
            // passes. There depth is 32-bit float (same 24 bits of precision for 0..1). PS2_DEPTH=24 or 32 chooses on any phone.
            // Report #60 (32-bit depth on the same phone): still there, so 24-bit stays the default.
            bool deep = false;
            if (const char *v = std::getenv("PS2_DEPTH")) deep = std::atoi(v) == 32;
            // Adreno 8xx with car shadows: when the shadow mask passes and the main passes go to the GPU in one submission, whole
            // screen tiles of the road are lost (sky or far rocks over it). Tested on a Galaxy S25 Ultra (Adreno 830, Samsung
            // Remote Test Lab): the same replayed race broke at 1:39 and 1:55 every time, and was whole with the masks submitted
            // on their own. There they are. PS2_MASK_FLUSH=0/1 chooses on any phone; PS2_SHADOW_MASK=0 leaves the masks out.
            maskFlush = digit && *digit == '8' && std::isdigit(uint8_t(digit[1])) && std::isdigit(uint8_t(digit[2]));
            if (const char *v = std::getenv("PS2_MASK_FLUSH")) maskFlush = *v == '1';
            if (const char *v = std::getenv("PS2_SHADOW_MASK")) noMasks = *v == '0';
            std::fprintf(stderr, "[gs] shadow masks submitted alone %d%s%c", int(maskFlush), noMasks ? ", left out" : "", 10);
            if (deep && device->GetTextureFormatInfoExt(TEX_FORMAT_D32_FLOAT_S8X24_UINT).BindFlags & BIND_DEPTH_STENCIL) depthFormat = TEX_FORMAT_D32_FLOAT_S8X24_UINT;
            std::fprintf(stderr, "[gs] depth %s%c", depthFormat == TEX_FORMAT_D32_FLOAT_S8X24_UINT ? "32-bit float" : "24-bit", 10);
            // PowerVR (0.4 report #55, GE8320): with pictures handed to GL through a shared buffer the driver fails a sync wait
            // ("PVRSRVFenceWaitI: sync_wait failed ... Invalid argument") and its queue stops for good: the picture freezes after
            // the opening screen. There pictures go the old way, copied through the CPU. PS2_HW_SHARE=1 keeps the shared buffer.
            const char *share = std::getenv("PS2_HW_SHARE");
            if (sharing && std::strstr(name, "PowerVR") && !(share && *share == '1')) sharing = false;
            // PowerVR GE8320 (OPPO CPH2269, Android 11, reports #61/#63): the GPU stops for good at the first frame drawn with the
            // shader variants made in the background (pipelines 40001a0 40121c0 40001ac), 4-5 s after the start; every frame
            // before, drawn with the general shader, finished. A Galaxy A04 with the same GPU and driver build (Android 14) did
            // not stop. The general shader only, unless PS2_HW_SPEC=1.
            if (std::strstr(name, "PowerVR")) { const char *v = std::getenv("PS2_HW_SPEC"); spec = v && *v == '1'; }
            // With the variants off it still stopped at that frame (report #71): its pipeline 1ac was the first one used that
            // was made on the background thread (100, 1a0, 1c0 were made while drawing). On PowerVR every pipeline is made
            // while drawing, unless PS2_HW_BG_PSO=1. PS2_HW_DROP=1ac,... leaves out the draws of those pipelines (a test).
            if (std::strstr(name, "PowerVR")) { const char *v = std::getenv("PS2_HW_BG_PSO"); bgPso = v && *v == '1'; ladder = true; }
            if (std::strstr(name, "PowerVR") || std::getenv("PS2_HW_SAFE_UV")) { const char *v = std::getenv("PS2_HW_SAFE_UV"); safeUv = !v || *v != '0'; }
            if (std::strstr(name, "PowerVR")) runs = false;
            if (const char *v = std::getenv("PS2_HW_RUNS"); v && *v) runs = *v != '0';
            if (const char *v = std::getenv("PS2_HW_BG_PSO"); v && *v) bgPso = *v == '1'; // any GPU (a test)
            if (std::getenv("PS2_TEST_LADDER")) ladder = true; // with PS2_TEST_STALL: the GPU test on any phone
            if (const char *v = std::getenv("PS2_HW_DROP")) for (const char *c = v; *c;) { char *e; const unsigned long k = std::strtoul(c, &e, 16); if (e == c) break; dropped.insert(uint32_t(k)); c = *e ? e + 1 : e; }
            std::fprintf(stderr, "[gs] shader variants %d, pipelines made in the background %d, left out %zu%c", int(spec), int(bgPso), dropped.size(), 10);
            // A GPU that stalled once with them (gpu.cfg, written below) does without from then on.
            if (FILE *f = std::fopen(rr_path::file(rr_touch::kGpuFile).c_str(), "r"))
            {
                char text[512] = {}; text[std::fread(text, 1, sizeof text - 1, f)] = 0; std::fclose(f);
                // Without sure=2 or a step it comes from 1.0 to 1.0.3, whose watch also wrote it when the GPU was not the cause: try again.
                // The same without real=1: 1.0.4 and before took a GPU that was late for 0.3 s for a stopped one (Pace, #596).
                if (std::strstr(text, "shared=0") && (std::strstr(text, "real=1") || std::strstr(text, "depth=")) && !(share && *share == '1')) { sharing = false; std::fprintf(stderr, "[gs] shared pictures off: gpu.cfg%c", 10); }
                if (const char *at = std::strstr(text, "depth=")) stage = std::clamp(std::atoi(at + 6), 0, kLastStep);
                if (stage >= 2 && stage <= 8 && !std::strstr(text, "real=1")) // steps that leave things out, reached that way: the whole picture again
                {
                    std::fprintf(stderr, "[gs] step %d came from a short delay: back to step 1%c", stage, 10); stage = 1;
                    if (FILE *g = std::fopen(rr_path::file("gpu_steps.log").c_str(), "a")) { std::fputs("== 1.0.5: back to step 1 ==\n", g); std::fclose(g); }
                    WriteGpuFile(!sharing);
                }
                if (std::strstr(text, "depth=")) {}
                else if (std::strstr(text, "ladder=") || std::strstr(text, "stage=") || std::strstr(text, "drop=")) stage = 1; // PowerVR8-10 stopped: start at 1
            }
            // PowerVR13: step 0 (24-bit depth) stopped the GE8320 at the first depth frame twice (#97 frame 359, #101 frame 322),
            // so a GE8320 with no step written yet starts at step 1 instead of stopping once first. (A Galaxy A04 with this GPU
            // ran step 0; 32-bit float depth is checked below and falls back to 24-bit where it is missing.)
            if (stage == 0 && std::strstr(name, "GE8320"))
                if (FILE *f = std::fopen(rr_path::file(rr_touch::kGpuFile).c_str(), "r"); !f || [&] { char t[512] = {}; t[std::fread(t, 1, sizeof t - 1, f)] = 0; std::fclose(f); return !std::strstr(t, "depth="); }())
                    {
                        stage = 1; std::fprintf(stderr, "[gs] GE8320: starting at step 1 (stopped at step 0 in #97, #101)%c", 10);
                        if (FILE *g = std::fopen(rr_path::file("gpu_steps.log").c_str(), "a")) { std::fputs("== GE8320: step 0 skipped (stopped in #97, #101) ==\n", g); std::fclose(g); } // the GPU test starts
                        WriteGpuFile(!sharing); // once
                    }
            // PowerVR14: the steps start again from step 1 once with safe texture coordinates (gpu.cfg uv=1 marks it done).
            if (safeUv && std::strstr(name, "GE8320"))
                if (FILE *f = std::fopen(rr_path::file(rr_touch::kGpuFile).c_str(), "r"); f && [&] { char t[512] = {}; t[std::fread(t, 1, sizeof t - 1, f)] = 0; std::fclose(f); return !std::strstr(t, "uv=1"); }())
                {
                    stage = 1; std::fprintf(stderr, "[gs] GE8320: steps again from step 1 with safe texture coordinates%c", 10);
                    if (FILE *g = std::fopen(rr_path::file("gpu_steps.log").c_str(), "a")) { std::fputs("== safe texture coordinates (uv=1): steps again from step 1 ==\n", g); std::fclose(g); }
                    WriteGpuFile(!sharing);
                }
            // 0.6: the steps start again from step 1 once with vertex runs off (gpu.cfg runs=0 marks it done): the runs drew the
            // GE8320's broken frames (Tab A7 Lite), so an earlier stop (OPPO CPH2269, every step) may have been them too.
            if (!runs && std::strstr(name, "PowerVR"))
                if (FILE *f = std::fopen(rr_path::file(rr_touch::kGpuFile).c_str(), "r"); f && [&] { char t[512] = {}; t[std::fread(t, 1, sizeof t - 1, f)] = 0; std::fclose(f); return !std::strstr(t, "runs=0"); }())
                {
                    stage = std::strstr(name, "GE8320") ? 1 : 0; std::fprintf(stderr, "[gs] PowerVR: steps again from step %d with vertex runs off%c", stage, 10);
                    if (FILE *g = std::fopen(rr_path::file("gpu_steps.log").c_str(), "a")) { std::fprintf(g, "== vertex runs off (runs=0): steps again from step %d ==\n", stage); std::fclose(g); }
                    WriteGpuFile(!sharing);
                }
            // 0.6: a GE8320 whose every depth step stopped (gpu_steps.log ends "every step stopped") goes on once with the
            // draw steps (4-7); gpu.cfg drops=1 marks them started.
            if (stage == 3 && std::strstr(name, "GE8320"))
                if (FILE *f = std::fopen(rr_path::file(rr_touch::kGpuFile).c_str(), "r"); f && [&] { char t[512] = {}; t[std::fread(t, 1, sizeof t - 1, f)] = 0; std::fclose(f); return !std::strstr(t, "drops=1"); }())
                {
                    std::string log; if (FILE *g = std::fopen(rr_path::file("gpu_steps.log").c_str(), "r")) { char b[4096]; size_t n; while ((n = std::fread(b, 1, sizeof b, g))) log.append(b, n); std::fclose(g); }
                    if (log.size() >= 28 && log.compare(log.size() - 28, 28, "every step stopped ==\nfinished\n") == 0)
                    {
                        stage = 4; std::fprintf(stderr, "[gs] GE8320: every depth step stopped, now the draw steps from step 4%c", 10);
                        if (FILE *g = std::fopen(rr_path::file("gpu_steps.log").c_str(), "a")) { std::fputs("== draw steps: 4 without 1a0 1c0 1ac, 5 without 1a0, 6 without 1c0, 7 without 1ac (32-bit float depth) ==\n", g); std::fclose(g); }
                        WriteGpuFile(!sharing);
                    }
                }
            // 0.6 (#186): step 9 ran to the menu; a GE8320 there goes on once to step 10 (11 if 10 stops, back to 9 if 11 stops).
            if (stage == 9 && std::strstr(name, "GE8320"))
            {
                std::string log; if (FILE *g = std::fopen(rr_path::file("gpu_steps.log").c_str(), "r")) { char b[4096]; size_t n; while ((n = std::fread(b, 1, sizeof b, g))) log.append(b, n); std::fclose(g); }
                if (log.find("== step 10") == std::string::npos)
                {
                    stage = 10; std::fprintf(stderr, "[gs] GE8320: step 9 ran, now step 10 (each pass submitted, no probes)%c", 10);
                    if (FILE *g = std::fopen(rr_path::file("gpu_steps.log").c_str(), "a")) { std::fputs("== step 10: each pass submitted at once, no probes (11: probes, no extra submit) ==\n", g); std::fclose(g); }
                    WriteGpuFile(!sharing);
                }
            }
            // 0.6 (#171): a GE8320 that stopped at step 8 too (gpu_steps.log ends "finished") goes on once to step 9, the probes.
            if (stage == 8 && std::strstr(name, "GE8320"))
            {
                std::string log; if (FILE *g = std::fopen(rr_path::file("gpu_steps.log").c_str(), "r")) { char b[4096]; size_t n; while ((n = std::fread(b, 1, sizeof b, g))) log.append(b, n); std::fclose(g); }
                if (log.size() >= 9 && log.compare(log.size() - 9, 9, "finished\n") == 0)
                {
                    stage = 9; std::fprintf(stderr, "[gs] GE8320: step 8 stopped too, now step 9 (probes)%c", 10);
                    if (FILE *g = std::fopen(rr_path::file("gpu_steps.log").c_str(), "a")) { std::fputs("== step 9: the usual drawing with probes after each piece ==\n", g); std::fclose(g); }
                    WriteGpuFile(!sharing);
                }
            }
            // 1.1: films no longer go through the GPU here, and a stop that passes is waited out: a phone at step 9 to 11 tries once again
            // from the start (gpu.cfg film=1 marks it done).
            if (const char *v = std::getenv("PS2_HW_FILMCPU"); v && *v) filmCpu = *v != '0'; else filmCpu = std::strstr(name, "PowerVR") != nullptr;
            if (stage >= 9 && filmCpu && ladder)
                if (FILE *f = std::fopen(rr_path::file(rr_touch::kGpuFile).c_str(), "r"); f && [&] { char t[512] = {}; t[std::fread(t, 1, sizeof t - 1, f)] = 0; std::fclose(f); return !std::strstr(t, "film=1"); }())
                {
                    stage = std::strstr(name, "GE8320") ? 1 : 0; std::fprintf(stderr, "[gs] PowerVR: steps again from step %d, films without the GPU%c", stage, 10);
                    if (FILE *g = std::fopen(rr_path::file("gpu_steps.log").c_str(), "a")) { std::fprintf(g, "== films without the GPU (film=1): steps again from step %d ==\n", stage); std::fclose(g); }
                    WriteGpuFile(!sharing);
                }
            std::fprintf(stderr, "[gs] safe texture coordinates %d, vertex runs %d%c", int(safeUv), int(runs), 10);
            if (const char *v = std::getenv("PS2_HW_STAGE"); v && *v) stage = std::clamp(std::atoi(v), 0, kLastStep); // a test
            if (stage >= 4 && stage <= 7) for (uint32_t k : stage == 4 ? std::initializer_list<uint32_t>{0x1a0, 0x1c0, 0x1ac} : stage == 5 ? std::initializer_list<uint32_t>{0x1a0} : stage == 6 ? std::initializer_list<uint32_t>{0x1c0} : std::initializer_list<uint32_t>{0x1ac}) dropped.insert(k);
            noReads = stage == 8; if (const char *v = std::getenv("PS2_HW_NOREAD"); v && *v) noReads = *v == '1';
            if (stage >= 4) std::fprintf(stderr, "[gs] step %d: %s%c", stage, kStep[stage], 10);
            if (stage) std::fprintf(stderr, "[gs] step %d after an earlier GPU stop (gpu.cfg)%c", stage, 10);
#if defined(__ANDROID__)
            if (ladder) hw_share::gpuStep = stage;
#endif
            const auto depthOk = [&](TEXTURE_FORMAT f) { return (device->GetTextureFormatInfoExt(f).BindFlags & BIND_DEPTH_STENCIL) != 0; };
            if (depthStep(stage) == 1 && depthOk(TEX_FORMAT_D32_FLOAT_S8X24_UINT)) depthFormat = TEX_FORMAT_D32_FLOAT_S8X24_UINT;
            else if (depthStep(stage) == 2 && depthOk(TEX_FORMAT_D16_UNORM)) { depthFormat = TEX_FORMAT_D16_UNORM; depthStencil = false; }
            else if (depthStep(stage) >= 2) noDepth = true; // step 3, or no 16-bit depth
            if (stage) std::fprintf(stderr, "[gs] depth now %s%c", noDepth ? "none" : depthFormat == TEX_FORMAT_D32_FLOAT_S8X24_UINT ? "32-bit float" : depthFormat == TEX_FORMAT_D16_UNORM ? "16-bit, no stencil" : "24-bit", 10);
            rr_touch::sharedOn = sharing;
            std::fprintf(stderr, "[gs] adapter %s, shadow mask with depth %d, shared pictures %d%c", name, int(maskDepth), int(sharing), 10);
        }

        for (int i = 0; i < 3; ++i)
        {
            ShaderCreateInfo ci;
            ci.SourceLanguage = SHADER_SOURCE_LANGUAGE_HLSL;
            ci.Source = HwSource();
            ci.EntryPoint = "main";
            ci.Desc.UseCombinedTextureSamplers = true;
            ci.Desc.ShaderType = i == 0 ? SHADER_TYPE_VERTEX : SHADER_TYPE_PIXEL;
            ci.Desc.Name = i == 0 ? "HW GS VS" : "HW GS PS";
            ShaderMacro vertex[] = {{"VERTEX", "1"}, {"SAFE_UV", "1"}}, ate[] = {{"ATE", "1"}, {"SAFE_UV", "1"}}, none[] = {{"PLAIN", "1"}, {"SAFE_UV", "1"}};
            ci.Macros = ShaderMacroArray{i == 0 ? vertex : i == 1 ? none : ate, safeUv ? 2u : 1u};
            device->CreateShader(ci, i == 0 ? &vs : &ps[i - 1]);
        }
        if (!vs || !ps[0] || !ps[1]) throw std::runtime_error("HW GS: shader compilation failed");

        PipelineResourceDesc res[] = {
            {SHADER_TYPE_PIXEL, "g_Tex", 1, SHADER_RESOURCE_TYPE_TEXTURE_SRV, SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE},
            {SHADER_TYPE_PIXEL, "g_Tex_sampler", 1, SHADER_RESOURCE_TYPE_SAMPLER, SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE}};
        PipelineResourceSignatureDesc sig;
        sig.Name = "HW GS signature";
        sig.Resources = res; sig.NumResources = 2;
        sig.UseCombinedTextureSamplers = true;
        device->CreatePipelineResourceSignature(sig, &signature);
        if (!signature) throw std::runtime_error("HW GS: signature failed");

        MakeSamplers();
        FenceDesc fd; fd.Name = "HW GS frames";
        device->CreateFence(fd, &fence);
        fd.Name = "HW GS pacing"; device->CreateFence(fd, &paced);
        fd.Name = "HW GS probe"; device->CreateFence(fd, &probe);
#if defined(__ANDROID__)
        hw_share::setDone([this] { return fence->GetCompletedValue(); });
        hw_share::leakTest = [this](const std::function<void(const std::string &)> &say) { return LeakTest(say); };
#endif
        const uint32_t one = 0xffffffffu;
        MakeTexture(white, 1, 1, {one}, false);
    }
    void MakeSamplers()
    {
        for (uint32_t i = 0; i < samplers.size(); ++i) // bit0 linear, bit1 clamp U, bit2 clamp V, bit3 mips
        {
            SamplerDesc s;
            const auto filter = i & 1 ? FILTER_TYPE_LINEAR : FILTER_TYPE_POINT;
            s.MinFilter = s.MagFilter = filter;
            s.MipFilter = i & 8 ? FILTER_TYPE_LINEAR : FILTER_TYPE_POINT;
            s.AddressU = i & 2 ? TEXTURE_ADDRESS_CLAMP : TEXTURE_ADDRESS_WRAP;
            s.AddressV = i & 4 ? TEXTURE_ADDRESS_CLAMP : TEXTURE_ADDRESS_WRAP;
            if (!(i & 8)) s.MaxLOD = 0;
            else if ((i & 1) && aniso)
            {
                s.MinFilter = s.MagFilter = s.MipFilter = FILTER_TYPE_ANISOTROPIC; s.MaxAnisotropy = 1u << aniso;
            }
            samplers[i].Release();
            device->CreateSampler(s, &samplers[i]);
        }
    }
    // Twice the size: between four texels, blend along the diagonal that changes least, then bring back some of the contrast.
    static std::vector<uint32_t> Upscale(const std::vector<uint32_t> &src, uint32_t w, uint32_t h)
    {
        std::vector<uint32_t> out(size_t(w) * h * 4);
        const auto apart = [](uint32_t p, uint32_t q) {
            int d = 0; for (int k = 0; k < 32; k += 8) d += std::abs(int(p >> k & 255) - int(q >> k & 255)); return d; };
        for (int y = -1; y < int(h); ++y)
            for (int x = -1; x < int(w); ++x)
            {
                const uint32_t x0 = uint32_t(std::max(x, 0)), x1 = std::min(uint32_t(x + 1), w - 1), y0 = uint32_t(std::max(y, 0)), y1 = std::min(uint32_t(y + 1), h - 1);
                const uint32_t t[4]{src[y0 * w + x0], src[y0 * w + x1], src[y1 * w + x0], src[y1 * w + x1]};
                // weights (of 16) of the texels for the output texel nearest to each
                static constexpr int plain[4][4] = {{9, 3, 3, 1}, {3, 9, 1, 3}, {3, 1, 9, 3}, {1, 3, 3, 9}};
                static constexpr int down[4][4] = {{12, 0, 0, 4}, {4, 8, 0, 4}, {4, 0, 8, 4}, {4, 0, 0, 12}};  // like along 0-3
                static constexpr int up[4][4] = {{8, 4, 4, 0}, {0, 12, 4, 0}, {0, 4, 12, 0}, {0, 4, 4, 8}};    // like along 1-2
                const int a = apart(t[0], t[3]), b = apart(t[1], t[2]);
                const auto &weights = a * 2 < b ? down : b * 2 < a ? up : plain;
                uint32_t made[4]{};
                if (t[0] == t[1] && t[0] == t[2] && t[0] == t[3]) made[0] = made[1] = made[2] = made[3] = t[0];
                else
                    for (int k = 0; k < 32; k += 8)
                    {
                        const int c[4]{int(t[0] >> k & 255), int(t[1] >> k & 255), int(t[2] >> k & 255), int(t[3] >> k & 255)};
                        const int low = std::min({c[0], c[1], c[2], c[3]}), high = std::max({c[0], c[1], c[2], c[3]}), mean = (c[0] + c[1] + c[2] + c[3]) / 4;
                        for (int i = 0; i < 4; ++i)
                        {
                            const int v = (weights[i][0] * c[0] + weights[i][1] * c[1] + weights[i][2] * c[2] + weights[i][3] * c[3] + 8) / 16;
                            made[i] |= uint32_t(std::clamp(v + (v - mean) / 2, low, high)) << k;
                        }
                    }
                for (int i = 0; i < 4; ++i)
                    if (const int ox = x * 2 + 1 + (i & 1), oy = y * 2 + 1 + (i >> 1); ox >= 0 && oy >= 0 && ox < int(w * 2) && oy < int(h * 2)) out[size_t(oy) * w * 2 + ox] = made[i];
            }
        return out;
    }

    void MakeTexture(Texture &t, uint32_t w, uint32_t h, std::vector<uint32_t> level0, bool mip)
    {
        TextureDesc d;
        d.Name = "HW GS texture"; d.Type = RESOURCE_DIM_TEX_2D;
        d.Width = w; d.Height = h; d.Format = TEX_FORMAT_RGBA8_UNORM;
        d.BindFlags = BIND_SHADER_RESOURCE; d.Usage = USAGE_IMMUTABLE;
        std::vector<std::vector<uint32_t>> levels; levels.push_back(std::move(level0));
        uint32_t mw = w, mh = h;
        while (mip && (mw > 1 || mh > 1) && levels.size() < 8)
        {
            const auto &src = levels.back();
            const uint32_t nw = std::max(mw / 2, 1u), nh = std::max(mh / 2, 1u);
            std::vector<uint32_t> dst(size_t(nw) * nh);
            for (uint32_t y = 0; y < nh; ++y)
                for (uint32_t x = 0; x < nw; ++x)
                {
                    const uint32_t x0 = std::min(x * 2, mw - 1), x1 = std::min(x * 2 + 1, mw - 1);
                    const uint32_t y0 = std::min(y * 2, mh - 1), y1 = std::min(y * 2 + 1, mh - 1);
                    const uint32_t p[4]{src[y0 * mw + x0], src[y0 * mw + x1], src[y1 * mw + x0], src[y1 * mw + x1]};
                    uint32_t out = 0;
                    for (uint32_t k = 0; k < 32; k += 8)
                        out |= (((p[0] >> k & 255) + (p[1] >> k & 255) + (p[2] >> k & 255) + (p[3] >> k & 255) + 2) / 4) << k;
                    dst[y * nw + x] = out;
                }
            levels.push_back(std::move(dst)); mw = nw; mh = nh;
        }
        d.MipLevels = uint32_t(levels.size());
        t.bytes = 0; for (auto &l : levels) t.bytes += l.size() * 4;
        std::vector<TextureSubResData> sub;
        uint32_t row = w;
        for (auto &l : levels) { sub.push_back({l.data(), uint64_t(row) * 4}); row = std::max(row / 2, 1u); }
        TextureData data{sub.data(), uint32_t(sub.size())};
        t.tex.Release();
        for (auto &s : t.srb) s.Release();
#if defined(__ANDROID__)
        const int way = t.bytes >= 512u << 10 ? hw_share::filmWay.load(std::memory_order_relaxed) : 0;
        if (way == 1)
        {
            // Film frames in the same few textures: some drivers keep memory for every new one (android_leak.inl).
            d.Usage = USAGE_DEFAULT;
            for (auto it = filmPool.begin(); it != filmPool.end(); ++it)
            {
                const auto &have = (*it)->tex->GetDesc();
                if (it->use_count() != 1 || have.Width != w || have.Height != h || have.MipLevels != d.MipLevels) continue;
                t.tex = (*it)->tex; t.srb = (*it)->srb; filmPool.erase(it);
                ctx->SetRenderTargets(0, nullptr, nullptr, RESOURCE_STATE_TRANSITION_MODE_NONE);
                for (uint32_t m = 0; m < levels.size(); ++m)
                    ctx->UpdateTexture(t.tex, m, 0, Box(0, std::max(w >> m, 1u), 0, std::max(h >> m, 1u)), sub[m], RESOURCE_STATE_TRANSITION_MODE_TRANSITION, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
                return;
            }
        }
#else
        const int way = 0;
#endif
        static const bool points = [] { const char *v = std::getenv("PS2_HW_POINTS"); return v && *v == '1'; }();
        if ((points || way == 2) && PointsReady())
        {
            // Stage 1 (gpu.cfg, after a GPU stop): no buffer-to-image copy; the texels are drawn into the texture.
            d.Usage = USAGE_DEFAULT; d.BindFlags = BIND_SHADER_RESOURCE | BIND_RENDER_TARGET;
            device->CreateTexture(d, nullptr, &t.tex);
            if (!t.tex) throw std::runtime_error("HW GS: texture creation failed");
            for (uint32_t m = 0; m < levels.size(); ++m) DrawnUpload(t.tex, m, std::max(w >> m, 1u), std::max(h >> m, 1u), levels[m]);
            return;
        }
        device->CreateTexture(d, &data, &t.tex);
        if (!t.tex) throw std::runtime_error("HW GS: texture creation failed");
        // A film's frame is a new texture drawn once or twice. Its upload is a submit of its own, and where passes are submitted at
        // once too (steps 9-11) the draw seems to come before the texels are there: wait for the upload first.
        if (stage >= 9 && t.bytes >= 512u << 10 && !fenceStuck && Filming()) device->IdleGPU();
    }

    RefCntAutoPtr<IPipelineState> pointPso; RefCntAutoPtr<IBuffer> pointBuf; uint64_t drawnUploads = 0; bool pointsFailed = false;
    static constexpr uint32_t Chunk = 65536; // points a draw
    struct Point { float x, y; uint32_t rgba; };
    bool PointsReady() // made once; a driver that refuses them keeps the usual upload
    {
        if (!pointPso && !pointsFailed)
        {
            RefCntAutoPtr<IShader> shaders[2];
            for (int i = 0; i < 2; ++i)
            {
                ShaderCreateInfo ci;
                ci.SourceLanguage = SHADER_SOURCE_LANGUAGE_HLSL; ci.Source = PointShader; ci.EntryPoint = "main";
                ci.Desc.ShaderType = i == 0 ? SHADER_TYPE_VERTEX : SHADER_TYPE_PIXEL; ci.Desc.Name = "HW GS upload";
                ShaderMacro vertex[] = {{"VERTEX", "1"}}, pixel[] = {{"PIXEL", "1"}};
                ci.Macros = ShaderMacroArray{i == 0 ? vertex : pixel, 1};
                device->CreateShader(ci, &shaders[i]);
            }
            GraphicsPipelineStateCreateInfo ci;
            ci.PSODesc.Name = "HW GS upload"; ci.PSODesc.PipelineType = PIPELINE_TYPE_GRAPHICS;
            auto &g = ci.GraphicsPipeline;
            g.NumRenderTargets = 1; g.RTVFormats[0] = TEX_FORMAT_RGBA8_UNORM; g.DSVFormat = TEX_FORMAT_UNKNOWN;
            g.PrimitiveTopology = PRIMITIVE_TOPOLOGY_POINT_LIST;
            g.RasterizerDesc.CullMode = CULL_MODE_NONE; g.DepthStencilDesc.DepthEnable = false;
            LayoutElement layout[] = {{0, 0, 2, VT_FLOAT32, False}, {1, 0, 4, VT_UINT8, True}};
            g.InputLayout.LayoutElements = layout; g.InputLayout.NumElements = 2;
            ci.pVS = shaders[0]; ci.pPS = shaders[1];
            if (shaders[0] && shaders[1]) device->CreateGraphicsPipelineState(ci, &pointPso);
            BufferDesc d; d.Name = "HW GS upload points"; d.Size = Chunk * sizeof(Point); d.BindFlags = BIND_VERTEX_BUFFER; d.Usage = USAGE_DEFAULT;
            if (pointPso) device->CreateBuffer(d, nullptr, &pointBuf);
            pointsFailed = !pointPso || !pointBuf;
            std::fprintf(stderr, pointsFailed ? "[gs] points refused: textures uploaded as usual (stage %d)%c" : "[gs] textures drawn as points (stage %d)%c", stage, 10);
        }
        return !pointsFailed;
    }
    void DrawnUpload(ITexture *tex, uint32_t mip, uint32_t w, uint32_t h, const std::vector<uint32_t> &texels)
    {
        TextureViewDesc vd; vd.ViewType = TEXTURE_VIEW_RENDER_TARGET; vd.TextureDim = RESOURCE_DIM_TEX_2D;
        vd.MostDetailedMip = mip; vd.NumMipLevels = 1;
        RefCntAutoPtr<ITextureView> rtv; tex->CreateView(vd, &rtv);
        if (!rtv) throw std::runtime_error("HW GS: upload view failed");
        ITextureView *rtvs[]{rtv};
        ctx->SetRenderTargets(1, rtvs, nullptr, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        Viewport vp; vp.Width = float(w); vp.Height = float(h);
        ctx->SetViewports(1, &vp, w, h);
        ctx->SetPipelineState(pointPso);
        const float kx = 2.f / float(w), ky = 2.f / float(h);
        std::vector<Point> pts; pts.reserve(std::min<size_t>(Chunk, texels.size()));
        for (size_t at = 0; at < texels.size();)
        {
            pts.clear();
            for (; at < texels.size() && pts.size() < Chunk; ++at)
            {
                const uint32_t x = uint32_t(at % w), y = uint32_t(at / w);
                pts.push_back({(float(x) + 0.5f) * kx - 1.f, 1.f - (float(y) + 0.5f) * ky, texels[at]});
            }
            ctx->UpdateBuffer(pointBuf, 0, uint32_t(pts.size() * sizeof(Point)), pts.data(), RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
            IBuffer *bufs[]{pointBuf};
            ctx->SetVertexBuffers(0, 1, bufs, nullptr, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, SET_VERTEX_BUFFERS_FLAG_RESET);
            ctx->SetRenderTargets(1, rtvs, nullptr, RESOURCE_STATE_TRANSITION_MODE_TRANSITION); // the copy above ended the pass
            ctx->SetViewports(1, &vp, w, h);
            DrawAttribs a(uint32_t(pts.size()), DRAW_FLAG_NONE);
            ctx->Draw(a);
        }
        ctx->SetRenderTargets(0, nullptr, nullptr, RESOURCE_STATE_TRANSITION_MODE_NONE);
        if (!fenceStuck && drawnUploads++ < 1000000) Note(" drawn%ux%u", w, h);
    }

    IShaderResourceBinding *Binding(ITexture *tex, std::array<RefCntAutoPtr<IShaderResourceBinding>, 8> &srb, uint32_t sampler, bool mip)
    {
        auto &b = srb[sampler];
        if (!b)
        {
            RefCntAutoPtr<ITextureView> view;
            TextureViewDesc vd; vd.ViewType = TEXTURE_VIEW_SHADER_RESOURCE; vd.TextureDim = RESOURCE_DIM_TEX_2D;
            tex->CreateView(vd, &view);
            view->SetSampler(samplers[sampler | (mip ? 8u : 0u)]);
            signature->CreateShaderResourceBinding(&b, true);
            b->GetVariableByName(SHADER_TYPE_PIXEL, "g_Tex")->Set(view);
        }
        return b;
    }

    // PSO key: 0 ate, 1-4 blend, 5-6 zfunc(0 off,1 always,2 ge,3 gt), 7 zwrite, 8 colour, 9-11 stencil, 12 mask target
    // Bits 13-26 name a shader made for exactly these draws (see Variant). It is built on a worker;
    // until it is ready, and on drivers that refuse it, the general shader draws the same picture.
    static constexpr uint32_t BaseKey = 0x1fff;
    static uint32_t Variant(uint32_t flags, bool ate)
    {
        uint32_t v = flags & 1 ? flags & 15 : 0;                    // texture function
        if (ate) v |= flags & 7 << 4;                               // alpha test method
        v |= (flags >> 17 & 1) << 7 | (flags & 1 ? flags >> 18 & 1 : 0) << 8 | (flags >> 19 & 1) << 9; // fog, mask source, fixed alpha
        v |= (flags >> 28 & 7) << 10;                               // blend mode
        return v << 13 | 1u << 26;
    }
    static uint32_t VariantFlags(uint32_t key)
    {
        const uint32_t v = key >> 13;
        return (v & 0x7f) | (v >> 7 & 7) << 17 | (v >> 10 & 7) << 28;
    }
    std::thread specThread;
    std::mutex specMutex;
    std::condition_variable specWake;
    std::vector<uint32_t> specWanted;
    std::vector<std::pair<uint32_t, RefCntAutoPtr<IPipelineState>>> specDone;
    std::atomic<bool> specReady{false};
    bool specStop = false, spec = true, bgPso = true;
    std::unordered_set<uint32_t> dropped;
    std::unordered_set<uint32_t> specAsked, refused;
    void SpecWorker()
    {
        std::unique_lock lock(specMutex);
        for (;;)
        {
            specWake.wait(lock, [&] { return specStop || !specWanted.empty(); });
            if (specStop) return;
            const uint32_t key = specWanted.back(); specWanted.pop_back();
            lock.unlock();
            if (!(key >> 13)) // a general pipeline known from an earlier race
            {
                auto made = MakePso(key, ps[key & 1]);
                lock.lock();
                specDone.emplace_back(key, made); specReady = true;
                continue;
            }
            char text[16]; std::snprintf(text, sizeof text, "0x%x", VariantFlags(key));
            ShaderMacro macros[] = {{"SPEC", text}, {key & 1 ? "ATE" : "PLAIN", "1"}, {"SAFE_UV", "1"}};
            ShaderCreateInfo ci;
            ci.SourceLanguage = SHADER_SOURCE_LANGUAGE_HLSL; ci.Source = HwSource(); ci.EntryPoint = "main";
            ci.Desc.UseCombinedTextureSamplers = true; ci.Desc.ShaderType = SHADER_TYPE_PIXEL; ci.Desc.Name = "HW GS PS variant";
            ci.Macros = ShaderMacroArray{macros, safeUv ? 3u : 2u};
            RefCntAutoPtr<IShader> shader; RefCntAutoPtr<IPipelineState> made;
            device->CreateShader(ci, &shader);
            if (shader) made = MakePso(key & BaseKey, shader);
            lock.lock();
            specDone.emplace_back(key, made); specReady = true;
        }
    }
    // Making a pipeline in the middle of a race costs up to 0.1 s. Every one ever needed is noted in a
    // file and made in the background at the next start, before the first race.
    void LoadKeys()
    {
#if defined(__ANDROID__)
        std::vector<uint32_t> base, variants;
        for (uint32_t k : KnownKeys) if (specAsked.insert(k).second) (k >> 13 ? variants : base).push_back(k);
        if (FILE *f = std::fopen(KeyFile().c_str(), "r"))
        {
            for (unsigned k; specAsked.size() < 512 && std::fscanf(f, "%x", &k) == 1;)
                if (k < 1u << 27 && specAsked.insert(k).second) (k >> 13 ? variants : base).push_back(k);
            std::fclose(f);
        }
        if (!spec) variants.clear();
        if (!bgPso) variants.clear(), base.clear();
        specWanted = variants; specWanted.insert(specWanted.end(), base.begin(), base.end()); // taken from the back
        if (!specWanted.empty()) specThread = std::thread([this] { SpecWorker(); });
#endif
    }
    void SaveKey(uint32_t key)
    {
#if defined(__ANDROID__)
        std::thread([key] { if (FILE *f = std::fopen(KeyFile().c_str(), "a")) { std::fprintf(f, "%x%c", key, 10); std::fclose(f); } }).detach(); // storage can be slow
#endif
        (void)key;
    }
    static constexpr uint32_t KnownKeys[] = {0xc3, 0x100, 0x102, 0x104, 0x10c, 0x140, 0x141, 0x142, 0x143, 0x144, 0x145, 0x148, 0x1a0, 0x1ac, 0x1c0, 0x1c1, 0x1c2, 0x1c3, 0x1c4, 0x1c5, 0x302, 0x346, 0x347, 0x400, 0x544, 0x7c7, 0x1100, 0x4000100, 0x400010c, 0x40001a0, 0x40001ac, 0x40001c0, 0x4001100, 0x40021c0, 0x4012100, 0x4012140, 0x40121c0, 0x4016100, 0x4052141, 0x40b21c1, 0x4212346, 0x4272347, 0x42d27c7, 0x4800102, 0x4800104, 0x4800142, 0x4800144, 0x48001c2, 0x4800544, 0x4802142, 0x4812142, 0x4812144, 0x4812148, 0x48121c2, 0x48121c4, 0x4840143, 0x4852143, 0x4852145, 0x48a01c3, 0x48b20c3, 0x48b21c3, 0x48b21c5, 0x4c00102, 0x4c00144, 0x4c001c2, 0x4c12142, 0x4c12148, 0x4c121c2, 0x4c12302, 0x4c52143, 0x4cb21c3, 0x6c00400}; // used by races on all 15 tracks
    static std::string KeyFile() { return rr_path::file("pipelines-1.txt"); } // new number when keys change meaning
    static int TestMode()
    {
        static const int envTest = [] { const char *e = std::getenv("PS2_HW_TESTMODE"); return e && *e ? std::atoi(e) : 0; }();
        return envTest ? envTest : rr_touch::hwTestMode.load(std::memory_order_relaxed);
    }
    IPipelineState *Pso(uint32_t key)
    {
        if (specReady.exchange(false))
        {
            std::lock_guard lock(specMutex);
            for (auto &[k, made] : specDone) if (made) psos[k] = made; else Warn("shader variant refused", k);
            specDone.clear();
        }
        if ((key >> 13) && rr_touch::hwNoSpec.load(std::memory_order_relaxed)) return Pso(key & BaseKey); // a test report's picture: the general shader
        // Black cars on Adreno 8xx (#161 #164 #167 #172; replays of the same frames white on PC): which draws make them black.
        // 1 darkening blends (3, 6) left out, 2 each pass submitted on its own, 3 the GPU idled after each pass (Execute),
        // 4 stencil off, 5 depth test off. PC replay of #164 with 5: black car and a big white haze, as on the phones.
        // From a test report (rr_touch::hwTestMode) or PS2_HW_TESTMODE (replays on PC).
        if (const int tm = TestMode(); tm && !(key >> 12 & 1))
        {
            const uint32_t bl = key >> 1 & 15;
            if (tm == 1 && (bl == 3 || bl == 6)) return nullptr;
            if (tm == 4 && (key >> 9 & 7)) return Pso(key & ~(7u << 9));
            if (tm == 5 && (key >> 5 & 3) >= 2) return Pso((key & ~(3u << 5)) | 1u << 5);
        }
        if (!dropped.empty() && dropped.contains(key & BaseKey)) return nullptr; // before the cache: pipelines made in the background are in it
        if (const auto it = psos.find(key); it != psos.end()) return it->second;
        if (key >> 13)
        {
            if (spec && specAsked.insert(key).second)
            {
                if (!specThread.joinable() && bgPso) specThread = std::thread([this] { SpecWorker(); });
                { std::lock_guard lock(specMutex); specWanted.push_back(key); }
                specWake.notify_one(); SaveKey(key);
            }
            return Pso(key & BaseKey);
        }
        if (refused.contains(key)) return nullptr;
        const auto begun = std::chrono::steady_clock::now();
        auto made = MakePso(key, ps[key & 1]);
        if (specAsked.insert(key).second) SaveKey(key);
        std::fprintf(stderr, "[pso] %x made while drawing, %.0f ms%c", key, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begun).count(), 10);
        if (!made) { refused.insert(key); Warn("pipeline refused", key); return nullptr; } // lose these draws, not the game
        return psos[key] = made;
    }
    RefCntAutoPtr<IPipelineState> MakePso(uint32_t key, IShader *pixel)
    {
        RefCntAutoPtr<IPipelineState> p;
        GraphicsPipelineStateCreateInfo ci;
        ci.PSODesc.Name = "HW GS pipeline"; ci.PSODesc.PipelineType = PIPELINE_TYPE_GRAPHICS;
        auto &g = ci.GraphicsPipeline;
        const bool mask = key >> 12 & 1;
        g.NumRenderTargets = 1; g.RTVFormats[0] = TEX_FORMAT_RGBA8_UNORM;
        g.DSVFormat = (mask && !maskDepth) || noDepth ? TEX_FORMAT_UNKNOWN : depthFormat;
        g.PrimitiveTopology = PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        g.RasterizerDesc.CullMode = CULL_MODE_NONE;
        g.RasterizerDesc.ScissorEnable = true;
        g.RasterizerDesc.DepthClipEnable = true;
        const uint32_t zf = key >> 5 & 3;
        g.DepthStencilDesc.DepthEnable = !mask && zf != 0 && !noDepth;
        g.DepthStencilDesc.DepthWriteEnable = (key >> 7 & 1) && !noDepth;
        g.DepthStencilDesc.DepthFunc = zf == 2 ? COMPARISON_FUNC_GREATER_EQUAL : zf == 3 ? COMPARISON_FUNC_GREATER : COMPARISON_FUNC_ALWAYS;
        const uint32_t st = key >> 9 & 7; // bit0 test, bit1 write, bit2 test value
        if (st && !mask && !noDepth && depthStencil)
        {
            auto &d = g.DepthStencilDesc;
            d.StencilEnable = true;
            StencilOpDesc op;
            op.StencilFunc = st & 1 ? COMPARISON_FUNC_EQUAL : COMPARISON_FUNC_ALWAYS;
            op.StencilPassOp = !(st & 2) ? STENCIL_OP_KEEP : !(st & 1) ? STENCIL_OP_REPLACE : st & 4 ? STENCIL_OP_KEEP : STENCIL_OP_INCR_SAT;
            d.FrontFace = d.BackFace = op;
        }
        auto &b = g.BlendDesc.RenderTargets[0];
        b.RenderTargetWriteMask = key >> 8 & 1 && (key >> 1 & 15) != 8 ? COLOR_MASK_RGB : COLOR_MASK_NONE;
        const uint32_t blend = key >> 1 & 15;
        if (blend && blend != 8) // 8 keeps the old colour; some PowerVR drivers refuse Zero/One blending
        {
            static constexpr struct { BLEND_FACTOR s, d; BLEND_OPERATION op; } T[] = {
                {BLEND_FACTOR_ONE, BLEND_FACTOR_ZERO, BLEND_OPERATION_ADD},
                {BLEND_FACTOR_ONE, BLEND_FACTOR_INV_SRC_ALPHA, BLEND_OPERATION_ADD},  // 1 lerp
                {BLEND_FACTOR_ONE, BLEND_FACTOR_ONE, BLEND_OPERATION_ADD},            // 2 add
                {BLEND_FACTOR_ZERO, BLEND_FACTOR_INV_SRC_ALPHA, BLEND_OPERATION_ADD}, // 3 darken
                {BLEND_FACTOR_ONE, BLEND_FACTOR_ONE, BLEND_OPERATION_REV_SUBTRACT},   // 4 subtract
                {BLEND_FACTOR_ONE, BLEND_FACTOR_SRC_ALPHA, BLEND_OPERATION_ADD},      // 5 src + dst*a
                {BLEND_FACTOR_ZERO, BLEND_FACTOR_SRC_ALPHA, BLEND_OPERATION_ADD},     // 6 dst*a
                {BLEND_FACTOR_DEST_COLOR, BLEND_FACTOR_ONE, BLEND_OPERATION_ADD},     // 7 dst*(1+a)
                {BLEND_FACTOR_ZERO, BLEND_FACTOR_ONE, BLEND_OPERATION_ADD},           // 8 dst
            };
            b.BlendEnable = true;
            b.SrcBlend = T[blend].s; b.DestBlend = T[blend].d; b.BlendOp = T[blend].op;
        }
        LayoutElement layout[] = {{0, 0, 3, VT_FLOAT32, False}, {1, 0, 4, VT_UINT8, True}, {2, 0, 3, VT_FLOAT32, False},
            {3, 0, 1, VT_UINT32, False}, {4, 0, 4, VT_UINT8, True}};
        g.InputLayout.LayoutElements = layout; g.InputLayout.NumElements = 5;
        ci.pVS = vs; ci.pPS = pixel;
        IPipelineResourceSignature *sigs[] = {signature};
        ci.ppResourceSignatures = sigs; ci.ResourceSignaturesCount = 1;
        device->CreateGraphicsPipelineState(ci, &p);
        return p;
    }

    void MakeTarget(Target &t, uint32_t w, uint32_t h)
    {
        TextureDesc d;
        d.Name = "HW GS target"; d.Type = RESOURCE_DIM_TEX_2D;
        d.Width = w * sx; d.Height = h * sy; d.Format = TEX_FORMAT_RGBA8_UNORM;
        d.BindFlags = BIND_RENDER_TARGET | BIND_SHADER_RESOURCE; d.Usage = USAGE_DEFAULT;
        device->CreateTexture(d, nullptr, &t.tex);
        if (!t.tex) throw std::runtime_error("HW GS: target creation failed");
        t.w = w; t.h = h;
    }
    Target *GetTarget(const GSFrameReg &f, uint32_t maxY)
    {
        const uint32_t fbw = std::max(f.fbw, 1u);
        auto &t = targets[f.fbp | fbw << 16];
        const uint32_t h = maxY >= 256 ? 512 : 256;
        if (!t || t->h < h)
        {
            if (t) { Execute(); ctx->Flush(); }
            t = std::make_unique<Target>();
            t->fbp = f.fbp; t->fbw = fbw;
            MakeTarget(*t, fbw * 64, h);
            if (!fenceStuck) Note(" newtarget%x %ux%u", f.fbp, fbw * 64, h);
        }
        return t.get();
    }
    ITexture *GetDepth(uint32_t w, uint32_t h)
    {
        auto &z = depths[w | h << 16];
        if (!z)
        {
            TextureDesc d;
            d.Name = "HW GS depth"; d.Type = RESOURCE_DIM_TEX_2D;
            d.Width = w * sx; d.Height = h * sy; d.Format = depthFormat;
            d.BindFlags = BIND_DEPTH_STENCIL; d.Usage = USAGE_DEFAULT;
            device->CreateTexture(d, nullptr, &z);
            if (!z) throw std::runtime_error("HW GS: depth creation failed");
            auto *dsv = z->GetDefaultView(TEXTURE_VIEW_DEPTH_STENCIL);
            ctx->SetRenderTargets(0, nullptr, dsv, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
            ctx->ClearDepthStencil(dsv, depthStencil ? CLEAR_DEPTH_FLAG | CLEAR_STENCIL_FLAG : CLEAR_DEPTH_FLAG, 0.f, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        }
        return z;
    }

    // ---- textures -----------------------------------------------------
    uint32_t ReadRaw(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const
    {
        const auto w32 = [&] { uint32_t v; std::memcpy(&v, vram + (GSPSMCT32::addrPSMCT32(base, std::max(bw, 1u), x, y) & (VramSize - 4)), 4); return v; };
        const auto h16 = [&](uint32_t a) { uint16_t v; std::memcpy(&v, vram + (a & (VramSize - 2)), 2); return uint32_t(v); };
        switch (psm)
        {
        case GS_PSM_CT32: return w32();
        case GS_PSM_CT24: return w32() & 0xffffff;
        case GS_PSM_CT16: return h16(GSPSMCT16::addrPSMCT16(base, std::max(bw, 1u), x, y));
        case GS_PSM_CT16S: return h16(GSPSMCT16::addrPSMCT16S(base, std::max(bw, 1u), x, y));
        case GS_PSM_T8: return vram[GSPSMT8::addrPSMT8(base, bw, x, y) & (VramSize - 1)];
        case GS_PSM_T4: { const uint32_t a = GSPSMT4::addrPSMT4(base, bw, x, y); return vram[(a >> 1) & (VramSize - 1)] >> ((a & 1) * 4) & 15; }
        case GS_PSM_T8H: return w32() >> 24;
        case GS_PSM_T4HL: return w32() >> 24 & 15;
        case GS_PSM_T4HH: return w32() >> 28;
        default: return 0;
        }
    }
    static uint32_t Expand(const GSTexaReg &a, uint32_t psm, uint32_t v)
    {
        if (psm == GS_PSM_CT32) return v;
        if (psm == GS_PSM_CT24) return v | uint32_t(a.aem && v == 0 ? 0 : a.ta0) << 24;
        const uint32_t rgb = (v & 31) << 3 | (v >> 5 & 31) << 11 | (v >> 10 & 31) << 19;
        return rgb | uint32_t(v & 32768 ? a.ta1 : a.aem && !(v & 32767) ? 0 : a.ta0) << 24;
    }
    // TEXCLUT is only for CSM2 palettes; a CSM1 one (all this game uses) lies at CBP. Read for both, one rubbish write to it turned
    // every picture to coloured noise for good, the HUD too (#204, #694, Mali-G52; seen in their GS captures).
    static GSTexClutReg PaletteAt(const GSDrawState &s)
    {
        static const bool old = [] { const char *v = std::getenv("PS2_TEST_CLUT_OLD"); return v && *v == '1'; }();
        return s.context.tex0.csm || old ? s.texclut : GSTexClutReg{};
    }
    static uint32_t ClutIndex(const GSTex0Reg &t, uint32_t index)
    {
        if (t.csm) return index;
        const bool p16 = t.cpsm == GS_PSM_CT16 || t.cpsm == GS_PSM_CT16S;
        index = (index + ((t.csa & (p16 ? 31u : 15u)) << 4)) & (p16 ? 511u : 255u);
        return (index & ~24u) | (index & 8) << 1 | (index & 16) >> 1;
    }
    uint32_t Clut(const GSDrawState &s, uint32_t index) const
    {
        const auto &t = s.context.tex0;
        index = ClutIndex(t, index);
        return Expand(s.texa, t.cpsm, ReadRaw(t.cpsm, t.cbp, std::max(uint32_t(PaletteAt(s).cbw), 1u),
            PaletteAt(s).cou + (index & 15), PaletteAt(s).cov + (index >> 4)));
    }
    static void AddPages(std::bitset<512> &set, uint32_t psm, uint32_t base, uint32_t bw, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1)
    {
        const bool indexed = psm == GS_PSM_T8 || psm == GS_PSM_T4;
        const uint32_t pw = indexed ? 128 : 64;
        const uint32_t ph = psm == GS_PSM_T4 ? 128 : psm == GS_PSM_T8 || psm == GS_PSM_CT16 || psm == GS_PSM_CT16S ||
            psm == GS_PSM_Z16 || psm == GS_PSM_Z16S ? 64 : 32;
        const uint32_t row = std::max(indexed ? bw >> 1 : bw, 1u);
        for (uint32_t y = y0 / ph; y <= y1 / ph; ++y)
            for (uint32_t x = x0 / pw; x <= x1 / pw; ++x)
            {
                const uint32_t p = (base >> 5) + y * row + x;
                set.set(p & 511); if (base & 31) set.set((p + 1) & 511);
            }
    }
    // Texel offsets inside one memory page; pages and the base just add to them.
    struct PageLayout { uint32_t xs, ys; std::vector<uint16_t> at; };
    template <class F> static PageLayout MakeLayout(uint32_t xs, uint32_t ys, F f)
    {
        PageLayout l{xs, ys, std::vector<uint16_t>(size_t(1) << (xs + ys))};
        for (uint32_t y = 0; y < 1u << ys; ++y)
            for (uint32_t x = 0; x < 1u << xs; ++x) l.at[y << xs | x] = uint16_t(f(x, y));
        return l;
    }
    void Decode(const GSDrawState &s, uint32_t w, uint32_t h, uint8_t &lo, uint8_t &hi)
    {
        static const PageLayout l32 = MakeLayout(6, 5, [](uint32_t x, uint32_t y) { return GSPSMCT32::addrPSMCT32(0, 1, x, y); });
        static const PageLayout l16 = MakeLayout(6, 6, [](uint32_t x, uint32_t y) { return GSPSMCT16::addrPSMCT16(0, 1, x, y); });
        static const PageLayout l16s = MakeLayout(6, 6, [](uint32_t x, uint32_t y) { return GSPSMCT16::addrPSMCT16S(0, 1, x, y); });
        static const PageLayout l8 = MakeLayout(7, 6, [](uint32_t x, uint32_t y) { return GSPSMT8::addrPSMT8(0, 2, x, y); });
        static const PageLayout l4 = MakeLayout(7, 7, [](uint32_t x, uint32_t y) { return GSPSMT4::addrPSMT4(0, 2, x, y); });
        const auto &t = s.context.tex0;
        const bool pal = IsPalette(t.psm);
        std::array<uint32_t, 256> clut{};
        if (pal) for (uint32_t i = 0; i < (t.psm == GS_PSM_T8 || t.psm == GS_PSM_T8H ? 256u : 16u); ++i) clut[i] = Clut(s, i);
        decoded.resize(size_t(w) * h);
        uint32_t low = 0xffffffffu, high = 0;
        const auto walk = [&](const PageLayout &l, uint32_t shift, uint32_t pageUnit, uint32_t blockUnit, auto texel)
        {
            const uint32_t row = std::max(uint32_t(t.tbw) >> shift, 1u);
            for (uint32_t y = 0; y < h; ++y)
            {
                uint32_t *out = decoded.data() + size_t(y) * w;
                const uint16_t *at = l.at.data() + ((y & ((1u << l.ys) - 1)) << l.xs);
                uint32_t base = t.tbp0 * blockUnit + (y >> l.ys) * row * pageUnit;
                for (uint32_t x = 0; x < w; base += pageUnit)
                {
                    const uint32_t n = std::min(w - x, 1u << l.xs);
                    for (uint32_t i = 0; i < n; ++i)
                    {
                        const uint32_t c = texel(base + at[i]);
                        out[x + i] = c; low = std::min(low, c >> 24); high = std::max(high, c >> 24);
                    }
                    x += n;
                }
            }
        };
        const auto word = [&](uint32_t a) { uint32_t v; std::memcpy(&v, vram + (a & (VramSize - 4)), 4); return v; };
        const auto half = [&](uint32_t a) { uint16_t v; std::memcpy(&v, vram + (a & (VramSize - 2)), 2); return Expand(s.texa, t.psm, v); };
        switch (t.psm)
        {
        case GS_PSM_CT32: walk(l32, 0, 8192, 256, word); break;
        case GS_PSM_CT24: walk(l32, 0, 8192, 256, [&](uint32_t a) { return Expand(s.texa, GS_PSM_CT24, word(a) & 0xffffff); }); break;
        case GS_PSM_CT16: walk(l16, 0, 8192, 256, half); break;
        case GS_PSM_CT16S: walk(l16s, 0, 8192, 256, half); break;
        case GS_PSM_T8: walk(l8, 1, 8192, 256, [&](uint32_t a) { return clut[vram[a & (VramSize - 1)]]; }); break;
        case GS_PSM_T4: walk(l4, 1, 16384, 512, [&](uint32_t a) { return clut[vram[(a >> 1) & (VramSize - 1)] >> ((a & 1) * 4) & 15]; }); break;
        case GS_PSM_T8H: walk(l32, 0, 8192, 256, [&](uint32_t a) { return clut[word(a) >> 24]; }); break;
        case GS_PSM_T4HL: walk(l32, 0, 8192, 256, [&](uint32_t a) { return clut[word(a) >> 24 & 15]; }); break;
        case GS_PSM_T4HH: walk(l32, 0, 8192, 256, [&](uint32_t a) { return clut[word(a) >> 28]; }); break;
        default: // unknown format: all texels read as zero
        {
            const uint32_t c = pal ? clut[0] : Expand(s.texa, t.psm, 0);
            std::fill(decoded.begin(), decoded.end(), c); low = high = c >> 24;
        }
        }
        lo = uint8_t(low); hi = uint8_t(high);
        static const bool check = std::getenv("PS2_HW_TEXCHECK") != nullptr;
        if (check)
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w; ++x)
                {
                    const uint32_t v = ReadRaw(t.psm, t.tbp0, t.tbw, x, y);
                    if ((pal ? clut[v & 255] : Expand(s.texa, t.psm, v)) == decoded[y * w + x]) continue;
                    std::fprintf(stderr, "[hwtex] DIFFERS psm %x tbp %x tbw %u at %u,%u\n", unsigned(t.psm), unsigned(t.tbp0), unsigned(t.tbw), x, y);
                    return;
                }
    }
    std::array<uint64_t, 3> Hash(uint32_t w, uint32_t h, bool mip) const
    {
        const auto rot = [](uint64_t v) { return v << 29 | v >> 35; };
        uint64_t a = 0x9e3779b97f4a7c15ull, b = 0xc2b2ae3d27d4eb4full;
        size_t i = 0; const size_t n = decoded.size();
        for (; i + 4 <= n; i += 4)
        {
            uint64_t v[2]; std::memcpy(v, &decoded[i], 16);
            a = rot(a ^ v[0] * 0x87c37b91114253d5ull) * 0x9fb21c651e98df25ull + v[1];
            b = rot(b ^ v[1] * 0x4cf5ad432745937full) * 0xd6e8feb86659fd93ull + v[0];
        }
        for (; i < n; ++i) { a = rot(a ^ decoded[i]) * 0x9fb21c651e98df25ull; b = rot(b + decoded[i]) * 0xd6e8feb86659fd93ull; }
        return {a ^ a >> 32, b ^ b >> 29, uint64_t(w) | uint64_t(h) << 20 | uint64_t(mip) << 40};
    }
    Texture *GetTexture(const GSDrawState &s, bool mip)
    {
        const auto &t = s.context.tex0;
        const bool pal = IsPalette(t.psm);
        const uint32_t csize = pal ? t.cpsm : t.psm;
        const uint64_t texa = csize == GS_PSM_CT32 ? 0 : uint64_t(s.texa.ta0) | uint64_t(s.texa.aem) << 8 | uint64_t(s.texa.ta1) << 16 | 1ull << 24;
        // Wide menu pictures. With the wide pictures from files any 512x448 or larger texture may be matched against them (the
        // main menu's own picture is not drawn as sprites; the car paint matches none). Made on the phone (a player's ISO without
        // them) only a flat picture (sprites) is widened: the 512x512 car paint on the car select screen was widened too, its
        // sides blurred and darkened (black patches on the car, #167/#172/#174).
        const bool menuShape = s.textureWidth == 512 && s.textureHeight >= 448 && (s.prim.type == GS_PRIM_SPRITE || rr_touch::menuFiles.load(std::memory_order_relaxed));
        const std::array<uint64_t, 4> key{
            uint64_t(t.tbp0) | uint64_t(t.tbw) << 14 | uint64_t(t.psm) << 20 | uint64_t(s.textureWidth) << 28 | uint64_t(s.textureHeight) << 40 | uint64_t(mip) << 52 | uint64_t(menuShape) << 53,
            pal ? uint64_t(t.cbp) | uint64_t(t.cpsm) << 14 | uint64_t(t.csm) << 20 | uint64_t(t.csa) << 24 : 0,
            pal ? uint64_t(PaletteAt(s).cbw) | uint64_t(PaletteAt(s).cou) << 8 | uint64_t(PaletteAt(s).cov) << 16 : 0, texa};
        auto &e = textures[key];
        e.used = presents + 1;
        bool fresh = !e.image;
        if (!fresh && e.checked != stamp)
        {
            uint64_t newest = 0;
            for (auto p : e.pages) newest = std::max(newest, pageStamp[p]);
            e.checked = stamp;
            fresh = newest > e.stamp;
        }
        // Self-check: now and then a texture whose pages kept their stamps is read again from VRAM. A different picture means
        // VRAM changed with no stamp, and the old picture would stay until a setting emptied the cache (cars with black or
        // jumbled paint, #49/#78/#81). Named in the log and drawn from VRAM again. PS2_HW_STALECHECK=0 turns it off.
        const uint32_t w = s.textureWidth, h = s.textureHeight;
        bool recheck = false;
        // Test (PS2_HW_TEXFRESH=1): every texture read again from VRAM each frame it is used, no cache trusted.
        static const bool everyFrame = [] { const char *v = std::getenv("PS2_HW_TEXFRESH"); return v && *v == '1'; }();
        if (!fresh && everyFrame && e.verified != presents) recheck = true;
        else if (!fresh && staleCheck && e.verified + 120 <= presents)
        {
            if (checkAt != presents) { checkAt = presents; checkLeft = 65536; } // texels read again per frame, at most
            // A texture over the limit (512x512 car and menu sheets) was never checked: it may take a whole frame's turn.
            if (w * h <= checkLeft) { checkLeft -= w * h; recheck = true; }
            else if (checkLeft == 65536) { checkLeft = 0; recheck = true; }
        }
        uint8_t lo = 255, hi = 0;
        std::array<uint64_t, 3> sum{};
        if (!fresh && e.image && e.image->filmed && !Filming()) fresh = true; // the film is over and the picture still stands: wide now
        if (fresh || recheck)
        {
            Decode(s, w, h, lo, hi);
            sum = Hash(w, h, mip); sum[2] |= uint64_t(menuShape) << 41;
            if (recheck && sum != e.image->hash)
            {
                if (++staleSeen <= 20)
                    std::fprintf(stderr, "[hwtex] stale: texture tbp %x tbw %u psm %x %ux%u cbp %x cpsm %x changed in VRAM with no page stamp (right %llu frames ago)%c",
                        unsigned(t.tbp0), unsigned(t.tbw), unsigned(t.psm), w, h, unsigned(t.cbp), unsigned(t.cpsm), (unsigned long long)(presents - e.verified), 10);
                fresh = true;
            }
            e.verified = presents;
        }
        if (fresh)
        {
            auto &image = images[sum];
            if (image && image->filmed && !Filming()) image.reset();
            if (!image)
            {
                static const bool log = std::getenv("PS2_HW_TEXLOG") != nullptr;
                if (log) std::fprintf(stderr, "[hwtex] %s tbp %x psm %x %ux%u cbp %x\n", e.image ? "changed" : "new", unsigned(t.tbp0), unsigned(t.psm), w, h, unsigned(t.cbp));
                auto made = std::make_shared<Texture>();
                made->amin = lo; made->amax = hi; made->hash = sum; made->born = presents;
                std::vector<uint32_t> wider; uint32_t ww = 0, wh = 0;
                auto menu = menuShape && rr_gfx::get(rr_gfx::gScreen) < 3 ? rr_touch::menuPicture.load() : nullptr;
                if (menu && Filming()) { menu = nullptr; made->filmed = true; } // never for a film's frames (#403)
                if (menu && menu(decoded, w, h, wider, ww, wh)) { MakeTexture(*made, ww, wh, std::move(wider), mip); made->wide = true; }
                else if (hd && w * h <= 65536 && w >= 8 && h >= 8) MakeTexture(*made, w * 2, h * 2, Upscale(decoded, w, h), mip);
                else MakeTexture(*made, w, h, decoded, mip);
                image = std::move(made);
                ++uploads; rr_touch::texMade.fetch_add(1, std::memory_order_relaxed);
            }
            // A film is a new 512x448 picture (0.9 MB) in the same place for every frame it shows. The cache kept each one until the
            // next clean-up (every 300 presents): some 270 MB of GPU memory, with Android closing the game on phones with 3 GB
            // (PowerVR GE8320 on Android 11, 20-40 s after the start, #175-#298). A large picture replaced soon after it was made
            // is let go at once; the frame being drawn still holds it. PS2_HW_FILMKEEP=1: as before (a test).
            static const bool keepFilm = [] { const char *v = std::getenv("PS2_HW_FILMKEEP"); return v && *v == '1'; }();
            if (e.image && e.image != image && !keepFilm && e.image->bytes >= 512u << 10 && e.image->born + 120 > presents)
            {
                // So a film is on: at once when the game has just opened one, else after three such frames in half a second.
                static uint32_t last = 0; static int run = 0; const uint32_t now = rr_touch::now();
                run = now - last < 500 ? run + 1 : 1; last = now;
                if (const uint32_t opened = rr_touch::filmOpened.load(); !image->wide && (run >= 3 || (opened && now - opened < 4000))) rr_touch::filmTime = now;
                const auto was = e.image->hash; e.image = image;
                if (auto at = images.find(was); at != images.end() && at->second && std::count(keepAlive.begin(), keepAlive.end(), at->second) + 1 == at->second.use_count()) { Recycle(at->second); images.erase(at); ++filmDropped; }
            }
            e.image = image;
            if (e.pages.empty())
            {
                std::bitset<512> set;
                AddPages(set, t.psm, t.tbp0, t.tbw, 0, 0, w - 1, h - 1);
                if (pal) AddPages(set, t.cpsm, t.cbp, std::max(uint32_t(PaletteAt(s).cbw), 1u), PaletteAt(s).cou, PaletteAt(s).cov, PaletteAt(s).cou + 15u, PaletteAt(s).cov + 31u);
                for (uint32_t i = 0; i < 512; ++i) if (set[i]) e.pages.push_back(uint16_t(i));
            }
            e.stamp = e.checked = stamp;
        }
        // Test (PS2_HW_TEXDRAWN=1): a texture read from VRAM pages a target drew on the GPU sees what the CPU copy held,
        // not the drawing (no page stamp follows a GPU draw). Named once per texture and target.
        if (static const bool watch = std::getenv("PS2_HW_TEXDRAWN") != nullptr; watch)
            for (auto &[k, tg] : targets)
            {
                if (!tg->drawn) continue;
                bool hit = false;
                for (auto p : e.pages) { const uint32_t rel = (p - tg->fbp) & 511, row = rel / std::max(tg->fbw, 1u), col = rel % std::max(tg->fbw, 1u); if (row < (tg->h + 31) / 32 && col < tg->fbw) { hit = true; break; } }
                if (!hit) continue;
                static std::set<std::pair<uint64_t, uint32_t>> said;
                if (said.insert({key[0] ^ key[1] * 31, k}).second)
                    std::fprintf(stderr, "[hwtex] texture tbp %x tbw %u psm %x %ux%u cbp %x reads target fbp %x fbw %u %ux%u drawn on the GPU%c", unsigned(t.tbp0), unsigned(t.tbw), unsigned(t.psm), unsigned(s.textureWidth), unsigned(s.textureHeight), pal ? unsigned(t.cbp) : 0u, tg->fbp, tg->fbw, tg->w, tg->h, 10);
            }
        e.image->used = presents + 1;
        if (e.image->wide) rr_touch::wideShown = rr_touch::now();
        if (e.image->wide || (s.textureWidth == 512 && s.textureHeight >= 448)) rr_touch::fullShown = rr_touch::now(); // a whole-screen picture (loading)
        keepAlive.push_back(e.image);
        return e.image.get();
    }
    // Phones with little memory keep fewer pictures: Android closes the game when it grows past about a third of the RAM.
#if defined(_WIN32)
    static long PageBytes() { return 4096; }
#else
    static long PageBytes() { return sysconf(_SC_PAGESIZE); }
#endif
    // A film's frames look like menu pictures (512x448). A slow phone needs 310 ms to make one wide, so the frames came 350 ms apart
    // and were never taken for a film (three new pictures in half a second): the opening ran at 3 to 5 pictures a second (#403,
    // Infinix X669C; #393, OPPO CPH2239). So the film files the game opens count first. PS2_TEST_FILMWIDE=1: as before (a test).
    static bool Filming()
    {
        static const bool off = [] { const char *v = std::getenv("PS2_TEST_FILMWIDE"); return v && *v == '1'; }();
        const uint32_t now = rr_touch::now(), opened = rr_touch::filmOpened.load(), seen = rr_touch::filmTime.load();
        return !off && ((opened && now - opened < 4000) || (seen && now - seen < 700));
    }
    static uint64_t TextureBudget()
    {
        if (const char *v = std::getenv("PS2_HW_BUDGET_MB"); v && *v) return uint64_t(std::atoi(v)) << 20; // a test: a small phone's budget
#if defined(_WIN32)
        const uint64_t ram = 0; // PC: no budget
#else
        const uint64_t ram = uint64_t(sysconf(_SC_PHYS_PAGES)) * uint64_t(sysconf(_SC_PAGESIZE)) >> 20; // MB
#endif
        return ram && ram < 3600 ? 64ull << 20 : ram && ram < 4600 ? 128ull << 20 : ram && ram < 6600 ? 256ull << 20 : 0;
    }
    const uint64_t budget = TextureBudget();
    uint32_t filmLook = 0; // when a film's picture was last looked at (is it still moving?)
    std::vector<std::shared_ptr<Texture>> filmPool; // film way 1: textures to write again once no pending draw holds them
    void Recycle(const std::shared_ptr<Texture> &t)
    {
#if defined(__ANDROID__)
        if (hw_share::filmWay.load(std::memory_order_relaxed) != 1 || !t->tex || t->tex->GetDesc().Usage != USAGE_DEFAULT) return;
        if (filmPool.size() >= 6) filmPool.erase(filmPool.begin());
        filmPool.push_back(t);
#endif
    }
#if defined(__ANDROID__)
    // Which of the renderer's steps make the GPU driver keep memory (android_leak.inl), each done 16 times the way a frame does it.
    int LeakTest(const std::function<void(const std::string &)> &say)
    {
        std::lock_guard lock(mutex);
        if (!hw_share::gpuKB || !paced) return 0;
        constexpr uint32_t w = 512, h = 448; constexpr int n = 16;
        const auto submit = [&] {
            SignalPace(); ctx->Flush(); ctx->FinishFrame(); device->ReleaseStaleResources();
            for (int i = 0; i < 400 && paced->GetCompletedValue() + 1 < paceSerial; ++i) std::this_thread::sleep_for(std::chrono::microseconds(500));
        };
        const auto settle = [&] {
            submit(); for (int i = 0; i < 2000 && paced->GetCompletedValue() < paceSerial; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            device->ReleaseStaleResources(); return hw_share::gpuKB(); };
        RefCntAutoPtr<ITexture> target, read;
        { TextureDesc d; d.Name = "leak target"; d.Type = RESOURCE_DIM_TEX_2D; d.Width = w; d.Height = h; d.Format = TEX_FORMAT_RGBA8_UNORM; d.BindFlags = BIND_RENDER_TARGET | BIND_SHADER_RESOURCE; device->CreateTexture(d, nullptr, &target);
          d.Name = "leak readback"; d.BindFlags = BIND_NONE; d.Usage = USAGE_STAGING; d.CPUAccessFlags = CPU_ACCESS_READ; device->CreateTexture(d, nullptr, &read); }
        if (!target || !read) { say("test: renderer textures refused"); return 0; }
        const auto clear = [&](int i) {
            ITextureView *rt[]{target->GetDefaultView(TEXTURE_VIEW_RENDER_TARGET)}; const float c[]{float(i % 8) / 8, 0, 0, 1};
            ctx->SetRenderTargets(1, rt, nullptr, RESOURCE_STATE_TRANSITION_MODE_TRANSITION); ctx->ClearRenderTarget(rt[0], c, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
            ctx->SetRenderTargets(0, nullptr, nullptr, RESOURCE_STATE_TRANSITION_MODE_NONE); };
        const auto measure = [&](const char *what, const std::function<void(int)> &once) {
            if (paced->GetCompletedValue() < paceSerial) { say(std::string("test: ") + what + " left out, the GPU does not finish"); return 1e6; }
            for (int i = 0; i < 4; ++i) { once(i); submit(); }
            const long a = settle(); for (int i = 0; i < n; ++i) { once(i); submit(); }
            const double each = double(settle() - a) / n; char line[160];
            std::snprintf(line, sizeof line, "test: %s %+.0f KB each, fence %llu of %llu", what, each, (unsigned long long)paced->GetCompletedValue(), (unsigned long long)paceSerial); say(line);
            return each; };
        // Does what was drawn or uploaded come back (two PowerVR phones showed only black, #309/#322)?
        const auto check = [&](const char *what, ITexture *from, uint32_t want) {
            if (paced->GetCompletedValue() < paceSerial) return;
            Box box(0, w, 0, h); CopyTextureAttribs a(from, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, read, RESOURCE_STATE_TRANSITION_MODE_TRANSITION); a.pSrcBox = &box;
            ctx->SetRenderTargets(0, nullptr, nullptr, RESOURCE_STATE_TRANSITION_MODE_NONE); ctx->CopyTexture(a); settle();
            MappedTextureSubresource m; ctx->MapTextureSubresource(read, 0, 0, MAP_READ, MAP_FLAG_DO_NOT_WAIT, nullptr, m); char line[160];
            if (!m.pData) { say(std::string("test: ") + what + " cannot be read back"); return; }
            uint32_t wrong = 0, sample = 0;
            for (uint32_t y = 0; y < h; y += 7) for (uint32_t x = 0; x < w; x += 5) if (const uint32_t v = reinterpret_cast<const uint32_t *>(static_cast<const uint8_t *>(m.pData) + y * m.Stride)[x]; v != want) { ++wrong; sample = v; }
            ctx->UnmapTextureSubresource(read, 0, 0);
            std::snprintf(line, sizeof line, "test: %s %s (%u wrong, %08x for %08x)", what, wrong ? "WRONG" : "right", wrong, sample, want); say(line); };
        measure("submit alone", [](int) {});
        measure("draw", clear);
        measure("draw and read back", [&](int i) {
            clear(i); Box box(0, w, 0, h); CopyTextureAttribs a(target, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, read, RESOURCE_STATE_TRANSITION_MODE_TRANSITION); a.pSrcBox = &box; ctx->CopyTexture(a); });
        {
            ITextureView *rt[]{target->GetDefaultView(TEXTURE_VIEW_RENDER_TARGET)}; const float c[]{1, 0, 1, 1};
            ctx->SetRenderTargets(1, rt, nullptr, RESOURCE_STATE_TRANSITION_MODE_TRANSITION); ctx->ClearRenderTarget(rt[0], c, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
            check("a cleared picture", target, 0xffff00ffu);
        }
        measure("three submits", [&](int i) { clear(i); ctx->Flush(); clear(i + 1); ctx->Flush(); });
        static constexpr const char *names[] = {"film frame as a new texture", "film frame in used textures", "film frame by points"};
        double best = 1e9; int choice = 0;
        for (int k = 0; k < 3; ++k)
        {
            hw_share::filmWay = k;
            const double each = measure(names[k], [&](int i) {
                auto t = std::make_shared<Texture>(); MakeTexture(*t, w, h, std::vector<uint32_t>(size_t(w) * h, 0xff000000u + uint32_t(i)), false); Recycle(t); });
            if (auto t = std::make_shared<Texture>(); true) { MakeTexture(*t, w, h, std::vector<uint32_t>(size_t(w) * h, 0xff3060c0u), false); check(names[k], t->tex, 0xff3060c0u); }
            if (best > 250 && each < best - 150) { best = each; choice = k; }
        }
        filmPool.clear(); hw_share::filmWay = 0; settle();
        return choice;
    }
#endif
    uint64_t filmDropped = 0; // large pictures let go as soon as the next one took their place
    void DropOldTextures()
    {
        const uint64_t keep = budget ? 120 : 600, keepImage = budget ? 60 : 180;
        std::erase_if(textures, [&](auto &e) { return !e.second.image || e.second.used + keep < presents; });
        std::erase_if(images, [&](auto &i) { return !i.second || (i.second.use_count() == 1 && i.second->used + keepImage < presents); });
        uint64_t total = 0;
        for (auto &[k, i] : images) total += i->bytes;
        if (budget && total > budget)
        {
            // Oldest first, none drawn in the last half second.
            std::vector<std::pair<uint64_t, decltype(textures)::iterator>> old;
            for (auto it = textures.begin(); it != textures.end(); ++it) if (it->second.used + 30 <= presents) old.emplace_back(it->second.used, it);
            std::sort(old.begin(), old.end(), [](auto &a, auto &b) { return a.first < b.first; });
            uint64_t freed = 0;
            for (auto &[used, it] : old)
            {
                if (total - freed <= budget * 3 / 4) break;
                if (it->second.image.use_count() == 2) freed += it->second.image->bytes; // only this entry and the image list hold it
                textures.erase(it);
            }
            std::erase_if(images, [&](auto &i) { return i.second.use_count() == 1 && i.second->used + 30 <= presents; });
            total = 0; for (auto &[k, i] : images) total += i->bytes;
        }
        if (presents % (rr_gfx::smallRam() ? 300 : 600) == 0) // (called every 300 presents) more often on a small phone: Android may end the game within seconds
        {
            long pages = 0, resident = 0;
            if (FILE *f = std::fopen("/proc/self/statm", "r")) { if (std::fscanf(f, "%ld %ld", &pages, &resident) != 2) resident = 0; std::fclose(f); }
            std::fprintf(stderr, "[mem] rss %ld MB, pictures %zu (%llu MB, limit %llu MB, %llu film frames let go), targets %zu, depths %zu, gpu behind %llu (waits %llu), stale %llu%c", resident * PageBytes() >> 20,
                images.size(), (unsigned long long)(total >> 20), (unsigned long long)(budget >> 20), (unsigned long long)filmDropped, targets.size(), depths.size(),
                (unsigned long long)behindMost, (unsigned long long)paceWaits, (unsigned long long)staleSeen, 10);
            behindMost = 0; paceWaits = 0;
#if defined(__ANDROID__)
            // Every third note (about 30 s), on its own thread (smaps can be long): where the memory is, the app's own (anon),
            // files, shared, and the GPU driver's mappings (Mali phones grew to 800 MB in a race, #114, pictures only 20-30 MB).
            static int notes = 0; static std::atomic<bool> busy{false};
            if ((stage >= 9 || ++notes % 3 == 1) && !busy.exchange(true)) // every note on the PowerVR steps 9-11
                std::thread([] {
                    long anon = 0, file = 0, shmem = 0, driver = 0;
                    if (FILE *f = std::fopen("/proc/self/status", "r"))
                    {
                        char l[160];
                        while (std::fgets(l, sizeof l, f)) { std::sscanf(l, "RssAnon: %ld", &anon); std::sscanf(l, "RssFile: %ld", &file); std::sscanf(l, "RssShmem: %ld", &shmem); }
                        std::fclose(f);
                    }
                    if (FILE *f = std::fopen("/proc/self/smaps", "r"))
                    {
                        char l[512]; bool ours = false; long kb;
                        while (std::fgets(l, sizeof l, f))
                            if (std::isxdigit(uint8_t(l[0])) && std::strchr(l, '-')) ours = std::strstr(l, "mali") || std::strstr(l, "kgsl") || std::strstr(l, "dmabuf") || std::strstr(l, "dma_buf") || std::strstr(l, "pvr");
                            else if (ours && std::sscanf(l, "Rss: %ld", &kb) == 1) driver += kb;
                        std::fclose(f);
                    }
                    std::fprintf(stderr, "[mem] split: anon %ld MB, files %ld MB, shared %ld MB, driver mappings %ld MB%c", anon >> 10, file >> 10, shmem >> 10, driver >> 10, 10);
                    // #186 (PowerVR): killed at pss 1.3 GB with rss near 200 MB: the GPU's memory is not in rss. Pss, dma-buf handles
                    // (their size from fdinfo), PowerVR driver handles and the phone's free memory.
                    long pss = 0, avail = 0, dmabuf = 0, dmaCount = 0, pvrCount = 0;
                    if (FILE *f = std::fopen("/proc/self/smaps_rollup", "r")) { char l[160]; while (std::fgets(l, sizeof l, f)) std::sscanf(l, "Pss: %ld", &pss); std::fclose(f); }
                    if (pss > 0) { hw_share::pssAnonKB = anon; hw_share::pssKB = pss; }
                    // "other": the phone's memory that is in no list of the kernel, which is mostly what GPU drivers took. Growing while
                    // the game runs = the driver keeps memory.
                    long other = 0;
                    if (FILE *f = std::fopen("/proc/meminfo", "r"))
                    {
                        char l[160], name[40]; long kb;
                        while (std::fgets(l, sizeof l, f))
                        {
                            if (std::sscanf(l, "%39[^:]: %ld", name, &kb) != 2) continue;
                            if (!std::strcmp(name, "MemAvailable")) avail = kb;
                            else if (!std::strcmp(name, "MemTotal")) other += kb;
                            else for (const char *n : {"MemFree", "Buffers", "Cached", "SwapCached", "AnonPages", "Slab", "KernelStack", "PageTables"}) if (!std::strcmp(name, n)) other -= kb;
                        }
                        std::fclose(f);
                    }
                    static int reads = 0; const long graphics = hw_share::gpuKB && reads++ < 30 ? hw_share::gpuKB() : -1;
                    if (DIR *d = opendir("/proc/self/fd"))
                    {
                        while (dirent *e = readdir(d))
                        {
                            if (e->d_name[0] == '.') continue;
                            char path[64], link[256]; std::snprintf(path, sizeof path, "/proc/self/fd/%s", e->d_name);
                            const ssize_t n = readlink(path, link, sizeof link - 1); if (n <= 0) continue; link[n] = 0;
                            if (std::strstr(link, "pvr")) ++pvrCount;
                            if (!std::strstr(link, "dmabuf") && !std::strstr(link, "dma_buf")) continue;
                            ++dmaCount; std::snprintf(path, sizeof path, "/proc/self/fdinfo/%s", e->d_name);
                            if (FILE *f = std::fopen(path, "r")) { char l[160]; long size = 0; while (std::fgets(l, sizeof l, f)) std::sscanf(l, "size: %ld", &size); dmabuf += size; std::fclose(f); }
                        }
                        closedir(d);
                    }
                    std::fprintf(stderr, "[mem] gpu: pss %ld MB, dma-buf %ld MB in %ld, pvr handles %ld, phone free %ld MB, other %ld MB, graphics %ld MB%c", pss >> 10, dmabuf >> 20, dmaCount, pvrCount, avail >> 10, other >> 10, graphics < 0 ? -1 : graphics >> 10, 10);
                    busy = false;
                }).detach();
#endif
        }
    }

    // ---- command building --------------------------------------------
    std::vector<Pass> &List(bool mask) { return mask ? masks : mains; }
    Pass &PassFor(Target *t, bool mask)
    {
        auto &list = List(mask);
        if (list.empty() || list.back().target != t) { list.emplace_back(); list.back().target = t; list.back().mask = mask; }
        return list.back();
    }
    void AddItem(uint32_t pso, uint32_t first, uint32_t count, IShaderResourceBinding *srb, uint32_t stencil, const uint16_t sc[4], Target *t, bool mask)
    {
        pso |= Variant(verts[indices[first]].flags, pso & 1);
        auto &p = PassFor(t, mask);
        if (!p.items.empty())
        {
            auto &l = p.items.back();
            if (l.pso == pso && l.srb == srb && l.stencil == stencil && l.first + l.count == first && std::equal(sc, sc + 4, l.sc))
            { l.count += count; return; }
        }
        Item i; i.pso = pso; i.first = first; i.count = count; i.srb = srb; i.stencil = stencil;
        std::copy(sc, sc + 4, i.sc);
        p.items.push_back(i);
        ++drawCounter; t->drawn = drawCounter; if (rr_lag::on()) t->mark = rr_lag::drawing;
    }
    static uint32_t Key(uint32_t ate, const Resolved &r, bool zwrite, bool color, uint32_t stencil)
    {
        return ate | r.blend << 1 | r.zfunc << 5 | uint32_t(zwrite) << 7 | uint32_t(color) << 8 | stencil << 9 | uint32_t(r.mask) << 12;
    }
    void CloseRun()
    {
        const uint32_t count = uint32_t(indices.size()) - runFirst;
        if (!count || run.skip) { MarkRun(); return; }
        const uint32_t first = runFirst, firstVertex = runVertex; MarkRun();
        // Alpha range decides whether the alpha test can be dropped.
        uint32_t method = run.ate ? (run.flags >> 4 & 7) : 1u, ref = run.flags >> 7 & 255;
        bool all = !run.ate || method == 1, none = run.ate && method == 0;
        if (run.ate && method > 1)
        {
            uint32_t lo = runAmin, hi = runAmax;
            if (run.textured && run.tcc)
            {
                const uint32_t tfx = run.flags >> 1 & 3;
                if (tfx == 0) { lo = std::min(255u, run.amin * lo >> 7); hi = std::min(255u, (run.amax * hi >> 7) + 1); }
                else if (tfx == 1 || tfx == 3) { lo = run.amin; hi = run.amax; }
                else { lo = std::min(255u, lo + run.amin); hi = std::min(255u, hi + run.amax); }
            }
            switch (method)
            {
            case 2: all = hi < ref; none = lo >= ref; break;
            case 3: all = hi <= ref; none = lo > ref; break;
            case 4: all = lo == ref && hi == ref; none = hi < ref || lo > ref; break;
            case 5: all = lo >= ref; none = hi < ref; break;
            case 6: all = lo > ref; none = hi <= ref; break;
            case 7: none = lo == ref && hi == ref; all = hi < ref || lo > ref; break;
            }
        }
        const bool color = run.colorOn;
        if (run.sprite && run.ate && !all && !none && run.afail == 1 && run.zwrite)
        {
            // Layered 2D text: keep painter's order in colour, then write depth where the test passes.
            AddItem(Key(0, run, false, color, run.stencil), first, count, run.srb, run.stencilRef, runSc, run.target, run.mask);
            AddItem(Key(1, run, true, false, run.stencil & ~2u), first, count, run.srb, run.stencilRef, runSc, run.target, run.mask);
            return;
        }
        if (!none)
        {
            // When failing pixels would be written identically there is no need to test.
            const bool same = !all && run.afail == 1 && !run.zwrite;
            AddItem(Key(all || same ? 0 : 1, run, run.zwrite, color, run.stencil), first, count, run.srb, run.stencilRef, runSc, run.target, run.mask);
            if (same) return;
        }
        if (!all && run.afail != 0)
        {
            bool z = run.zwrite, c = color; uint32_t st = run.stencil;
            if (run.afail == 1) z = false;
            else if (run.afail == 2) { c = false; st &= ~2u; }
            else { z = false; st &= ~2u; }
            if (!z && !c && !(st & 2)) return;
            if (none) { AddItem(Key(0, run, z, c, st), first, count, run.srb, run.stencilRef, runSc, run.target, run.mask); return; }
            // Second pass draws the pixels that failed the test.
            static constexpr uint32_t inverse[] = {1, 0, 5, 6, 7, 2, 3, 4};
            const uint32_t start = uint32_t(indices.size()), copy = uint32_t(verts.size());
            for (uint32_t i = firstVertex; i < copy; ++i)
            {
                Vertex v = verts[i];
                v.flags = (v.flags & ~(7u << 4)) | inverse[method] << 4;
                verts.push_back(v);
            }
            for (uint32_t i = 0; i < count; ++i) indices.push_back(indices[first + i] - firstVertex + copy);
            MarkRun();
            AddItem(Key(1, run, z, c, st), start, count, run.srb, run.stencilRef, runSc, run.target, run.mask);
        }
    }

    // Frame memory written by the host: redraw those pages into the target.
    void SyncTarget(Target *t)
    {
        uint64_t newest = 0;
        for (uint32_t i = 0; i < t->fbw * (t->h / 32); ++i) newest = std::max(newest, colorStamp[(t->fbp + i) & 511]);
        if (!t->fresh && newest <= t->synced) return;
        const uint64_t since = t->fresh ? 0 : t->synced;
        t->synced = stamp; t->fresh = false;
        if (!fenceStuck) Note(" sync%x", t->fbp); // named in the notes of a frame that never finished
        std::vector<uint32_t> px(size_t(t->w) * t->h);
        for (uint32_t y = 0; y < t->h; ++y)
            for (uint32_t x = 0; x < t->w; ++x) px[y * t->w + x] = ReadRaw(GS_PSM_CT32, t->fbp * 32, t->fbw, x, y) | 0xff000000u;
        auto tex = std::make_shared<Texture>();
        MakeTexture(*tex, t->w, t->h, std::move(px), false);
        keepAlive.push_back(tex);
        auto *srb = Binding(tex->tex, tex->srb, 0 | 2 | 4, false);
        const uint32_t first = uint32_t(indices.size());
        const uint32_t flags = 1 | 1 << 1 | 1 << 3; // textured, decal
        const auto put = [&](float x, float y) { Push({x * 2 - 1, 1 - y * 2, 0, 0xffffffffu, x, y, 1, flags, 0}); };
        put(0, 0); put(1, 0); put(0, 1); put(1, 0); put(1, 1); put(0, 1);
        for (uint32_t row = 0; row < t->h / 32; ++row)
            for (uint32_t col = 0; col < t->fbw; ++col)
                if (colorStamp[(t->fbp + row * t->fbw + col) & 511] > since)
                {
                    const uint16_t sc[4]{uint16_t(col * 64), uint16_t(row * 32), uint16_t(col * 64 + 64), uint16_t(row * 32 + 32)};
                    AddItem(1u << 8, first, 6, srb, 0, sc, t, false);
                }
        MarkRun();
    }

    Target *NewMask(uint32_t fbp, uint32_t fbw, uint32_t w, uint32_t h)
    {
        size_t i = 0;
        for (; i < maskPool.size(); ++i) if (!maskBusy[i] && maskPool[i]->w == w && maskPool[i]->h == h) break;
        if (i == maskPool.size())
        {
            maskPool.push_back(std::make_unique<Target>()); maskBusy.push_back(false);
            MakeTarget(*maskPool[i], w, h);
        }
        maskBusy[i] = true;
        maskPool[i]->fbp = fbp; maskPool[i]->fbw = fbw;
        return lastMask[fbp | fbw << 16] = maskPool[i].get();
    }

    void Resolve(const GSPrimitiveBatch &b)
    {
        const auto &s = b.state; const auto &c = s.context;
        run = {};
        run.sprite = s.prim.type == GS_PRIM_SPRITE;
        const uint32_t ztst = c.test >> 17 & 3;
        if (ztst == 0 || c.scissor.x1 < c.scissor.x0 || c.scissor.y1 < c.scissor.y0) return;
        const bool c32 = c.frame.psm == GS_PSM_CT32;
        if (!c32 && c.frame.psm != GS_PSM_CT24) Warn("frame psm", c.frame.psm);
        const uint32_t fbw = std::max(c.frame.fbw, 1u);

        // Silhouettes drawn only into spare alpha bits: an independent mask target.
        if (c32 && (c.frame.fbmsk & 0x80ffffffu) == 0x80ffffffu && c.frame.fbmsk != 0xffffffffu)
        {
            if (!rr_gfx::get(rr_gfx::gShadow) || noMasks) return;
            const uint32_t w = fbw * 64, h = uint32_t(c.scissor.y1) + 1;
            bool clear = false;
            if (run.sprite)
            {
                const auto &v0 = b.vertices[0]; const auto &v1 = b.vertices[1];
                clear = std::abs(v1.x - v0.x) >= w - 1 && std::abs(v1.y - v0.y) >= h - 1;
            }
            auto it = lastMask.find(c.frame.fbp | fbw << 16);
            Target *t = clear || it == lastMask.end() || it->second->h != h ? NewMask(c.frame.fbp, fbw, w, h) : it->second;
            run.skip = false; run.mask = true; run.target = t;
            run.srb = Binding(white.tex, white.srb, 0, false);
            run.flags = 0;
            return;
        }

        const bool rgb = (c.frame.fbmsk & 0xffffffu) != 0xffffffu;
        if (rgb && (c.frame.fbmsk & 0xffffffu)) Warn("partial colour mask", c.frame.fbmsk);
        const bool alphaBit = c32 && !(c.frame.fbmsk & 0x80000000u);
        run.zwrite = !c.zbuf.zmask;
        if (!rgb && !alphaBit && !run.zwrite) return;
        run.target = GetTarget(c.frame, c.scissor.y1);
        run.colorOn = rgb;
        run.zfunc = ztst == 1 ? (run.zwrite ? 1 : 0) : ztst;

        run.ate = c.test & 1;
        run.afail = c.test >> 12 & 3;
        uint32_t flags = run.ate ? (uint32_t(c.test >> 1) & 7) << 4 | (uint32_t(c.test >> 4) & 255) << 7 : 0;
        if (c32 && (c.test >> 14 & 1)) run.stencil |= 1u | (c.test >> 15 & 1 ? 4u : 0u);
        run.stencilRef = c.test >> 15 & 1;
        if (alphaBit)
        {
            if (c.fba & 1) { run.stencil |= 2; if (!(run.stencil & 1)) run.stencilRef = 1; }
            else if (!s.prim.tme) { run.stencil |= 2; if (!(run.stencil & 1)) run.stencilRef = b.vertices[b.vertexCount - 1].a >> 7; }
            else Warn("textured alpha write", c.frame.fbmsk);
        }

        if (s.prim.abe)
        {
            if (s.pabe) Warn("pabe");
            const uint32_t sel = c.alpha & 255, A = sel & 3, B = sel >> 2 & 3, C = sel >> 4 & 3, D = sel >> 6 & 3;
            uint32_t mode = 0, blend = 0;
            const auto n = [](uint32_t v) { return std::min(v, 2u); };
            const uint32_t a = n(A), bb = n(B), d = n(D);
            if (a == bb) { if (d == 1) blend = 8; else if (d == 2) { blend = 0; mode = 5; } }
            else if (a == 0 && bb == 1 && d == 1) { blend = 1; mode = 1; }
            else if (a == 0 && bb == 2 && d == 1) { blend = 2; mode = 1; }
            else if (a == 2 && bb == 1 && d == 1) blend = 3;
            else if (a == 2 && bb == 0 && d == 1) { blend = 4; mode = 1; }
            else if (a == 0 && bb == 2 && d == 2) mode = 1;
            else if (a == 0 && bb == 2 && d == 0) mode = 4;
            else if (a == 2 && bb == 0 && d == 0) mode = 2;
            else if (a == 2 && bb == 0 && d == 2) mode = 5;
            else if (a == 1 && bb == 0 && d == 0) { blend = 5; mode = 2; }
            else if (a == 1 && bb == 2 && d == 0) blend = 5;
            else if (a == 1 && bb == 2 && d == 2) blend = 6;
            else if (a == 1 && bb == 2 && d == 1) { blend = 7; mode = 3; }
            else { Warn("blend", c.alpha); blend = 1; mode = 1; }
            run.blend = blend;
            flags |= mode << 28;
            if (C == 1) { Warn("destination alpha blend", c.alpha); flags |= 1u << 19 | 128u << 20; }
            else if (C == 2) flags |= 1u << 19 | uint32_t(c.alpha >> 32 & 255) << 20;
        }
        if (c.frame.psm == GS_PSM_CT24 || c32) {}
        if (s.prim.fge && rr_gfx::get(rr_gfx::gFog))
        {
            flags |= 1u << 17;
            run.extra = uint32_t(s.fogR) | uint32_t(s.fogG) << 8 | uint32_t(s.fogB) << 16;
        }
        run.srb = Binding(white.tex, white.srb, 0, false);
        if (s.prim.tme)
        {
            const auto &t = c.tex0;
            run.textured = true; run.tcc = t.tcc;
            flags |= 1u | uint32_t(t.tfx) << 1 | uint32_t(t.tcc ? 1 : 0) << 3;
            const uint32_t wu = c.clamp & 3, wv = c.clamp >> 2 & 3;
            if (wu > 1 || wv > 1) Warn("region clamp", c.clamp);
            const uint32_t sampler = uint32_t(s.linearFilter && rr_gfx::get(rr_gfx::gFilter)) | (wu & 1) << 1 | (wv & 1) << 2 | (wu == 2 ? 2 : 0) | (wv == 2 ? 4 : 0);
            Target *source = nullptr; bool maskSource = false;
            if (noReads) {}
            else if (t.psm == GS_PSM_T8H && (t.tbp0 & 31) == 0)
            {
                auto it = lastMask.find(t.tbp0 >> 5 | uint32_t(std::max<uint32_t>(t.tbw, 1)) << 16);
                if (it != lastMask.end()) { source = it->second; maskSource = true; }
            }
            else if ((t.psm == GS_PSM_CT32 || t.psm == GS_PSM_CT24) && (t.tbp0 & 31) == 0)
            {
                auto it = targets.find(t.tbp0 >> 5 | uint32_t(std::max<uint32_t>(t.tbw, 1)) << 16);
                if (it != targets.end() && it->second->drawn) { source = it->second.get(); if (source == run.target) { Warn("feedback"); source = nullptr; } }
            }
            if (maskSource)
            {
                flags |= 1u << 18;
                run.extra = (Clut(s, 0) >> 24) | (Clut(s, 64) >> 24) << 8;
                run.srb = Binding(source->tex, source->srb, sampler | 1, false);
                run.amin = 0; run.amax = 255;
            }
            else if (source)
            {
                SyncTarget(source);
                run.srb = Binding(source->tex, source->srb, sampler, false);
                if (run.ate) { run.ate = false; flags &= ~(0x7ffu << 4); } // frame alpha is not stored
                run.su = float(s.textureWidth) / source->w; run.sv = float(s.textureHeight) / source->h;
            }
            else
            {
                const bool mip = mips && ((c.tex1 >> 6) & 7) >= 2 && s.textureWidth > 8 && s.textureHeight > 8;
                auto *tex = GetTexture(s, mip);
                run.srb = Binding(tex->tex, tex->srb, sampler, mip);
                run.amin = tex->amin; run.amax = tex->amax;
            }
        }
        run.flags = flags;
        run.skip = false;
        SyncTarget(run.target);
    }

    void BeginState(const GSPrimitiveBatch &b)
    {
        if (!b.state.prim.tme && b.state.prim.abe && b.state.prim.type == GS_PRIM_SPRITE && std::abs(b.vertices[1].x - b.vertices[0].x) > 300) // a black sheet over the screen: the game's fade
        {
            const auto &k = b.vertices[1];
            if (!k.r && !k.g && !k.b) { rr_touch::coverAlpha = k.a; rr_touch::coverShown = rr_touch::now(); }
        }
        if (!lastValid || std::memcmp(&b.state, &lastState, sizeof lastState) != 0)
        {
            CloseRun();
            std::memcpy(static_cast<void *>(&lastState), &b.state, sizeof lastState);
            lastValid = true;
            runAmin = 255; runAmax = 0;
            Resolve(b);
            MarkRun();
            const auto &sc = b.state.context.scissor;
            runSc[0] = sc.x0; runSc[1] = sc.y0; runSc[2] = uint16_t(sc.x1 + 1); runSc[3] = uint16_t(sc.y1 + 1);
        }
        else if (run.mask && run.sprite) { CloseRun(); Resolve(b); MarkRun(); }
    }
    // Same vertices as Draw() makes one by one; shared between triangles, invisible triangles left out.
    bool DrawRun(const GSPrimitiveBatch &b, const VertexRun &r)
    {
        BeginState(b);
        if (run.skip) { ++skipped; return true; }
        if (run.mask) return false;
        const auto &s = b.state; const auto &c = s.context;
        const float kx = 2.f / run.target->w, ky = 2.f / run.target->h;
        const int ofx = c.xyoffset.ofx >> 4, ofy = c.xyoffset.ofy >> 4;
        const float ox = float(ofx), oy = float(ofy);
        const int left = (ofx + c.scissor.x0) * 16, right = (ofx + c.scissor.x1 + 1) * 16;
        const int top = (ofy + c.scissor.y0) * 16, bottom = (ofy + c.scissor.y1 + 1) * 16;
        const uint32_t base = uint32_t(verts.size()), begin = uint32_t(indices.size()), n = r.count;
        verts.resize(base + n); indices.resize(begin + size_t(n) * 3);
        if (outside.size() < n) outside.resize(n);
        Vertex *v = verts.data() + base; uint32_t *out = indices.data() + begin; uint8_t *code = outside.data();
        const uint8_t *p = r.data;
        uint8_t amin = runAmin, amax = runAmax;
#if defined(__aarch64__)
        // run.* copied out: the vertex writes below could alias it.
        const bool textured = run.textured, fogged = s.prim.fge;
        const uint32_t flagsWord = run.flags, extraWord = run.extra;
        const auto edge = [](int x, int y) { const uint32_t e[2] = {uint32_t(std::max(x, 0)), uint32_t(std::max(y, 0))}; return vld1_u32(e); };
        const auto pair = [](float x, float y) { const float e[2] = {x, y}; return vld1_f32(e); };
        const uint32x2_t lowEdge = edge(left, top), highEdge = edge(right, bottom), lowBit = edge(1, 4), highBit = edge(2, 8);
        const float32x2_t posAdd = pair(-1.f, 1.f), posScale = pair(kx, -ky), posOrigin = pair(ox, oy), stScale = pair(run.su, run.sv);
#endif
        for (uint32_t i = 0; i < n; ++i, p += 48, ++v)
        {
#if defined(__aarch64__)
            const uint32x4_t col = vld1q_u32(reinterpret_cast<const uint32_t *>(p + 16));
            const uint32x4_t pos = vld1q_u32(reinterpret_cast<const uint32_t *>(p + 32));
            const uint32x2_t xy = vand_u32(vget_low_u32(pos), vdup_n_u32(0xffff));
            const uint32x2_t low = vcle_u32(xy, lowEdge), high = vcge_u32(xy, highEdge);
            code[i] = uint8_t(vaddv_u32(vorr_u32(vand_u32(low, lowBit), vand_u32(high, highBit))));
            vst1_f32(&v->x, vfma_f32(posAdd, vsub_f32(vmul_n_f32(vcvt_f32_u32(xy), 0.0625f), posOrigin), posScale));
            const uint32_t zw = vgetq_lane_u32(pos, 2);
            const float z = float(r.fogInPosition ? (zw >> 4 & 0xffffffu) : zw);
            v->z = float(std::min(double(z), 16777215.0) * (1.0 / 16777215.0));
            const uint32_t rgba = vget_lane_u32(vreinterpret_u32_u8(vmovn_u16(vcombine_u16(vmovn_u32(col), vdup_n_u16(0)))), 0);
            const uint8_t a = uint8_t(rgba >> 24);
            amin = std::min(amin, a); amax = std::max(amax, a);
            v->rgba = rgba;
            const float32x2_t st = vld1_f32(reinterpret_cast<const float *>(p));
            vst1_f32(&v->s, vmul_f32(st, stScale));
            float q; std::memcpy(&q, p + 8, 4);
            v->q = (q == 0.f || !textured) ? 1.f : q;
            v->flags = flagsWord;
            v->extra = fogged ? extraWord | (r.fogInPosition ? vgetq_lane_u32(pos, 3) >> 4 & 255u : uint32_t(r.fog)) << 24 : extraWord;
#else
            uint32_t w[12]; std::memcpy(w, p, 48);
            const int x = int(w[8] & 0xffff), y = int(w[9] & 0xffff);
            code[i] = uint8_t(x <= left) | uint8_t(x >= right) << 1 | uint8_t(y <= top) << 2 | uint8_t(y >= bottom) << 3;
            v->x = (float(x) / 16.0f - ox) * kx - 1.f; v->y = 1.f - (float(y) / 16.0f - oy) * ky;
            const float z = float(r.fogInPosition ? (w[10] >> 4 & 0xffffffu) : w[10]);
            v->z = float(std::min(double(z), 16777215.0) * (1.0 / 16777215.0));
            const uint8_t a = uint8_t(w[7]);
            amin = std::min(amin, a); amax = std::max(amax, a);
            v->rgba = (w[4] & 255) | (w[5] & 255) << 8 | (w[6] & 255) << 16 | uint32_t(a) << 24;
            float q = std::bit_cast<float>(w[2]);
            if (q == 0.f || !run.textured) q = 1.f;
            v->s = std::bit_cast<float>(w[0]) * run.su; v->t = std::bit_cast<float>(w[1]) * run.sv; v->q = q;
            v->flags = run.flags;
            v->extra = run.extra | (s.prim.fge ? uint32_t(r.fogInPosition ? (w[11] >> 4 & 255u) : r.fog) << 24 : 0);
#endif
        }
        runAmin = amin; runAmax = amax;
        const uint8_t *at = r.data;
        const auto word = [](const uint8_t *where) { uint32_t x; std::memcpy(&x, where, 4); return x; };
        const auto spot = [&](uint32_t i) { return (word(at + size_t(i) * 48 + 32) & 0xffffu) | word(at + size_t(i) * 48 + 36) << 16; };
        for (uint32_t i = 2, step = r.strip ? 1 : 3; i < n; i += step)
        {
            if (at[size_t(i) * 48 + 45] & 0x80 || (code[i] & code[i - 1] & code[i - 2])) continue;
            const uint32_t e = spot(i), f = spot(i - 1), g = spot(i - 2);
            if (e == f || f == g || e == g) continue;
            out[0] = base + i - 2; out[1] = base + i - 1; out[2] = base + i; out += 3;
            ++gpuDraws;
        }
        indices.resize(size_t(out - indices.data()));
        if (indices.size() == begin) verts.resize(base);
        return true;
    }
    // A film straight to the display, without the GPU (PowerVR). The game shows each frame as one whole-screen sprite of a new 512x512
    // texture and fades out with black sheets over it, nothing else (PC, PS2_TEST_FILMLOG). On the GE8320 with Android 10 and 11 the GPU
    // stood still around the opening films in 1.0.8 reports, and at steps 9-11 the films were black or stood still (24 of 24 phones at
    // step 10). So nothing of a film goes to the GPU there. PS2_HW_FILMCPU=0/1 forces it. Returns true when the draw is dealt with.
    bool filmCpu = false, filmOn = false, filmLeaving = false, paceRest = false;
    std::vector<uint32_t> filmPic; uint32_t filmFbp = 0, filmSeen = 0; uint64_t filmSerial = 0, filmSent = 0, filmGate = 0, filmHash = 0, filmFrames = 0;
    static constexpr uint32_t FilmW = 512, FilmH = 448;
    bool FilmDirect(const GSPrimitiveBatch &b)
    {
        if (!filmCpu || sharing || filmLeaving) return false;
        // Every triangle of a race comes by here: the clock is only asked for a whole-screen sprite (it took 12% of this thread on the A04).
        if (!filmOn && (b.state.prim.type != GS_PRIM_SPRITE || !b.state.prim.tme || b.state.textureWidth != FilmW || b.state.textureHeight != 512)) return false;
        const auto &s = b.state; const auto &c = s.context; const uint32_t now = rr_touch::now();
        const bool film = Filming() || (filmOn && now - filmSeen < 1500);
        if (!filmOn && !film) return false;
        const auto &v0 = b.vertices[0], &v1 = b.vertices[1];
        const float ox = float(c.xyoffset.ofx >> 4), oy = float(c.xyoffset.ofy >> 4);
        const bool whole = s.prim.type == GS_PRIM_SPRITE && b.vertexCount == 2 && c.frame.fbw == FilmW / 64 && (c.frame.psm == GS_PSM_CT32 || c.frame.psm == GS_PSM_CT24)
            && v0.x == ox && v0.y == oy && v1.x == ox + FilmW && v1.y == oy + FilmH && c.scissor.x0 == 0 && c.scissor.y0 == 0 && c.scissor.x1 >= FilmW - 1 && c.scissor.y1 >= FilmH - 1;
        if (whole && film && s.prim.tme && !s.prim.abe && !s.prim.fst && !s.prim.fge && (c.tex0.psm == GS_PSM_CT32 || c.tex0.psm == GS_PSM_CT24)
            && s.textureWidth == FilmW && s.textureHeight == 512 && v0.s == 0.f && v0.t == 0.f && v1.s == 1.f && v1.t == 0.875f && v1.r >= 127 && v1.r <= 128 && v1.g == v1.r && v1.b == v1.r)
        {
            uint8_t lo, hi; Decode(s, FilmW, FilmH, lo, hi);
            uint64_t h = 14695981039346656037ull; for (size_t i = 0; i < decoded.size(); i += 31) h = (h ^ decoded[i]) * 1099511628211ull;
            if (!filmOn) { std::fprintf(stderr, "[mem] film: shown without the GPU%c", 10); CloseRun(); lastValid = false; filmOn = true; filmHash = h; }
            else if (h != filmHash) { filmHash = h; filmSeen = now; rr_touch::filmTime = now; ++filmFrames; }
            if (!filmSeen) filmSeen = now;
            filmPic.swap(decoded); filmFbp = c.frame.fbp; ++filmSerial;
            return true;
        }
        if (!filmOn) return false;
        // The black sheet of the fade: (black - picture) * alpha + picture, as the GPU blends it.
        if (whole && !s.prim.tme && s.prim.abe && !v1.r && !v1.g && !v1.b && (c.alpha & 0xff) == 0x44 && c.frame.fbp == filmFbp)
        {
            rr_touch::coverAlpha = v1.a; rr_touch::coverShown = now; filmSeen = now;
            if (const uint32_t keep = 128 - std::min<uint32_t>(v1.a, 128); keep < 128)
            {
                for (auto &q : filmPic) q = ((q & 0xff00ff) * keep >> 7 & 0xff00ff) | ((q >> 8 & 0xff) * keep >> 7) << 8 | 0xff000000u;
                ++filmSerial;
            }
            return true;
        }
        // Anything else: the film is over. Its place in the GPU's picture is black, whatever the last picture there was.
        filmOn = false; filmSeen = 0; filmLeaving = true; filmGate = serial; lastDrawn = 0; lastFbp = ~0u;
        std::fprintf(stderr, "[mem] film: over after %llu pictures%c", (unsigned long long)filmFrames, 10); filmFrames = 0;
        GSContext under = c; under.frame.fbp = filmFbp; under.frame.fbw = FilmW / 64; under.frame.psm = GS_PSM_CT32; under.frame.fbmsk = 0;
        under.scissor.x0 = 0; under.scissor.y0 = 0; under.scissor.x1 = FilmW - 1; under.scissor.y1 = FilmH - 1;
        Clear(under, 0x80000000u);
        filmLeaving = false;
        return false;
    }
    void Draw(const GSPrimitiveBatch &b)
    {
        if (static std::FILE *fl = [] { const char *v = std::getenv("PS2_TEST_FILMLOG"); return v ? std::fopen(v, "w") : nullptr; }(); fl) // what the game draws while a film is on
        {
            const auto &c = b.state.context; const auto &k = b.vertices[b.vertexCount - 1]; static uint64_t last = ~0ull; static int told = 0;
            if (last != presents) { last = presents; told = 0; }
            if (told++ < 12) std::fprintf(fl, "%llu film%d type%d v%u tme%d abe%d fst%d fbp%x fbw%u xy %.1f,%.1f %.1f,%.1f uv %u,%u %u,%u st %.3f,%.3f %.3f,%.3f rgba %u,%u,%u,%u tex %x psm%x %ux%u test%x off %u,%u sc %d,%d,%d,%d%c", (unsigned long long)presents, int(Filming()), int(b.state.prim.type), unsigned(b.vertexCount), int(b.state.prim.tme), int(b.state.prim.abe), int(b.state.prim.fst),
                unsigned(c.frame.fbp), unsigned(c.frame.fbw), b.vertices[0].x, b.vertices[0].y, k.x, k.y, unsigned(b.vertices[0].u), unsigned(b.vertices[0].v), unsigned(k.u), unsigned(k.v), b.vertices[0].s, b.vertices[0].t, k.s, k.t, k.r, k.g, k.b, k.a,
                unsigned(c.tex0.tbp0), unsigned(c.tex0.psm), unsigned(b.state.textureWidth), unsigned(b.state.textureHeight), unsigned(c.test), unsigned(c.xyoffset.ofx >> 4), unsigned(c.xyoffset.ofy >> 4), int(c.scissor.x0), int(c.scissor.y0), int(c.scissor.x1), int(c.scissor.y1), 10);
            std::fflush(fl);
        }
        if (FilmDirect(b)) return;
        BeginState(b);
        if (run.skip) { ++skipped; return; }
        const auto &s = b.state; const auto &c = s.context;
        const float kx = 2.f / run.target->w, ky = 2.f / run.target->h;
        const float ox = float(c.xyoffset.ofx >> 4), oy = float(c.xyoffset.ofy >> 4);
        const uint32_t n = b.vertexCount;
        Vertex v[3];
        const bool flat = !s.prim.iip || run.sprite;
        for (uint32_t i = 0; i < n; ++i)
        {
            const auto &g = b.vertices[i]; const auto &k = flat ? b.vertices[n - 1] : g;
            v[i].x = (g.x - ox) * kx - 1.f; v[i].y = 1.f - (g.y - oy) * ky;
            v[i].z = float(std::min(g.z, 16777215.0) * (1.0 / 16777215.0));
            if (run.mask) v[i].rgba = k.a & 0x40 ? 0xffffffffu : 0xff000000u;
            else v[i].rgba = uint32_t(k.r) | uint32_t(k.g) << 8 | uint32_t(k.b) << 16 | uint32_t(k.a) << 24;
            runAmin = std::min(runAmin, k.a); runAmax = std::max(runAmax, k.a);
            if (s.prim.fst) { v[i].s = g.u / (16.f * s.textureWidth); v[i].t = g.v / (16.f * s.textureHeight); v[i].q = 1.f; }
            else { v[i].s = g.s; v[i].t = g.t; v[i].q = run.sprite ? b.vertices[n - 1].q : g.q; }
            v[i].s *= run.su; v[i].t *= run.sv;
            if (!run.textured || v[i].q == 0.f) v[i].q = run.textured ? 1e-8f : 1.f;
            v[i].flags = run.flags;
            v[i].extra = run.extra | (s.prim.fge ? uint32_t(run.sprite ? b.vertices[1].fog : g.fog) << 24 : 0);
        }
        ++gpuDraws;
        if (run.sprite && n >= 2)
        {
            v[0].z = v[1].z;
            Vertex p = v[1], q = v[0];
            p.x = v[0].x; p.s = v[0].s;   // left bottom
            q.x = v[1].x; q.s = v[1].s;   // right top
            p.q = q.q = v[0].q = v[1].q;
            for (const auto &e : {v[0], q, p, q, v[1], p}) Push(e);
        }
        else if (n == 3 && s.prim.type >= GS_PRIM_TRIANGLE) { Push(v[0]); Push(v[1]); Push(v[2]); }
        else if (n == 2)
        {
            // Lines: one-pixel-wide quads.
            const float dx = (v[1].x - v[0].x) / kx, dy = (v[1].y - v[0].y) / ky;
            const bool steep = std::abs(dy) > std::abs(dx);
            const float hx = steep ? kx * .5f : 0, hy = steep ? 0 : ky * .5f;
            Vertex a0 = v[0], a1 = v[0], b0 = v[1], b1 = v[1];
            a0.x -= hx; a0.y -= hy; a1.x += hx; a1.y += hy; b0.x -= hx; b0.y -= hy; b1.x += hx; b1.y += hy;
            for (const auto &e : {a0, a1, b0, a1, b1, b0}) Push(e);
        }
        else if (n == 1)
        {
            Vertex a = v[0], e[4]{a, a, a, a};
            e[1].x += kx; e[2].y -= ky; e[3].x += kx; e[3].y -= ky;
            for (const auto &o : {e[0], e[1], e[2], e[1], e[3], e[2]}) Push(o);
        }
    }

    // ---- execution ----------------------------------------------------
    void Execute()
    {
        CloseRun();
        lastValid = false;
        if (!verts.empty() && (!masks.empty() || !mains.empty()))
        {
            auto &vb = vbs[vbIndex = (vbIndex + 1) % vbs.size()];
            const uint32_t bytes = uint32_t(verts.size() * sizeof(Vertex));
            if (vb.size < bytes)
            {
                vb.size = std::max(bytes * 3 / 2, 2u << 20);
                BufferDesc d; d.Name = "HW GS vertices"; d.Size = vb.size; d.BindFlags = BIND_VERTEX_BUFFER; d.Usage = USAGE_DEFAULT;
                vb.buf.Release(); device->CreateBuffer(d, nullptr, &vb.buf);
                if (!vb.buf) throw std::runtime_error("HW GS: vertex buffer failed");
            }
            ctx->UpdateBuffer(vb.buf, 0, bytes, verts.data(), RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
            const uint32_t idxBytes = uint32_t(indices.size() * sizeof(uint32_t));
            if (vb.idxSize < idxBytes)
            {
                vb.idxSize = std::max(idxBytes * 3 / 2, 1u << 20);
                BufferDesc d; d.Name = "HW GS indices"; d.Size = vb.idxSize; d.BindFlags = BIND_INDEX_BUFFER; d.Usage = USAGE_DEFAULT;
                vb.idx.Release(); device->CreateBuffer(d, nullptr, &vb.idx);
                if (!vb.idx) throw std::runtime_error("HW GS: index buffer failed");
            }
            ctx->UpdateBuffer(vb.idx, 0, idxBytes, indices.data(), RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
            // PS2_PASS_FLUSH=1 submits after every pass (a test).
            static const bool passFlush = [] { const char *v = std::getenv("PS2_PASS_FLUSH"); return v && *v == '1'; }();
            for (auto *list : {&masks, &mains})
            {
                for (auto &p : *list) { RunPass(p, vb.buf, vb.idx); Probe("pass"); const int tm = TestMode(); if (passFlush || tm == 2) ctx->Flush(); if (tm == 3) ctx->WaitForIdle(); }
                if (maskFlush && list == &masks && !masks.empty()) ctx->Flush();
            }
        }
        masks.clear(); mains.clear(); verts.clear(); indices.clear(); MarkRun(); keepAlive.clear();
        std::fill(maskBusy.begin(), maskBusy.end(), false);
    }
    void RunPass(Pass &p, IBuffer *vb, IBuffer *ib)
    {
        auto *t = p.target;
        // Sampled resources must leave the render-target state before the pass begins.
        for (auto &i : p.items) ctx->TransitionShaderResources(i.srb);
        ITextureView *rtv = t->tex->GetDefaultView(TEXTURE_VIEW_RENDER_TARGET);
        if (!fenceStuck) Note(" [%x %ux%u%s n%zu", t->fbp, t->w, t->h, p.mask ? " mask" : "", p.items.size());
        ITextureView *dsv = (p.mask && !maskDepth) || noDepth ? nullptr : GetDepth(t->w, t->h)->GetDefaultView(TEXTURE_VIEW_DEPTH_STENCIL);
        // PS2_MASK_TRANSFER=1: the mask cleared before its pass begins (a transfer clear), not inside it.
        static const bool maskTransfer = [] { const char *v = std::getenv("PS2_MASK_TRANSFER"); return v && *v == '1'; }();
        if (p.mask && maskTransfer)
        {
            const float zero[4]{0, 0, 0, 1};
            ctx->SetRenderTargets(0, nullptr, nullptr, RESOURCE_STATE_TRANSITION_MODE_NONE);
            ctx->ClearRenderTarget(rtv, zero, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        }
        ctx->SetRenderTargets(1, &rtv, dsv, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        if (p.mask && !maskTransfer)
        {
            const float zero[4]{0, 0, 0, 1};
            ctx->ClearRenderTarget(rtv, zero, RESOURCE_STATE_TRANSITION_MODE_VERIFY);
        }
        IBuffer *bufs[]{vb};
        ctx->SetVertexBuffers(0, 1, bufs, nullptr, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, SET_VERTEX_BUFFERS_FLAG_RESET);
        ctx->SetIndexBuffer(ib, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        IPipelineState *current = nullptr;
        uint32_t pso = ~0u, stencil = ~0u; IShaderResourceBinding *srb = nullptr; uint16_t sc[4]{0, 0, 0, 0}; bool first = true;
        static const int limit = std::getenv("PS2_HW_LIMIT") ? std::atoi(std::getenv("PS2_HW_LIMIT")) : 1 << 30;
        static const bool trace = std::getenv("PS2_HW_TRACE") != nullptr;
        int index = 0;
        for (auto &i : p.items)
        {
            if (index++ >= limit) break;
            if (trace && presents < 4) std::fprintf(stderr, "[HW] pass %x item %d pso %x first %u n %u z %f flags %x srb %p st %u\n", p.target->fbp, index, i.pso, i.first, i.count, verts[indices[i.first]].z, verts[indices[i.first]].flags, (void *)i.srb, i.stencil);
            if (i.pso != pso)
            {
                current = Pso(i.pso); pso = i.pso; srb = nullptr;
                if (current) ctx->SetPipelineState(current);
            }
            if (!current) continue;
            if (i.srb != srb) { ctx->CommitShaderResources(i.srb, RESOURCE_STATE_TRANSITION_MODE_VERIFY); srb = i.srb; }
            if (first || !std::equal(sc, sc + 4, i.sc))
            {
                std::copy(i.sc, i.sc + 4, sc); first = false;
                Rect r(int(sc[0] * sx), int(sc[1] * sy), int(std::min<uint32_t>(sc[2], t->w) * sx), int(std::min<uint32_t>(sc[3], t->h) * sy));
                ctx->SetScissorRects(1, &r, t->w * sx, t->h * sy);
            }
            if (i.stencil != stencil) { ctx->SetStencilRef(i.stencil); stencil = i.stencil; }
            if (!fenceStuck && i.pso != notedPso) { notedPso = i.pso; if (notedSet.insert(i.pso).second) Note(" p%x", i.pso); }
            DrawIndexedAttribs a(i.count, VT_UINT32, DRAW_FLAG_NONE, 1, i.first);
            ctx->DrawIndexed(a);
        }
    }

    uint32_t notedPso = ~0u; std::set<uint32_t> notedSet; // pipelines already named in this frame
    void Touch(const GSTransferCommand &c, bool color)
    {
        if (!c.trxreg.rrw || !c.trxreg.rrh) return;
        std::bitset<512> set;
        const auto psm = c.bitbltbuf.dpsm;
        AddPages(set, psm, c.bitbltbuf.dbp, std::max<uint32_t>(c.bitbltbuf.dbw, 1), c.trxpos.dsax, c.trxpos.dsay,
            uint32_t(c.trxpos.dsax) + c.trxreg.rrw - 1, uint32_t(c.trxpos.dsay) + c.trxreg.rrh - 1);
        ++stamp;
        const bool high = psm == GS_PSM_T8H || psm == GS_PSM_T4HL || psm == GS_PSM_T4HH;
        static const bool noStamp = std::getenv("PS2_TEST_NOSTAMP") != nullptr; // a test: textures miss their new VRAM, as the self-check should catch
        for (uint32_t i = 0; i < 512; ++i) if (set[i]) { if (!noStamp) pageStamp[i] = stamp; if (color && !high) colorStamp[i] = stamp; }
        lastValid = false;
    }

public:
    explicit GSHwBackend(const char *api)
    {
        colorStamp.fill(1);
        if (const char *p = std::getenv("PS2_HW_SCALE"))
        {
            unsigned a = 1, b = 0;
            const int n = std::sscanf(p, "%u,%u", &a, &b);
            sx = std::clamp(a, 1u, 8u); sy = n > 1 ? std::clamp(b, 1u, 8u) : sx;
        }
        rr_gfx::load();
#if defined(__ANDROID__)
        sx = rr_gfx::kScale[rr_gfx::get(rr_gfx::gRes)].x; sy = rr_gfx::kScale[rr_gfx::get(rr_gfx::gRes)].y;
        aniso = rr_gfx::get(rr_gfx::gAniso); hd = rr_gfx::get(rr_gfx::gHd);
#endif
        if (const char *p = std::getenv("PS2_HW_SPEC")) spec = std::strcmp(p, "0") != 0;
        if (const char *p = std::getenv("PS2_HW_MIPS")) mips = std::strcmp(p, "0") != 0;
        CreateDevice(api);
        LoadKeys();
    }
    ~GSHwBackend() override
    {
#if defined(__ANDROID__)
        hw_share::setDone(nullptr); hw_share::leakTest = nullptr;
#endif
        if (specThread.joinable())
        {
            { std::lock_guard lock(specMutex); specStop = true; }
            specWake.notify_one(); specThread.join();
        }
        if (ctx) { ctx->Flush(); ctx->WaitForIdle(); }
    }

    void Initialize(uint8_t *memory, uint32_t size) override
    {
        std::lock_guard lock(mutex);
        vram = memory; cpu.Initialize(memory, size);
        ++stamp; pageStamp.fill(stamp); colorStamp.fill(stamp); lastValid = false;
    }
    void Reset() override { std::lock_guard lock(mutex); CloseRun(); lastValid = false; cpu.Reset(); }
    void Submit(const GSPrimitiveBatch &b) override { SubmitBatch({&b, 1}); }
    bool SupportsBatchedSubmit() const override { return true; }
    void SubmitBatch(std::span<const GSPrimitiveBatch> list) override
    {
        std::lock_guard lock(mutex);
        if (!vram) return;
        for (const auto &b : list) { gsTexCount(b, b.vertexCount); Draw(b); }
    }
    bool SubmitVertexRun(const GSPrimitiveBatch &first, const VertexRun &r) override
    {
        std::lock_guard lock(mutex);
        if (!vram) return true;
        if (!runs || rr_touch::hwNoRuns.load(std::memory_order_relaxed) || !DrawRun(first, r)) return false;
        gsTexCount(first, r.count); return true;
    }
    void BeginTransfer(const GSTransferCommand &c) override
    {
        std::lock_guard lock(mutex);
        transfer = c;
        if (c.direction == 0) CloseRun(), lastValid = false; // ordering only: textures are captured at Resolve
        cpu.BeginTransfer(c);
        if (c.direction == 2) { CloseRun(); Touch(c, true); }
    }
    void UploadImage(const uint8_t *data, uint32_t size) override
    {
        std::lock_guard lock(mutex);
        CloseRun();
        cpu.UploadImage(data, size);
        Touch(transfer, true);
    }
    void Flush() override {}
    void TextureFlush() override {}
    void Sync(GSSyncReason) override {}

#if defined(__ANDROID__)
    void EndGpuTimer()
    {
        if (!gpuOpen) return;
        ctx->EndQuery(gpuQueries[gpuNext++ % gpuQueries.size()]);
        gpuOpen = false;
    }
    void BeginGpuTimer()
    {
        if (!hw_share::wantGpu.load(std::memory_order_relaxed) || !device->GetDeviceInfo().Features.DurationQueries) return;
        for (QueryDataDuration data; gpuRead < gpuNext; ++gpuRead)
        {
            if (!gpuQueries[gpuRead % gpuQueries.size()]->GetData(&data, sizeof(data))) break;
            if (!data.Frequency) continue;
            const double us = double(data.Duration) * 1e6 / double(data.Frequency);
            gpuAverage = gpuAverage ? gpuAverage * 0.95 + us * 0.05 : us;
            hw_share::gpuMicros.store(uint32_t(gpuAverage), std::memory_order_relaxed);
            gpuSum += us;
            if (++gpuCount == 300) { std::fprintf(stderr, "[gpu] %.2f ms, %zu pipelines%c", gpuSum / 300000, psos.size(), 10); gpuSum = 0; gpuCount = 0; }
        }
        if (gpuNext - gpuRead >= gpuQueries.size()) return;
        auto &q = gpuQueries[gpuNext % gpuQueries.size()];
        if (!q) { QueryDesc d; d.Name = "HW GS frame"; d.Type = QUERY_TYPE_DURATION; device->CreateQuery(d, &q); }
        if (q) { ctx->BeginQuery(q); gpuOpen = true; }
    }
    // Copy the finished picture into shared GPU memory; the display draws it without any CPU copy.
    bool PresentShared(Target *t, uint32_t fbp, uint32_t pw, uint32_t ph)
    {
        Shared *sent = nullptr;
        if (t->drawn != lastDrawn || fbp != lastFbp)
            for (int i = 0; i < hw_share::Slots; ++i)
            {
                auto &s = shared[i];
                if (!hw_share::writable(i)) continue;
                if (!s.tex || s.frame.width != pw || s.frame.height != ph)
                {
                    if (s.frame.buffer) AHardwareBuffer_release(s.frame.buffer);
                    s.tex.Release();
                    if (s.image || s.memory) retiredShared.push_back({s.image, s.memory, serial, presents});
                    s.image = VK_NULL_HANDLE; s.memory = VK_NULL_HANDLE;
                    s.frame = {}; s.tex = hw_share::createShared(device, pw, ph, s.frame.buffer, s.image, s.memory);
                    if (!s.tex) { sharing = false; Warn("shared frame"); return false; }
                    s.frame.width = pw; s.frame.height = ph; s.frame.slot = i; s.frame.generation = ++sharedGeneration;
                }
                Box box(0, pw, 0, ph);
                CopyTextureAttribs a(t->tex, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, s.tex, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
                a.pSrcBox = &box;
                ctx->SetRenderTargets(0, nullptr, nullptr, RESOURCE_STATE_TRANSITION_MODE_NONE);
                ctx->CopyTexture(a);
                StateTransitionDesc done{s.tex, RESOURCE_STATE_UNKNOWN, RESOURCE_STATE_SHADER_RESOURCE, STATE_TRANSITION_FLAG_UPDATE_STATE};
                ctx->TransitionResourceStates(1, &done);
                hw_share::release(device, ctx, s.tex);
                ctx->EnqueueSignal(fence, s.serial = ++serial);
                if (rr_lag::on()) { s.frame.mark = t->mark; s.frame.mark.latch = rr_lag::now(); }
                s.frame.vsync = std::exchange(rr_lag::handed, 0); s.frame.ready = 0;
                pace::note('d', (long long)serial); sent = &s; lastDrawn = t->drawn; lastFbp = fbp;
                break;
            }
        EndGpuTimer();
        SignalPace();
        ctx->Flush();
        ctx->FinishFrame();
        BeginGpuTimer();
        device->ReleaseStaleResources();
        if (!retiredShared.empty())
        {
            const uint64_t done = fence->GetCompletedValue();
            for (size_t i = 0; i < retiredShared.size();)
                if (retiredShared[i].serial <= done && presents >= retiredShared[i].presents + 4)
                {
                    hw_share::destroyShared(device, retiredShared[i].image, retiredShared[i].memory);
                    retiredShared[i] = retiredShared.back(); retiredShared.pop_back();
                    if (++sharedFreed <= 3 || sharedFreed % 50 == 0) std::fprintf(stderr, "[mem] shared picture freed (%llu so far)%c", (unsigned long long)sharedFreed, 10);
                }
                else ++i;
        }
        Pace();
        if (presents % 300 == 0)
            DropOldTextures();
        if (sent) hw_share::submit(sent->frame, sent->serial);
        // What the way through the CPU left behind (up to 3 x 27 MB at 2560 x 1792).
        if (spare.capacity()) std::vector<uint8_t>().swap(spare);
        for (auto &s : shots) if (s.tex) { if (s.pending && s.serial <= fence->GetCompletedValue()) s.pending = false; if (!s.pending) s = {}; }
        readbacks = hw_share::shown.load(std::memory_order_relaxed);
        return true;
    }
#endif
    PresentationFrame Present(const GSPresentationRequest &r) override
    {
        rr_touch::gsPresents.fetch_add(1, std::memory_order_relaxed);
        std::lock_guard lock(mutex);
        auto out = PresentFrame(r);
#if defined(__ANDROID__)
        Adopt();
#endif
        return out;
    }
    // New graphics settings, taken over between two frames.
    void Adopt()
    {
        const auto scale = rr_gfx::kScale[rr_gfx::get(rr_gfx::gRes)]; const int wantAniso = rr_gfx::get(rr_gfx::gAniso), wantHd = rr_gfx::get(rr_gfx::gHd);
        const bool size = scale.x != sx || scale.y != sy, look = wantAniso != aniso || wantHd != hd;
        if (!size && !look && !anew) return;
        Execute();
        ctx->SetRenderTargets(0, nullptr, nullptr, RESOURCE_STATE_TRANSITION_MODE_NONE);
        ctx->Flush();
        run = {}; lastValid = false;
        if (anew)
        {
            for (auto &s : shots) s = {};
            for (auto &v : vbs) v = {};
            filmPool.clear();
        }
        if (size || anew)
        {
            sx = scale.x; sy = scale.y;
            targets.clear(); depths.clear(); maskPool.clear(); maskBusy.clear(); lastMask.clear();
            lastDrawn = 0; lastFbp = ~0u;
        }
        if (look || anew)
        {
            anew = false; aniso = wantAniso; hd = wantHd;
            textures.clear(); images.clear(); MakeSamplers();
            for (auto &b : white.srb) b.Release();
        }
        ctx->FinishFrame(); device->ReleaseStaleResources();
    }
    PresentationFrame PresentFilm(uint32_t w, uint32_t h)
    {
        PresentationFrame out;
        Execute();
        hw_share_withdraw();
        ctx->Flush(); ctx->FinishFrame(); device->ReleaseStaleResources();
        paceRest = true; filmGate = serial; rr_touch::gameShown = rr_touch::now(); // the film's clock, not the GPU's
        if (filmSent == filmSerial) { out.pending = true; return out; }
        filmSent = filmSerial;
        w = std::min(w, FilmW); h = std::min(h, FilmH);
        out.pixels.swap(spare); out.pixels.resize(size_t(w) * h * 4);
        auto *dst = reinterpret_cast<uint32_t *>(out.pixels.data());
        for (uint32_t y = 0; y < h; ++y) for (uint32_t x = 0; x < w; ++x) dst[size_t(y) * w + x] = filmPic[size_t(y) * FilmW + x] | 0xff000000u;
        out.width = out.stride = w; out.height = h; out.displayFbp = out.sourceFbp = filmFbp;
        ++readbacks;
        return out;
    }
    static void hw_share_withdraw()
    {
#if defined(__ANDROID__)
        hw_share::withdraw();
#endif
    }
    PresentationFrame PresentFrame(const GSPresentationRequest &r)
    {
        PresentationFrame out;
        if (!vram) return out;
        ++presents;
        const uint64_t dispfb = r.pmode & 1 ? r.dispfb1 : r.dispfb2, display = r.pmode & 1 ? r.display1 : r.display2;
        if (!(r.pmode & 3)) { Execute(); ctx->Flush(); return out; }
        GSFrameReg f; f.fbp = dispfb & 511; f.fbw = dispfb >> 9 & 63; f.psm = uint8_t(dispfb >> 15 & 31);
        if (!f.fbw) { Execute(); return cpu.Present(r); }
        const uint32_t mag = display >> 23 & 15;
        uint32_t w = (uint32_t(display >> 32 & 4095) + 1) / (mag + 1), h = uint32_t(display >> 44 & 2047) + 1;
        if (w < 64 || h < 64) { w = 640; h = 448; }
        w = std::min({w, f.fbw * 64, 640u}); h = std::min(h, 512u);
        if (f.psm != GS_PSM_CT32 && f.psm != GS_PSM_CT24) { Warn("display psm", f.psm); Execute(); return cpu.Present(r); }
        if (filmOn && f.fbp == filmFbp) return PresentFilm(w, h);
        Target *t = GetTarget(f, h - 1);
        CloseRun();
        SyncTarget(t);
        lastValid = false;
        Execute();
#if defined(__ANDROID__)
        if (sharing && PresentShared(t, f.fbp, w * sx, h * sy)) { out.pending = true; return out; }
        hw_share::withdraw();
#endif
        if (t->drawn != lastDrawn || f.fbp != lastFbp)
            for (auto &s : shots)
                if (!s.pending)
                {
                    const uint32_t pw = w * sx, ph = h * sy;
                    if (!s.tex || s.w != pw || s.h != ph)
                    {
                        TextureDesc d; d.Name = "HW GS readback"; d.Type = RESOURCE_DIM_TEX_2D; d.Width = pw; d.Height = ph;
                        d.Format = TEX_FORMAT_RGBA8_UNORM; d.Usage = USAGE_STAGING; d.CPUAccessFlags = CPU_ACCESS_READ;
                        s.tex.Release(); device->CreateTexture(d, nullptr, &s.tex); s.w = pw; s.h = ph;
                        if (!fenceStuck) Note(" newread%ux%u", pw, ph); // frame notes: what a frame that never finished held
                    }
                    if (!fenceStuck) Note(" read%x", f.fbp);
                    Box box(0, pw, 0, ph);
                    CopyTextureAttribs a(t->tex, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, s.tex, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
                    a.pSrcBox = &box;
                    ctx->SetRenderTargets(0, nullptr, nullptr, RESOURCE_STATE_TRANSITION_MODE_NONE);
                    ctx->CopyTexture(a);
                    ctx->EnqueueSignal(fence, s.serial = ++serial);
                    Probe("copy");
                    s.fbp = f.fbp; s.pending = true;
                    lastDrawn = t->drawn; lastFbp = f.fbp;
                    break;
                }
        Probe("end");
#if defined(__ANDROID__)
        EndGpuTimer(); // the GPU line of the overlay, with shared pictures off as well
#endif
        SignalPace();
        ctx->Flush();
        ctx->FinishFrame();
#if defined(__ANDROID__)
        BeginGpuTimer();
#endif
        device->ReleaseStaleResources();
        Pace();
        if (presents % 300 == 0)
            DropOldTextures();
        const uint64_t done = fence->GetCompletedValue();
        Shot *best = nullptr;
        for (auto &s : shots)
            if (s.pending && s.serial <= done)
            {
                if (best && best->serial < s.serial) best->pending = false;
                if (!best || best->serial < s.serial) best = &s; else s.pending = false;
            }
        if (best && best->serial <= filmGate) { best->pending = false; best = nullptr; } // from before the film
        rr_touch::gpuDone = done; rr_touch::gpuSent = serial;
        if (!best) { out.pending = true; return out; }
        rr_touch::gameShown = rr_touch::now();
        MappedTextureSubresource m;
        ctx->MapTextureSubresource(best->tex, 0, 0, MAP_READ, MAP_FLAG_DO_NOT_WAIT, nullptr, m);
        if (m.pData)
        {
            out.pixels.swap(spare);
            out.pixels.resize(size_t(best->w) * best->h * 4);
            for (uint32_t y = 0; y < best->h; ++y)
            {
                const auto *src = reinterpret_cast<const uint32_t *>(static_cast<const uint8_t *>(m.pData) + y * m.Stride);
                auto *dst = reinterpret_cast<uint32_t *>(out.pixels.data()) + size_t(y) * best->w;
                for (uint32_t x = 0; x < best->w; ++x) dst[x] = src[x] | 0xff000000u;
            }
            ctx->UnmapTextureSubresource(best->tex, 0, 0);
            if (static uint64_t looks = 0; looks++ % 300 == 60 && looks < 300 * 40) // is it only black (#309, #322)? The share of pixels with light, and the lightest
            {
                size_t lit = 0, all = 0; uint32_t top = 0;
                for (size_t i = 0; i + 4 <= out.pixels.size(); i += 4 * 61) { const uint32_t v = std::max({out.pixels[i], out.pixels[i + 1], out.pixels[i + 2]}); ++all; lit += v > 16; top = std::max(top, v); }
                std::fprintf(stderr, "[mem] picture %ux%u: %zu%% lit, lightest %u%c", best->w, best->h, all ? lit * 100 / all : 0, top, 10);
            }
#if defined(__ANDROID__)
            // Still standing after that? Films go by unseen then, so this one is skipped: the picture the same for 4 s while 60 new film
            // frames came (steps 9-11 only). PS2_TEST_FILMSTUCK=1 (a test): any step, and every picture counts as the same.
            static const bool stuckTest = std::getenv("PS2_TEST_FILMSTUCK") != nullptr;
            if ((stage >= 9 || stuckTest) && Filming())
            {
                static uint64_t was = 0, from = 0; static uint32_t at = 0; uint64_t now = 14695981039346656037ull;
                if (!stuckTest) for (size_t i = 0; i + 4 <= out.pixels.size(); i += 4 * 61) now = (now ^ out.pixels[i] ^ uint64_t(out.pixels[i + 1]) << 8 ^ uint64_t(out.pixels[i + 2]) << 16) * 1099511628211ull;
                const uint32_t t = rr_touch::now();
                if (now != was || t - filmLook > 1000) { was = now; from = filmDropped; at = t; }
                else if (t - at > 4000 && filmDropped - from > 60) { std::fprintf(stderr, "[mem] film stands still for %u ms while %llu frames came: skipped%c", t - at, (unsigned long long)(filmDropped - from), 10); rr_touch::skipFilm = true; at = t; from = filmDropped; }
                filmLook = t;
            }
#endif
            out.width = out.stride = best->w; out.height = best->h;
            out.displayFbp = out.sourceFbp = best->fbp;
            ++readbacks;
        }
        else out.pending = true;
        best->pending = false;
        return out;
    }
    void RecyclePresentation(std::vector<uint8_t> &pixels) override
    { std::lock_guard lock(mutex); if (spare.empty()) spare.swap(pixels); }

    bool ClearFramebuffer(const GSContext &c, uint32_t rgba) override
    {
        std::lock_guard lock(mutex);
        if (vram) Clear(c, rgba);
        return true;
    }
    void Clear(const GSContext &c, uint32_t rgba)
    {
        GSPrimitiveBatch b{};
        b.state.context = c;
        b.state.context.test = 1u << 17; b.state.context.zbuf.zmask = true; b.state.context.fba = 0;
        b.state.prim.type = GS_PRIM_SPRITE;
        b.vertexCount = 2;
        b.vertices[0].x = float(c.xyoffset.ofx >> 4) + c.scissor.x0; b.vertices[0].y = float(c.xyoffset.ofy >> 4) + c.scissor.y0;
        b.vertices[1].x = float(c.xyoffset.ofx >> 4) + c.scissor.x1 + 1; b.vertices[1].y = float(c.xyoffset.ofy >> 4) + c.scissor.y1 + 1;
        for (int i = 0; i < 2; ++i)
        { b.vertices[i].r = uint8_t(rgba); b.vertices[i].g = uint8_t(rgba >> 8); b.vertices[i].b = uint8_t(rgba >> 16); b.vertices[i].a = uint8_t(rgba >> 24); }
        gsTexCount(b, b.vertexCount); Draw(b);
    }
    uint32_t ConsumeLocalToHostBytes(uint8_t *d, uint32_t n) override { std::lock_guard lock(mutex); return cpu.ConsumeLocalToHostBytes(d, n); }
    uint32_t ReadVram(uint32_t p, uint32_t b, uint32_t w, uint32_t x, uint32_t y) const override { std::lock_guard lock(mutex); return cpu.ReadVram(p, b, w, x, y); }
    void WriteVram(uint32_t p, uint32_t b, uint32_t w, uint32_t x, uint32_t y, uint32_t v) override
    {
        std::lock_guard lock(mutex);
        CloseRun();
        cpu.WriteVram(p, b, w, x, y, v);
        GSTransferCommand c{}; c.bitbltbuf.dbp = b; c.bitbltbuf.dbw = uint8_t(w); c.bitbltbuf.dpsm = uint8_t(p);
        c.trxpos.dsax = uint16_t(x); c.trxpos.dsay = uint16_t(y); c.trxreg.rrw = c.trxreg.rrh = 1;
        Touch(c, true);
    }
    void SnapshotVram(std::vector<uint8_t> &o) const override { std::lock_guard lock(mutex); cpu.SnapshotVram(o); }
    GSTransferSnapshot GetTransferSnapshot() const override { std::lock_guard lock(mutex); return cpu.GetTransferSnapshot(); }
    GSBackendStats GetBackendStats() const override
    { GSBackendStats s; s.name = "hw"; s.gpuDraws = gpuDraws; s.uploads = uploads; s.readbacks = readbacks; return s; }
};
}

std::unique_ptr<GSRasterBackend> CreateHwGSBackend(const char *api) { return std::make_unique<GSHwBackend>(api); }
