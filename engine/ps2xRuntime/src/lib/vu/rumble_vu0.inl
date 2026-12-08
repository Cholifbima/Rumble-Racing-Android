// local: VU0 microprograms as native NEON code (included by ps2_runtime.cpp).
// Every program is compared with the interpreter on its first runs; a difference
// switches that program back to the interpreter. PS2_VU0_NATIVE=0 turns it off.
#if defined(__aarch64__) && __has_include("rumble_vu0_gen.inl")
#include <arm_neon.h>
#define RUMBLE_VU0_NATIVE 1
namespace rumble_vu0
{
    using F = float32x4_t;
    struct Program { uint32_t entry; uint32_t (*run)(R5900Context *); };
    inline constexpr float kOne[4] = {0.0f, 0.0f, 0.0f, 1.0f};
#define ONE vld1q_f32(kOne)
    // Infinity/NaN patterns become the largest number and denormals zero, as on the VU.
    inline F norm(F x)
    {
        const uint32x4_t bits = vreinterpretq_u32_f32(x), sign = vdupq_n_u32(0x80000000u);
        uint32x4_t magnitude = vminq_u32(vbicq_u32(bits, sign), vdupq_n_u32(0x7f7fffffu));
        magnitude = vandq_u32(magnitude, vcgeq_u32(magnitude, vdupq_n_u32(0x00800000u)));
        return vreinterpretq_f32_u32(vbslq_u32(sign, bits, magnitude));
    }
    inline float normq(float x) { return vgetq_lane_f32(norm(vdupq_n_f32(x)), 0); }
    template <unsigned Dest> inline F sel(F value, F old)
    {
        alignas(16) static constexpr uint32_t mask[4] = {Dest & 8 ? ~0u : 0u, Dest & 4 ? ~0u : 0u, Dest & 2 ? ~0u : 0u, Dest & 1 ? ~0u : 0u};
        return vbslq_f32(vld1q_u32(mask), value, old);
    }
    inline F pickMAX(F a, F b) { return vbslq_f32(vcgtq_f32(a, b), a, b); }
    inline F pickMINI(F a, F b) { return vbslq_f32(vcltq_f32(a, b), a, b); }
    inline F yzx(F x) { return __builtin_shufflevector(x, x, 1, 2, 0, 3); }
    inline F zxy(F x) { return __builtin_shufflevector(x, x, 2, 0, 1, 3); }
    inline F divide(F a, int i, F b, int j)
    {
        const float n = a[i], d = b[j];
        if (d == 0.0f) return vdupq_n_f32(std::signbit(n) != std::signbit(d) ? -std::numeric_limits<float>::max() : std::numeric_limits<float>::max());
        return vdupq_n_f32(n / d);
    }
    // Zero and sign flags of acc + x * y, judged before rounding like the interpreter.
    inline uint32_t mac(float acc, float x, float y, uint32_t lane)
    {
        const double exact = double(acc) + double(x) * double(y);
        return (std::fabs(exact) < double(std::numeric_limits<float>::min()) ? lane : 0u) | (std::signbit(exact) ? lane << 4 : 0u);
    }
#include "rumble_vu0_gen.inl"
#undef ONE
    struct Gate { std::atomic<uint32_t> matched{0}; std::atomic<bool> off{false}; };
    inline Gate gates[std::size(kPrograms)];
    inline int index(uint32_t pc)
    {
        for (size_t i = 0; i < std::size(kPrograms); ++i) if (kPrograms[i].entry == pc) return int(i);
        return -1;
    }
    inline bool codeKnown(const uint8_t *code, uint64_t generation)
    {
        static uint64_t seen = ~0ull; // guest thread only
        static bool known = false;
        static const bool enabled = [] { const char *v = std::getenv("PS2_VU0_NATIVE"); return !v || std::strcmp(v, "0"); }();
        if (seen != generation)
        {
            uint64_t h = 1469598103934665603ull;
            for (uint32_t i = 0; i < PS2_VU0_CODE_SIZE; ++i) h = (h ^ code[i]) * 1099511628211ull;
            known = h == kCodeHash;
            seen = generation;
        }
        return known && enabled;
    }
    // Round toward zero and flush denormals, like the VU.
    __attribute__((noinline)) inline void call(const Program &program, R5900Context *ctx)
    {
        uint64_t old;
        __asm__ volatile("mrs %0, fpcr" : "=r"(old) : : "memory");
        __asm__ volatile("msr fpcr, %0" : : "r"(old | 0x01c00000ull) : "memory");
        const uint32_t pc = program.run(ctx);
        __asm__ volatile("msr fpcr, %0" : : "r"(old) : "memory");
        ctx->vu0_pc = ctx->vu0_tpc = pc;
        ctx->vu0_vpu_stat &= 0xFF00u;
        ctx->vu0_vpu_stat2 = 0;
    }
    inline void compare(int i, const R5900Context &native, const R5900Context &real)
    {
        Gate &gate = gates[i];
        const bool same = !std::memcmp(native.vu0_vf, real.vu0_vf, sizeof(real.vu0_vf)) && !std::memcmp(native.vi, real.vi, sizeof(real.vi)) &&
            !std::memcmp(&native.vu0_acc, &real.vu0_acc, 16) && !std::memcmp(&native.vu0_q, &real.vu0_q, 4) && native.vu0_pc == real.vu0_pc;
        if (same)
        {
            if (++gate.matched == 256) std::fprintf(stderr, "[vu0] %x native\n", kPrograms[i].entry);
            return;
        }
        gate.off = true;
        std::fprintf(stderr, "[vu0] %x differs after %u matches, pc %x/%x:", kPrograms[i].entry, gate.matched.load(), native.vu0_pc, real.vu0_pc);
        const uint32_t *a = reinterpret_cast<const uint32_t *>(native.vu0_vf), *b = reinterpret_cast<const uint32_t *>(real.vu0_vf);
        for (int k = 0; k < 128; ++k) if (a[k] != b[k]) std::fprintf(stderr, " f%d.%d %08x/%08x", k / 4, k % 4, a[k], b[k]);
        for (int k = 0; k < 16; ++k) if (native.vi[k] != real.vi[k]) std::fprintf(stderr, " i%d %x/%x", k, native.vi[k], real.vi[k]);
        std::fprintf(stderr, "\n");
    }
}
#endif
