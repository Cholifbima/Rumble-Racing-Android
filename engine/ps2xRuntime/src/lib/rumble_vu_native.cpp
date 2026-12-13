#include "pace_log.h"
// Rumble retail VU1428 packet-dataflow candidate, validated first in Python.
// Opt-in hot-routine specialization; all unsupported cases use the interpreter.
#include "rumble_vu_native.h"
#include "runtime/ps2_memory.h"
#include "runtime/ps2_vu1.h"
#include <atomic>
#include <algorithm>
#include <bit>
#include <cfenv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <limits>
#if (defined(_M_X64) && !defined(_M_ARM64EC)) || defined(__x86_64__)
#include <xmmintrin.h>
#define PS2_RUMBLE_SSE_TRANSFORM 1
#endif
// local: same transform and lane-parallel FMAC/ADD fast paths for ARM64. They
// take only the domain the scalar code already proves flag-neutral, so results
// stay bit-identical; everything else falls through to the scalar code.
#if defined(__aarch64__)
#include <arm_neon.h>
#define PS2_RUMBLE_SSE_TRANSFORM 1
#define PS2_RUMBLE_NEON 1
#define PS2_VU_INLINE __attribute__((always_inline))
#define PS2_VU_COUNT(i) ++rumble_neon::slowVertices[i]
namespace rumble_neon
{
    using Vec = std::array<uint32_t, 4>;
    // VU write masks: bit 8 is x (lane 0), bit 1 is w (lane 3).
    PS2_VU_INLINE inline uint32x4_t lanes(unsigned mask)
    {
        const uint32x4_t bit = {8, 4, 2, 1};
        return vtstq_u32(vdupq_n_u32(mask), bit);
    }
    // Flush denormals; `ok` lanes are zero or within [2^-39, 2^39] (see inside()).
    PS2_VU_INLINE inline uint32x4_t load(const Vec &v, uint32x4_t &ok)
    {
        const uint32x4_t x = vld1q_u32(v.data());
        const uint32x4_t magnitude = vbicq_u32(x, vdupq_n_u32(0x80000000u));
        const uint32x4_t tiny = vcltq_u32(magnitude, vdupq_n_u32(0x00800000u));
        const uint32x4_t inside = vcleq_u32(vsubq_u32(magnitude, vdupq_n_u32(0x2c000000u)), vdupq_n_u32(0x27000000u));
        ok = vandq_u32(ok, vorrq_u32(tiny, inside));
        return vbicq_u32(x, vandq_u32(tiny, vdupq_n_u32(0x7fffffffu)));
    }
    PS2_VU_INLINE inline bool all(uint32x4_t ok, uint32x4_t active)
    { return vminvq_u32(vornq_u32(ok, active)) != 0; }
    PS2_VU_INLINE inline void finish(const Vec &left, float32x4_t value, uint32x4_t active, Vec &result)
    { vst1q_u32(result.data(), vbslq_u32(active, vreinterpretq_u32_f32(value), vld1q_u32(left.data()))); }
    PS2_VU_INLINE inline bool fmac(const Vec &left, const Vec &right, const Vec *base, unsigned mask, bool subtract, Vec &result)
    {
        const uint32x4_t active = lanes(mask);
        uint32x4_t ok = vdupq_n_u32(~0u);
        const float32x4_t a = vreinterpretq_f32_u32(load(left, ok)), b = vreinterpretq_f32_u32(load(right, ok));
        float32x4_t addend{};
        if (base) addend = vreinterpretq_f32_u32(load(*base, ok));
        if (!all(ok, active)) return false;
        float32x4_t value = vmulq_f32(a, b);
        if (base) value = subtract ? vsubq_f32(addend, value) : vaddq_f32(addend, value);
        finish(left, value, active, result);
        return true;
    }
    PS2_VU_INLINE inline bool add(const Vec &left, const Vec &right, unsigned mask, bool subtract, Vec &result)
    {
        const uint32x4_t active = lanes(mask);
        uint32x4_t ok = vdupq_n_u32(~0u);
        const float32x4_t a = vreinterpretq_f32_u32(load(left, ok)), b = vreinterpretq_f32_u32(load(right, ok));
        if (!all(ok, active)) return false;
        finish(left, subtract ? vsubq_f32(a, b) : vaddq_f32(a, b), active, result);
        return true;
    }
    // FMAC/ADD that also needs current/MAC/sticky flags (sign and zero only here).
    PS2_VU_INLINE inline uint32_t bitsOf(uint32x4_t compare)
    { const uint32x4_t bit = {8, 4, 2, 1}; return vaddvq_u32(vandq_u32(compare, bit)); }
    PS2_VU_INLINE inline bool flagged(const Vec &left, const Vec &right, const Vec *base, unsigned mask, bool subtract, bool multiply,
        Vec &result, uint32_t &current, uint32_t &sticky, uint32_t &mac)
    {
        const uint32x4_t active = lanes(mask), none = vdupq_n_u32(0);
        uint32x4_t ok = vdupq_n_u32(~0u);
        const float32x4_t a = vreinterpretq_f32_u32(load(left, ok)), b = vreinterpretq_f32_u32(load(right, ok));
        float32x4_t addend{}, value;
        if (base) addend = vreinterpretq_f32_u32(load(*base, ok));
        if (!all(ok, active)) return false;
        uint32_t extra = 0;
        if (!multiply) value = subtract ? vsubq_f32(a, b) : vaddq_f32(a, b);
        else
        {
            value = vmulq_f32(a, b);
            if (base)
            {
                const uint32x4_t productZero = vandq_u32(vceqzq_f32(value), active);
                const uint32_t ps = bitsOf(vandq_u32(vcltq_s32(vreinterpretq_s32_f32(value), vreinterpretq_s32_u32(none)), active));
                value = subtract ? vsubq_f32(addend, value) : vaddq_f32(addend, value);
                // A rounded product can cancel while the exact sum is nonzero.
                if (vmaxvq_u32(vandq_u32(vbicq_u32(vceqzq_f32(value), productZero), active))) return false;
                extra = (vmaxvq_u32(productZero) ? 1u : 0u) | (ps ? 2u : 0u);
            }
        }
        const uint32_t z = bitsOf(vandq_u32(vceqzq_f32(value), active));
        const uint32_t n = bitsOf(vandq_u32(vcltq_s32(vreinterpretq_s32_f32(value), vreinterpretq_s32_u32(none)), active));
        current = (z ? 1u : 0u) | (n ? 2u : 0u);
        sticky |= current | extra;
        mac = z | n << 4;
        finish(left, value, active, result);
        return true;
    }
    // MAX/MINI and FTOI only need the exponent-255 rejection.
    PS2_VU_INLINE inline bool limit(const Vec &value, float bound, bool maximum, unsigned mask, Vec &result)
    {
        uint32x4_t ok = vdupq_n_u32(~0u);
        const uint32x4_t active = lanes(mask);
        const float32x4_t a = vreinterpretq_f32_u32(load(value, ok)), b = vdupq_n_f32(bound);
        if (!all(ok, active)) return false;
        finish(value, vbslq_f32(maximum ? vcgtq_f32(a, b) : vcltq_f32(a, b), a, b), active, result);
        return true;
    }
    PS2_VU_INLINE inline bool integer(const Vec &value, double scale, unsigned mask, Vec &result)
    {
        if (scale != 1.0 && scale != 16.0) return false;
        uint32x4_t ok = vdupq_n_u32(~0u);
        const uint32x4_t active = lanes(mask);
        const float32x4_t a = vreinterpretq_f32_u32(load(value, ok));
        if (!all(ok, active)) return false;
        finish(value, vreinterpretq_f32_s32(vcvtq_s32_f32(vmulq_n_f32(a, float(scale)))), active, result);
        return true;
    }
    PS2_VU_INLINE inline void put(Vec &target, const Vec &source, unsigned mask)
    { vst1q_u32(target.data(), vbslq_u32(lanes(mask), vld1q_u32(source.data()), vld1q_u32(target.data()))); }
    // Whole-vertex fast paths. Domain: zero or [2^-39, 2^39]. A product of two such floats is a
    // multiple of 2^-124 and below 2^79, so products and sums stay normal or exactly zero and
    // only sign/zero flags can occur. Rounding is toward zero (FPCR), never fused.
    inline uint64_t fastVertices[5], slowVertices[5]; // Lit, ReflectLit, Reflect, clip, plain
    PS2_VU_INLINE inline uint32x4_t inside(float32x4_t v)
    {
        const uint32x4_t m = vreinterpretq_u32_f32(vabsq_f32(v));
        return vorrq_u32(vceqzq_u32(m), vcleq_u32(vsubq_u32(m, vdupq_n_u32(0x2c000000u)), vdupq_n_u32(0x27000000u)));
    }
    PS2_VU_INLINE inline uint32x4_t inside3(float32x4_t v)
    { const uint32x4_t w = {0, 0, 0, ~0u}; return vorrq_u32(inside(v), w); }
    PS2_VU_INLINE inline float32x4_t row(const Vec &v) { return vreinterpretq_f32_u32(vld1q_u32(v.data())); }
    PS2_VU_INLINE inline void keep(Vec &v, float32x4_t x) { vst1q_u32(v.data(), vreinterpretq_u32_f32(x)); }
    PS2_VU_INLINE inline float32x4_t quad(const uint8_t *data, uint32_t index) { return vreinterpretq_f32_u8(vld1q_u8(data + index * 16)); }
    PS2_VU_INLINE inline float32x4_t spin(const float32x4_t *m, float32x4_t v) // m: x, y, z rows
    {
        float32x4_t t = vmulq_laneq_f32(m[2], v, 2);
        const float32x4_t y = vmulq_laneq_f32(m[1], v, 1); t = vaddq_f32(t, y);
        const float32x4_t x = vmulq_laneq_f32(m[0], v, 0); return vaddq_f32(t, x);
    }
    PS2_VU_INLINE inline float32x4_t place(const float32x4_t *m, float32x4_t w, float32x4_t v)
    {
        const float32x4_t z = vmulq_laneq_f32(m[2], v, 2); float32x4_t t = vaddq_f32(w, z);
        const float32x4_t y = vmulq_laneq_f32(m[1], v, 1); t = vaddq_f32(t, y);
        const float32x4_t x = vmulq_laneq_f32(m[0], v, 0); return vaddq_f32(t, x);
    }
    PS2_VU_INLINE inline float32x4_t above0(float32x4_t v) { return vbslq_f32(vcgtzq_f32(v), v, vdupq_n_f32(0.0f)); }
    PS2_VU_INLINE inline float32x4_t below255(float32x4_t v) { const float32x4_t m = vdupq_n_f32(255.0f); return vbslq_f32(vcltq_f32(v, m), v, m); }
    PS2_VU_INLINE inline float sum3(float32x4_t v)
    { const float a = vgetq_lane_f32(v, 0) + vgetq_lane_f32(v, 1); return a + vgetq_lane_f32(v, 2); }
    PS2_VU_INLINE inline float inverse(float32x4_t v)
    { const float l = vget_lane_f32(vsqrt_f32(vdup_n_f32(sum3(vmulq_f32(v, v)))), 0); return l != 0 ? 1.0f / l : l; }
    PS2_VU_INLINE inline uint32_t clipBits(float32x4_t v)
    {
        const uint32x4_t b = vreinterpretq_u32_f32(v), above = {1, 4, 16, 0}, below = {2, 8, 32, 0};
        const uint32_t w = vgetq_lane_u32(b, 3);
        const int32x4_t limit = vdupq_n_s32((w & 0x7f800000u) ? int32_t(w & 0x7fffffffu) : 0x7fffff);
        return vaddvq_u32(vorrq_u32(vandq_u32(vcgtq_s32(vreinterpretq_s32_u32(b), limit), above),
            vandq_u32(vcgtq_s32(vreinterpretq_s32_u32(veorq_u32(b, vdupq_n_u32(0x80000000u))), limit), below)));
    }
}
#endif

#ifndef PS2_VU_COUNT
#define PS2_VU_COUNT(i) (void)0
#endif
namespace rumble_vu
{
    struct ComparisonStats
    {
        std::atomic<uint64_t> attempted{0}, rejected{0}, matched{0}, mismatched{0};
        std::atomic<uint64_t> comparedWords{0}, nativeNanoseconds{0}, interpreterNanoseconds{0};
        std::atomic<uint64_t> firstMismatchWord{4096};
        std::atomic<uint64_t> registerChecks{0}, registerMismatches{0}, firstMismatchRegister{155};
        std::atomic<uint64_t> contractMismatches{0};
    };
    ComparisonStats comparisonStats; // Bounded, debugger-readable; no log files.
    struct NativeStats
    {
        std::atomic<uint64_t> attempted{0}, rejected{0}, executed{0}, cycles{0};
    };
    NativeStats nativeStats;
    ComparisonStats resultsComparisonStats;
    NativeStats resultsExecutionStats;
    // Multi-group packet chains have their own bounded live comparison gate
    // in race/results phases; single-group warmup cannot approve them.
    std::array<ComparisonStats,2> multiGroupComparisonStats{};
    std::array<NativeStats,2> multiGroupNativeStats{};
    ComparisonStats &packetComparisonStats(bool results,bool multiGroup)
    { return multiGroup ? multiGroupComparisonStats[results ? 1 : 0] : results ? resultsComparisonStats : comparisonStats; }

    struct ClipNativeStats
    {
        std::atomic<uint64_t> attempted{0}, rejected{0}, compared{0}, matched{0}, mismatched{0};
        std::atomic<uint64_t> executed{0}, cycles{0}, nativeNanoseconds{0}, interpreterNanoseconds{0};
        std::atomic<uint64_t> firstStateWord{166}, firstDataWord{4096};
    };
    ClipNativeStats clipNativeStats;
    struct ClipRejectionStats
    {
        std::atomic<uint64_t> builder{0}, budget{0};
        std::atomic<uint32_t> firstLine{0}, firstCycles{0}, firstLimit{0};
    };
    ClipRejectionStats clipRejectionStats; // Numeric diagnostics; no additional sample storage.

    struct SplitNativeStats
    {
        std::atomic<uint64_t> compared{0},matched{0},mismatched{0},executed{0};
    };
    SplitNativeStats splitNativeStats; // Emitted multi-packet clipping, bounded counters only.
    ClipNativeStats reflectNativeStats;
    ClipNativeStats litNativeStats;
    ClipNativeStats reflectLitNativeStats;
    ClipNativeStats dualBasisNativeStats;
    ClipNativeStats quadNativeStats;
    ClipNativeStats debrisNativeStats;
    // Results keep the track scene alive. Validate their inputs independently
    // instead of spending every results frame in the reference interpreter.
    std::array<ClipNativeStats, 7> resultsNativeStats{};
    struct BoundaryRecord
    {
        uint64_t cycles = 0;
        uint32_t top = 0, groups = 0, prefix = 0, vertices = 0, packetQwords = 0;
        uint32_t entryStatus = 0, exitStatus = 0, registerMismatch = 155;
    };
    std::array<BoundaryRecord, 256> boundaryRecords{};
    struct BoundarySample
    {
        VU1State entry{}, actual{};
        Packet expected;
    };
    // Last successful comparison or first failure, in memory only.
    BoundarySample boundarySample;

    struct ClipBoundarySample
    {
        VU1State entry{}, actual{};
        std::array<uint8_t, 16384> before{}, after{};
        uint64_t ordinal = 0;
        uint32_t maxCycles = 0, entryIdle = 0, exitIdle = 0;
        // Published once, after all fields are written. Completed slots are
        // immutable; external readers must require ready == 1.
        std::atomic<uint32_t> ready{0};
    };
    std::array<ClipBoundarySample, 16> clipSamples{};
    std::atomic<uint64_t> clipSampleCalls{0}, clipSampleReserved{0};

    namespace
    {
#if defined(PS2_RUMBLE_SSE_TRANSFORM)
        // Called only for the proven bounded domain with saturated S/Z sticky
        // flags. SSE obeys the surrounding round-toward-zero scope. Strict FP
        // compilation keeps these separate multiplications and additions.
        __m128 saturatedTransformSSE(const float *x, const float *y, const float *z,
            const void *translation, const float *position, void *accumulator)
        {
            __m128 acc;
            std::memcpy(&acc, translation, sizeof(acc));
            acc = _mm_add_ps(acc, _mm_mul_ps(_mm_loadu_ps(z), _mm_set1_ps(position[2])));
            acc = _mm_add_ps(acc, _mm_mul_ps(_mm_loadu_ps(y), _mm_set1_ps(position[1])));
            std::memcpy(accumulator, &acc, sizeof(acc));
            return _mm_add_ps(acc, _mm_mul_ps(_mm_loadu_ps(x), _mm_set1_ps(position[0])));
        }
#endif

        using Clock = std::chrono::steady_clock;
        struct Rounding
        {
            std::fenv_t saved;
            bool captured = std::fegetenv(&saved) == 0;
            bool valid = captured && std::fesetround(FE_TOWARDZERO) == 0;
            ~Rounding() { if (captured) std::fesetenv(&saved); }
        };
        struct Work
        {
            Packet output;
            Clock::time_point start;
            const VU1State *owner = nullptr;
            VU1State entry{};
            uint32_t index = 0;
            std::array<uint64_t, 4> lastCheckedNativeCalls{};
            bool multiGroup = false;
            bool results = false;
        };
        thread_local Work work;
        struct ClipWork
        {
            ClipPacket output;
            ClipTransfers transfers;
            bool hasTransfers = false;
            const VU1State *owner = nullptr;
            Clock::time_point start;
            std::array<uint64_t, 14> lastCheckExecution{};
            bool results = false;
        };
        thread_local ClipWork clipWorkNative;
        unsigned clipIndex(uint32_t pc)
        { return pc == 0x20 ? 6 : pc == 0x24c0 ? 5 : pc == 0xdb0 ? 4 : pc == 0x840 ? 3 : pc == 0x400 ? 2 : pc == 0xb38 ? 1 : 0; }
        ClipNativeStats &clipStats(uint32_t pc, bool results)
        {
            if (results) return resultsNativeStats[clipIndex(pc)];
            return pc == 0x20 ? debrisNativeStats : pc == 0x24c0 ? quadNativeStats : pc == 0xdb0 ? dualBasisNativeStats : pc == 0x840 ? reflectLitNativeStats :
                pc == 0x400 ? litNativeStats : pc == 0xb38 ? reflectNativeStats : clipNativeStats;
        }

        thread_local uint32_t clipBuildRejectLine = 0;
        thread_local bool clipCaptureRejected = false;
        thread_local ClipBoundarySample *clipWork = nullptr;
        thread_local const VU1State *clipOwner = nullptr;
        bool nativeEnabled()
        {
            static const bool enabled = [] {
                const char *value = std::getenv("PS2_RUMBLE_NATIVE_VU");
                return value && std::strcmp(value, "1") == 0;
            }();
            return enabled;
        }
        bool matchesProgram(const uint8_t *code, uint32_t size, PS2Memory *memory)
        {
            if (!memory || !code || size != 16384 || code != memory->getVU1Code()) return false;
            struct Cache { const uint8_t *code = nullptr; PS2Memory *memory = nullptr; uint64_t generation = 0; bool matched = false; };
            thread_local Cache cache;
            const uint64_t generation = memory->getVU1CodeGeneration();
            if (cache.code != code || cache.memory != memory || cache.generation != generation)
            {
                uint64_t hash = UINT64_C(14695981039346656037);
                for (uint32_t i = 0; i < size; ++i) hash = (hash ^ code[i]) * UINT64_C(1099511628211);
                cache = {code, memory, generation, hash == UINT64_C(0xa1a24307237d2123)};
            }
            return cache.matched;
        }
        uint32_t word(const uint8_t *data, uint32_t index)
        {
            uint32_t value;
            std::memcpy(&value, data + index * 4u, 4);
            return value;
        }
        bool operand(float &value, bool saturate = false)
        {
            uint32_t bits = std::bit_cast<uint32_t>(value);
            const auto exponent = (bits >> 23) & 255u;
            if (exponent == 255u)
            {
                if (!saturate) return false;
                value = std::bit_cast<float>((bits & 0x80000000u) | 0x7f7fffffu);
            }
            if (!exponent) value = std::bit_cast<float>(bits & 0x80000000u);
            return true;
        }
        bool rounded(double value, float &out)
        {
            const uint64_t raw = std::bit_cast<uint64_t>(value);
            const uint64_t magnitude = raw & UINT64_C(0x7fffffffffffffff);
            // IEEE magnitudes are ordered. This rejects infinities/NaNs too,
            // without strict-FP CRT classification calls for every vector lane.
            constexpr uint64_t maximum = std::bit_cast<uint64_t>(double(std::numeric_limits<float>::max()));
            constexpr uint64_t minimum = std::bit_cast<uint64_t>(double(std::numeric_limits<float>::min()));
            if (magnitude > maximum) return false;
            if (magnitude < minimum)
                out = std::bit_cast<float>(uint32_t(raw >> 32) & 0x80000000u);
            else
                out = static_cast<float>(value); // Strict FP, FE_TOWARDZERO.
            return true;
        }
        // Shared by the validated lighting specializations. Inputs are
        // normalized first. This domain excludes arithmetic overflow/underflow,
        // while retaining separate product/sum rounding and observable flags.
        template<bool needFlags = true>
        bool boundedLightingFmac(float a, float b, float addend, bool hasBase, bool subtract,
            uint32_t &result, uint32_t &currentFlags, uint32_t &productFlags)
        {
            const auto bounded = [](float v) {
                const uint32_t magnitude = std::bit_cast<uint32_t>(v) & 0x7fffffffu;
                return !magnitude || (magnitude >= 0x2f800000u && magnitude <= 0x4f800000u);
            };
            if (!bounded(a) || !bounded(b) || (hasBase && !bounded(addend))) return false;
            // [2^-32,2^32] products lie on a 2^-110 grid. A following
            // addition/subtraction cannot create a nonzero subnormal float.
            if constexpr (!needFlags)
            {
                const float product = a * b;
                const float value = hasBase ? (subtract ? addend - product : addend + product) : product;
                // This bounded domain can set only S/Z. Once both sticky bits
                // are set and no current/MAC flags survive, their exact-result
                // calculation adds no state (VU manual pp39-40). Keep separate
                // float product/sum rounding. An exact cancellation implies a
                // representable product, so its signed zero is also preserved.
                result = std::bit_cast<uint32_t>(value);
                currentFlags = productFlags = 0;
                return true;
            }
            const double productExact = double(a) * double(b);
            const float product = a * b;
            const double exact = hasBase ? (subtract ? double(addend) - productExact : double(addend) + productExact) : productExact;
            const float value = hasBase ? (subtract ? addend - product : addend + product) : product;
            const uint64_t raw = std::bit_cast<uint64_t>(exact);
            const uint64_t rawProduct = std::bit_cast<uint64_t>(productExact);
            currentFlags = (uint32_t(raw >> 62) & 2u) | uint32_t((raw << 1) == 0);
            productFlags = (uint32_t(rawProduct >> 62) & 2u) | uint32_t((rawProduct << 1) == 0);
            result = (currentFlags & 1u) ? ((currentFlags & 2u) << 30) : std::bit_cast<uint32_t>(value);
            return true;
        }

        // Per-packet cache for immutable matrices. Call only when S/Z sticky
        // flags are saturated and this transform's current/MAC flags are dead.
        struct BoundedMatrix
        {
            using Vec = std::array<uint32_t, 4>;
            std::array<std::array<float, 4>, 4> rows{};
            bool ready = false, bounded = true;

            bool evaluate(const std::array<Vec, 32> &vf, unsigned first,
                const Vec &value, Vec &acc, Vec &result)
            {
                const auto inBounds = [](float lane) {
                    const float magnitude = std::abs(lane);
                    return magnitude == 0 || (magnitude >= 0x1p-32f && magnitude <= 0x1p32f);
                };
                if (!ready)
                {
                    for (unsigned row = 0; row < 4; ++row)
                        for (unsigned c = 0; c < 4; ++c)
                        {
                            float lane = std::bit_cast<float>(vf[first + row][c]);
                            const bool supported = operand(lane);
                            rows[row][c] = lane;
                            bounded &= supported && inBounds(lane);
                        }
                    ready = true;
                }
                std::array<float, 3> position{};
                bool supported = bounded;
                for (unsigned c = 0; c < 3; ++c)
                {
                    position[c] = std::bit_cast<float>(value[c]);
                    supported &= operand(position[c]) && inBounds(position[c]);
                }
                if (!supported) return false;
                // Products/partial sums remain normal or zero. Translation*1
                // is normalized translation; keep separate MUL/ADD rounding.
#if defined(PS2_RUMBLE_SSE_TRANSFORM)
                const auto packed = saturatedTransformSSE(rows[0].data(), rows[1].data(),
                    rows[2].data(), rows[3].data(), position.data(), acc.data());
                std::memcpy(result.data(), &packed, sizeof(packed));
#else
                for (unsigned c = 0; c < 4; ++c)
                {
                    const float z = rows[2][c] * position[2];
                    const float az = rows[3][c] + z;
                    const float y = rows[1][c] * position[1];
                    const float ay = az + y;
                    acc[c] = std::bit_cast<uint32_t>(ay);
                    const float x = rows[0][c] * position[0];
                    result[c] = std::bit_cast<uint32_t>(ay + x);
                }
#endif
                return true;
            }
        };

        uint32_t flags(double value)
        {
            if constexpr (sizeof(double) == sizeof(uint64_t) &&
                std::numeric_limits<double>::is_iec559 && std::numeric_limits<double>::digits == 53)
            {
                uint64_t raw;
                std::memcpy(&raw, &value, sizeof(raw));
                const uint64_t magnitude = raw & UINT64_C(0x7fffffffffffffff);
                const uint32_t sign = uint32_t(raw >> 62) & 2u;
                constexpr uint64_t maximum = std::bit_cast<uint64_t>(double(std::numeric_limits<float>::max()));
                constexpr uint64_t minimum = std::bit_cast<uint64_t>(double(std::numeric_limits<float>::min()));
                if (!magnitude) return sign | 1u;
                if (magnitude < minimum) return sign | 5u;
                // Preserve the old comparison semantics for NaN: no O flag.
                if (magnitude > maximum && magnitude <= UINT64_C(0x7ff0000000000000)) return sign | 8u;
                return sign;
            }
            // Platforms with extended double keep their original precision.
            uint32_t result = std::signbit(value) ? 2u : 0u;
            if (value == 0) return result | 1u;
            if (std::fabs(value) < std::numeric_limits<float>::min()) return result | 5u;
            if (std::fabs(value) > std::numeric_limits<float>::max()) return result | 8u;
            return result;
        }
    }

    // local: previous contents of every quadword a clip builder overwrote (VU thread only).
    namespace
    {
        struct ClipUndo
        {
            struct Entry { uint8_t *at; uint64_t old[2]; };
            std::array<Entry, 4096> entries;
            uint32_t count = 0;
            std::vector<Entry> more; // beyond the fixed part; not expected
#if defined(__clang__)
            __attribute__((always_inline))
#endif
            void write(uint8_t *data, uint32_t index, const uint32_t *value)
            {
                Entry e; e.at = data + index * 16;
                std::memcpy(e.old, e.at, 16);
                if (count < entries.size()) [[likely]] entries[count++] = e; else more.push_back(e);
                std::memcpy(e.at, value, 16);
            }
            void begin() { count = 0; more.clear(); }
            void undo()
            {
                for (; !more.empty(); more.pop_back()) std::memcpy(more.back().at, more.back().old, 16);
                while (count) { const Entry &e = entries[--count]; std::memcpy(e.at, e.old, 16); }
            }
        };
        ClipUndo clipUndo;
        std::array<uint8_t, 16384> clipExpected; // outcome to compare with the interpreter
    }
    void undoClip() { clipUndo.undo(); }

    bool buildPacket(const uint8_t *data, uint32_t top, const VU1State &entry, Packet &out, bool referenceTransform)
    {
        if (!data || top >= 1024) return false;
        Rounding rounding;
        if (!rounding.valid) return false;
        float matrix[20];
        std::memcpy(matrix, entry.vf, sizeof(matrix));
        if (!pace::seen && pace::on()) { std::memcpy(pace::view, matrix + 4, 64); pace::seen = 1; }
        for (float &x : matrix) if (!operand(x)) return false;
        if (matrix[0] != 0 || matrix[1] != 0 || matrix[2] != 0 || matrix[3] != 1) return false;
        const uint32_t groups = word(data, top * 4) & 65535u;
        const uint32_t prefix = word(data, top * 4 + 1) & 65535u;
        if (!groups || groups > 32 || prefix >= 224 || top + 224 + prefix >= 1024) return false;
        out.compared.fill(0);
        std::memcpy(out.vf.data(), entry.vf, sizeof(entry.vf));
        std::memcpy(out.vi.data(), entry.vi, sizeof(entry.vi));
        out.vfCompared.fill(1);
        out.scalar[5] = std::bit_cast<uint32_t>(entry.p);
        out.scalar[6] = std::bit_cast<uint32_t>(entry.i);
        out.scalar[7] = entry.r;
        out.scalar[9] = entry.clip;
        out.groups = groups; out.prefix = prefix; out.vertices = 0;
        // Starts saturated: no VU1 program of this game reads status flags (tools/vu1live.py).
        uint32_t sticky = referenceTransform ? 0u : 3u, currentStatus = 0;
        const auto bounded = [](float value) {
            const uint32_t magnitude = std::bit_cast<uint32_t>(value) & 0x7fffffffu;
            return !magnitude || (magnitude >= 0x2f800000u && magnitude <= 0x4f800000u);
        };
        bool boundedMatrix = !referenceTransform;
        for (unsigned i = 4; i < 20; ++i) boundedMatrix &= bounded(matrix[i]);
        const auto transform = [&](const float *position, float *transformed) {
            if (boundedMatrix && bounded(position[0]) && bounded(position[1]) && bounded(position[2]))
            {
                // The bounded transform can add only sign/zero sticky bits.
                // Once those are saturated, preserve the separate rounded
                // products/sums and ACC without reclassifying exact results.
                if ((sticky & 3u) == 3u)
                {
#if defined(PS2_RUMBLE_SSE_TRANSFORM)
                    _mm_storeu_ps(transformed, saturatedTransformSSE(matrix + 4, matrix + 8, matrix + 12,
                        matrix + 16, position, out.scalar.data()));
#else
                    for (unsigned c = 0; c < 4; ++c)
                    {
                        float acc = matrix[16 + c];
                        for (int axis = 2; axis >= 0; --axis)
                        {
                            const float product = matrix[(axis + 1) * 4 + c] * position[axis];
                            acc = acc + product;
                            if (axis == 1) out.scalar[c] = std::bit_cast<uint32_t>(acc);
                        }
                        transformed[c] = acc;
                    }
#endif
                    return true;
                }
                // Same bound as the clip transform: products are multiples of
                // 2^-110, and all intermediate magnitudes stay below 2^66.
                // No nonzero result can underflow/overflow binary32. Preserve
                // separate product/sum rounding and exact-result sign/zero flags.
                for (unsigned c = 0; c < 4; ++c)
                {
                    float acc = matrix[16 + c];
                    const uint32_t initial = std::bit_cast<uint32_t>(acc);
                    sticky |= ((initial >> 30) & 2u) | uint32_t((initial << 1) == 0);
                    for (int axis = 2; axis >= 0; --axis)
                    {
                        const float coefficient = matrix[(axis + 1) * 4 + c];
                        const double productExact = double(coefficient) * double(position[axis]);
                        const double exact = double(acc) + productExact;
                        const float product = coefficient * position[axis];
                        const float sum = acc + product;
                        const uint32_t productBits = std::bit_cast<uint32_t>(product);
                        const uint64_t raw = std::bit_cast<uint64_t>(exact);
                        const uint32_t f = (uint32_t(raw >> 62) & 2u) | uint32_t((raw << 1) == 0);
                        sticky |= ((productBits >> 30) & 2u) | uint32_t((productBits << 1) == 0) | f;
                        acc = (f & 1u) ? std::bit_cast<float>((f & 2u) << 30) : sum;
                        if (axis == 1) out.scalar[c] = std::bit_cast<uint32_t>(acc);
                    }
                    transformed[c] = acc;
                }
                return true;
            }
            for (uint32_t c = 0; c < 4; ++c)
            {
                float acc = matrix[16 + c];
                sticky |= flags(acc);
                for (int axis = 2; axis >= 0; --axis)
                {
                    const double exactProduct = static_cast<double>(matrix[(axis + 1) * 4 + c]) * position[axis];
                    const double exactSum = static_cast<double>(acc) + exactProduct;
                    sticky |= flags(exactProduct) | flags(exactSum);
                    float product;
                    if (!rounded(static_cast<double>(exactProduct), product) ||
                        !rounded(static_cast<double>(acc) + product, acc)) return false;
                    // Match the reference FMAC's exact-result normalization.
                    if (std::fabs(exactSum) < std::numeric_limits<float>::min())
                        acc = std::copysign(0.0f, static_cast<float>(exactSum));
                    if (std::fabs(exactSum) > std::numeric_limits<float>::max()) return false;
                    if (axis == 1) out.scalar[c] = std::bit_cast<uint32_t>(acc);
                }
                transformed[c] = acc;
            }
            return true;
        };
#if defined(PS2_RUMBLE_NEON)
        struct FlagSet // sign and zero flags of exact results, for operands in the bounded domain
        {
            uint32x4_t sign = vdupq_n_u32(0), zero = vdupq_n_u32(0), doubtful = vdupq_n_u32(0);
            PS2_VU_INLINE void add(float32x4_t v) { sign = vorrq_u32(sign, vreinterpretq_u32_f32(v)); zero = vorrq_u32(zero, vceqzq_f32(v)); }
            // A rounded product can cancel where the exact sum does not: let the scalar code decide.
            PS2_VU_INLINE void sum(float32x4_t s, float32x4_t product)
            { doubtful = vorrq_u32(doubtful, vbicq_u32(vceqzq_f32(s), vceqzq_f32(product))); add(product); add(s); }
            PS2_VU_INLINE void copy(uint8x16_t raw)
            {
                const uint32x4_t v = vreinterpretq_u32_u8(raw), tiny = vceqzq_u32(vandq_u32(v, vdupq_n_u32(0x7f800000u)));
                zero = vorrq_u32(zero, tiny); sign = vorrq_u32(sign, vbicq_u32(v, tiny));
            }
            bool unsure() const { return vmaxvq_u32(doubtful) != 0; }
            uint32_t flags() const { return (vmaxvq_u32(sign) >> 30 & 2u) | uint32_t(vmaxvq_u32(zero) != 0); }
        };
#endif
        out.vf[0] = out.vf[1] = out.vf[2] = 0;
        out.vf[3] = 0x3f800000u;
        out.vi[0] = 0;
        const auto put = [&](uint32_t index, uint32_t value) {
            out.words[index] = value; // coverage is marked once, below
        };
        const auto copyQuad = [&](uint32_t source, uint32_t destination) {
            for (uint32_t c = 0; c < 4; ++c) put(destination * 4 + c, word(data, source * 4 + c));
        };
        for (uint32_t i = 0; i < prefix; ++i) copyQuad(top + 1 + i, top + 224 + i);
        uint32_t cursor = top + 1 + prefix, output = top + 224 + prefix;
        for (uint32_t group = 0; group < groups; ++group)
        {
            if (cursor >= 1024) return false;
            const uint32_t count = word(data, cursor * 4) & 32767u;
            if (count < 2 || count > 128 || cursor + 1 + 3 * count > top + 224 || output + 1 + 3 * count > 1024) return false;
            copyQuad(cursor, output);
            for (uint32_t vertex = 0; vertex < count; ++vertex)
            {
#if defined(PS2_RUMBLE_NEON)
                // local: four vertices at a time, the same operations lane by lane.
                if (boundedMatrix && (sticky & 3u) == 3u)
                {
                    const uint32_t stop = group + 1 < groups ? count : count - 1, from = vertex;
                    const uint32x4_t lowest = vdupq_n_u32(0x2f800000u), reach = vdupq_n_u32(0x20000000u);
                    const auto inside = [&](float32x4_t v) PS2_VU_INLINE {
                        const uint32x4_t m = vreinterpretq_u32_f32(vabsq_f32(v));
                        return vorrq_u32(vceqzq_u32(m), vcleq_u32(vsubq_u32(m, lowest), reach));
                    };
                    const float32x4_t one = vdupq_n_f32(1.0f);
                    const uint32x4_t kept = vdupq_n_u32(out.vf[27 * 4 + 3]);
                    for (; vertex + 4 <= stop; vertex += 4)
                    {
                        const float32x4x4_t p = vld4q_f32(reinterpret_cast<const float *>(data + (cursor + 1 + vertex) * 16));
                        const float32x4x4_t s = vld4q_f32(reinterpret_cast<const float *>(data + (cursor + 1 + count + vertex) * 16));
                        const uint32x4x4_t c = vld4q_u32(reinterpret_cast<const uint32_t *>(data + (cursor + 1 + 2 * count + vertex) * 16));
                        float32x4_t t[4];
                        uint32x4_t okay = vandq_u32(vandq_u32(inside(p.val[0]), inside(p.val[1])), inside(p.val[2]));
                        for (unsigned k = 0; k < 4; ++k)
                        {
                            float32x4_t sum = vaddq_f32(vdupq_n_f32(matrix[16 + k]), vmulq_n_f32(p.val[2], matrix[12 + k]));
                            sum = vaddq_f32(sum, vmulq_n_f32(p.val[1], matrix[8 + k]));
                            t[k] = vaddq_f32(sum, vmulq_n_f32(p.val[0], matrix[4 + k]));
                            okay = vandq_u32(okay, inside(t[k]));
                        }
                        const float32x4_t q4 = vdivq_f32(one, t[3]);
                        okay = vandq_u32(vandq_u32(okay, inside(q4)), vandq_u32(vandq_u32(inside(s.val[0]), inside(s.val[1])), inside(s.val[2])));
                        if (!vminvq_u32(okay)) break;
                        uint32x4x4_t uv, xyz;
                        for (unsigned k = 0; k < 3; ++k)
                        {
                            uv.val[k] = vreinterpretq_u32_f32(vmulq_f32(s.val[k], q4));
                            xyz.val[k] = vreinterpretq_u32_s32(vcvtq_n_s32_f32(vmulq_f32(t[k], q4), 4));
                        }
                        uv.val[3] = kept;
                        xyz.val[3] = vbslq_u32(vtstq_u32(c.val[2], vdupq_n_u32(1)), vdupq_n_u32(0x7fffu), vdupq_n_u32(0xffff8000u));
                        uint32_t *to = out.words.data() + (output + 1 + 3 * vertex) * 4;
                        uint32_t a[16], e[16];
                        vst4q_u32(a, uv); vst4q_u32(e, xyz);
                        for (unsigned i = 0; i < 4; ++i, to += 12)
                        {
                            vst1q_u32(to, vld1q_u32(a + i * 4));
                            std::memcpy(to + 4, data + (cursor + 1 + 2 * count + vertex + i) * 16, 16);
                            vst1q_u32(to + 8, vld1q_u32(e + i * 4));
                        }
                    }
                    rumble_neon::fastVertices[4] += vertex - from;
                    if (vertex == count) break;
                }
                // local: same proven domain as the scalar fast path below (sticky S/Z saturated,
                // everything within [2^-64, 2^64]); the packet's last vertex stays scalar.
                if (boundedMatrix && (vertex + 1 < count || group + 1 < groups))
                {
                    const bool track = (sticky & 3u) != 3u; // sign/zero flags still to be collected
                    const auto inside = [](float32x4_t v) PS2_VU_INLINE {
                        const uint32x4_t m = vreinterpretq_u32_f32(vabsq_f32(v));
                        return vorrq_u32(vceqzq_u32(m), vcleq_u32(vsubq_u32(m, vdupq_n_u32(0x2f800000u)), vdupq_n_u32(0x20000000u)));
                    };
                    const auto load = [&](uint32_t quad) PS2_VU_INLINE { return vreinterpretq_f32_u8(vld1q_u8(data + quad * 16)); };
                    const float32x4_t pos = vsetq_lane_f32(0.0f, load(cursor + 1 + vertex), 3);
                    float32x4_t tex = load(cursor + 1 + count + vertex);
                    float32x4_t t = vld1q_f32(matrix + 16);
                    const float32x4_t base = t, pz = vmulq_laneq_f32(vld1q_f32(matrix + 12), pos, 2);
                    const float32x4_t tz = t = vaddq_f32(t, pz);
                    const float32x4_t py = vmulq_laneq_f32(vld1q_f32(matrix + 8), pos, 1);
                    const float32x4_t ty = t = vaddq_f32(t, py);
                    const float32x4_t px = vmulq_laneq_f32(vld1q_f32(matrix + 4), pos, 0);
                    t = vaddq_f32(t, px);
                    const float q = 1.0f / vgetq_lane_f32(t, 3);
                    tex = vsetq_lane_f32(q, tex, 3);
                    bool plain = vminvq_u32(vandq_u32(vandq_u32(inside(pos), inside(tex)), inside(t)));
                    if (plain && track)
                    {
                        FlagSet set;
                        set.add(base); set.sum(tz, pz); set.sum(ty, py); set.sum(t, px);
                        const float32x4_t copied = vaddq_f32(t, vdupq_n_f32(0.0f));
                        if (vertex) set.add(copied);
                        set.add(vmulq_n_f32(copied, q));
                        set.add(vreinterpretq_f32_u32(vsetq_lane_u32(0x3f800000u, vreinterpretq_u32_f32(vmulq_n_f32(tex, q)), 3)));
                        plain = !set.unsure();
                        if (plain) sticky |= set.flags();
                    }
                    if (plain) [[likely]]
                    {
                        const uint32x4_t uv = vreinterpretq_u32_f32(vmulq_n_f32(tex, q));
                        const uint32x4_t xyzw = vreinterpretq_u32_s32(vcvtq_n_s32_f32(vmulq_n_f32(t, q), 4));
                        const uint32x4_t colour = vreinterpretq_u32_f32(load(cursor + 1 + 2 * count + vertex));
                        const uint32_t first = (output + 1 + 3 * vertex) * 4;
                        uint32_t *to = out.words.data() + first;
                        vst1q_u32(to, vsetq_lane_u32(out.vf[27 * 4 + 3], uv, 3));
                        vst1q_u32(to + 4, colour); ++rumble_neon::fastVertices[4];
                        vst1q_u32(to + 8, vsetq_lane_u32((vgetq_lane_u32(colour, 2) & 1u) ? 0x7fffu : 0xffff8000u, xyzw, 3));
                        continue;
                    }
                }
#endif
                PS2_VU_COUNT(4); float position[3], texture[3], transformed[4];
                for (uint32_t c = 0; c < 3; ++c)
                {
                    position[c] = std::bit_cast<float>(word(data, (cursor + 1 + vertex) * 4 + c));
                    texture[c] = std::bit_cast<float>(word(data, (cursor + 1 + count + vertex) * 4 + c));
                    if (!operand(position[c]) || !operand(texture[c])) return false;
                }
                if (!transform(position, transformed)) return false;
                float q;
                if (!transformed[3] || !rounded(1.0 / static_cast<double>(transformed[3]), q)) return false;
                out.scalar[4] = std::bit_cast<uint32_t>(q);
                // Binary32 products in [2^-64, 2^64] cannot underflow or
                // overflow. Their direct float rounding matches the exact
                // double product followed by rounded(). Only S/Z can change;
                // retain final current/MAC flags even after sticky saturation.
                bool boundedProjection = !referenceTransform && bounded(q);
                if (boundedProjection)
                {
                    for (float x : transformed) boundedProjection &= bounded(x);
                    for (float x : texture) boundedProjection &= bounded(x);
                }
                for (uint32_t c = 0; c < 4; ++c)
                {
                    float copied = transformed[c] + 0.0f;
                    // The accepted transform returns only normalized finite
                    // floats. Its ADD-to-zero copy can add S/Z, never U/O.
                    // Saturated S/Z cannot change, but preserve the rounded
                    // copy itself and the following MULq's complete flags.
                    if (vertex && (referenceTransform || (sticky & 3u) != 3u)) sticky |= flags(copied);
                    if (!boundedProjection || (sticky & 3u) != 3u)
                        sticky |= flags(static_cast<double>(copied) * q);
                    out.vf[26 * 4 + c] = std::bit_cast<uint32_t>(copied);
                }
                // Only the last vertex's MULq.xyz current/MAC flags escape
                // this straight-line packet routine; no intermediate FMAND
                // reads them. Sticky flags still accumulate every vertex
                // (VU manual 3.3.1-3.3.2). Keep full flag work for comparison.
                const bool finalFlags = referenceTransform || (group + 1 == groups && vertex + 1 == count);
                if (finalFlags) { currentStatus = 0; out.scalar[8] = 0; }
                const uint32_t stq = (output + 1 + 3 * vertex) * 4;
                const uint32_t xyz = stq + 8;
                // MULq.xyz never writes VF27.W; SQI stores its raw bits.
                put(stq + 3, out.vf[27 * 4 + 3]);
                for (uint32_t c = 0; c < 3; ++c)
                {
                    float coordinate, uv;
                    if (boundedProjection)
                    {
                        coordinate = transformed[c] * q;
                        uv = texture[c] * q;
                    }
                    else if (!rounded(static_cast<double>(transformed[c]) * q, coordinate) ||
                             !rounded(static_cast<double>(texture[c]) * q, uv)) return false;
                    const double scaled = static_cast<double>(coordinate) * 16.0;
                    const int32_t integer = scaled >= 2147483647.0 ? INT32_MAX :
                                            scaled <= -2147483648.0 ? INT32_MIN : static_cast<int32_t>(scaled);
                    put(xyz + c, static_cast<uint32_t>(integer));
                    put(stq + c, std::bit_cast<uint32_t>(uv));
                    const auto laneFlags = boundedProjection ?
                        (((std::bit_cast<uint32_t>(uv) >> 30) & 2u) | uint32_t(uv == 0)) :
                        flags(static_cast<double>(texture[c]) * q);
                    sticky |= laneFlags;
                    if (finalFlags)
                    {
                        currentStatus |= laneFlags;
                        for (uint32_t bit = 0; bit < 4; ++bit)
                            if (laneFlags & (1u << bit)) out.scalar[8] |= (8u >> c) << (4 * bit);
                    }
                }
                const uint32_t color = cursor + 1 + 2 * count + vertex;
                copyQuad(color, output + 2 + 3 * vertex);
                put(xyz + 3, (word(data, color * 4 + 2) & 1u) ? 0x7fffu : 0xffff8000u);
            }
#if defined(PS2_RUMBLE_NEON)
            // local: the copy pipeline's flags (quads 3..count) at once instead of lane by lane.
            if (!referenceTransform && (sticky & 3u) != 3u)
            {
                FlagSet set;
                for (uint32_t index = 3; index <= count; ++index) set.copy(vld1q_u8(data + (cursor + 1 + index) * 16));
                sticky |= set.flags();
                if (group + 1 < groups && boundedMatrix)
                {
                    float ahead[3], ignored[4];
                    std::memcpy(ahead, data + (cursor + 1 + count) * 16, sizeof(ahead));
                    if (bounded(ahead[0]) && bounded(ahead[1]) && bounded(ahead[2]))
                    {
                        FlagSet last;
                        last.copy(vld1q_u8(data + (cursor + 2 + count) * 16));
                        sticky |= last.flags();
                        const float32x4_t v = {ahead[0], ahead[1], ahead[2], 0}, base = vld1q_f32(matrix + 16);
                        const float32x4_t pz = vmulq_laneq_f32(vld1q_f32(matrix + 12), v, 2), tz = vaddq_f32(base, pz);
                        const float32x4_t py = vmulq_laneq_f32(vld1q_f32(matrix + 8), v, 1), ty = vaddq_f32(tz, py);
                        const float32x4_t px = vmulq_laneq_f32(vld1q_f32(matrix + 4), v, 0), tx = vaddq_f32(ty, px);
                        FlagSet turned;
                        turned.add(base); turned.sum(tz, pz); turned.sum(ty, py); turned.sum(tx, px);
                        if (!turned.unsure()) sticky |= turned.flags();
                        else if (!transform(ahead, ignored)) return false;
                        out.vertices += count; cursor += 1 + 3 * count; output += 1 + 3 * count;
                        continue;
                    }
                }
            }
#endif
            if (group + 1 < groups && boundedMatrix && (sticky & 3u) == 3u)
            {
                // local: every register set below is set again by the next group; a bounded
                // look-ahead vertex can only add the sign/zero flags that are already there.
                float ahead[3];
                std::memcpy(ahead, data + (cursor + 1 + count) * 16, sizeof(ahead));
                if (bounded(ahead[0]) && bounded(ahead[1]) && bounded(ahead[2]))
                {
                    out.vertices += count; cursor += 1 + 3 * count; output += 1 + 3 * count;
                    continue;
                }
            }
            float lookahead[3], transformedTail[4];
            for (uint32_t c = 0; c < 3; ++c)
            {
                lookahead[c] = std::bit_cast<float>(word(data, (cursor + 1 + count) * 4 + c));
                if (!operand(lookahead[c])) return false;
            }
            if (!transform(lookahead, transformedTail)) return false;
            for (uint32_t c = 0; c < 4; ++c)
            {
                out.vf[25 * 4 + c] = std::bit_cast<uint32_t>(transformedTail[c]);
                out.vf[28 * 4 + c] = word(data, (cursor + 2 + count) * 4 + c);
            }
            // The ADD copy pipeline touches vertices3..N+1, including
            // lookahead texture quads. Normalization plus ADD-to-zero can
            // only add S/Z sticky flags (VU manual pp39-40; current runtime's
            // exponent255 normalization is documented separately). Once both
            // are set, intermediate copies have no surviving effect. Keep the
            // final VF29 value and retain the full path for comparisons.
            #if defined(PS2_RUMBLE_NEON)
            const uint32_t copyStart = referenceTransform ? 3 : count + 1; // the rest was collected above
#else
            const uint32_t copyStart=!referenceTransform && (sticky&3u)==3u ? count+1 : 3;
#endif
            for (uint32_t index = copyStart; index < count + 2; ++index)
                for (uint32_t c = 0; c < 4; ++c)
                {
                    float x = std::bit_cast<float>(word(data, (cursor + 1 + index) * 4 + c));
                    operand(x, true);
                    x += 0.0f;
                    sticky |= flags(x);
                    out.vf[29 * 4 + c] = std::bit_cast<uint32_t>(x);
                }
            for (uint32_t lane = 0; lane < 4; ++lane)
            {
                out.vf[18 * 4 + lane] = word(data, cursor * 4 + lane);
                out.vf[30 * 4 + lane] = word(data, (cursor + 2 * count) * 4 + lane);
                out.vf[31 * 4 + lane] = word(data, (cursor + 3 * count) * 4 + lane);
                out.vf[24 * 4 + lane] = out.words[(output + 3 * count) * 4 + lane];
                out.vf[27 * 4 + lane] = out.words[(output + 3 * count - 2) * 4 + lane];
            }
            out.vi[1] = 1;
            out.vi[2] = static_cast<int32_t>(cursor + 1 + 2 * count);
            out.vi[3] = out.vi[6] = static_cast<int32_t>(cursor + 1 + 3 * count);
            out.vi[4] = static_cast<int32_t>(output + 1 + 3 * count);
            out.vi[5] = static_cast<int32_t>(top + 224);
            out.vi[8] = -32768;
            out.vi[9] = out.vi[4] - 4; // IADDI's signed five-bit immediate.
            out.vi[10] = (out.vf[31 * 4 + 2] & 1u) ? 32767 : -32768;
            out.vi[11] = 32767;
            out.vi[12] = static_cast<int32_t>(count);
            out.vi[13] = 0;
            out.vertices += count;
            cursor += 1 + 3 * count;
            output += 1 + 3 * count;
        }
        out.packetQwords = output - (top + 224);
        std::fill(out.compared.begin() + (top + 224) * 4, out.compared.begin() + output * 4, decltype(out.compared)::value_type(1));
        // All accepted divisors are nonzero: final current D/I flags clear.
        out.scalar[10] = (entry.status & 0xfc0u) | (sticky << 6) | currentStatus;
        return true;
    }

    uint32_t firstRegisterMismatch(const Packet &expected, const VU1State &actual)
    {
        for (uint32_t i = 0; i < expected.vf.size(); ++i)
            if (expected.vfCompared[i] && expected.vf[i] != std::bit_cast<uint32_t>(actual.vf[i / 4][i % 4]))
                return i;
        for (uint32_t i = 0; i < expected.vi.size(); ++i)
            if (expected.vi[i] != actual.vi[i]) return 128 + i;
        const uint32_t scalar[] = {
            std::bit_cast<uint32_t>(actual.acc[0]), std::bit_cast<uint32_t>(actual.acc[1]),
            std::bit_cast<uint32_t>(actual.acc[2]), std::bit_cast<uint32_t>(actual.acc[3]),
            std::bit_cast<uint32_t>(actual.q), std::bit_cast<uint32_t>(actual.p),
            std::bit_cast<uint32_t>(actual.i), actual.r, actual.mac, actual.clip, actual.status};
        for (uint32_t i = 0; i < expected.scalar.size(); ++i)
            if (i != 8 && i != 10 && expected.scalar[i] != scalar[i]) return 144 + i; // not MAC/status: dead flags
        return 155;
    }

    bool validateTransfer(Packet &packet, uint32_t top, bool coverage)
    {
        if (top >= 1024 || !packet.groups || !packet.packetQwords ||
            packet.packetQwords > 1024 - top || top + 224 + packet.packetQwords > 1024) return false;
        const uint32_t first = top + 224, end = first + packet.packetQwords;
        if (!coverage) {}
        else if constexpr (sizeof(packet.compared[0]) == 1)
        {
            if (std::memchr(&packet.compared[first * 4], 0, (end - first) * 4)) return false;
        }
        else for (uint32_t i = first * 4; i < end * 4; ++i)
            if (!packet.compared[i]) return false;
        uint32_t cursor = first;
        while (cursor < end)
        {
            const uint64_t tag = packet.words[cursor * 4] | (static_cast<uint64_t>(packet.words[cursor * 4 + 1]) << 32);
            const uint32_t loops = static_cast<uint32_t>(tag & 0x7fffu);
            const uint32_t format = static_cast<uint32_t>((tag >> 58) & 3u);
            if (format == 3) return false; // Reference XGKICK rejects this reserved format.
            const uint32_t registers = ((tag >> 60) & 15u) ? static_cast<uint32_t>((tag >> 60) & 15u) : 16u;
            const uint32_t payload = format == 0 ? loops * registers : format == 1 ? (loops * registers + 1) / 2 : loops;
            if (payload + 1 > end - cursor) return false;
            cursor += payload + 1;
            if (tag & 0x8000u)
            {
                if (cursor != end) return false; // Early EOP changes transfer timing.
                packet.kickCycles = 13 * packet.vertices + 21 * packet.groups + 7 + 5 * packet.prefix;
                packet.totalCycles = packet.kickCycles + 2 * packet.packetQwords - 1;
                return true;
            }
        }
        return false; // No terminating tag.
    }

    bool buildReflectPacket(const uint8_t *data, const VU1State &entry, ClipPacket &out, bool referenceArithmetic)
    {
        if (!data || entry.pc != 0xb38 || entry.top < 128 || entry.top >= 1024 || entry.ebit || entry.haltAfterDelaySlot ||
            entry.dBitEnabled || entry.tBitEnabled || entry.stoppedByD || entry.stoppedByT || entry.branchPending)
            return false;
        Rounding rounding;
        if (!rounding.valid) return false;
        using Vec = std::array<uint32_t, 4>;
        std::array<Vec, 32> vf;
        Vec acc;
        std::memcpy(vf.data(), entry.vf, sizeof(entry.vf));
        std::memcpy(acc.data(), entry.acc, sizeof(entry.acc));
        if (vf[0] != Vec{0, 0, 0, 0x3f800000}) return false;
        out.state = entry;
        out.data = const_cast<uint8_t *>(data);
        auto &vi = out.state.vi;
        uint32_t q = std::bit_cast<uint32_t>(entry.q), clip = entry.clip;
        uint32_t sticky = referenceArithmetic ? 0u : 3u, current = 0, mac = 0;
        bool valid = true;
        const auto number = [&](uint32_t bits) {
            float value = std::bit_cast<float>(bits);
            if (!operand(value)) { valid = false; return 0.0f; }
            return value;
        };
        const auto bits = [&](double value) {
            float result = 0;
            if (!rounded(value, result)) valid = false;
            return std::bit_cast<uint32_t>(result);
        };
        const auto arithmeticScalar = [&](const Vec &left, const Vec &right, const Vec *base, unsigned mask = 15, bool subtract = false, bool finalFlags = false) {
            const bool writeFlags = referenceArithmetic || finalFlags;
            const auto calculate = [&]<bool trackFlags>() {
                Vec result = left;
                if (writeFlags) current = mac = 0;
                for (unsigned c = 0; c < 4; ++c) if (mask & (8u >> c))
                {
                    const float a = number(left[c]), b = number(right[c]);
                    const float addend = base ? number((*base)[c]) : 0.0f;
                    uint32_t fastFlags = 0, fastProductFlags = 0;
                    if (!referenceArithmetic && boundedLightingFmac<trackFlags>(a, b, addend, base != nullptr, subtract,
                        result[c], fastFlags, fastProductFlags))
                    {
                        if (base) sticky |= fastProductFlags;
                        sticky |= fastFlags;
                        if (writeFlags)
                        {
                            current |= fastFlags;
                            const uint32_t lane = 8u >> c;
                            mac |= ((fastFlags & 1u) ? lane : 0u) | ((fastFlags & 2u) ? lane << 4 : 0u);
                        }
                        continue;
                    }
                    const double productExact = static_cast<double>(a) * b;
                    const float product = a * b;
                    const double exact = base ? (subtract ? static_cast<double>(addend) - productExact : static_cast<double>(addend) + productExact) : productExact;
                    // Keep exceptional/intermediate-underflow arithmetic on the
                    // interpreter until separately validated. Do not flush it early.
                    const uint32_t productFlags = flags(productExact);
                    if (base && (productFlags & 12u)) valid = false;
                    const float value = base ? (subtract ? addend - product : addend + product) : product;
                    const uint32_t f = base ? flags(exact) : productFlags;
                    if (base) sticky |= productFlags;
                    sticky |= f;
                    if (writeFlags)
                    {
                        current |= f;
                        for (unsigned bit = 0; bit < 4; ++bit) if (f & (1u << bit)) mac |= (8u >> c) << (4 * bit);
                    }
                    result[c] = (f & 5) ? ((f & 2u) << 30) : bits(value);
                }
                return result;
            };
            if (!writeFlags && (sticky & 3u) == 3u) return calculate.template operator()<false>();
            return calculate.template operator()<true>();
        };
#if defined(PS2_RUMBLE_NEON)
        const auto arithmetic = [&](const Vec &l, const Vec &r, const Vec *base, unsigned mask = 15, bool subtract = false, bool finalFlags = false) PS2_VU_INLINE -> Vec {
            Vec fast;
            if (!referenceArithmetic && (sticky & 3u) == 3u && !finalFlags && rumble_neon::fmac(l, r, base, mask, subtract, fast)) return fast;
            return arithmeticScalar(l, r, base, mask, subtract, finalFlags);
        };
#else
        const auto &arithmetic = arithmeticScalar;
#endif
        const auto broadcast = [](uint32_t value) { return Vec{value, value, value, value}; };
        const auto move = [&](const Vec &source) {
            Vec result;
            current = mac = 0;
            for (unsigned c = 0; c < 4; ++c)
            {
                const float value = number(source[c]) + number(vf[0][0]);
                const uint32_t f = flags(value);
                current |= f; sticky |= f;
                for (unsigned bit = 0; bit < 4; ++bit) if (f & (1u << bit)) mac |= (8u >> c) << (4 * bit);
                result[c] = bits(value);
            }
            return result;
        };
        const auto transform = [&](const Vec &position, unsigned first) {
            acc = arithmetic(vf[first + 3], broadcast(vf[0][3]), nullptr);
            for (int axis = 2; axis >= 1; --axis)
                acc = arithmetic(vf[first + axis], broadcast(position[axis]), &acc);
            return arithmetic(vf[first], broadcast(position[0]), &acc);
        };
        const auto pushClip = [&](const Vec &value) {
            const uint32_t w = value[3];
            const int32_t limit = (w & 0x7f800000) ? int32_t(w & 0x7fffffff) : 0x7fffff;
            uint32_t f = 0;
            for (unsigned c = 0; c < 3; ++c)
                for (unsigned negative = 0; negative < 2; ++negative)
                    if (std::bit_cast<int32_t>(value[c] ^ (negative << 31)) > limit) f |= 1u << (2 * c + negative);
            clip = ((clip << 6) | f) & 0xffffff;
        };
        const auto quad = [&](uint32_t index) {
            Vec result{};
            if (index >= 1024) valid = false;
            else std::memcpy(result.data(), out.data + index * 16, 16);
            return result;
        };
        const auto store = [&](uint32_t index, const Vec &value) {
            if (index >= 1024) valid = false;
            else clipUndo.write(out.data, uint32_t(index), value.data());
        };
        const auto storeVi = [&](uint32_t index, unsigned lane, int32_t value) {
            Vec row = quad(index); row[lane] = uint32_t(value) & 65535; store(index, row);
        };
        const auto divide = [&](uint32_t numerator, uint32_t denominator) {
            const float den = number(denominator);
            if (den == 0) { valid = false; return 0u; }
            return bits(number(numerator) / den);
        };

        const auto addScalar = [&](const Vec &left, const Vec &right, unsigned mask = 15, bool subtract = false) {
            Vec result = left; if (referenceArithmetic) current = mac = 0;
            for (unsigned c=0;c<4;++c) if (mask & (8u>>c)) {
                const float a=number(left[c]), b=number(right[c]);
                const double exact=subtract ? static_cast<double>(a)-b : static_cast<double>(a)+b;
                const float value=subtract ? a-b : a+b;
                const uint32_t f=flags(exact); sticky|=f;
                if (referenceArithmetic) {
                    current|=f;
                    for (unsigned bit = 0; bit < 4; ++bit) if (f & (1u << bit)) mac |= (8u >> c) << (4 * bit);
                }
                result[c]=(f&5) ? ((f&2u)<<30) : bits(value);
            }
            return result;
        };
#if defined(PS2_RUMBLE_NEON)
        const auto add = [&](const Vec &l, const Vec &r, unsigned mask = 15, bool subtract = false) PS2_VU_INLINE -> Vec {
            Vec fast;
            if (!referenceArithmetic && (sticky & 3u) == 3u && rumble_neon::add(l, r, mask, subtract, fast)) return fast;
            return addScalar(l, r, mask, subtract);
        };
#else
        const auto &add = addScalar;
#endif
        const auto put = [](Vec &target, const Vec &source, unsigned mask) {
#if defined(PS2_RUMBLE_NEON)
            rumble_neon::put(target, source, mask);
#else
            for (unsigned c=0;c<4;++c) if (mask&(8u>>c)) target[c]=source[c];
#endif
        };
        const auto inverseLength = [&](const Vec &value) {
            const float x=number(value[0]),y=number(value[1]),z=number(value[2]);
            const float length=std::sqrt(x*x+y*y+z*z);
            if ((std::bit_cast<uint32_t>(length)&0x7f800000u)==0x7f800000u) valid=false;
            return bits(length!=0 ? 1.0f/length : length);
        };
        const auto integer4Scalar = [&](const Vec &value) {
            Vec result;
            for (unsigned c=0;c<4;++c) {
                const double scaled=double(number(value[c]))*16.0;
                result[c]=uint32_t(scaled>=2147483647.0 ? INT32_MAX : scaled<=-2147483648.0 ? INT32_MIN : int32_t(scaled));
            }
            return result;
        };
#if defined(PS2_RUMBLE_NEON)
        const auto integer4 = [&](const Vec &v) PS2_VU_INLINE -> Vec {
            Vec fast;
            if (!referenceArithmetic && rumble_neon::integer(v, 16.0, 15, fast)) return fast;
            return integer4Scalar(v);
        };
#else
        const auto &integer4 = integer4Scalar;
#endif
        const auto header=quad(entry.top);
        const uint32_t groups=header[0]&65535, prefix=header[1]&65535;
        if (!groups || groups>32 || prefix>=224 || entry.top+224+prefix>=1024 || (vi[9]!=0 && vi[9]!=1)) return false;
        uint32_t p=std::bit_cast<uint32_t>(entry.p), immediate=std::bit_cast<uint32_t>(entry.i), di=entry.status&0x30;
        uint32_t vertices=0, corrections=0;
#if defined(PS2_RUMBLE_NEON)
        float32x4_t turnView[4], turnBox[4], turnNormal[3];
        const float32x4_t eye = rumble_neon::row(vf[16]), centre = rumble_neon::row(vf[15]);
        bool quick = !referenceArithmetic;
        {
            uint32x4_t okay = vandq_u32(rumble_neon::inside(eye), rumble_neon::inside3(centre));
            for (unsigned i = 0; i < 4; ++i)
            {
                okay = vandq_u32(okay, rumble_neon::inside(turnView[i] = rumble_neon::row(vf[1 + i])));
                okay = vandq_u32(okay, rumble_neon::inside(turnBox[i] = rumble_neon::row(vf[5 + i])));
                if (i < 3) okay = vandq_u32(okay, rumble_neon::inside(turnNormal[i] = rumble_neon::row(vf[9 + i])));
            }
            quick = quick && vminvq_u32(okay);
        }
#endif
        vi[4]=vi[5]=entry.top+224;vi[6]=entry.top+1;vi[12]=prefix;vi[13]=groups;
        for (unsigned i=0;i<prefix;++i) {
            vf[29]=quad(vi[6]++);store(vi[4]++,vf[29]);--vi[12];
        }
        for (unsigned group=0;group<groups;++group) {
            const uint32_t cursor=vi[6];
            const Vec groupHeader=quad(cursor);
            const uint32_t count=groupHeader[0]&32767;
            if (!count || count>128 || cursor+1+2*count>entry.top+224 || vi[4]+1+3*count>1024) return false;
            vertices+=count;vi[12]=count;vi[11]=32767;
            vf[29]=quad(cursor+1);vf[19]=quad(cursor+2);
            vf[27]=add(vf[16],vf[29],15,true);p=inverseLength(vf[27]);
            vf[31]=transform(vf[29],5);
            vf[24]=groupHeader;++vi[6];vi[3]=vi[6]+count;
            vf[17]=add(vf[16],vf[19],15,true);vf[30]=quad(vi[3]++);
            vf[21]=arithmetic(vf[0],broadcast(vf[0][0]),nullptr);
            put(vf[13],add(vf[0],broadcast(vf[0][3]),2),2);vi[7]=-32768;
            vi[6]+=2;store(vi[4]++,vf[24]);--vi[13];
            put(vf[21],add(vf[0],broadcast(vf[13][3]),2),2);
            vf[26][3]=p;
            for (unsigned vertex=0;vertex<count;++vertex) {
#if defined(PS2_RUMBLE_NEON)
                if (const uint32_t stop = count - uint32_t(group + 1 == groups); quick && (sticky & 3u) == 3u && vertex < stop)
                {
                    using namespace rumble_neon;
                    float32x4_t ray = row(vf[27]), toEye = row(vf[17]), at = row(vf[29]), facing = row(vf[30]), after = row(vf[19]), boxed = row(vf[31]);
                    float unit = std::bit_cast<float>(vf[26][3]);
                    const float32x4_t offset = row(vf[21]), none = vdupq_n_f32(0.0f);
                    const float third = std::bit_cast<float>(vf[13][2]);
                    const uint32_t from = vertex;
                    do
                    {
                        const float32x4_t way = vmulq_n_f32(ray, unit), seen = place(turnView, turnView[3], at);
                        const float dot = sum3(vmulq_f32(facing, way)), depth = 1.0f / vgetq_lane_f32(seen, 3);
                        const float32x4_t normal = spin(turnNormal, facing), turned = spin(turnNormal, way);
                        const float32x4_t next19 = rumble_neon::quad(out.data, vi[6]), next30 = rumble_neon::quad(out.data, vi[3]);
                        const float32x4_t half = vmulq_n_f32(turned, -0.5f), push = vmulq_n_f32(normal, dot);
                        const float32x4_t start = vaddq_f32(vaddq_f32(centre, none), half), look = vaddq_f32(start, push);
                        const float32x4_t scalars = {unit, depth, dot, 0};
                        uint32x4_t okay = vandq_u32(vandq_u32(inside(ray), inside(toEye)), vandq_u32(inside3(at), inside3(facing)));
                        okay = vandq_u32(okay, vandq_u32(vandq_u32(inside3(way), inside3(normal)), vandq_u32(inside(seen), inside(next19))));
                        okay = vandq_u32(okay, vandq_u32(inside(scalars), inside3(look)));
                        const float z = vgetq_lane_f32(look, 2);
                        if (!vminvq_u32(okay) || z == 0) break;
                        const float s = third * depth;
                        float32x4_t texture = vmulq_n_f32(look, depth);
                        if (z < 0)
                        {
                            const float32x4_t side = vsubq_f32(look, centre);
                            const float square = z * z, radicand = 0.25f - square;
                            const float root = vget_lane_f32(vsqrt_f32(vdup_n_f32(std::fabs(radicand))), 0);
                            if (!root) break;
                            const float grow = 1.0f / root;
                            const float32x4_t grown = vmulq_n_f32(side, grow), spread = vaddq_f32(vsubq_f32(centre, side), grown);
                            const uint32x4_t fine = vandq_u32(vandq_u32(inside(side), inside(spread)), inside(vdupq_n_f32(grow)));
                            if (!vminv_u32(vget_low_u32(fine))) break;
                            texture = vmulq_n_f32(spread, s);
                            vf[22][2] = std::bit_cast<uint32_t>(radicand);
                            if (radicand < 0) sticky |= 0x10u;
                            ++corrections;
                        }
                        texture = vsetq_lane_f32(std::bit_cast<float>(vf[23][3]), vsetq_lane_f32(s, texture, 2), 3);
                        clip = ((clip << 6) | clipBits(boxed)) & 0xffffff;
                        int32_t hidden = int32_t((clip & 0x3ffff) != 0) & vi[9];
                        hidden |= int32_t(~vgetq_lane_u32(vreinterpretq_u32_f32(facing), 2) & 1u);
                        hidden = -hidden & vi[7];
                        const float32x4_t flat = vmulq_n_f32(seen, depth);
                        Vec a, c; keep(a, texture);
                        vst1q_u32(c.data(), vreinterpretq_u32_s32(vsetq_lane_s32(hidden & 65535, vcvtq_n_s32_f32(vaddq_f32(offset, flat), 4), 3)));
                        clipUndo.write(out.data, uint32_t(vi[4]) + 1, vf[14].data());
                        clipUndo.write(out.data, uint32_t(vi[4]) + 2, c.data());
                        clipUndo.write(out.data, uint32_t(vi[4]), a.data());
                        ray = vaddq_f32(toEye, none); unit = inverse(toEye);
                        at = after; after = next19; facing = next30;
                        boxed = place(turnBox, turnBox[3], at);
                        toEye = vsubq_f32(eye, after);
                        ++vi[3]; ++vi[6]; vi[4] += 3; --vi[12];
                    } while (++vertex < stop);
                    keep(vf[27], ray); keep(vf[17], toEye); keep(vf[29], at); keep(vf[30], facing); keep(vf[19], after); keep(vf[31], boxed);
                    vf[26][3] = p = std::bit_cast<uint32_t>(unit);
                    fastVertices[2] += vertex - from;
                    if (vertex == count) break;
                }
                ++rumble_neon::slowVertices[2];
#endif
                vf[27]=arithmetic(vf[27],broadcast(vf[26][3]),nullptr);
                const uint32_t nextP=inverseLength(vf[17]);
                acc=arithmetic(vf[4],broadcast(vf[0][3]),nullptr);vi[8]=32;
                acc=arithmetic(vf[3],broadcast(vf[29][2]),&acc);
                acc=arithmetic(vf[2],broadcast(vf[29][1]),&acc);
                put(vf[25],arithmetic(vf[30],vf[27],nullptr,14),14);
                vf[20]=arithmetic(vf[1],broadcast(vf[29][0]),&acc);
                acc=arithmetic(vf[11],broadcast(vf[30][2]),nullptr);vf[29]=vf[19];
                acc=arithmetic(vf[10],broadcast(vf[30][1]),&acc);vf[19]=quad(vi[6]++);
                vf[24]=arithmetic(vf[9],broadcast(vf[30][0]),&acc);
                put(acc,arithmetic(vf[0],broadcast(vf[25][0]),nullptr,1),1);
                q=divide(vf[0][3],vf[20][3]);di=0;
                put(acc,arithmetic(vf[0],broadcast(vf[25][1]),&acc,1),1);
                vf[30]=quad(vi[3]++);
                put(vf[25],arithmetic(vf[0],broadcast(vf[25][2]),&acc,1),1);--vi[12];
                acc=arithmetic(vf[11],broadcast(vf[27][2]),nullptr);vi[4]+=3;
                acc=arithmetic(vf[10],broadcast(vf[27][1]),&acc);
                vi[10]=int16_t(quad(vi[3]-2)[2]&65535);
                vf[27]=arithmetic(vf[9],broadcast(vf[27][0]),&acc);vi[1]=1;
                pushClip(vf[31]);store(vi[4]-2,vf[14]);
                acc=add(vf[21],broadcast(vf[0][0]));immediate=0xbf000000u;
                vf[20]=arithmetic(vf[20],broadcast(q),&acc);
                vi[10]=int16_t(vi[1]-vi[10]);
                put(acc,add(vf[15],broadcast(vf[0][0]),14),14);vi[10]&=vi[1];
                put(acc,arithmetic(vf[27],broadcast(immediate),&acc,14),14);
                vi[1]=(clip&0x3ffff)!=0;
                // This MAC result controls the reflection correction branch.
                put(vf[18],arithmetic(vf[24],broadcast(vf[25][3]),&acc,14,false,true),14);
                const uint32_t reflectionMac=mac;
                vi[1]&=vi[9];vf[20]=integer4(vf[20]);vi[1]|=vi[10];
                acc=arithmetic(vf[8],broadcast(vf[0][3]),nullptr);vi[1]=-vi[1];
                vf[31]=arithmetic(vf[7],broadcast(vf[29][2]),&acc);vi[1]&=vi[7];
                put(vf[23],arithmetic(vf[13],broadcast(q),nullptr,2),2);vi[2]=reflectionMac&32;
                put(vf[23],arithmetic(vf[18],broadcast(q),nullptr,12),12);
                vf[27]=add(vf[17],broadcast(vf[0][0]));vf[26][3]=p=nextP;
                if (vi[2]) {
                    ++corrections;
                    put(vf[18],add(vf[18],vf[15],12,true),12);immediate=0x3e800000u;
                    put(acc,add(vf[0],broadcast(immediate),2),2);
                    put(vf[22],arithmetic(vf[18],vf[18],&acc,2,true),2);
                    const float radicand=number(vf[22][2]);
                    const float root=std::sqrt(std::bit_cast<float>(std::bit_cast<uint32_t>(radicand)&0x7fffffffu));
                    if (!root) return false;
                    q=bits(number(vf[0][3])/root);di=radicand<0 ? 0x10u : 0u;sticky|=di;
                    put(acc,add(vf[15],vf[18],12,true),12);
                    put(vf[18],arithmetic(vf[18],broadcast(q),&acc,12),12);
                    put(vf[23],arithmetic(vf[18],broadcast(vf[23][2]),nullptr,12),12);
                }
                vf[17]=add(vf[16],vf[19],15,true);store(vi[4]-1,vf[20]);
                acc=arithmetic(vf[31],broadcast(vf[0][3]),nullptr);storeVi(vi[4]-1,3,vi[1]);
                acc=arithmetic(vf[6],broadcast(vf[29][1]),&acc);
                // The last group's last FMAC supplies the exit current/MAC flags.
                vf[31]=arithmetic(vf[5],broadcast(vf[29][0]),&acc,15,false,
                    group+1==groups && vertex+1==count);store(vi[4]-3,vf[23]);
                if (!valid) return false;
            }
            vi[6]=vi[3]-1;
        }
        // Both tail branches retain the selected 0/1 rendering pass.
        out.packetStart=vi[5];uint32_t cursor=out.packetStart;
        for (;;) {
            if (cursor>=1024) return false;
            uint64_t tag;std::memcpy(&tag,out.data+cursor*16,8);
            const uint32_t count=tag&32767,format=(tag>>58)&3;
            const uint32_t regs=((tag>>60)&15) ? uint32_t((tag>>60)&15) : 16;
            if (format==3) return false;
            cursor+=1+(format==0 ? count*regs : format==1 ? (count*regs+1)/2 : count);
            if (cursor>1024) return false;
            if (tag&32768) break;
        }
        out.packetQwords=cursor-out.packetStart;
        out.kickCycles=8+39*groups+5*prefix+31*vertices+25*corrections;
        out.totalCycles=std::max(out.kickCycles+5,out.kickCycles+2*out.packetQwords-1);
        std::memcpy(out.state.vf,vf.data(),sizeof(entry.vf));
        std::memcpy(out.state.acc,acc.data(),sizeof(entry.acc));
        out.state.q=std::bit_cast<float>(q);out.state.p=std::bit_cast<float>(p);out.state.i=std::bit_cast<float>(immediate);
        out.state.mac=mac;out.state.clip=clip;out.state.status=(entry.status&0xfc0)|current|di|(sticky<<6);
        out.state.pc=0xb38;out.state.cycles=entry.cycles+out.totalCycles;
        out.state.ebit=out.state.haltAfterDelaySlot=out.state.branchPending=false;
        out.state.branchTarget=0xb28;out.state.branchDelay=0;
        return valid;
    }

    bool buildQuadPacket(const uint8_t *data, const VU1State &entry, ClipPacket &out)
    {
        if (!data || entry.pc != 0x24c0 || entry.top < 128 || entry.top >= 1024 || entry.ebit || entry.haltAfterDelaySlot ||
            entry.dBitEnabled || entry.tBitEnabled || entry.stoppedByD || entry.stoppedByT || entry.branchPending)
            return false;
        Rounding rounding;
        if (!rounding.valid) return false;
        using Vec = std::array<uint32_t, 4>;
        std::array<Vec, 32> vf;
        Vec acc;
        std::memcpy(vf.data(), entry.vf, sizeof(entry.vf));
        std::memcpy(acc.data(), entry.acc, sizeof(entry.acc));
        if (vf[0] != Vec{0, 0, 0, 0x3f800000}) return false;
        out.state = entry;
        out.data = const_cast<uint8_t *>(data);
        auto &vi = out.state.vi;
        uint32_t q = std::bit_cast<uint32_t>(entry.q), clip = entry.clip;
        uint32_t sticky = 0, current = 0, mac = 0;
        bool valid = true;
        const auto number = [&](uint32_t bits) {
            float value = std::bit_cast<float>(bits);
            if (!operand(value)) { valid = false; return 0.0f; }
            return value;
        };
        const auto bits = [&](double value) {
            float result = 0;
            if (!rounded(value, result)) valid = false;
            return std::bit_cast<uint32_t>(result);
        };
        const auto arithmetic = [&](const Vec &left, const Vec &right, const Vec *base, unsigned mask = 15, bool subtract = false) {
#if defined(PS2_RUMBLE_NEON)
            if (Vec fast; rumble_neon::fmac(left, right, base, mask, subtract, fast)) return fast;
            if (Vec fast; rumble_neon::flagged(left, right, base, mask, subtract, true, fast, current, sticky, mac)) return fast;
#endif
            Vec result = left;
            current = mac = 0;
            for (unsigned c = 0; c < 4; ++c) if (mask & (8u >> c))
            {
                const float a = number(left[c]), b = number(right[c]);
                const double productExact = static_cast<double>(a) * b;
                const float product = a * b;
                const float addend = base ? number((*base)[c]) : 0.0f;
                const double exact = base ? (subtract ? static_cast<double>(addend) - productExact : static_cast<double>(addend) + productExact) : productExact;
                // Keep exceptional/intermediate-underflow arithmetic on the
                // interpreter until separately validated. Do not flush it early.
                const uint32_t productFlags = flags(productExact);
                if (base && (productFlags & 12u)) valid = false;
                const float value = base ? (subtract ? addend - product : addend + product) : product;
                const uint32_t f = base ? flags(exact) : productFlags;
                if (base) sticky |= productFlags;
                current |= f; sticky |= f;
                for (unsigned bit = 0; bit < 4; ++bit) if (f & (1u << bit)) mac |= (8u >> c) << (4 * bit);
                result[c] = (f & 5) ? ((f & 2u) << 30) : bits(value);
            }
            return result;
        };
        const auto broadcast = [](uint32_t value) { return Vec{value, value, value, value}; };
        const auto pushClip = [&](const Vec &value) {
#if defined(PS2_RUMBLE_NEON)
            clip = ((clip << 6) | rumble_neon::clipBits(vreinterpretq_f32_u32(vld1q_u32(value.data())))) & 0xffffff;
            return;
#endif
            const uint32_t w = value[3];
            const int32_t limit = (w & 0x7f800000) ? int32_t(w & 0x7fffffff) : 0x7fffff;
            uint32_t f = 0;
            for (unsigned c = 0; c < 3; ++c)
                for (unsigned negative = 0; negative < 2; ++negative)
                    if (std::bit_cast<int32_t>(value[c] ^ (negative << 31)) > limit) f |= 1u << (2 * c + negative);
            clip = ((clip << 6) | f) & 0xffffff;
        };
        const auto quad = [&](uint32_t index) {
            Vec result{};
            if (index >= 1024) valid = false;
            else std::memcpy(result.data(), out.data + index * 16, 16);
            return result;
        };
        const auto store = [&](uint32_t index, const Vec &value) {
            if (index >= 1024) valid = false;
            else clipUndo.write(out.data, uint32_t(index), value.data());
        };
        const auto storeVi = [&](uint32_t index, unsigned lane, int32_t value) {
            Vec row = quad(index); row[lane] = uint32_t(value) & 65535; store(index, row);
        };
        const auto divide = [&](uint32_t numerator, uint32_t denominator) {
            const float den = number(denominator);
            if (den == 0) { valid = false; return 0u; }
            return bits(number(numerator) / den);
        };

        const auto add = [&](const Vec &left, const Vec &right, unsigned mask = 15, bool subtract = false) {
#if defined(PS2_RUMBLE_NEON)
            if (Vec fast; rumble_neon::add(left, right, mask, subtract, fast)) return fast;
            if (Vec fast; rumble_neon::flagged(left, right, nullptr, mask, subtract, false, fast, current, sticky, mac)) return fast;
#endif
            Vec result = left; current = mac = 0;
            for (unsigned c=0;c<4;++c) if (mask & (8u>>c)) {
                const float a=number(left[c]), b=number(right[c]);
                const double exact=subtract ? static_cast<double>(a)-b : static_cast<double>(a)+b;
                const float value=subtract ? a-b : a+b;
                const uint32_t f=flags(exact); current|=f;sticky|=f;
                for (unsigned bit = 0; bit < 4; ++bit) if (f & (1u << bit)) mac |= (8u >> c) << (4 * bit);
                result[c]=(f&5) ? ((f&2u)<<30) : bits(value);
            }
            return result;
        };
        const auto put = [](Vec &target, const Vec &source, unsigned mask) {
#if defined(PS2_RUMBLE_NEON)
            rumble_neon::put(target, source, mask);
#else
            for (unsigned c=0;c<4;++c) if (mask&(8u>>c)) target[c]=source[c];
#endif
        };

        const auto transform = [&](const Vec &position) {
            acc = arithmetic(vf[4], broadcast(vf[0][3]), nullptr);
            acc = arithmetic(vf[3], broadcast(position[2]), &acc);
            acc = arithmetic(vf[2], broadcast(position[1]), &acc);
            return arithmetic(vf[1], broadcast(position[0]), &acc);
        };
        const auto integer = [&](const Vec &value, double scale) {
            Vec result;
#if defined(PS2_RUMBLE_NEON)
            const uint32x4_t raw = vld1q_u32(value.data()), top = vdupq_n_u32(0x7f800000u);
            if (!vmaxvq_u32(vceqq_u32(vandq_u32(raw, top), top)))
            {
                const float32x4_t v = vreinterpretq_f32_u32(raw);
                vst1q_u32(result.data(), vreinterpretq_u32_s32(scale == 1 ? vcvtq_s32_f32(v) : vcvtq_n_s32_f32(v, 4)));
                return result;
            }
#endif
            for (unsigned c = 0; c < 4; ++c) {
                if ((value[c] & 0x7f800000) == 0x7f800000) {
                    result[c] = (value[c] & 0x80000000) ? 0x80000000 : 0x7fffffff;
                    continue;
                }
                const double scaled = double(number(value[c])) * scale;
                result[c] = uint32_t(scaled >= 2147483647.0 ? INT32_MAX :
                    scaled <= -2147483648.0 ? INT32_MIN : int32_t(scaled));
            }
            return result;
        };
        const auto clipAgainst = [&](Vec value, uint32_t limit) { value[3] = limit; pushClip(value); };
        const uint32_t prefix = quad(entry.top)[1] & 65535;
        if (prefix >= 224) return false;
        const uint32_t input = entry.top + 1 + prefix;
        const uint32_t count = quad(input)[0] & 32767;
        if (!count || count > 64 || input + 3 * count + 3 >= entry.top + 224 ||
            entry.top + 224 + prefix + 1 + 12 * count > 1024) return false;
        vi[4] = vi[5] = entry.top + 224; vi[6] = entry.top + 1; vi[10] = 32767;
        for (uint32_t i = 0; i < prefix; ++i) { vf[23] = quad(vi[6]++); store(vi[4]++, vf[23]); }
        vf[29] = quad(vi[6] + 1); vf[24] = quad(vi[6] + 3); vf[18] = quad(vi[6]++);
        put(vf[28], quad(vi[6] + 1), 13);
        vf[25] = quad(119); vf[10] = quad(120); vf[30] = transform(vf[29]);
        vi[8] = count; vi[11] = -32768; vi[9] = int16_t(count * 4 | 32768);
        put(vf[27], add(vf[0], broadcast(vf[28][1]), 8, true), 8);
        put(vf[27], add(vf[0], broadcast(vf[28][0]), 4), 4);
        put(vf[28], arithmetic(vf[28], broadcast(vf[10][2]), nullptr, 1), 1);
        q = divide(vf[0][3], vf[30][3]); vf[24] = integer(vf[24], 1);
        store(vi[4]++, vf[18]); storeVi(vi[4] - 1, 0, vi[9]);
        uint32_t kick = 23 + 5 * prefix;
        for (uint32_t item = 0; item < count; ++item) {
            put(vf[12], add(vf[30], broadcast(vf[25][2]), 1, true), 1); vf[19] = vf[0];
            put(vf[28], arithmetic(vf[28], broadcast(vf[10][0]), nullptr, 4), 4); vf[18] = vf[0];
            put(vf[27], arithmetic(vf[27], broadcast(vf[10][0]), nullptr, 4), 4); vf[28][2] = vf[0][2];
            put(vf[28], arithmetic(vf[28], broadcast(q), nullptr, 1), 1); vf[17] = vf[0];
            vf[31] = arithmetic(vf[30], broadcast(q), nullptr); vi[4] += 12;
            put(vf[19], add(vf[0], broadcast(q), 2), 2); store(vi[4] - 11, vf[24]);
            put(vf[18], add(vf[0], broadcast(q), 6), 6); store(vi[4] - 8, vf[24]);
            put(vf[28], arithmetic(vf[28], broadcast(vf[28][3]), nullptr, 12), 12); store(vi[4] - 5, vf[24]);
            put(vf[27], arithmetic(vf[27], broadcast(vf[28][3]), nullptr, 12), 12); store(vi[4] - 2, vf[24]);
            put(vf[17], add(vf[0], broadcast(q), 10), 10); store(vi[4] - 3, vf[19]);
            put(vf[16], add(vf[0], broadcast(q), 14), 14); vi[6] += 3;
            put(vf[23], add(vf[31], vf[28], 14, true), 14); vf[29] = quad(vi[6]);
            put(vf[22], add(vf[31], vf[28], 14), 14); vf[12][2] = vf[12][3];
            put(vf[21], add(vf[31], vf[28], 14, true), 14); store(vi[4] - 6, vf[18]);
            put(vf[20], add(vf[31], vf[28], 14), 14);
            put(vf[23], add(vf[23], vf[27], 12, true), 12); store(vi[4] - 9, vf[17]);
            put(vf[22], add(vf[22], vf[27], 12, true), 12);
            put(vf[21], add(vf[21], vf[27], 12), 12); store(vi[4] - 12, vf[16]);
            put(vf[20], add(vf[20], vf[27], 12), 12);
            put(vf[15], add(vf[23], vf[25], 12, true), 12);
            put(vf[14], add(vf[22], vf[25], 12, true), 12); vf[24] = quad(vi[6] + 2);
            put(vf[13], add(vf[21], vf[25], 12, true), 12);
            put(vf[12], add(vf[20], vf[25], 12, true), 12);
            vf[23] = integer(vf[23], 16); put(vf[28], quad(vi[6] + 1), 13);
            vf[22] = integer(vf[22], 16);
            vf[21] = integer(vf[21], 16); vf[11] = quad(121);
            vf[20] = integer(vf[20], 16);
            for (unsigned i = 0; i < 4; ++i) {
                clipAgainst(vf[15 - i], vf[25][3]); store(vi[4] - 1 - i * 3, vf[23 - i]);
            }
            vf[30] = transform(vf[29]); --vi[8];
            storeVi(vi[4] - 7, 3, vi[11]); storeVi(vi[4] - 10, 3, vi[11]);
            for (unsigned reg : {15u, 14u, 13u, 12u}) put(vf[reg], add(vf[reg], vf[11], 12, true), 12);
            put(vf[15], arithmetic(vf[15], broadcast(vf[10][1]), nullptr, 4), 4);
            const bool near = (clip & 0x3cf3ef) != 0;
            for (unsigned reg : {14u, 13u, 12u}) put(vf[reg], arithmetic(vf[reg], broadcast(vf[10][1]), nullptr, 4), 4);
            q = divide(vf[0][3], vf[30][3]);
            for (unsigned reg : {15u, 14u, 13u, 12u}) clipAgainst(vf[reg], vf[10][3]);
            vi[7] = vi[11];
            put(vf[27], add(vf[0], broadcast(vf[28][1]), 8, true), 8);
            put(vf[27], add(vf[0], broadcast(vf[28][0]), 4), 4);
            put(vf[28], arithmetic(vf[28], broadcast(vf[10][2]), nullptr, 1), 1);
            vf[24] = integer(vf[24], 1);
            constexpr uint32_t masks[] = {0xdf7df7, 0xefbefb, 0xf7df7d, 0xfbefbe};
            vi[1] = (clip | masks[0]) == 0xffffff;
            uint32_t tested = 0, kept = 0;
            if (!near) {
                bool clipped = false;
                for (unsigned j = 0; j < 4; ++j) {
                    const bool take = vi[1] != 0; ++tested;
                    // The next FCOR executes in the branch delay slot.
                    if (j < 3) vi[1] = (clip | masks[j + 1]) == 0xffffff;
                    if (take) { clipped = true; break; }
                }
                if (!clipped) { vi[7] = 0; kept = 1; }
            }
            storeVi(vi[4] - 1, 3, vi[7]); storeVi(vi[4] - 4, 3, vi[7]);
            kick += 54 + 2 * tested + kept;
            if (!valid) return false;
        }
        out.packetStart = entry.top + 224; out.packetQwords = prefix + 1 + 12 * count;
        uint32_t at = out.packetStart;
        for (;;) {
            if (at >= out.packetStart + out.packetQwords) return false;
            uint64_t tag; std::memcpy(&tag, out.data + at * 16, 8);
            const uint32_t n = tag & 32767, fmt = (tag >> 58) & 3;
            const uint32_t regs = ((tag >> 60) & 15) ? uint32_t((tag >> 60) & 15) : 16;
            if (fmt == 3) return false;
            at += 1 + (fmt == 0 ? n * regs : fmt == 1 ? (n * regs + 1) / 2 : n);
            if (at > out.packetStart + out.packetQwords) return false;
            if (tag & 32768) break;
        }
        if (at != out.packetStart + out.packetQwords) return false;
        out.kickCycles = kick; out.kickPc = 0x2790;
        out.totalCycles = std::max(kick + 5, kick + 2 * out.packetQwords - 1);
        std::memcpy(out.state.vf, vf.data(), sizeof(entry.vf));
        std::memcpy(out.state.acc, acc.data(), sizeof(entry.acc));
        out.state.q = std::bit_cast<float>(q); out.state.mac = mac; out.state.clip = clip;
        out.state.status = (entry.status & 0xfc0) | current | (sticky << 6);
        out.state.pc = 0x24c0; out.state.branchTarget = 0x24b0;
        out.state.cycles = entry.cycles + out.totalCycles;
        out.state.ebit = out.state.haltAfterDelaySlot = out.state.branchPending = false;
        out.state.branchDelay = 0;
        return valid;
    }

    // local: program 20. Six rigid chunks of four lit triangles each (explosion debris). Its path never
    // branches on data, so every run takes the same 2115 cycles. Values outside the proven float
    // domain go back to the interpreter.
    bool buildDebrisPacket(const uint8_t *data, const VU1State &entry, ClipPacket &out)
    {
#if defined(PS2_RUMBLE_NEON)
        using namespace rumble_neon;
        constexpr uint32_t kQwords = 222, kCycles = 2115;
        const uint32_t top = entry.top;
        if (!data || entry.pc != 0x20 || top + 224 + kQwords > 1024 || entry.ebit || entry.haltAfterDelaySlot ||
            entry.dBitEnabled || entry.tBitEnabled || entry.stoppedByD || entry.stoppedByT || entry.branchPending)
            return false;
        Rounding rounding;
        if (!rounding.valid) return false;
        out.state = entry;
        out.data = const_cast<uint8_t *>(data);
        auto &vf = out.state.vf;
        const auto reg = [&](unsigned i) { return vld1q_f32(entry.vf[i]); };
        const auto at = [&](uint32_t i) { return quad(out.data, i); };
        const auto store = [&](uint32_t i, float32x4_t v) {
            uint32_t w[4]; vst1q_u32(w, vreinterpretq_u32_f32(v)); clipUndo.write(out.data, i, w);
        };
        const uint32x4_t xyz = {~0u, ~0u, ~0u, 0};
        uint32x4_t ok = inside3(at(top + 6));
        const auto need = [&](float32x4_t v) { ok = vandq_u32(ok, inside(v)); };
        const auto need3 = [&](float32x4_t v) { ok = vandq_u32(ok, inside3(v)); };
        for (unsigned i : {9u, 11u, 13u, 14u, 15u, 16u}) need3(reg(i));
        for (unsigned i : {1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 21u}) need(reg(i));

        for (uint32_t i = 0; i < 6; ++i) store(top + 224 + i, at(top + i));
        const float32x4_t light = at(top + 6), f9 = reg(9), f11 = reg(11), f16 = reg(16), f21 = reg(21);
        const float32x4_t tint[3] = {reg(13), reg(14), reg(15)};
        float32x4_t f18{}, f19{}, f20{};
        for (uint32_t chunk = 0; chunk < 6; ++chunk)
        {
            const uint32_t base = top + 127 + chunk * 3;
            const float32x4_t m[3] = {at(base), at(base + 1), at(base + 2)};
            need3(m[0]); need3(m[1]); need3(m[2]);
            f18 = vbslq_f32(xyz, spin(m, light), reg(18));
            need3(f18);
            for (uint32_t t = 0; t < 4; ++t)
            {
                const float32x4_t origin = at(top + 103 + chunk * 4 + t);
                need3(origin);
                for (uint32_t c = 0; c < 3; ++c)
                {
                    const uint32_t where = top + 7 + (chunk * 4 + t) * 4 + c;
                    const float32x4_t v = at(where);
                    need3(v);
                    const float32x4_t moved = vbslq_f32(xyz, place(m, origin, v), v);
                    need3(moved);
                    store(where, moved);
                }
            }
            // The program drops the y term here; so does this.
            const float32x4_t lz = vmulq_laneq_f32(f11, f18, 2), lx = vmulq_laneq_f32(f9, f18, 0);
            f19 = vaddq_f32(lz, lx);
            const float32x4_t lit = above0(f19);
            need3(lit);
            float32x4_t sum = vmulq_laneq_f32(tint[0], lit, 0);
            const float32x4_t ly = vmulq_laneq_f32(tint[1], lit, 1); sum = vaddq_f32(sum, ly);
            const float32x4_t lw = vmulq_laneq_f32(tint[2], lit, 2); sum = vaddq_f32(sum, lw);
            sum = vsetq_lane_f32(1.0f, vaddq_f32(sum, f16), 3);
            need(sum);
            const float32x4_t scaled = vmulq_f32(sum, f21);
            f20 = below255(scaled);
            store(base, f20);
        }
        if (!vminvq_u32(ok)) return false;

        const float32x4_t f1 = reg(1), f2 = reg(2), f3 = reg(3), f4 = reg(4), f5 = reg(5), f6 = reg(6), f7 = reg(7), f8 = reg(8);
        const float32x4_t screen[3] = {f1, f2, f3}, space[3] = {f5, f6, f7};
        float32x4_t f17{}, f22{}, f23{}, f24{}, f25{}, f26{}, f27{}, f28{}, f29{}, f30{}, f31{};
        float q = 0, p = 0;
        uint32_t clip = entry.clip, to = top + 230;
        int32_t vi1 = 0;
        const float32x2_t one = vdup_n_f32(1.0f);
        for (uint32_t t = 0; t < 24; ++t, to += 9)
        {
            const uint32_t from = top + 7 + t * 4;
            if (t % 4 == 0) f31 = vreinterpretq_f32_s32(vcvtq_s32_f32(at(top + 127 + t / 4 * 3)));
            f22 = at(from); f23 = at(from + 1); f24 = at(from + 2);
            const float32x4_t st = at(from + 3);
            f25 = place(screen, f4, f22); f26 = place(screen, f4, f23); f27 = place(screen, f4, f24);
            need(f25); need(f26); need(f27);
            const float w0 = vgetq_lane_f32(f25, 3), w1 = vgetq_lane_f32(f26, 3), w2 = vgetq_lane_f32(f27, 3);
            if (w0 == 0 || w1 == 0 || w2 == 0) return false;
            const float q0 = vget_lane_f32(vdiv_f32(one, vdup_n_f32(w0)), 0);
            p = vget_lane_f32(vdiv_f32(one, vdup_n_f32(w1)), 0);
            q = vget_lane_f32(vdiv_f32(one, vdup_n_f32(w2)), 0);
            // Texture corners: (st.x, st.y), (st.z, st.w), (v0.w, v1.w).
            const float32x4_t a = vsetq_lane_f32(1.0f, st, 2);
            const float32x4_t b = vcombine_f32(vget_high_f32(st), one);
            const float32x4_t c = vcombine_f32(vset_lane_f32(vgetq_lane_f32(f23, 3), vdup_n_f32(vgetq_lane_f32(f22, 3)), 1), one);
            need3(a); need(b); need(c);
            f28 = vbslq_f32(xyz, vmulq_n_f32(a, q0), st);
            f29 = vbslq_f32(xyz, vmulq_n_f32(b, p), b);
            f30 = vbslq_f32(xyz, vmulq_n_f32(c, q), c);
            f17 = place(space, f8, f22); f18 = place(space, f8, f23); f19 = place(space, f8, f24);
            f25 = vreinterpretq_f32_s32(vcvtq_n_s32_f32(vmulq_n_f32(f25, q0), 4));
            f26 = vreinterpretq_f32_s32(vcvtq_n_s32_f32(vmulq_n_f32(f26, p), 4));
            f27 = vreinterpretq_f32_s32(vcvtq_n_s32_f32(vmulq_n_f32(f27, q), 4));
            f31 = vcopyq_laneq_f32(f31, 3, at(top + 103 + t), 3);
            for (const float32x4_t &v : {f17, f18, f19}) clip = (clip << 6 | clipBits(v)) & 0xffffff;
            vi1 = (clip & 0x3ffff) ? -32768 : 0;
            store(to, f28); store(to + 1, f31); store(to + 2, f25);
            store(to + 3, f29); store(to + 4, f31); store(to + 5, f26);
            store(to + 6, f30); store(to + 7, f31);
            store(to + 8, vreinterpretq_f32_s32(vsetq_lane_s32(vi1 & 65535, vreinterpretq_s32_f32(f27), 3)));
        }
        if (!vminvq_u32(ok)) return false;
        out.packetStart = top + 224; out.packetQwords = kQwords;
        for (uint32_t row = out.packetStart, end = row + kQwords;;)
        {
            if (row >= end) return false;
            uint64_t tag; std::memcpy(&tag, out.data + row * 16, 8);
            const uint32_t n = tag & 32767, fmt = (tag >> 58) & 3, regs = ((tag >> 60) & 15) ? uint32_t((tag >> 60) & 15) : 16;
            if (fmt == 3) return false;
            row += 1 + (fmt == 0 ? n * regs : fmt == 1 ? (n * regs + 1) / 2 : n);
            if (row > end || ((tag & 32768) && row != end)) return false;
            if (tag & 32768) break;
        }
        float32x4_t acc = f8;
        const float32x4_t az = vmulq_laneq_f32(f7, f24, 2); acc = vaddq_f32(acc, az);
        const float32x4_t ay = vmulq_laneq_f32(f6, f24, 1); acc = vaddq_f32(acc, ay);
        vst1q_f32(out.state.acc, acc);
        f22 = at(top + 103); f23 = at(top + 104);
        const float32x4_t last[] = {f17, f18, f19, vsetq_lane_f32(p, f20, 0)};
        for (unsigned i = 0; i < 4; ++i) vst1q_f32(vf[17 + i], last[i]);
        const float32x4_t rest[] = {f22, f23, f24, f25, f26, f27, f28, f29, f30, f31};
        for (unsigned i = 0; i < 10; ++i) vst1q_f32(vf[22 + i], rest[i]);
        auto &vi = out.state.vi;
        vi[1] = vi1; vi[4] = int32_t(top + 446); vi[5] = int32_t(top + 224); vi[6] = vi[7] = int32_t(top + 103);
        vi[8] = int32_t(top + 145); vi[9] = 0; vi[10] = 32767; vi[11] = -32768; vi[12] = -1; vi[13] = int32_t(top + 127);
        out.state.q = q; out.state.p = p; out.state.i = 255.0f; out.state.clip = clip;
        out.totalCycles = kCycles; out.kickCycles = kCycles - (2 * kQwords - 1); out.kickPc = 0x338;
        out.state.pc = 0x20; out.state.branchTarget = 0x10; out.state.branchDelay = 0;
        out.state.cycles = entry.cycles + kCycles;
        return true;
#else
        (void)data; (void)entry; (void)out;
        return false;
#endif
    }

    bool buildDualBasisPacket(const uint8_t *data, const VU1State &entry, ClipPacket &out)
    {
        if (!data || entry.pc != 0xdb0 || entry.top < 128 || entry.top >= 1024 || entry.ebit || entry.haltAfterDelaySlot ||
            entry.dBitEnabled || entry.tBitEnabled || entry.stoppedByD || entry.stoppedByT || entry.branchPending)
            return false;
        Rounding rounding;
        if (!rounding.valid) return false;
        using Vec = std::array<uint32_t, 4>;
        std::array<Vec, 32> vf;
        Vec acc;
        std::memcpy(vf.data(), entry.vf, sizeof(entry.vf));
        std::memcpy(acc.data(), entry.acc, sizeof(entry.acc));
        if (vf[0] != Vec{0, 0, 0, 0x3f800000}) return false;
        out.state = entry;
        out.data = const_cast<uint8_t *>(data);
        auto &vi = out.state.vi;
        uint32_t q = std::bit_cast<uint32_t>(entry.q), clip = entry.clip;
        uint32_t sticky = 3, current = 0, mac = 0; // local: no program reads these flags (as in buildPacket)
        bool valid = true;
        const auto number = [&](uint32_t bits) {
            float value = std::bit_cast<float>(bits);
            if (!operand(value)) { valid = false; return 0.0f; }
            return value;
        };
        const auto bits = [&](double value) {
            float result = 0;
            if (!rounded(value, result)) valid = false;
            return std::bit_cast<uint32_t>(result);
        };
        const auto arithmetic = [&](const Vec &left, const Vec &right, const Vec *base, unsigned mask = 15, bool subtract = false) {
#if defined(PS2_RUMBLE_NEON)
            if (Vec fast; rumble_neon::fmac(left, right, base, mask, subtract, fast)) return fast;
            if (Vec fast; rumble_neon::flagged(left, right, base, mask, subtract, true, fast, current, sticky, mac)) return fast;
#endif
            Vec result = left;
            current = mac = 0;
            for (unsigned c = 0; c < 4; ++c) if (mask & (8u >> c))
            {
                const float a = number(left[c]), b = number(right[c]);
                const double productExact = static_cast<double>(a) * b;
                const float product = a * b;
                const float addend = base ? number((*base)[c]) : 0.0f;
                const double exact = base ? (subtract ? static_cast<double>(addend) - productExact : static_cast<double>(addend) + productExact) : productExact;
                // Keep exceptional/intermediate-underflow arithmetic on the
                // interpreter until separately validated. Do not flush it early.
                const uint32_t productFlags = flags(productExact);
                if (base && (productFlags & 12u)) valid = false;
                const float value = base ? (subtract ? addend - product : addend + product) : product;
                const uint32_t f = base ? flags(exact) : productFlags;
                if (base) sticky |= productFlags;
                current |= f; sticky |= f;
                for (unsigned bit = 0; bit < 4; ++bit) if (f & (1u << bit)) mac |= (8u >> c) << (4 * bit);
                result[c] = (f & 5) ? ((f & 2u) << 30) : bits(value);
            }
            return result;
        };
        const auto broadcast = [](uint32_t value) { return Vec{value, value, value, value}; };
        const auto pushClip = [&](const Vec &value) {
            const uint32_t w = value[3];
            const int32_t limit = (w & 0x7f800000) ? int32_t(w & 0x7fffffff) : 0x7fffff;
            uint32_t f = 0;
            for (unsigned c = 0; c < 3; ++c)
                for (unsigned negative = 0; negative < 2; ++negative)
                    if (std::bit_cast<int32_t>(value[c] ^ (negative << 31)) > limit) f |= 1u << (2 * c + negative);
            clip = ((clip << 6) | f) & 0xffffff;
        };
        const auto quad = [&](uint32_t index) {
            Vec result{};
            if (index >= 1024) valid = false;
            else std::memcpy(result.data(), out.data + index * 16, 16);
            return result;
        };
        const auto store = [&](uint32_t index, const Vec &value) {
            if (index >= 1024) valid = false;
            else clipUndo.write(out.data, uint32_t(index), value.data());
        };
        const auto storeVi = [&](uint32_t index, unsigned lane, int32_t value) {
            Vec row = quad(index); row[lane] = uint32_t(value) & 65535; store(index, row);
        };
        const auto divide = [&](uint32_t numerator, uint32_t denominator) {
            const float den = number(denominator);
            if (den == 0) { valid = false; return 0u; }
            return bits(number(numerator) / den);
        };

        const auto add = [&](const Vec &left, const Vec &right, unsigned mask = 15, bool subtract = false) {
#if defined(PS2_RUMBLE_NEON)
            if (Vec fast; rumble_neon::add(left, right, mask, subtract, fast)) return fast;
            if (Vec fast; rumble_neon::flagged(left, right, nullptr, mask, subtract, false, fast, current, sticky, mac)) return fast;
#endif
            Vec result = left; current = mac = 0;
            for (unsigned c=0;c<4;++c) if (mask & (8u>>c)) {
                const float a=number(left[c]), b=number(right[c]);
                const double exact=subtract ? static_cast<double>(a)-b : static_cast<double>(a)+b;
                const float value=subtract ? a-b : a+b;
                const uint32_t f=flags(exact); current|=f;sticky|=f;
                for (unsigned bit = 0; bit < 4; ++bit) if (f & (1u << bit)) mac |= (8u >> c) << (4 * bit);
                result[c]=(f&5) ? ((f&2u)<<30) : bits(value);
            }
            return result;
        };
        const auto put = [](Vec &target, const Vec &source, unsigned mask) {
#if defined(PS2_RUMBLE_NEON)
            rumble_neon::put(target, source, mask);
#else
            for (unsigned c=0;c<4;++c) if (mask&(8u>>c)) target[c]=source[c];
#endif
        };
        const auto integer4 = [&](const Vec &value) {
            Vec result;
            for (unsigned c=0;c<4;++c) {
                const double scaled=double(number(value[c]))*16.0;
                result[c]=uint32_t(scaled>=2147483647.0 ? INT32_MAX : scaled<=-2147483648.0 ? INT32_MIN : int32_t(scaled));
            }
            return result;
        };
        // Header/payload vectors followed by one coordinate/control row per vertex.
        // Keep lookahead loads and untouched vector lanes identical to the microprogram.
        const Vec header = quad(entry.top + 6);
        const uint32_t count = header[0] & 32767;
        if (!count || entry.top + 8 + count > entry.top + 224 ||
            entry.top + 225 + 2 * count > 1024) return false;
        vi[6] = entry.top; vi[4] = vi[5] = entry.top + 224;
        vf[30] = quad(vi[6]++); vf[10] = quad(vi[6]++);
        vf[11] = quad(vi[6]++); vf[31] = quad(vi[6]++); vi[7] = 1;
        vf[27] = quad(vi[6]++); vf[28] = quad(vi[6]++);
        put(vf[12], arithmetic(vf[10], broadcast(vf[31][1]), nullptr, 14), 14);
        vi[12] = int16_t(quad(vi[6])[0]);
        put(vf[13], arithmetic(vf[11], broadcast(vf[31][1]), nullptr, 14), 14);
        vf[18] = quad(vi[6]++);
        put(vf[10], arithmetic(vf[10], broadcast(vf[31][0]), nullptr, 14), 14);
        vi[13] = int16_t(quad(vi[6])[3]);
        put(vf[11], arithmetic(vf[11], broadcast(vf[31][0]), nullptr, 14), 14);
        vf[29] = quad(vi[6]++); vi[11] = 32767;
        store(vi[4]++, vf[18]); vi[9] = vi[13] & vi[7]; clip = 0;
        uint32_t forced = 0;
        bool forceLast = false;
#if defined(PS2_RUMBLE_NEON)
        float32x4_t turnView[4], turnBox[4];
        const float32x4_t origin = rumble_neon::row(vf[30]), across[2] = {rumble_neon::row(vf[12]), rumble_neon::row(vf[10])},
            down[2] = {rumble_neon::row(vf[13]), rumble_neon::row(vf[11])};
        uint32x4_t steady = rumble_neon::inside(origin);
        for (unsigned i = 0; i < 2; ++i) steady = vandq_u32(steady, vandq_u32(rumble_neon::inside3(across[i]), rumble_neon::inside3(down[i])));
        for (unsigned i = 0; i < 4; ++i)
        {
            steady = vandq_u32(steady, rumble_neon::inside(turnView[i] = rumble_neon::row(vf[1 + i])));
            steady = vandq_u32(steady, rumble_neon::inside(turnBox[i] = rumble_neon::row(vf[5 + i])));
        }
        const bool quick = vminvq_u32(steady) != 0;
#endif
        for (uint32_t vertex = 0; vertex < count; ++vertex) {
#if defined(PS2_RUMBLE_NEON)
            if (quick && (sticky & 3u) == 3u && vertex + 1 < count)
            {
                using namespace rumble_neon;
                const unsigned basis = vi[9] > 0;
                const float32x4_t where = row(vf[29]);
                const float32x4_t ax = vmulq_laneq_f32(across[basis], where, 0), ay = vmulq_laneq_f32(down[basis], where, 1);
                const float32x4_t at = vaddq_f32(vaddq_f32(vaddq_f32(origin, vdupq_n_f32(0.0f)), ax), ay);
                const float32x4_t seen = place(turnView, turnView[3], at);
                const float depth = 1.0f / vgetq_lane_f32(seen, 3);
                const float32x4_t used = {vgetq_lane_f32(where, 0), vgetq_lane_f32(where, 1), depth, 0};
                if (vminvq_u32(vandq_u32(vandq_u32(inside(used), inside3(at)), inside(seen))))
                {
                    const float32x4_t box = place(turnBox, turnBox[3], at);
                    clip = ((clip << 6) | clipBits(box)) & 0xffffff;
                    const bool hide = (vi[13] & 2) != 0 || (clip & 0x3ffff) != 0;
                    int32x4_t spot = vcvtq_n_s32_f32(vmulq_n_f32(seen, depth), 4);
                    if (hide) { spot = vsetq_lane_s32(0x8000, spot, 3); ++forced; }
                    Vec c; vst1q_u32(c.data(), vreinterpretq_u32_s32(spot));
                    const Vec texture = vf[basis ? 27 : 28];
                    clipUndo.write(out.data, uint32_t(vi[4]), texture.data());
                    clipUndo.write(out.data, uint32_t(vi[4]) + 1, c.data());
                    vi[4] += 2; vi[12] = (vi[12] & vi[11]) - 1;
                    vf[29] = quad(vi[6]++);
                    vi[13] = int16_t(vf[29][3]); vi[9] = vi[13] & vi[7];
                    continue;
                }
            }
#endif
            const bool firstBasis = vi[9] > 0;
            acc = add(vf[30], broadcast(vf[0][0])); vi[8] = 2;
            put(acc, arithmetic(vf[firstBasis ? 10 : 12], broadcast(vf[29][0]), &acc, 14), 14);
            put(vf[23], arithmetic(vf[firstBasis ? 11 : 13], broadcast(vf[29][1]), &acc, 14), 14);
            store(vi[4]++, vf[firstBasis ? 27 : 28]);
            acc = arithmetic(vf[4], broadcast(vf[0][3]), nullptr);
            vi[12] &= vi[11]; vi[2] = vi[13] & vi[8];
            acc = arithmetic(vf[3], broadcast(vf[23][2]), &acc); --vi[12];
            acc = arithmetic(vf[2], broadcast(vf[23][1]), &acc);
            vi[13] = int16_t(quad(vi[6])[3]);
            vf[25] = arithmetic(vf[1], broadcast(vf[23][0]), &acc);
            acc = arithmetic(vf[8], broadcast(vf[0][3]), nullptr); ++vi[4];
            acc = arithmetic(vf[7], broadcast(vf[23][2]), &acc); vi[10] = int16_t(vi[11] + 1);
            acc = arithmetic(vf[6], broadcast(vf[23][1]), &acc); vi[9] = vi[13] & vi[7];
            vf[26] = arithmetic(vf[5], broadcast(vf[23][0]), &acc);
            q = divide(vf[0][3], vf[25][3]);
            pushClip(vf[26]);
            vf[25] = arithmetic(vf[25], broadcast(q), nullptr);
            vi[1] = (clip & 0x3ffff) != 0;
            // FTOI4/LQI is also the delay slot on the unclipped branch.
            vf[24] = integer4(vf[25]); vf[29] = quad(vi[6]++);
            forceLast = vi[2] > 0 || vi[1] != 0;
            store(vi[4] - 1, vf[24]);
            if (forceLast) { ++forced; storeVi(vi[4] - 1, 3, vi[10]); }
            if (!valid) return false;
        }
        out.packetStart = vi[5]; uint32_t cursor = out.packetStart;
        for (;;) {
            if (cursor >= 1024) return false;
            uint64_t tag; std::memcpy(&tag, out.data + cursor * 16, 8);
            const uint32_t count = tag & 32767, format = (tag >> 58) & 3;
            const uint32_t regs = ((tag >> 60) & 15) ? uint32_t((tag >> 60) & 15) : 16;
            if (format == 3) return false;
            cursor += 1 + (format == 0 ? count * regs : format == 1 ? (count * regs + 1) / 2 : count);
            if (cursor > 1024) return false;
            if (tag & 32768) break;
        }
        out.packetQwords = cursor - out.packetStart;
        out.kickCycles = 19 + 29 * count + 2 * forced;
        out.totalCycles = std::max(out.kickCycles + 1, out.kickCycles + 2 * out.packetQwords - 1);
        out.kickPc = forceLast ? 0xf08 : 0xf28;
        std::memcpy(out.state.vf, vf.data(), sizeof(entry.vf));
        std::memcpy(out.state.acc, acc.data(), sizeof(entry.acc));
        out.state.q = std::bit_cast<float>(q);
        out.state.mac = mac; out.state.clip = clip;
        out.state.status = (entry.status & 0xfc0) | current | (sticky << 6);
        out.state.pc = out.state.branchTarget = 0xdb0;
        out.state.cycles = entry.cycles + out.totalCycles;
        out.state.ebit = out.state.haltAfterDelaySlot = out.state.branchPending = false;
        out.state.branchDelay = 0;
        return valid;
    }

    bool buildReflectLitPacket(const uint8_t *data, const VU1State &entry, ClipPacket &out, bool referenceArithmetic)
    {
        if (!data || entry.pc != 0x840 || entry.top < 128 || entry.top >= 1024 || entry.ebit || entry.haltAfterDelaySlot ||
            entry.dBitEnabled || entry.tBitEnabled || entry.stoppedByD || entry.stoppedByT || entry.branchPending)
            return false;
        Rounding rounding;
        if (!rounding.valid) return false;
        using Vec = std::array<uint32_t, 4>;
        std::array<Vec, 32> vf;
        Vec acc;
        std::memcpy(vf.data(), entry.vf, sizeof(entry.vf));
        std::memcpy(acc.data(), entry.acc, sizeof(entry.acc));
        if (vf[0] != Vec{0, 0, 0, 0x3f800000}) return false;
        out.state = entry;
        out.data = const_cast<uint8_t *>(data);
        auto &vi = out.state.vi;
        uint32_t q = std::bit_cast<uint32_t>(entry.q), clip = entry.clip;
        uint32_t sticky = referenceArithmetic ? 0u : 3u, current = 0, mac = 0;
        bool valid = true;
        const auto number = [&](uint32_t bits) {
            float value = std::bit_cast<float>(bits);
            if (!operand(value)) { valid = false; return 0.0f; }
            return value;
        };
        const auto bits = [&](double value) {
            float result = 0;
            if (!rounded(value, result)) valid = false;
            return std::bit_cast<uint32_t>(result);
        };
        const auto arithmeticScalar = [&](const Vec &left, const Vec &right, const Vec *base, unsigned mask = 15, bool subtract = false, bool finalFlags = false) {
            Vec result = left;
            const bool writeFlags = referenceArithmetic || finalFlags;
            if (writeFlags) current = mac = 0;
            for (unsigned c = 0; c < 4; ++c) if (mask & (8u >> c))
            {
                const float a = number(left[c]), b = number(right[c]);
                const float addend = base ? number((*base)[c]) : 0.0f;
                uint32_t fastFlags = 0, fastProductFlags = 0;
                if (!referenceArithmetic && boundedLightingFmac(a, b, addend, base != nullptr, subtract,
                    result[c], fastFlags, fastProductFlags))
                {
                    if (base) sticky |= fastProductFlags;
                    sticky |= fastFlags;
                    if (writeFlags)
                    {
                        current |= fastFlags;
                        const uint32_t lane = 8u >> c;
                        mac |= ((fastFlags & 1u) ? lane : 0u) | ((fastFlags & 2u) ? lane << 4 : 0u);
                    }
                    continue;
                }
                const double productExact = static_cast<double>(a) * b;
                const float product = a * b;
                const double exact = base ? (subtract ? static_cast<double>(addend) - productExact : static_cast<double>(addend) + productExact) : productExact;
                // Keep exceptional/intermediate-underflow arithmetic on the
                // interpreter until separately validated. Do not flush it early.
                const uint32_t productFlags = flags(productExact);
                if (base && (productFlags & 12u)) valid = false;
                const float value = base ? (subtract ? addend - product : addend + product) : product;
                const uint32_t f = base ? flags(exact) : productFlags;
                if (base) sticky |= productFlags;
                sticky |= f;
                if (writeFlags)
                {
                    current |= f;
                    for (unsigned bit = 0; bit < 4; ++bit) if (f & (1u << bit)) mac |= (8u >> c) << (4 * bit);
                }
                result[c] = (f & 5) ? ((f & 2u) << 30) : bits(value);
            }
            return result;
        };
#if defined(PS2_RUMBLE_NEON)
        const auto arithmetic = [&](const Vec &l, const Vec &r, const Vec *base, unsigned mask = 15, bool subtract = false, bool finalFlags = false) PS2_VU_INLINE -> Vec {
            Vec fast;
            if (!referenceArithmetic && (sticky & 3u) == 3u && !finalFlags && rumble_neon::fmac(l, r, base, mask, subtract, fast)) return fast;
            return arithmeticScalar(l, r, base, mask, subtract, finalFlags);
        };
#else
        const auto &arithmetic = arithmeticScalar;
#endif
        const auto broadcast = [](uint32_t value) { return Vec{value, value, value, value}; };
        std::array<BoundedMatrix, 3> matrices{};
        const auto transform = [&](const Vec &value, unsigned first) {
            // VF1..8 and VF13..16 are immutable; no transform here supplies
            // the exit current/MAC flags. Reflection/normal arithmetic stays
            // in its original order outside these complete transforms.
            Vec result;
            if (!referenceArithmetic && (sticky & 3u) == 3u &&
                matrices[first == 13 ? 2 : (first - 1) / 4].evaluate(vf, first, value, acc, result))
                return result;
            acc = arithmetic(vf[first + 3], broadcast(vf[0][3]), nullptr);
            acc = arithmetic(vf[first + 2], broadcast(value[2]), &acc);
            acc = arithmetic(vf[first + 1], broadcast(value[1]), &acc);
            return arithmetic(vf[first], broadcast(value[0]), &acc);
        };
        const auto pushClip = [&](const Vec &value) {
            const uint32_t w = value[3];
            const int32_t limit = (w & 0x7f800000) ? int32_t(w & 0x7fffffff) : 0x7fffff;
            uint32_t f = 0;
            for (unsigned c = 0; c < 3; ++c)
                for (unsigned negative = 0; negative < 2; ++negative)
                    if (std::bit_cast<int32_t>(value[c] ^ (negative << 31)) > limit) f |= 1u << (2 * c + negative);
            clip = ((clip << 6) | f) & 0xffffff;
        };
        const auto quad = [&](uint32_t index) {
            Vec result{};
            if (index >= 1024) valid = false;
            else std::memcpy(result.data(), out.data + index * 16, 16);
            return result;
        };
        const auto store = [&](uint32_t index, const Vec &value) {
            if (index >= 1024) valid = false;
            else clipUndo.write(out.data, uint32_t(index), value.data());
        };
        const auto divide = [&](uint32_t numerator, uint32_t denominator) {
            const float den = number(denominator);
            if (den == 0) { valid = false; return 0u; }
            return bits(number(numerator) / den);
        };

        const auto addScalar = [&](const Vec &left, const Vec &right, unsigned mask = 15, bool subtract = false) {
            Vec result = left; if (referenceArithmetic) current = mac = 0;
            for (unsigned c=0;c<4;++c) if (mask & (8u>>c)) {
                const float a=number(left[c]), b=number(right[c]);
                const double exact=subtract ? static_cast<double>(a)-b : static_cast<double>(a)+b;
                const float value=subtract ? a-b : a+b;
                const uint32_t f=flags(exact); sticky|=f;
                if (referenceArithmetic) {
                    current|=f;
                    for (unsigned bit = 0; bit < 4; ++bit) if (f & (1u << bit)) mac |= (8u >> c) << (4 * bit);
                }
                result[c]=(f&5) ? ((f&2u)<<30) : bits(value);
            }
            return result;
        };
#if defined(PS2_RUMBLE_NEON)
        const auto add = [&](const Vec &l, const Vec &r, unsigned mask = 15, bool subtract = false) PS2_VU_INLINE -> Vec {
            Vec fast;
            if (!referenceArithmetic && (sticky & 3u) == 3u && rumble_neon::add(l, r, mask, subtract, fast)) return fast;
            return addScalar(l, r, mask, subtract);
        };
#else
        const auto &add = addScalar;
#endif
        const auto put = [](Vec &target, const Vec &source, unsigned mask) {
#if defined(PS2_RUMBLE_NEON)
            rumble_neon::put(target, source, mask);
#else
            for (unsigned c=0;c<4;++c) if (mask&(8u>>c)) target[c]=source[c];
#endif
        };
        const auto inverseLength = [&](const Vec &value) {
            const float x=number(value[0]),y=number(value[1]),z=number(value[2]);
            const float length=std::sqrt(x*x+y*y+z*z);
            if ((std::bit_cast<uint32_t>(length)&0x7f800000u)==0x7f800000u) valid=false;
            return bits(length!=0 ? 1.0f/length : length);
        };
        const auto integerScalar = [&](const Vec &value, double scale, unsigned mask) {
            Vec result = value;
            for (unsigned c = 0; c < 4; ++c) if (mask & (8u >> c)) {
                const double scaled = double(number(value[c])) * scale;
                result[c] = uint32_t(scaled >= 2147483647.0 ? INT32_MAX :
                    scaled <= -2147483648.0 ? INT32_MIN : int32_t(scaled));
            }
            return result;
        };
#if defined(PS2_RUMBLE_NEON)
        const auto integer = [&](const Vec &v, double scale, unsigned mask) PS2_VU_INLINE -> Vec {
            Vec fast;
            if (!referenceArithmetic && rumble_neon::integer(v, scale, mask, fast)) return fast;
            return integerScalar(v, scale, mask);
        };
#else
        const auto &integer = integerScalar;
#endif
        const auto limitScalar = [&](const Vec &value, float bound, bool maximum, unsigned mask = 15) {
            Vec result = value;
            for (unsigned c = 0; c < 4; ++c) if (mask & (8u >> c)) {
                const float a = number(value[c]);
                result[c] = bits((maximum ? a > bound : a < bound) ? a : bound);
            }
            return result; // MAX/MINI leave FMAC flags unchanged.
        };
#if defined(PS2_RUMBLE_NEON)
        const auto limit = [&](const Vec &v, float bound, bool maximum, unsigned mask = 15) PS2_VU_INLINE -> Vec {
            Vec fast;
            if (!referenceArithmetic && rumble_neon::limit(v, bound, maximum, mask, fast)) return fast;
            return limitScalar(v, bound, maximum, mask);
        };
#else
        const auto &limit = limitScalar;
#endif
        const auto header = quad(entry.top);
        const uint32_t groups = header[0] & 65535, prefix = header[1] & 65535;
        if (!groups || groups > 32 || prefix >= 224 || entry.top + 224 + prefix >= 1024) return false;
        uint32_t p = std::bit_cast<uint32_t>(entry.p), nextP = p, immediate = 0, di = entry.status & 0x30;
        uint32_t vertices = 0;
#if defined(PS2_RUMBLE_NEON)
        float32x4_t turnView[4], turnBox[4], turnNormal[3], turnLight[4];
        const float32x4_t tint = rumble_neon::row(vf[21]), eye = rumble_neon::row(vf[12]);
        bool quick = !referenceArithmetic;
        {
            uint32x4_t okay = vandq_u32(rumble_neon::inside(tint), rumble_neon::inside(eye));
            for (unsigned i = 0; i < 4; ++i)
            {
                okay = vandq_u32(okay, rumble_neon::inside(turnView[i] = rumble_neon::row(vf[1 + i])));
                okay = vandq_u32(okay, rumble_neon::inside(turnBox[i] = rumble_neon::row(vf[5 + i])));
                okay = vandq_u32(okay, rumble_neon::inside(turnLight[i] = rumble_neon::row(vf[13 + i])));
                if (i < 3) okay = vandq_u32(okay, rumble_neon::inside(turnNormal[i] = rumble_neon::row(vf[9 + i])));
            }
            quick = quick && vminvq_u32(okay);
        }
#endif
        vi[4] = vi[5] = entry.top + 224; vi[6] = entry.top + 1; vi[12] = prefix; vi[13] = groups;
        for (unsigned i = 0; i < prefix; ++i) {
            vf[29] = quad(vi[6]++); store(vi[4]++, vf[29]); --vi[12];
        }
        for (unsigned group = 0; group < groups; ++group) {
            const uint32_t cursor = vi[6];
            const Vec groupHeader = quad(cursor);
            const uint32_t count = groupHeader[0] & 32767;
            if (!count || count > 128 || cursor + 1 + 3 * count > entry.top + 224 ||
                vi[4] + 1 + 3 * count > 1024) return false;
            vertices += count; vi[12] = count; vi[11] = 32767;
            vf[27] = groupHeader; ++vi[6]; vi[3] = vi[6] + count;
            vf[29] = quad(vi[3]); vf[24] = quad(vi[3] + 1);
            vf[17] = add(vf[12], vf[29], 15, true); vi[2] = vi[3] + count;
            vf[18] = add(vf[12], vf[24], 15, true); vf[31] = quad(vi[6]++);
            vf[25] = arithmetic(vf[17], vf[17], nullptr); immediate = 0x40000000;
            put(vf[19], arithmetic(vf[17], vf[31], nullptr, 14), 14);
            nextP = inverseLength(vf[18]);
            put(vf[20], arithmetic(vf[31], broadcast(immediate), nullptr, 14), 14); ++vi[3];
            put(acc, arithmetic(vf[0], broadcast(vf[25][0]), nullptr, 1), 1);
            put(acc, arithmetic(vf[0], broadcast(vf[25][1]), &acc, 1), 1);
            put(vf[25], arithmetic(vf[0], broadcast(vf[25][2]), &acc, 1), 1);
            put(acc, arithmetic(vf[0], broadcast(vf[19][0]), nullptr, 1), 1);
            put(acc, arithmetic(vf[0], broadcast(vf[19][1]), &acc, 1), 1);
            put(vf[19], arithmetic(vf[0], broadcast(vf[19][2]), &acc, 1), 1);
            acc = arithmetic(vf[0], broadcast(vf[0][3]), nullptr);
            const float radicand = number(vf[25][3]);
            const float root = std::sqrt(std::bit_cast<float>(std::bit_cast<uint32_t>(radicand) & 0x7fffffff));
            if (!root) return false;
            q = bits(number(vf[0][3]) / root); di = radicand < 0 ? 0x10u : 0u; sticky |= di;
            acc = arithmetic(vf[11], broadcast(vf[31][2]), &acc);
            acc = arithmetic(vf[10], broadcast(vf[31][1]), &acc); --vi[13];
            vf[23] = arithmetic(vf[9], broadcast(vf[31][0]), &acc);
            store(vi[4]++, vf[27]);
            put(acc, add(vf[0], vf[17], 14, true), 14); vi[7] = -32768;
            put(vf[19], arithmetic(vf[20], broadcast(vf[19][3]), &acc, 14), 14);
            vf[19] = arithmetic(vf[19], broadcast(q), nullptr);
            for (unsigned vertex = 0; vertex < count; ++vertex) {
#if defined(PS2_RUMBLE_NEON)
                if (const uint32_t stop = count - uint32_t(group + 1 == groups); quick && (sticky & 3u) == 3u && vertex < stop)
                {
                    using namespace rumble_neon;
                    float32x4_t toEye = row(vf[18]), mirror = row(vf[19]), light = row(vf[23]), at = row(vf[29]), facing = row(vf[31]);
                    float unit = std::bit_cast<float>(nextP);
                    const float32x4_t one = {0, 0, 0, 1}, none = vdupq_n_f32(0.0f);
                    const uint32_t from = vertex;
                    do
                    {
                        const float32x4_t ahead = rumble_neon::quad(out.data, vi[3] + 1), tex = rumble_neon::quad(out.data, vi[2]);
                        const float32x4_t nextAt = rumble_neon::quad(out.data, vi[3]), nextFacing = rumble_neon::quad(out.data, vi[6]);
                        const float32x4_t seen = place(turnView, turnView[3], at), boxed = place(turnBox, turnBox[3], at);
                        const float depth = 1.0f / vgetq_lane_f32(seen, 3);
                        const float32x4_t shine = above0(spin(turnNormal, mirror)), shine2 = vmulq_f32(shine, shine), shine4 = vmulq_f32(shine2, shine2);
                        const float32x4_t ray = vmulq_n_f32(toEye, unit), nextEye = vsubq_f32(eye, ahead);
                        const float32x4_t base = above0(light);
                        const float32x4_t gleam = vmulq_laneq_f32(shine4, eye, 3);
                        const float32x4_t lit = vsetq_lane_f32(vgetq_lane_f32(base, 3), vaddq_f32(base, gleam), 3);
                        const float32x4_t colour = place(turnLight, turnLight[3], lit);
                        const float dot = sum3(vmulq_f32(ray, nextFacing));
                        const float32x4_t scalars = {unit, depth, dot, 0};
                        uint32x4_t okay = vandq_u32(vandq_u32(inside3(at), inside3(mirror)), vandq_u32(inside(ahead), inside(toEye)));
                        okay = vandq_u32(okay, vandq_u32(vandq_u32(inside(seen), inside(scalars)), vandq_u32(inside3(shine), inside3(shine2))));
                        okay = vandq_u32(okay, vandq_u32(vandq_u32(inside3(shine4), inside3(lit)), vandq_u32(inside(colour), inside3(ray))));
                        okay = vandq_u32(okay, vandq_u32(inside3(tex), inside3(nextFacing)));
                        if (!vminvq_u32(okay)) break;
                        clip = ((clip << 6) | clipBits(boxed)) & 0xffffff;
                        int32_t hidden = int32_t((clip & 0x3ffff) != 0) & vi[8];
                        hidden |= int32_t(~vgetq_lane_u32(vreinterpretq_u32_f32(facing), 2) & 1u);
                        hidden = int16_t(-hidden) & vi[7];
                        Vec a, b, c;
                        keep(a, vsetq_lane_f32(vgetq_lane_f32(tex, 3), vmulq_n_f32(tex, depth), 3));
                        vst1q_u32(b.data(), vreinterpretq_u32_s32(vcvtq_s32_f32(below255(vmulq_f32(colour, tint)))));
                        vst1q_u32(c.data(), vreinterpretq_u32_s32(vsetq_lane_s32(int16_t(hidden), vcvtq_n_s32_f32(vmulq_n_f32(seen, depth), 4), 3)));
                        clipUndo.write(out.data, uint32_t(vi[4]), a.data());
                        clipUndo.write(out.data, uint32_t(vi[4]) + 1, b.data());
                        clipUndo.write(out.data, uint32_t(vi[4]) + 2, c.data());
                        light = place(turnNormal, one, nextFacing);
                        const float32x4_t twice = vmulq_n_f32(nextFacing, 2.0f), bounce = vmulq_n_f32(twice, dot);
                        mirror = vaddq_f32(vsubq_f32(none, ray), bounce);
                        toEye = nextEye; unit = inverse(nextEye); at = nextAt; facing = nextFacing;
                        ++vi[2]; ++vi[3]; ++vi[6]; vi[4] += 3; --vi[12];
                    } while (++vertex < stop);
                    keep(vf[18], toEye); keep(vf[23], light); keep(vf[29], at); keep(vf[31], facing);
                    { Vec m; keep(m, mirror); put(vf[19], m, 14); }
                    nextP = std::bit_cast<uint32_t>(unit);
                    fastVertices[1] += vertex - from;
                    if (vertex == count) break;
                }
                ++rumble_neon::slowVertices[1];
#endif
                vi[10] = int16_t(vf[31][2] & 65535); vi[1] = 1;
                vf[24] = quad(vi[3] + 1);
                vf[25] = transform(vf[29], 1);
                p = nextP;
                put(acc, arithmetic(vf[11], broadcast(vf[19][2]), nullptr, 14), 14);
                vf[26][3] = p;
                put(acc, arithmetic(vf[10], broadcast(vf[19][1]), &acc, 14), 14);
                vi[10] = int16_t(1 - vi[10]);
                put(vf[19], arithmetic(vf[9], broadcast(vf[19][0]), &acc, 14), 14);
                vi[10] &= vi[1];
                vf[23] = limit(vf[23], 0.0f, true);
                q = divide(vf[0][3], vf[25][3]); di = 0;
                vf[17] = arithmetic(vf[18], broadcast(vf[26][3]), nullptr);
                vf[18] = add(vf[12], vf[24], 15, true);
                put(vf[19], limit(vf[19], 0.0f, true, 14), 14);
                put(vf[19], arithmetic(vf[19], vf[19], nullptr, 14), 14);
                nextP = inverseLength(vf[18]);
                vf[27] = transform(vf[29], 5);
                put(vf[19], arithmetic(vf[19], vf[19], nullptr, 14), 14);
                acc = arithmetic(vf[23], broadcast(vf[0][3]), nullptr);
                put(vf[23], arithmetic(vf[19], broadcast(vf[12][3]), &acc, 14), 14);
                vf[30] = quad(vi[2]++);
                pushClip(vf[27]);
                vf[29] = quad(vi[3]++);
                vf[31] = quad(vi[6]++);
                vf[22] = transform(vf[23], 13);
                vi[1] = (clip & 0x3ffff) != 0;
                vf[25] = arithmetic(vf[25], broadcast(q), nullptr);
                vi[1] &= vi[8];
                put(vf[30], arithmetic(vf[30], broadcast(q), nullptr, 14), 14);
                vi[1] |= vi[10];
                put(vf[19], arithmetic(vf[17], vf[31], nullptr, 14), 14);
                vi[1] = int16_t(-vi[1]);
                vf[22] = arithmetic(vf[22], vf[21], nullptr);
                vi[1] &= vi[7];
                vf[25] = integer(vf[25], 16.0, 14); immediate = 0x40000000;
                put(vf[20], arithmetic(vf[31], broadcast(immediate), nullptr, 14), 14);
                store(vi[4], vf[30]);
                put(acc, arithmetic(vf[0], broadcast(vf[19][0]), nullptr, 1), 1);
                immediate = 0x437f0000;
                vf[22] = limit(vf[22], 255.0f, false);
                put(acc, arithmetic(vf[0], broadcast(vf[19][1]), &acc, 1), 1);
                vf[25][3] = uint32_t(int16_t(vi[1]));
                put(vf[19], arithmetic(vf[0], broadcast(vf[19][2]), &acc, 1), 1);
                acc = arithmetic(vf[0], broadcast(vf[0][3]), nullptr);
                vf[22] = integer(vf[22], 1.0, 15);
                acc = arithmetic(vf[11], broadcast(vf[31][2]), &acc);
                store(vi[4] + 2, vf[25]);
                acc = arithmetic(vf[10], broadcast(vf[31][1]), &acc); --vi[12];
                vf[23] = arithmetic(vf[9], broadcast(vf[31][0]), &acc); vi[4] += 3;
                put(acc, add(vf[0], vf[17], 14, true), 14);
                // Only this final FMAC's current/MAC flags escape. Preserve
                // every intermediate sticky flag and arithmetic result.
                put(vf[19], arithmetic(vf[20], broadcast(vf[19][3]), &acc, 14, false,
                    group + 1 == groups && vertex + 1 == count), 14);
                store(vi[4] - 2, vf[22]);
                if (!valid) return false;
            }
            vi[6] = vi[2];
        }
        p = nextP; vi[8] = vi[8] != 0;
        out.packetStart=vi[5];uint32_t cursor=out.packetStart;
        for (;;) {
            if (cursor>=1024) return false;
            uint64_t tag;std::memcpy(&tag,out.data+cursor*16,8);
            const uint32_t count=tag&32767,format=(tag>>58)&3;
            const uint32_t regs=((tag>>60)&15) ? uint32_t((tag>>60)&15) : 16;
            if (format==3) return false;
            cursor+=1+(format==0 ? count*regs : format==1 ? (count*regs+1)/2 : count);
            if (cursor>1024) return false;
            if (tag&32768) break;
        }
        out.packetQwords=cursor-out.packetStart;
        out.kickCycles=8+41*groups+5*prefix+46*vertices;
        out.totalCycles=std::max(out.kickCycles+5,out.kickCycles+2*out.packetQwords-1);
        std::memcpy(out.state.vf,vf.data(),sizeof(entry.vf));
        std::memcpy(out.state.acc,acc.data(),sizeof(entry.acc));
        out.state.q=std::bit_cast<float>(q);out.state.p=std::bit_cast<float>(p);out.state.i=std::bit_cast<float>(immediate);
        out.state.mac=mac;out.state.clip=clip;out.state.status=(entry.status&0xfc0)|current|di|(sticky<<6);
        out.state.pc=0x840;out.state.cycles=entry.cycles+out.totalCycles;
        out.state.ebit=out.state.haltAfterDelaySlot=out.state.branchPending=false;
        out.state.branchTarget=0x830;out.state.branchDelay=0;
        return valid;
    }

    bool buildLitPacket(const uint8_t *data, const VU1State &entry, ClipPacket &out, bool referenceArithmetic)
    {
        if (!data || entry.pc != 0x400 || entry.top < 128 || entry.top >= 1024 || entry.ebit || entry.haltAfterDelaySlot ||
            entry.dBitEnabled || entry.tBitEnabled || entry.stoppedByD || entry.stoppedByT || entry.branchPending)
            return false;
        Rounding rounding;
        if (!rounding.valid) return false;
        using Vec = std::array<uint32_t, 4>;
        std::array<Vec, 32> vf;
        Vec acc;
        std::memcpy(vf.data(), entry.vf, sizeof(entry.vf));
        std::memcpy(acc.data(), entry.acc, sizeof(entry.acc));
        if (vf[0] != Vec{0, 0, 0, 0x3f800000}) return false;
        out.state = entry;
        out.data = const_cast<uint8_t *>(data);
        auto &vi = out.state.vi;
        uint32_t q = std::bit_cast<uint32_t>(entry.q), clip = entry.clip;
        uint32_t sticky = referenceArithmetic ? 0u : 3u, current = 0, mac = 0;
        bool valid = true;
        const auto number = [&](uint32_t bits) {
            float value = std::bit_cast<float>(bits);
            if (!operand(value)) { valid = false; return 0.0f; }
            return value;
        };
        const auto bits = [&](double value) {
            float result = 0;
            if (!rounded(value, result)) valid = false;
            return std::bit_cast<uint32_t>(result);
        };
        const auto arithmeticScalar = [&](const Vec &left, const Vec &right, const Vec *base, unsigned mask = 15, bool finalFlags = false) {
            const bool writeFlags = referenceArithmetic || finalFlags;
            const auto calculate = [&]<bool trackFlags>() {
                Vec result = left;
                if (writeFlags) current = mac = 0;
                for (unsigned c = 0; c < 4; ++c) if (mask & (8u >> c))
                {
                    const float a = number(left[c]), b = number(right[c]);
                    const float addend = base ? number((*base)[c]) : 0.0f;
                    uint32_t fastFlags = 0, fastProductFlags = 0;
                    if (!referenceArithmetic && boundedLightingFmac<trackFlags>(a, b, addend, base != nullptr, false,
                        result[c], fastFlags, fastProductFlags))
                    {
                        if (base) sticky |= fastProductFlags;
                        sticky |= fastFlags;
                        if (writeFlags)
                        {
                            current |= fastFlags;
                            const uint32_t lane = 8u >> c;
                            mac |= ((fastFlags & 1u) ? lane : 0u) | ((fastFlags & 2u) ? lane << 4 : 0u);
                        }
                        continue;
                    }
                    const double productExact = static_cast<double>(a) * b;
                    const float product = a * b;
                    const double exact = base ? static_cast<double>(addend) + productExact : productExact;
                    // Keep exceptional/intermediate-underflow arithmetic on the
                    // interpreter until separately validated. Do not flush it early.
                    const uint32_t productFlags = flags(productExact);
                    if (base && (productFlags & 12u)) valid = false;
                    const float value = base ? addend + product : product;
                    const uint32_t f = base ? flags(exact) : productFlags;
                    if (base) sticky |= productFlags;
                    sticky |= f;
                    if (writeFlags)
                    {
                        current |= f;
                        for (unsigned bit = 0; bit < 4; ++bit) if (f & (1u << bit)) mac |= (8u >> c) << (4 * bit);
                    }
                    result[c] = (f & 5) ? ((f & 2u) << 30) : bits(value);
                }
                return result;
            };
            if (!writeFlags && (sticky & 3u) == 3u) return calculate.template operator()<false>();
            return calculate.template operator()<true>();
        };
#if defined(PS2_RUMBLE_NEON)
        const auto arithmetic = [&](const Vec &l, const Vec &r, const Vec *base, unsigned mask = 15, bool finalFlags = false) PS2_VU_INLINE -> Vec {
            Vec fast;
            if (!referenceArithmetic && (sticky & 3u) == 3u && !finalFlags && rumble_neon::fmac(l, r, base, mask, false, fast)) return fast;
            return arithmeticScalar(l, r, base, mask, finalFlags);
        };
#else
        const auto &arithmetic = arithmeticScalar;
#endif
        const auto broadcast = [](uint32_t value) { return Vec{value, value, value, value}; };

        const auto quad = [&](uint32_t index) {
            Vec value{};
            if (index >= 1024) valid = false;
            else std::memcpy(value.data(), out.data + index * 16, 16);
            return value;
        };
        const auto store = [&](uint32_t index, const Vec &value) {
            if (index >= 1024) valid = false;
            else clipUndo.write(out.data, uint32_t(index), value.data());
        };
        const auto put = [](Vec &target, const Vec &source, unsigned mask) {
#if defined(PS2_RUMBLE_NEON)
            rumble_neon::put(target, source, mask);
#else
            for (unsigned c = 0; c < 4; ++c) if (mask & (8u >> c)) target[c] = source[c];
#endif
        };
        std::array<BoundedMatrix, 2> matrices{};
        const auto transform = [&](const Vec &value, unsigned first, bool finalFlags = false) {
            // VF1..4 and VF13..16 remain constant throughout this program.
            Vec result;
            if (!referenceArithmetic && !finalFlags && (sticky & 3u) == 3u &&
                matrices[first == 1 ? 0 : 1].evaluate(vf, first, value, acc, result))
                return result;
            acc = arithmetic(vf[first + 3], broadcast(vf[0][3]), nullptr);
            acc = arithmetic(vf[first + 2], broadcast(value[2]), &acc);
            acc = arithmetic(vf[first + 1], broadcast(value[1]), &acc);
            return arithmetic(vf[first], broadcast(value[0]), &acc, 15, finalFlags);
        };
        const auto normal = [&](const Vec &value) {
            acc = arithmetic(vf[11], broadcast(value[2]), nullptr);
            acc = arithmetic(vf[10], broadcast(value[1]), &acc);
            return arithmetic(vf[9], broadcast(value[0]), &acc);
        };
        const auto limitScalar = [&](const Vec &value, float bound, bool maximum) {
            Vec result;
            for (unsigned c = 0; c < 4; ++c) {
                const float a = number(value[c]);
                result[c] = bits((maximum ? a > bound : a < bound) ? a : bound);
            }
            return result; // MAX/MINI do not modify FMAC flags.
        };
#if defined(PS2_RUMBLE_NEON)
        const auto limit = [&](const Vec &v, float bound, bool maximum) PS2_VU_INLINE -> Vec {
            Vec fast;
            if (!referenceArithmetic && rumble_neon::limit(v, bound, maximum, 15, fast)) return fast;
            return limitScalar(v, bound, maximum);
        };
#else
        const auto &limit = limitScalar;
#endif
        const auto integerScalar = [&](const Vec &value, double scale, unsigned mask) {
            Vec result = value;
            for (unsigned c = 0; c < 4; ++c) if (mask & (8u >> c)) {
                const double scaled = double(number(value[c])) * scale;
                result[c] = uint32_t(scaled >= 2147483647.0 ? INT32_MAX :
                    scaled <= -2147483648.0 ? INT32_MIN : int32_t(scaled));
            }
            return result;
        };
#if defined(PS2_RUMBLE_NEON)
        const auto integer = [&](const Vec &v, double scale, unsigned mask) PS2_VU_INLINE -> Vec {
            Vec fast;
            if (!referenceArithmetic && rumble_neon::integer(v, scale, mask, fast)) return fast;
            return integerScalar(v, scale, mask);
        };
#else
        const auto &integer = integerScalar;
#endif
        const auto project = [&] {
            const float den = number(vf[25][3]);
            if (den == 0) { valid = false; return 0u; }
            return bits(1.0f / den);
        };
        const Vec header = quad(entry.top);
        const uint32_t groups = header[0] & 65535, prefix = header[1] & 65535;
        if (!groups || groups > 32 || prefix >= 224 || entry.top + 224 + prefix >= 1024) return false;
        uint32_t vertices = 0;
#if defined(PS2_RUMBLE_NEON)
        float32x4_t turnView[4], turnNormal[3], turnLight[4];
        const float32x4_t tint = rumble_neon::row(vf[21]);
        bool quick = !referenceArithmetic;
        {
            uint32x4_t okay = rumble_neon::inside(tint);
            for (unsigned i = 0; i < 4; ++i)
            {
                okay = vandq_u32(okay, rumble_neon::inside(turnView[i] = rumble_neon::row(vf[1 + i])));
                okay = vandq_u32(okay, rumble_neon::inside(turnLight[i] = rumble_neon::row(vf[13 + i])));
                if (i < 3) okay = vandq_u32(okay, rumble_neon::inside(turnNormal[i] = rumble_neon::row(vf[9 + i])));
            }
            quick = quick && vminvq_u32(okay);
        }
#endif
        vi[4] = vi[5] = entry.top + 224; vi[6] = entry.top + 1;
        vi[12] = prefix; vi[13] = groups;
        for (uint32_t i = 0; i < prefix; ++i) {
            vf[29] = quad(vi[6]++); store(vi[4]++, vf[29]); --vi[12];
        }
        for (uint32_t group = 0; group < groups; ++group) {
            const uint32_t cursor = vi[6];
            const Vec groupHeader = quad(cursor);
            const uint32_t count = groupHeader[0] & 32767;
            if (!count || count > 128 || cursor + 1 + 3 * count > entry.top + 224 ||
                vi[4] + 1 + 3 * count > 1024) return false;
            vertices += count; vi[12] = count; vi[11] = 32767;
            vf[31] = quad(cursor + 1); vf[18] = groupHeader; ++vi[6];
            vi[3] = vi[6] + count; vi[2] = vi[3] + count;
            vf[29] = quad(vi[3]++);
            vf[23] = limit(normal(vf[31]), 0.0f, true);
            vf[25] = transform(vf[29], 1);
            ++vi[6]; vf[31] = quad(vi[6]++);
            store(vi[4]++, vf[18]); vi[9] = 1; --vi[13];
            vf[22] = transform(vf[23], 13); q = project();
            for (uint32_t vertex = 0; vertex < count; ++vertex) {
#if defined(PS2_RUMBLE_NEON)
                if (const uint32_t stop = count - uint32_t(group + 1 == groups); quick && (sticky & 3u) == 3u && vertex < stop)
                {
                    using namespace rumble_neon;
                    float32x4_t light = row(vf[22]), seen = row(vf[25]), facing = row(vf[31]);
                    float depth = std::bit_cast<float>(q);
                    const uint32_t from = vertex;
                    do
                    {
                        const float32x4_t at = rumble_neon::quad(out.data, vi[3]), tex = rumble_neon::quad(out.data, vi[2]);
                        const float32x4_t shade = above0(spin(turnNormal, facing));
                        uint32x4_t okay = vandq_u32(inside(light), inside(vsetq_lane_f32(depth, seen, 3)));
                        okay = vandq_u32(okay, vandq_u32(inside3(facing), inside3(at)));
                        okay = vandq_u32(okay, vandq_u32(inside3(tex), inside3(shade)));
                        if (!vminvq_u32(okay)) break;
                        const uint32_t drawn = word(out.data, uint32_t(vi[6] - 2) * 4 + 2) & 1u;
                        Vec a, b, c;
                        keep(a, vsetq_lane_f32(vgetq_lane_f32(tex, 3), vmulq_n_f32(tex, depth), 3));
                        vst1q_u32(b.data(), vreinterpretq_u32_s32(vcvtq_s32_f32(below255(vmulq_f32(light, tint)))));
                        vst1q_u32(c.data(), vreinterpretq_u32_s32(vsetq_lane_s32(int32_t(drawn) - 1, vcvtq_n_s32_f32(vmulq_n_f32(seen, depth), 4), 3)));
                        clipUndo.write(out.data, uint32_t(vi[4]), a.data());
                        clipUndo.write(out.data, uint32_t(vi[4]) + 1, b.data());
                        clipUndo.write(out.data, uint32_t(vi[4]) + 2, c.data());
                        seen = place(turnView, turnView[3], at); light = place(turnLight, turnLight[3], shade);
                        depth = 1.0f / vgetq_lane_f32(seen, 3);
                        facing = rumble_neon::quad(out.data, vi[6]);
                        ++vi[2]; ++vi[3]; ++vi[6]; vi[4] += 3; --vi[12];
                    } while (++vertex < stop);
                    keep(vf[22], light); keep(vf[25], seen); keep(vf[31], facing); q = std::bit_cast<uint32_t>(depth);
                    fastVertices[0] += vertex - from;
                    if (vertex == count) break;
                }
                ++rumble_neon::slowVertices[0];
#endif
                vi[10] = int16_t(quad(vi[6] - 2)[2] & 65535);
                vf[23] = normal(vf[31]); vf[29] = quad(vi[3]++);
                vf[22] = arithmetic(vf[22], vf[21], nullptr);
                vf[30] = quad(vi[2]++);
                vi[10] = (vi[10] & vi[9]) - 1;
                put(vf[26], arithmetic(vf[25], broadcast(q), nullptr, 14), 14);
                vf[31] = quad(vi[6]++);
                vf[26][3] = uint32_t(vi[10]);
                vf[22] = limit(vf[22], 255.0f, false);
                put(vf[30], arithmetic(vf[30], broadcast(q), nullptr, 14), 14);
                vf[23] = limit(vf[23], 0.0f, true);
                vf[26] = integer(vf[26], 16.0, 14);
                vf[22] = integer(vf[22], 1.0, 15);
                vi[4] += 3; --vi[12];
                store(vi[4] - 3, vf[30]); store(vi[4] - 2, vf[22]); store(vi[4] - 1, vf[26]);
                vf[25] = transform(vf[29], 1);
                // Intermediate current/MAC flags are never read. The last
                // transform supplies the exit flags; sticky flags accumulate.
                vf[22] = transform(vf[23], 13, group + 1 == groups && vertex + 1 == count); q = project();
                if (!valid) return false;
            }
            vi[6] = vi[2];
        }
        out.packetStart = vi[5]; uint32_t cursor = out.packetStart;
        for (;;) {
            if (cursor >= 1024) return false;
            uint64_t tag; std::memcpy(&tag, out.data + cursor * 16, 8);
            const uint32_t count = tag & 32767, format = (tag >> 58) & 3;
            const uint32_t regs = ((tag >> 60) & 15) ? uint32_t((tag >> 60) & 15) : 16;
            if (format == 3) return false;
            cursor += 1 + (format == 0 ? count * regs : format == 1 ? (count * regs + 1) / 2 : count);
            if (cursor > 1024) return false;
            if (tag & 32768) break;
        }
        out.packetQwords = cursor - out.packetStart;
        out.kickCycles = 7 + 20 * groups + 5 * prefix + 18 * vertices;
        out.totalCycles = std::max(out.kickCycles + 5, out.kickCycles + 2 * out.packetQwords - 1);
        std::memcpy(out.state.vf, vf.data(), sizeof(entry.vf));
        std::memcpy(out.state.acc, acc.data(), sizeof(entry.acc));
        out.state.q = std::bit_cast<float>(q); out.state.i = 255.0f;
        out.state.mac = mac; out.state.status = (entry.status & 0xfc0) | current | (sticky << 6);
        out.state.pc = 0x400; out.state.cycles = entry.cycles + out.totalCycles;
        out.state.ebit = out.state.haltAfterDelaySlot = out.state.branchPending = false;
        out.state.branchTarget = 0x3f0; out.state.branchDelay = 0;
        return valid;
    }

    bool buildPolygonBoundary(const uint8_t *data, const VU1State &entry, ClipPacket &out)
    {
        if (!data || entry.pc != 0x1c68 || entry.ebit || entry.haltAfterDelaySlot || entry.dBitEnabled ||
            entry.tBitEnabled || entry.stoppedByD || entry.stoppedByT || entry.branchPending ||
            entry.vi[15] != 0x1608 / 8 || entry.vi[11] < 1 || entry.vi[11] > 8) return false;
        const int32_t planeMask = entry.vi[9];
        if (planeMask != 0x41 && planeMask != 0x82 && planeMask != 0x104 && planeMask != 0x208 && planeMask != 0x820) return false;
        Rounding rounding;
        if (!rounding.valid) return false;
        using Vec = PolygonVector;
        std::array<Vec,32> vf;
        Vec acc;
        std::memcpy(vf.data(),entry.vf,sizeof(entry.vf));
        std::memcpy(acc.data(),entry.acc,sizeof(entry.acc));
        if (vf[0] != Vec{0,0,0,0x3f800000}) return false;
        out.state=entry;out.data=const_cast<uint8_t *>(data);
        out.kickCycles=out.totalCycles=out.packetStart=out.packetQwords=out.kickPc=0;
        auto &vi=out.state.vi;
        uint32_t q=std::bit_cast<uint32_t>(entry.q),clip=entry.clip,sticky=0,current=0,mac=0;
        bool valid=true,divided=false;
        const auto number=[&](uint32_t raw) -> double {
            float value=std::bit_cast<float>(raw);
            if (!operand(value)) {valid=false;return 0;}
            return value;
        };
        const auto bits=[&](double value) {
            float result=0;if (!rounded(value,result)) valid=false;
            return std::bit_cast<uint32_t>(result);
        };
        enum class Op { Multiply, Add, Subtract };
        const auto arithmetic=[&](const Vec &left,const Vec &right,Op op=Op::Multiply,const Vec *base=nullptr,unsigned mask=15) {
#if defined(PS2_RUMBLE_NEON)
            if (Vec fast; rumble_neon::flagged(left, right, op == Op::Multiply ? base : nullptr, mask, op == Op::Subtract, op == Op::Multiply, fast, current, sticky, mac)) return fast;
#endif
            Vec result=left;current=mac=0;
            for (unsigned c=0;c<4;++c) if (mask & (8u>>c))
            {
                const double a=number(left[c]),b=number(right[c]);
                double exact;double value;
                if (op==Op::Add) {exact=static_cast<double>(a)+b;value=a+b;}
                else if (op==Op::Subtract) {exact=static_cast<double>(a)-b;value=a-b;}
                else if (base) {
                    const double product=a*b;sticky|=flags(static_cast<double>(a)*b);
                    const double addend=number((*base)[c]);
                    exact=static_cast<double>(addend)+static_cast<double>(a)*b;
                    value=addend+number(bits(product));
                }
                else {exact=static_cast<double>(a)*b;value=a*b;}
                const uint32_t f=flags(exact);current|=f;sticky|=f;
                for (unsigned bit = 0; bit < 4; ++bit) if (f & (1u << bit)) mac |= (8u >> c) << (4 * bit);
                result[c]=(f&5u) ? ((f&2u)<<30) : bits(value);
            }
            return result;
        };
        const auto broadcast=[](uint32_t word) {return Vec{word,word,word,word};};
        const auto move=[&](const Vec &value) {return arithmetic(value,broadcast(vf[0][0]),Op::Add);};
        const auto transform=[&](const Vec &position) {
            acc=arithmetic(vf[12],broadcast(vf[0][3]));
            for (unsigned axis:{2u,1u}) acc=arithmetic(vf[9+axis],broadcast(position[axis]),Op::Multiply,&acc);
            return arithmetic(vf[9],broadcast(position[0]),Op::Multiply,&acc);
        };
        const auto pushClip=[&](const Vec &value) {
            const uint32_t w=value[3];
            const int32_t limit=(w&0x7f800000u) ? int32_t(w&0x7fffffffu) : 0x7fffff;
            uint32_t f=0;
            for (unsigned c=0;c<3;++c) for (unsigned negative=0;negative<2;++negative)
                if (std::bit_cast<int32_t>(value[c]^(negative<<31))>limit) f|=1u<<(2*c+negative);
            clip=((clip<<6)|f)&0xffffff;
        };
        const auto quad=[&](int32_t index) {
            Vec value{};
            if (index<0 || index>=1024) valid=false;
            else std::memcpy(value.data(),out.data+index*16,16);
            return value;
        };
        const auto store=[&](int32_t index,const Vec &value) {
            if (index<0 || index>=1024) valid=false;
            else clipUndo.write(out.data, uint32_t(index), value.data());
        };
        const auto writeWord=[&](int32_t index,unsigned lane,int32_t value) {
            auto row=quad(index);row[lane]=uint32_t(value)&65535;store(index,row);
        };
        const auto readVi=[&](int32_t index,unsigned lane) {return int32_t(int16_t(quad(index)[lane]&65535));};
        // Avoid signed address overflow before the guarded individual accesses.
        if (vi[12]<0 || vi[12]>1000 || vi[13]<0 || vi[13]>994 || vi[14]<0 || vi[14]>1021) return false;
        for (unsigned j=0;j<3;++j) vf[14+j]=quad(vi[14]+j);
        vi[14]=63;vf[19]=quad(vi[13]+2);vf[30]=quad(vi[13]+5);
        vf[17]=transform(vf[16]);vi[10]=0;
        writeWord(120,0,vi[12]);writeWord(120,1,vi[13]);
        vf[13]=transform(vf[19]);pushClip(vf[17]);
        uint32_t cycles=14;
        const int32_t count=vi[11];
        for (int32_t index=0;index<count;++index)
        {
            pushClip(vf[13]);
            vf[19]=quad(vi[13]+2);vf[18]=quad(vi[13]+1);vf[17]=quad(vi[13]);
            vf[13]=transform(vf[30]);--vi[11];
            vi[1]=clip&0xfff;vi[8]=vi[1]&vi[9];vi[1]=vi[10]-8;vi[13]+=3;
            bool appendCurrent=false;uint32_t cost;
            if (vi[8]==vi[9]) cost=12;
            else if (!vi[8]) {appendCurrent=vi[1]<0;cost=appendCurrent ? 20 : 16;}
            else
            {
                vf[31]=arithmetic(vf[19],vf[16],Op::Subtract);
                vf[26]=arithmetic(vf[21],vf[16],Op::Subtract);
                vf[28]=arithmetic(vf[18],vf[15],Op::Subtract);
                vf[27]=arithmetic(vf[17],vf[14],Op::Subtract);
                vf[23]=arithmetic(vf[31],vf[20]);vf[29]=arithmetic(vf[26],vf[20]);
                for (unsigned axis:{1u,2u}) {
                    vf[23]=arithmetic(vf[23],broadcast(vf[23][axis]),Op::Add,nullptr,8);
                    vf[29]=arithmetic(vf[29],broadcast(vf[29][axis]),Op::Add,nullptr,8);
                }
                const double denominator=number(vf[23][0]);
                if (denominator==0) return false;
                q=bits(number(vf[29][0])/denominator);divided=true;
                if (vi[1]>=0) cost=34;
                else
                {
                    acc=move(vf[14]);vf[27]=arithmetic(vf[27],broadcast(q),Op::Multiply,&acc);vi[1]=vi[10]-7;
                    acc=move(vf[15]);vi[8]&=vi[14];vf[28]=arithmetic(vf[28],broadcast(q),Op::Multiply,&acc);
                    acc=move(vf[16]);++vi[10];vf[31]=arithmetic(vf[31],broadcast(q),Op::Multiply,&acc);
                    for (unsigned reg:{27u,28u,31u}) store(vi[12]++,vf[reg]);
                    appendCurrent=vi[8]<=0 && vi[1]<0;cost=vi[8]>0 ? 49 : appendCurrent ? 55 : 51;
                }
            }
            if (appendCurrent) {for (unsigned reg:{17u,18u,19u}) store(vi[12]++,vf[reg]);++vi[10];}
            vf[16]=move(vf[19]);vf[30]=quad(vi[13]+5);vf[15]=move(vf[18]);vf[14]=move(vf[17]);
            cycles+=cost;
        }
        vi[14]=vi[12]-3;vi[12]=readVi(120,1);vi[13]=readVi(120,0);vi[11]=vi[10];vi[15]=readVi(121,3);
        cycles+=9;
        std::memcpy(out.state.vf,vf.data(),sizeof(entry.vf));std::memcpy(out.state.acc,acc.data(),sizeof(entry.acc));
        out.state.q=std::bit_cast<float>(q);out.state.mac=mac;out.state.clip=clip;
        out.state.status=(entry.status & (divided ? 0xfc0u : 0xff0u))|current|(sticky<<6);
        out.state.pc=0x1618;out.state.cycles=entry.cycles+cycles;
        out.state.ebit=out.state.haltAfterDelaySlot=out.state.branchPending=false;
        out.state.branchTarget=0x1608;out.state.branchDelay=0;out.totalCycles=cycles;
        return valid;
    }

    bool buildClippedPolygon(const Polygon &input, const std::array<PolygonVector, 4> &matrix,
        uint32_t planeMask, const PolygonVector &normal, const PolygonVector &planePoint, Polygon &out)
    {
        if (!input.count || input.count > 8 || (planeMask != 0x41 && planeMask != 0x82 &&
            planeMask != 0x104 && planeMask != 0x208 && planeMask != 0x820)) return false;
        Rounding rounding;
        if (!rounding.valid) return false;
        bool valid = true;
        const auto number = [&](uint32_t raw) -> double {
            float value = std::bit_cast<float>(raw);
            if (!operand(value)) { valid = false; return 0.0f; }
            return double(value);
        };
        const auto bits = [&](double value) {
            float result = 0;
            if (!rounded(value, result)) valid = false;
            return std::bit_cast<uint32_t>(result);
        };
        const auto difference = [&](const PolygonVector &a, const PolygonVector &b) {
            PolygonVector result;
            for (unsigned c = 0; c < 4; ++c) result[c] = bits(number(a[c]) - number(b[c]));
            return result;
        };
        const auto outside = [&](const PolygonVector &position) {
            PolygonVector projected;
            for (unsigned c = 0; c < 4; ++c) projected[c] = bits(number(matrix[3][c]));
            for (int axis = 2; axis >= 0; --axis)
                for (unsigned c = 0; c < 4; ++c)
                    projected[c] = bits(number(projected[c]) + number(bits(number(matrix[axis][c]) * number(position[axis]))));
            const unsigned bit = std::countr_zero(planeMask & 63u);
            const uint32_t w = projected[3];
            const int32_t limit = (w & 0x7f800000u) ? int32_t(w & 0x7fffffffu) : 0x7fffff;
            return std::bit_cast<int32_t>(projected[bit / 2] ^ ((bit & 1u) << 31)) > limit;
        };
        const auto dotPlane = [&](const PolygonVector &delta) {
            std::array<uint32_t, 3> product;
            for (unsigned c = 0; c < 3; ++c) product[c] = bits(number(delta[c]) * number(normal[c]));
            return bits(number(bits(number(product[0]) + number(product[1]))) + number(product[2]));
        };
        Polygon result;
        PolygonVertex previous = input.vertices[input.count - 1];
        bool previousOutside = outside(previous[2]);
        for (unsigned i = 0; i < input.count; ++i)
        {
            const auto &current = input.vertices[i];
            const bool currentOutside = outside(current[2]);
            if (!(previousOutside && currentOutside))
            {
                if (previousOutside != currentOutside)
                {
                    PolygonVertex delta;
                    for (unsigned attribute = 0; attribute < 3; ++attribute)
                        delta[attribute] = difference(current[attribute], previous[attribute]);
                    const double denominator = number(dotPlane(delta[2]));
                    if (denominator == 0) return false;
                    const uint32_t amount = bits(number(dotPlane(difference(planePoint, previous[2]))) / denominator);
                    if (result.count < 8)
                    {
                        auto &intersection = result.vertices[result.count++];
                        for (unsigned attribute = 0; attribute < 3; ++attribute)
                            for (unsigned c = 0; c < 4; ++c)
                            {
                                const uint32_t base = bits(number(previous[attribute][c]) + 0.0);
                                const uint32_t product = bits(number(delta[attribute][c]) * number(amount));
                                intersection[attribute][c] = bits(number(base) + number(product));
                            }
                    }
                }
                if (!currentOutside && result.count < 8) result.vertices[result.count++] = current;
            }
            // The original helper advances attributes using ADDx VF0.x,
            // including operand normalization and signed-zero addition.
            for (unsigned attribute = 0; attribute < 3; ++attribute)
                for (unsigned c = 0; c < 4; ++c)
                    previous[attribute][c] = bits(number(current[attribute][c]) + 0.0);
            previousOutside = currentOutside;
        }
        if (!valid) return false;
        out = result;
        return true;
    }

    bool buildClipPacket(const uint8_t *data, const VU1State &entry, ClipPacket &out, bool referenceFlags, ClipTransfers *transfers)
    {
        clipBuildRejectLine=0;
        const auto reject = [](uint32_t line) { clipBuildRejectLine=line; return false; };
        if (transfers) transfers->count=transfers->size=0;
        if (!data || entry.pc != 0x1618 || entry.top < 128 || entry.top >= 1024 || entry.ebit || entry.haltAfterDelaySlot ||
            entry.dBitEnabled || entry.tBitEnabled || entry.stoppedByD || entry.stoppedByT || entry.branchPending)
            return reject(__LINE__);
        Rounding rounding;
        if (!rounding.valid) return reject(__LINE__);
        using Vec = std::array<uint32_t, 4>;
        std::array<Vec, 32> vf;
        Vec acc;
        std::memcpy(vf.data(), entry.vf, sizeof(entry.vf));
        std::memcpy(acc.data(), entry.acc, sizeof(entry.acc));
        if (vf[0] != Vec{0, 0, 0, 0x3f800000}) return reject(__LINE__);
        out.state = entry;
        out.data = const_cast<uint8_t *>(data);
        auto &vi = out.state.vi;
        uint32_t q = std::bit_cast<uint32_t>(entry.q), clip = entry.clip;
        uint32_t sticky = referenceFlags ? 0u : 3u, current = 0, mac = 0;
        bool valid = true;
        const auto number = [&](uint32_t bits) {
            float value = std::bit_cast<float>(bits);
            if (!operand(value)) { valid = false; return 0.0f; }
            return value;
        };
        const auto bits = [&](double value) {
            float result = 0;
            if (!rounded(value, result)) valid = false;
            return std::bit_cast<uint32_t>(result);
        };
        // This routine never reads transient FMAC/current-status results.
        // Every accepted exit executes the final move(vf[22]), which supplies
        // final MAC/current flags. Preserve all intermediate sticky flags.
        const auto boundedOperand = [](float value) {
            const uint32_t magnitude = std::bit_cast<uint32_t>(value) & 0x7fffffffu;
            return !magnitude || (magnitude >= 0x2f800000u && magnitude <= 0x4f800000u); // 2^-32 .. 2^32.
        };
        const auto multiply = [&](float a, float b, float addend, bool hasBase) {
            const double productExact = static_cast<double>(a) * b;
            const float product = a * b;
            const double exact = hasBase ? static_cast<double>(addend) + productExact : productExact;
            const uint32_t productFlags = flags(productExact);
            if (hasBase && (productFlags & 12u)) valid = false;
            const float value = hasBase ? addend + product : product;
            const uint32_t f = hasBase ? flags(exact) : productFlags;
            if (hasBase) sticky |= productFlags;
            sticky |= f;
            return (f & 5) ? ((f & 2u) << 30) : bits(value);
        };
        const auto multiplyBounded = [&](float a, float b, float addend) {
            // A bounded matrix/vector has products on a 2^-110 grid and
            // magnitude <=2^64. Three additions plus translation stay below
            // 2^66, with every nonzero exact/rounded result above FLT_MIN.
            // Only sign/zero flags are possible. Keep separate product and
            // sum rounding and exact-sum flags (not a fused multiply-add).
            const double productExact = double(a) * double(b);
            const float product = a * b;
            const double exact = double(addend) + productExact;
            const float value = addend + product;
            const uint32_t productBits = std::bit_cast<uint32_t>(product);
            const uint64_t raw = std::bit_cast<uint64_t>(exact);
            const uint32_t f = (uint32_t(raw >> 62) & 2u) | uint32_t((raw << 1) == 0);
            sticky |= ((productBits >> 30) & 2u) | uint32_t((productBits << 1) == 0) | f;
            return (f & 1u) ? ((f & 2u) << 30) : std::bit_cast<uint32_t>(value);
        };
        const auto arithmeticScalar = [&](const Vec &left, const Vec &right, const Vec *base, unsigned mask = 15) {
            Vec result = left;
            // Bounded projection/texture MUL has only normal-or-zero inputs
            // and products in [2^-64, 2^64]. After sign/zero become sticky,
            // neither operand normalization nor flag recomputation can change
            // the result. Check only active lanes; preserve masked-off bits.
            // Rounding still controls each float multiply and its signed zero.
            if (!referenceFlags && !base && (sticky & 3u) == 3u)
            {
                bool bounded = true;
                for (unsigned c = 0; c < 4; ++c) if (mask & (8u >> c))
                    bounded &= boundedOperand(std::bit_cast<float>(left[c])) &&
                               boundedOperand(std::bit_cast<float>(right[c]));
                if (bounded)
                {
                    for (unsigned c = 0; c < 4; ++c) if (mask & (8u >> c))
                        result[c] = std::bit_cast<uint32_t>(std::bit_cast<float>(left[c]) * std::bit_cast<float>(right[c]));
                    return result;
                }
            }
            for (unsigned c = 0; c < 4; ++c) if (mask & (8u >> c))
            {
                const float a = number(left[c]), b = number(right[c]);
                const float addend = base ? number((*base)[c]) : 0.0f;
                // Keep exceptional/intermediate-underflow arithmetic on the
                // interpreter until separately validated. Do not flush it early.
                result[c] = multiply(a, b, addend, base != nullptr);
            }
            return result;
        };
#if defined(PS2_RUMBLE_NEON)
        const auto arithmetic = [&](const Vec &l, const Vec &r, const Vec *base, unsigned mask = 15) PS2_VU_INLINE -> Vec {
            Vec fast;
            if (!referenceFlags && (sticky & 3u) == 3u && rumble_neon::fmac(l, r, base, mask, false, fast)) return fast;
            return arithmeticScalar(l, r, base, mask);
        };
#else
        const auto &arithmetic = arithmeticScalar;
#endif
        const auto broadcast = [](uint32_t value) { return Vec{value, value, value, value}; };
        const auto move = [&](const Vec &source, bool finalFlags = false, bool normalizeLookahead = false) {
            Vec result;
            if (referenceFlags || finalFlags) current = mac = 0;
            for (unsigned c = 0; c < 4; ++c)
            {
                float input=std::bit_cast<float>(source[c]);
                // The penultimate lookahead can contain packed 0xffffffff.
                // VU manual p26: exponent255 is finite on VU, not IEEE NaN.
                // This ADD-to-zero follows the existing runtime's operand
                // normalization. Intermediate VF23 values are overwritten;
                // final values/flags are compared too. Hardware exponent255's
                // wider finite range remains a separate runtime fidelity issue;
                // this does not claim that clamping is hardware-exact.
                if (!operand(input,normalizeLookahead)) valid=false;
                const float value=input + number(vf[0][0]);
                if (referenceFlags)
                {
                    const uint32_t f = flags(value);
                    current |= f; sticky |= f;
                    for (unsigned bit = 0; bit < 4; ++bit) if (f & (1u << bit)) mac |= (8u >> c) << (4 * bit);
                    result[c] = bits(value);
                }
                else
                {
                    // Only the final move's current/MAC flags escape this
                    // routine. Every normalized float + zero is finite and
                    // normal or zero, so intermediate moves can only add
                    // sticky sign/zero. Keep the addition for signed zero.
                    const uint32_t raw = std::bit_cast<uint32_t>(value);
                    if (finalFlags || (sticky & 3u) != 3u)
                    {
                        const uint32_t f = ((raw >> 30) & 2u) | uint32_t((raw << 1) == 0);
                        sticky |= f;
                        if (finalFlags)
                        {
                            current |= f;
                            mac |= (f & 1u ? 8u >> c : 0u) | (f & 2u ? (8u >> c) << 4 : 0u);
                        }
                    }
                    result[c] = raw;
                }
            }
            return result;
        };
        struct PreparedMatrix
        {
            std::array<std::array<float, 4>, 3> coefficients{};
            Vec translation{};
            bool ready = false;
            bool bounded = true;
        };
        std::array<PreparedMatrix, 3> matrices{};
        const auto transform = [&](const Vec &position, unsigned first) {
            // VF1..VF12 are constant throughout this microprogram. Prepare
            // only matrices actually used, so an unused exceptional matrix
            // cannot reject an otherwise supported packet. Translation FMAC
            // sticky flags are idempotent; its transient flags are not read.
            auto &matrix = matrices[(first - 1) / 4];
            if (!matrix.ready)
            {
                for (unsigned axis = 0; axis < 3; ++axis)
                    for (unsigned c = 0; c < 4; ++c)
                    {
                        matrix.coefficients[axis][c] = number(vf[first + axis][c]);
                        matrix.bounded &= boundedOperand(matrix.coefficients[axis][c]);
                    }
                matrix.translation = arithmetic(vf[first + 3], broadcast(vf[0][3]), nullptr);
                for (uint32_t lane : matrix.translation) matrix.bounded &= boundedOperand(std::bit_cast<float>(lane));
                matrix.ready = true;
            }
            acc = matrix.translation;
            const std::array<float, 3> scalar{number(position[0]), number(position[1]), number(position[2])};
            const auto evaluate = [&](auto &&madd) {
                for (int axis = 2; axis >= 1; --axis)
                    for (unsigned c = 0; c < 4; ++c)
                        acc[c] = madd(matrix.coefficients[axis][c], scalar[axis], std::bit_cast<float>(acc[c]));
                Vec result;
                for (unsigned c = 0; c < 4; ++c)
                    result[c] = madd(matrix.coefficients[0][c], scalar[0], std::bit_cast<float>(acc[c]));
                return result; // ACC retains the penultimate FMAC result.
            };
            if (matrix.bounded && boundedOperand(scalar[0]) && boundedOperand(scalar[1]) && boundedOperand(scalar[2]))
            {
                // This bounded domain can only accumulate sign/zero flags.
                // Once both are set, repeating their exact-result calculation
                // cannot change sticky status. Transient flags are not read.
                // Nonzero results cannot underflow here; exact cancellation
                // has the same signed zero after separate product/sum rounding.
                if (!referenceFlags && (sticky & 3u) == 3u)
                {
#if defined(PS2_RUMBLE_SSE_TRANSFORM)
                    const auto packed = saturatedTransformSSE(matrix.coefficients[0].data(),
                        matrix.coefficients[1].data(), matrix.coefficients[2].data(),
                        matrix.translation.data(), scalar.data(), acc.data());
                    Vec result;
                    std::memcpy(result.data(), &packed, sizeof(packed));
                    return result;
#else
                    return evaluate([](float a, float b, float addend) {
                        const float product = a * b;
                        const float value = addend + product;
                        return std::bit_cast<uint32_t>(value);
                    });
#endif
                }
                return evaluate(multiplyBounded);
            }
            return evaluate([&](float a, float b, float addend) { return multiply(a, b, addend, true); });
        };
        const auto pushClip = [&](const Vec &value) {
            const uint32_t w = value[3];
            const int32_t limit = (w & 0x7f800000) ? int32_t(w & 0x7fffffff) : 0x7fffff;
            uint32_t f = 0;
            for (unsigned c = 0; c < 3; ++c)
                for (unsigned negative = 0; negative < 2; ++negative)
                    if (std::bit_cast<int32_t>(value[c] ^ (negative << 31)) > limit) f |= 1u << (2 * c + negative);
            clip = ((clip << 6) | f) & 0xffffff;
        };
        const auto quad = [&](uint32_t index) {
            Vec result{};
            if (index >= 1024) valid = false;
            else std::memcpy(result.data(), out.data + index * 16, 16);
            return result;
        };
        const auto store = [&](uint32_t index, const Vec &value) {
            if (index >= 1024) valid = false;
            else clipUndo.write(out.data, uint32_t(index), value.data());
        };
        const auto storeVi = [&](uint32_t index, unsigned lane, int32_t value) {
            Vec row = quad(index); row[lane] = uint32_t(value) & 65535; store(index, row);
        };
        const auto divide = [&](uint32_t numerator, uint32_t denominator) {
            const float den = number(denominator);
            if (den == 0) { valid = false; return 0u; }
            return bits(number(numerator) / den);
        };
        const auto readVi = [&](uint32_t index,unsigned lane) { return int32_t(int16_t(quad(index)[lane]&65535)); };
        const auto emit = [&](uint32_t start,uint32_t cycle) {
            if (!transfers || transfers->count>=transfers->kicks.size()) {valid=false;return 0u;}
            uint32_t cursor=start;
            for (;;)
            {
                if (cursor>=1024) {valid=false;return 0u;}
                uint64_t tag;std::memcpy(&tag,out.data+cursor*16,8);
                const uint32_t count=tag&32767,format=(tag>>58)&3;
                const uint32_t regs=(tag>>60)&15 ? uint32_t((tag>>60)&15) : 16;
                if (format==3) {valid=false;return 0u;}
                cursor+=1+(format==0 ? count*regs : format==1 ? (count*regs+1)/2 : count);
                if (cursor>1024) {valid=false;return 0u;}
                if (tag&32768) break;
            }
            const uint32_t qwords=cursor-start,bytes=qwords*16;
            if (bytes>transfers->bytes.size()-transfers->size) {valid=false;return 0u;}
            transfers->kicks[transfers->count++]={cycle,start,qwords,transfers->size};
            std::memcpy(transfers->bytes.data()+transfers->size,out.data+start*16,bytes);
            transfers->size+=bytes;
            return qwords;
        };
        const auto polygonPass = [&]() {
            VU1State nested=out.state;
            std::memcpy(nested.vf,vf.data(),sizeof(nested.vf));
            std::memcpy(nested.acc,acc.data(),sizeof(nested.acc));
            nested.q=std::bit_cast<float>(q);nested.pc=0x1c68;nested.mac=mac;nested.clip=clip;
            nested.status=(entry.status&0xfc0)|current|(sticky<<6);
            nested.vi[15]=0x1608/8;
            static thread_local ClipPacket polygon; // local: 16 KB, fully overwritten by the builder.
            if (!buildPolygonBoundary(out.data,nested,polygon)) {valid=false;return 0u;}
            std::memcpy(vf.data(),polygon.state.vf,sizeof(polygon.state.vf));
            std::memcpy(acc.data(),polygon.state.acc,sizeof(polygon.state.acc));
            std::memcpy(vi,polygon.state.vi,sizeof(polygon.state.vi));
            q=std::bit_cast<uint32_t>(polygon.state.q);clip=polygon.state.clip;mac=polygon.state.mac;
            current=polygon.state.status&15;sticky=(polygon.state.status>>6)|(referenceFlags ? 0u : 3u);
            return polygon.totalCycles-3; // No standalone E-bit drain in nested call.
        };
        const auto convert = [&](Vec &value,double scale) {
            for (auto &word:value)
            {
                const double scaled=double(number(word))*scale;
                word=uint32_t(scaled>=2147483647.0 ? INT32_MAX : scaled<=-2147483648.0 ? INT32_MIN : int32_t(scaled));
            }
        };
        const auto splitPolygon = [&](bool badNear,const std::array<Vec,3> &positions,uint32_t helperCycle) {
            vi[13]=24;uint32_t elapsed;
            if (badNear)
            {
                vi[9]=0x820;vf[20]=quad(12);vf[21]=quad(13);
                elapsed=41+polygonPass();vi[4]=15;
            }
            else
            {
                elapsed=50;vi[4]=0;
                for (uint32_t mask:{0x8208u,0x4104u,0x2082u,0x1041u})
                {vi[1]=(clip&mask)!=0;vi[4]=(vi[4]<<1)|vi[1];}
            }
            vi[2]=22;vi[3]=4;vi[9]=0x41;
            for (unsigned plane=0;plane<4;++plane)
            {
                vi[10]=vi[11]-3;vi[1]=vi[9]&vi[4];--vi[3];
                if (vi[10]<0) {elapsed+=4;break;}
                elapsed+=9;vf[20]=quad(vi[2]);
                if (vi[1]) {vf[21]=quad(vi[2]+1);elapsed+=2+polygonPass();}
                if (!valid) return 0u;
                vi[9]*=2;vi[2]-=2;
            }
            vi[12]=vi[13];vi[10]=vi[11]-3;vi[13]=vi[7]+1;elapsed+=6;
            const bool emitted=vi[10]>=0;
            if (emitted)
            {
                if (vi[11]>8) {valid=false;return 0u;}
                elapsed+=18+11*(vi[11]-1);
                vf[29]=quad(vi[12]+2);vi[10]=vi[11]-1;
                vf[26]=transform(vf[29],1);vf[29]=quad(vi[12]+5);
                q=divide(vf[0][3],vf[26][3]);vf[21]=transform(vf[29],1);
                vf[30]=quad(vi[12]+1);vf[29]=quad(vi[12]+8);
                const unsigned count=unsigned(vi[11]);
                for (unsigned vertex=0;vertex+1<count;++vertex)
                {
                    vf[28]=arithmetic(vf[26],broadcast(q),nullptr);vf[31]=quad(vi[12]);
                    const auto texture=arithmetic(vf[30],broadcast(q),nullptr,14);
                    std::copy_n(texture.begin(),3,vf[27].begin());
                    q=divide(vf[0][3],vf[21][3]);vf[26]=vf[21];
                    vf[21]=transform(vf[29],1);vi[12]+=3;--vi[10];
                    convert(vf[31],1);convert(vf[28],16);
                    vf[30]=quad(vi[12]+1);vf[29]=quad(vi[12]+8);
                    for (unsigned reg:{27u,31u,28u}) store(vi[13]++,vf[reg]);
                }
                vf[28]=arithmetic(vf[26],broadcast(q),nullptr);vf[31]=quad(vi[12]);
                const auto texture=arithmetic(vf[30],broadcast(q),nullptr,14);
                std::copy_n(texture.begin(),3,vf[27].begin());
                convert(vf[31],1);convert(vf[28],16);
                for (unsigned reg:{27u,31u,28u}) store(vi[13]++,vf[reg]);
            }
            else elapsed+=13; // Includes VF21 dependency at1AB8 CLIP.
            vi[10]=readVi(119,2);vi[8]=readVi(119,0);vi[9]=readVi(119,1);
            vi[13]=readVi(119,3);vi[4]=readVi(120,2);vi[3]=readVi(120,3);vi[2]=readVi(121,2);
            vf[20]=transform(positions[1],5);vf[21]=transform(positions[2],5);
            q=divide(vf[0][3],vf[24][3]);pushClip(vf[20]);pushClip(vf[21]);
            if (emitted)
            {
                vi[12]=entry.top;vi[1]=readVi(entry.top,1);vi[11]=int16_t(vi[11]|vi[10]);
                storeVi(vi[7],0,vi[11]);storeVi(vi[12],1,0);
                if (vi[1])
                {
                    vi[11]=int16_t(readVi(vi[12]+1,0)|vi[10]);storeVi(vi[13],0,vi[11]);
                    vi[11]=vi[13];vi[13]+=vi[1];elapsed+=28; // Prefix ILW dependency.
                    const auto size=emit(vi[11],helperCycle+elapsed);
                    if (!valid) return 0u;
                    elapsed+=std::max(2u,2*size-1);
                }
                else elapsed+=20;
                vi[12]=69;emit(vi[7],helperCycle+elapsed);
                elapsed+=vi[7]==69 ? 5 : 6;vi[7]=vi[7]==69 ? 94 : 69;
            }
            vi[15]=readVi(121,3);vi[9]=1;
            return elapsed+30;
        };
        const auto header = quad(entry.top);
        const uint32_t groups = header[0] & 65535, prefix = header[1] & 65535;
        if (!groups || groups > 32 || prefix >= 224 || entry.top + 224 + prefix >= 1024) return reject(__LINE__);
        vi[4] = vi[13] = entry.top + 224; vi[5] = groups; vi[7] = 69; vi[9] = 1;
        for (unsigned index = 0; index < prefix; ++index) store(vi[4] + index, quad(entry.top + 1 + index));
        vi[4] += prefix;
        uint32_t cursor = entry.top + 1 + prefix;
        uint32_t kickCycle = 26 + 5 * prefix + 17 * (groups - 1);
        uint32_t iterationCycle=24+5*prefix;
        constexpr uint32_t cost[] = {16, 17, 20, 22, 24, 26, 28, 71};
        constexpr uint32_t masks[] = {0xfdf7df, 0xff7df7, 0xffbefb, 0xffdf7d, 0xffefbe};
        for (unsigned group = 0; group < groups; ++group)
        {
            const Vec sourceHeader = quad(cursor);
            const uint32_t count = sourceHeader[0] & 32767;
            if (count < 2 || count > 128 || cursor + 1 + 3 * count > entry.top + 224 || vi[4] + 1 + 3 * count > 1024) return reject(__LINE__);
            vf[18] = sourceHeader; store(vi[4]++, sourceHeader); --vi[5];
            vi[8] = count; vi[10] = -32768;
            vi[2] = cursor + 1 + count; vi[3] = cursor + 1 + 2 * count;
            vf[24] = transform(quad(cursor + 1), 1); vf[25] = transform(quad(cursor + 1), 5);
            q = divide(vf[0][3], vf[24][3]); pushClip(vf[25]);
            unsigned previous = 7;
            [[maybe_unused]] unsigned batchFrom = 0;
            for (unsigned vertex = 0; vertex < count; ++vertex)
            {
#if defined(PS2_RUMBLE_NEON)
                // local: four vertices at once, the same operations lane by lane as the single vertex below.
                // Any doubt (a value out of bounds, a triangle that needs clipping) leaves it to that code.
                if (!referenceFlags && (sticky & 3u) == 3u && vertex >= batchFrom && vertex + 4 <= (group + 1 < groups ? count : count - 1) &&
                    matrices[0].ready && matrices[0].bounded && matrices[1].ready && matrices[1].bounded)
                {
                    const uint8_t *const at = out.data;
                    const uint32_t texAt = uint32_t(vi[2]), colAt = uint32_t(vi[3]), outAt = uint32_t(vi[4]);
                    const uint32x4_t lowest = vdupq_n_u32(0x2f800000u), reach = vdupq_n_u32(0x20000000u), sign = vdupq_n_u32(0x80000000u);
                    const auto inside = [&](float32x4_t v) PS2_VU_INLINE {
                        const uint32x4_t m = vreinterpretq_u32_f32(vabsq_f32(v));
                        return vorrq_u32(vceqzq_u32(m), vcleq_u32(vsubq_u32(m, lowest), reach));
                    };
                    const float32x4x4_t p = vld4q_f32(reinterpret_cast<const float *>(at + (cursor + vertex + 2) * 16));
                    const auto turn = [&](const PreparedMatrix &m, unsigned k) PS2_VU_INLINE {
                        const float32x4_t z = vmulq_n_f32(p.val[2], m.coefficients[2][k]);
                        float32x4_t t = vaddq_f32(vdupq_n_f32(std::bit_cast<float>(m.translation[k])), z);
                        const float32x4_t y = vmulq_n_f32(p.val[1], m.coefficients[1][k]);
                        t = vaddq_f32(t, y);
                        const float32x4_t x = vmulq_n_f32(p.val[0], m.coefficients[0][k]);
                        return vaddq_f32(t, x);
                    };
                    const float32x4x4_t tex = vld4q_f32(reinterpret_cast<const float *>(at + texAt * 16));
                    const float32x4_t before = vreinterpretq_f32_u32(vld1q_u32(vf[24].data()));
                    float32x4_t next[4], shown[4];
                    uint32x4_t okay = inside(before);
                    for (unsigned k = 0; k < 3; ++k) okay = vandq_u32(okay, vandq_u32(inside(p.val[k]), inside(tex.val[k])));
                    for (unsigned k = 0; k < 4; ++k)
                    {
                        next[k] = turn(matrices[0], k);
                        shown[k] = vextq_f32(vdupq_n_f32(std::bit_cast<float>(vf[24][k])), next[k], 3);
                        okay = vandq_u32(okay, inside(next[k]));
                    }
                    const float32x4_t nextQ = vdivq_f32(vdupq_n_f32(1.0f), next[3]);
                    const float32x4_t qs = vextq_f32(vdupq_n_f32(std::bit_cast<float>(q)), nextQ, 3);
                    okay = vandq_u32(okay, vandq_u32(inside(nextQ), inside(qs)));
                    unsigned refused = vminvq_u32(okay) ? 4 : 3; // first vertex this batch cannot do
                    if (refused == 4) [[likely]]
                    {
                        float32x4_t boxed[4];
                        for (unsigned k = 0; k < 4; ++k) boxed[k] = turn(matrices[1], k);
                        const uint32x4_t w = vreinterpretq_u32_f32(boxed[3]);
                        const int32x4_t limit = vreinterpretq_s32_u32(vbslq_u32(vtstq_u32(w, vdupq_n_u32(0x7f800000u)), vbicq_u32(w, sign), vdupq_n_u32(0x7fffffu)));
                        uint32x4_t hits = vdupq_n_u32(0);
                        for (unsigned k = 0; k < 3; ++k)
                        {
                            const uint32x4_t v = vreinterpretq_u32_f32(boxed[k]);
                            hits = vorrq_u32(hits, vandq_u32(vcgtq_s32(vreinterpretq_s32_u32(v), limit), vdupq_n_u32(1u << (2 * k))));
                            hits = vorrq_u32(hits, vandq_u32(vcgtq_s32(vreinterpretq_s32_u32(veorq_u32(v, sign)), limit), vdupq_n_u32(2u << (2 * k))));
                        }
                        uint32_t hit[4]; vst1q_u32(hit, hits);
                        uint32_t newClip = clip, duration = 0, hidden = 0;
                        unsigned path = 1, came = previous; int32_t visible = 0, clipped = 0;
                        for (unsigned i = 0; i < 4; ++i)
                        {
                            uint32_t z; std::memcpy(&z, at + (colAt + i) * 16 + 8, 4);
                            visible = int32_t(z & 65535u) & vi[9];
                            clipped = (newClip & 0x3ffff) != 0; path = visible ? 1 : 0;
                            if (visible && clipped)
                            {
                                unsigned plane = 0;
                                while (plane < 5 && (newClip | masks[plane]) != 0xffffff) ++plane;
                                path = 2 + plane;
                                if (plane < 4) clipped = (newClip | masks[plane + 1]) == 0xffffff;
                                else if (plane == 4) clipped = 1;
                            }
                            if (path == 7) { refused = i; break; }
                            hidden |= uint32_t(path != 1) << i;
                            duration += cost[path] - unsigned(came == 7); came = path;
                            newClip = ((newClip << 6) | hit[i]) & 0xffffff;
                        }
                        if (refused == 4) [[likely]]
                        {
                            uint32x4x4_t uv, xyz;
                            for (unsigned k = 0; k < 4; ++k) xyz.val[k] = vreinterpretq_u32_s32(vcvtq_n_s32_f32(vmulq_f32(shown[k], qs), 4));
                            for (unsigned k = 0; k < 3; ++k) uv.val[k] = vreinterpretq_u32_f32(vmulq_f32(tex.val[k], qs));
                            uv.val[3] = vreinterpretq_u32_f32(tex.val[3]);
                            uint32_t a[16], e[16], last[4], tail[16], box[16];
                            vst4q_u32(a, uv); vst4q_u32(e, xyz);
                            std::memcpy(last, e + 12, 16);
                            for (unsigned i = 0; i < 4; ++i)
                            {
                                if (hidden >> i & 1) e[i * 4 + 3] = uint32_t(vi[10]) & 65535u;
                                uint32_t colour[4]; std::memcpy(colour, at + (colAt + i) * 16, 16);
                                clipUndo.write(out.data, outAt + 3 * i, a + i * 4);
                                clipUndo.write(out.data, outAt + 3 * i + 1, colour);
                                clipUndo.write(out.data, outAt + 3 * i + 2, e + i * 4);
                            }
                            for (unsigned k = 0; k < 4; ++k) { tail[k] = vgetq_lane_u32(vreinterpretq_u32_f32(next[k]), 3); box[k] = vgetq_lane_u32(vreinterpretq_u32_f32(boxed[k]), 3); }
                            std::memcpy(vf[31].data(), at + (colAt + 3) * 16, 16);
                            std::memcpy(vf[30].data(), a + 12, 16);
                            std::memcpy(vf[26].data(), last, 16);
                            std::memcpy(vf[27].data(), tail, 16);
                            std::memcpy(vf[25].data(), box, 16);
                            for (unsigned k = 0; k < 4; ++k) vf[24][k] = std::bit_cast<uint32_t>(std::bit_cast<float>(tail[k]) + 0.0f);
                            const uint32x4_t ahead = vreinterpretq_u32_u8(vld1q_u8(at + (cursor + vertex + 6) * 16));
                            vst1q_u32(vf[22].data(), ahead);
                            uint32x4_t magnitude = vminq_u32(vbicq_u32(ahead, sign), vdupq_n_u32(0x7f7fffffu));
                            magnitude = vandq_u32(magnitude, vcgeq_u32(magnitude, vdupq_n_u32(0x00800000u)));
                            vst1q_u32(vf[23].data(), vreinterpretq_u32_f32(vaddq_f32(vreinterpretq_f32_u32(vbslq_u32(sign, ahead, magnitude)), vdupq_n_f32(0.0f))));
                            q = std::bit_cast<uint32_t>(vgetq_lane_f32(nextQ, 3));
                            clip = newClip; previous = path;
                            vi[12] = visible; vi[1] = clipped; vi[8] -= 4; vi[3] += 4; vi[2] += 4; vi[4] += 12;
                            kickCycle += duration; iterationCycle += duration;
                            rumble_neon::fastVertices[3] += 4; vertex += 3;
                            continue;
                        }
                    }
                    batchFrom = vertex + refused + 1;
                }
                // local: the common vertex as straight NEON. Only where the code below is already
                // proven flag-neutral (sticky S/Z saturated, all values within [2^-32, 2^32]);
                // the packet's last vertex and triangles that need clipping stay on that code.
                if (!referenceFlags && (sticky & 3u) == 3u && (vertex + 1 < count || group + 1 < groups) &&
                    matrices[0].ready && matrices[0].bounded && matrices[1].ready && matrices[1].bounded)
                {
                    const auto load = [&](uint32_t index) PS2_VU_INLINE { return vreinterpretq_u32_u8(vld1q_u8(out.data + index * 16)); };
                    const uint32x4_t colour = load(vi[3]);
                    const int32_t visible = int32_t(vgetq_lane_u32(colour, 2) & 65535u) & vi[9];
                    int32_t clipped = (clip & 0x3ffff) != 0;
                    unsigned path = visible ? 1 : 0;
                    if (visible && clipped)
                    {
                        unsigned plane = 0;
                        while (plane < 5 && (clip | masks[plane]) != 0xffffff) ++plane;
                        path = 2 + plane;
                        if (plane < 4) clipped = (clip | masks[plane + 1]) == 0xffffff;
                        else if (plane == 4) clipped = 1;
                    }
                    if (path < 7) [[likely]]
                    {
                        const auto inside = [](float32x4_t v) PS2_VU_INLINE {
                            const uint32x4_t m = vreinterpretq_u32_f32(vabsq_f32(v));
                            return vorrq_u32(vceqzq_u32(m), vcleq_u32(vsubq_u32(m, vdupq_n_u32(0x2f800000u)), vdupq_n_u32(0x20000000u)));
                        };
                        const float32x4_t pos = vsetq_lane_f32(0.0f, vreinterpretq_f32_u32(load(cursor + vertex + 2)), 3);
                        const auto turn = [&](const PreparedMatrix &m) PS2_VU_INLINE {
                            float32x4_t t = vreinterpretq_f32_u32(vld1q_u32(m.translation.data()));
                            const float32x4_t z = vmulq_laneq_f32(vld1q_f32(m.coefficients[2].data()), pos, 2);
                            t = vaddq_f32(t, z);
                            const float32x4_t y = vmulq_laneq_f32(vld1q_f32(m.coefficients[1].data()), pos, 1);
                            t = vaddq_f32(t, y);
                            const float32x4_t x = vmulq_laneq_f32(vld1q_f32(m.coefficients[0].data()), pos, 0);
                            return vaddq_f32(t, x);
                        };
                        const float oldQ = std::bit_cast<float>(q);
                        const uint32x4_t rawTexture = load(vi[2]);
                        const float32x4_t texture = vsetq_lane_f32(oldQ, vreinterpretq_f32_u32(rawTexture), 3);
                        const float32x4_t current24 = vreinterpretq_f32_u32(vld1q_u32(vf[24].data()));
                        const float32x4_t next = turn(matrices[0]);
                        const float nextQ = 1.0f / vgetq_lane_f32(next, 3);
                        const uint32x4_t okay = vandq_u32(vandq_u32(inside(pos), inside(texture)),
                            vandq_u32(inside(current24), inside(vsetq_lane_f32(nextQ, next, 3))));
                        const uint32_t nextW = vgetq_lane_u32(inside(next), 3);
                        if (vminvq_u32(okay) && nextW) [[likely]]
                        {
                            const uint32x4_t boxed = vreinterpretq_u32_f32(turn(matrices[1]));
                            const uint32x4_t st = vsetq_lane_u32(vgetq_lane_u32(rawTexture, 3), vreinterpretq_u32_f32(vmulq_n_f32(texture, oldQ)), 3);
                            const uint32x4_t xyz = vreinterpretq_u32_s32(vcvtq_n_s32_f32(vmulq_n_f32(current24, oldQ), 4));
                            vst1q_u32(vf[31].data(), colour);
                            vst1q_u32(vf[30].data(), st);
                            vst1q_u32(vf[26].data(), xyz);
                            vst1q_u32(vf[27].data(), vreinterpretq_u32_f32(next));
                            vst1q_u32(vf[25].data(), boxed);
                            vst1q_u32(vf[24].data(), vreinterpretq_u32_f32(vaddq_f32(next, vdupq_n_f32(0.0f))));
                            const uint32x4_t ahead = load(cursor + vertex + 3), sign = vdupq_n_u32(0x80000000u);
                            vst1q_u32(vf[22].data(), ahead);
                            uint32x4_t magnitude = vminq_u32(vbicq_u32(ahead, sign), vdupq_n_u32(0x7f7fffffu));
                            magnitude = vandq_u32(magnitude, vcgeq_u32(magnitude, vdupq_n_u32(0x00800000u)));
                            vst1q_u32(vf[23].data(), vreinterpretq_u32_f32(vaddq_f32(vreinterpretq_f32_u32(vbslq_u32(sign, ahead, magnitude)), vdupq_n_f32(0.0f))));
                            q = std::bit_cast<uint32_t>(nextQ);
                            Vec last = vf[26];
                            if (path != 1) last[3] = uint32_t(vi[10]) & 65535u;
                            clipUndo.write(out.data, uint32_t(vi[4]), vf[30].data());
                            clipUndo.write(out.data, uint32_t(vi[4]) + 1, vf[31].data());
                            clipUndo.write(out.data, uint32_t(vi[4]) + 2, last.data());
                            const uint32_t w = vgetq_lane_u32(boxed, 3);
                            const int32x4_t limit = vdupq_n_s32((w & 0x7f800000u) ? int32_t(w & 0x7fffffffu) : 0x7fffff);
                            constexpr uint32x4_t above = {1, 4, 16, 0}, below = {2, 8, 32, 0};
                            const uint32x4_t hits = vorrq_u32(vandq_u32(vcgtq_s32(vreinterpretq_s32_u32(boxed), limit), above),
                                vandq_u32(vcgtq_s32(vreinterpretq_s32_u32(veorq_u32(boxed, sign)), limit), below));
                            clip = ((clip << 6) | vaddvq_u32(hits)) & 0xffffff;
                            vi[12] = visible; vi[1] = clipped; --vi[8]; ++vi[3]; ++vi[2]; vi[4] += 3;
                            const auto duration = cost[path] - unsigned(previous == 7);
                            kickCycle += duration; iterationCycle += duration; previous = path; ++rumble_neon::fastVertices[3];
                            continue;
                        }
                    }
                }
#endif
                PS2_VU_COUNT(3);
                const Vec nextPosition = quad(cursor + vertex + 2);
                vf[31] = quad(vi[3]++); vf[30] = quad(vi[2]++);
                vi[12] = (vf[31][2] & 65535) & vi[9]; vi[1] = (clip & 0x3ffff) != 0; --vi[8];
                const Vec projected = arithmetic(vf[24], broadcast(q), nullptr);
                vf[30] = arithmetic(vf[30], broadcast(q), nullptr, 14);
                vf[27] = transform(nextPosition, 1); vf[25] = transform(nextPosition, 5);
                q = divide(vf[0][3], vf[27][3]);
#if defined(PS2_RUMBLE_NEON)
                if (!rumble_neon::integer(projected, 16.0, 15, vf[26]))
#endif
                for (unsigned c = 0; c < 4; ++c)
                {
                    const double scaled = double(number(projected[c])) * 16.0;
                    vf[26][c] = uint32_t(scaled >= 2147483647.0 ? INT32_MAX : scaled <= -2147483648.0 ? INT32_MIN : int32_t(scaled));
                }
                vf[22] = quad(cursor + vertex + 3);
                store(vi[4], vf[30]); store(vi[4] + 1, vf[31]); store(vi[4] + 2, vf[26]);
                vf[24] = move(vf[27]);
                bool suppress = false; unsigned path = 1;
                if (!vi[12]) { suppress = true; path = 0; }
                else if (vi[1])
                {
                    unsigned plane = 0;
                    for (; plane < 5; ++plane)
                    {
                        vi[1] = (clip | masks[plane]) == 0xffffff;
                        if (!vi[1]) continue;
                        suppress = true; path = 2 + plane;
                        if (plane < 4) vi[1] = (clip | masks[plane + 1]) == 0xffffff; // Branch delay slot.
                        break;
                    }
                    if (plane == 5)
                    {
                        if (vertex < 2) return reject(__LINE__);
                        const bool badNear=(clip&0x20820)!=0;
                        path = 7;
                        std::array<Vec, 3> positions, textures, colors;
                        for (unsigned j = 0; j < 3; ++j)
                        {
                            positions[j] = quad(cursor + 1 + vertex - 2 + j);
                            textures[j] = quad(cursor + 1 + count + vertex - 2 + j);
                            colors[j] = quad(cursor + 1 + 2 * count + vertex - 2 + j);
                            vf[19 + j] = positions[j];
                            vf[14 + j] = transform(positions[j], 9);
                        }
                        vi[15] = 0x17c8 / 8;
                        storeVi(119, 3, vi[13]); storeVi(119, 0, vi[8]); storeVi(119, 1, vi[9]); storeVi(119, 2, vi[10]);
                        storeVi(120, 2, vi[4]); storeVi(120, 3, vi[3]); storeVi(121, 2, vi[2]); storeVi(121, 3, vi[15]);
                        for (unsigned j = 0; j < 3; ++j)
                        {
                            for (unsigned c = 0; c < 4; ++c) vf[26 + j][c] = bits(double(std::bit_cast<int32_t>(colors[j][c])));
                            store(24 + j * 3, vf[26 + j]); store(25 + j * 3, textures[j]); store(26 + j * 3, positions[j]);
                            pushClip(vf[14 + j]);
                        }
                        vf[20] = transform(positions[1], 5); vf[21] = transform(positions[2], 5);
                        vi[11] = 3; vi[12] = 45; vi[14] = 30;
                        if (badNear || (clip&0x3ffff))
                        {
                            if (!transfers) return reject(__LINE__); // Caller must own/apply every kick.
                            const uint32_t duration=splitPolygon(badNear,positions,iterationCycle+27-unsigned(previous==7));
                            if (!valid) return reject(__LINE__);
                            kickCycle+=duration-unsigned(previous==7);
                            iterationCycle+=duration-unsigned(previous==7);
                            suppress=true;path=8;
                        }
                        else
                        {
                            vi[1] = 0; vi[15] += vi[9]; vi[9] = 1;
                            pushClip(vf[20]); pushClip(vf[21]);
                        }
                    }
                }
                if (suppress) storeVi(vi[4] + 2, 3, vi[10]);
                const bool finalLookahead=group + 1 == groups && vertex + 1 == count;
                vf[23] = move(vf[22], finalLookahead, true); pushClip(vf[25]); vi[4] += 3;
                if (path!=8)
                {
                    const auto duration=cost[path]-unsigned(previous==7);
                    kickCycle+=duration;iterationCycle+=duration;
                }
                previous=path;
                if (!valid) return reject(__LINE__);
            }
            cursor = vi[3]; vi[6] = cursor;
            iterationCycle+=17;
        }
        out.packetStart = vi[13];
        cursor = out.packetStart;
        for (;;)
        {
            if (cursor >= 1024) return reject(__LINE__);
            uint64_t tag; std::memcpy(&tag, out.data + cursor * 16, 8);
            const uint32_t count = tag & 32767, format = (tag >> 58) & 3;
            const uint32_t regs = (tag >> 60) & 15 ? uint32_t((tag >> 60) & 15) : 16;
            if (format == 3) return reject(__LINE__);
            cursor += 1 + (format == 0 ? count * regs : format == 1 ? (count * regs + 1) / 2 : count);
            if (cursor > 1024) return reject(__LINE__);
            if (tag & 32768) break;
        }
        out.packetQwords = cursor - out.packetStart;
        if (transfers)
        {
            for (unsigned i=0;i<transfers->count;++i)
                kickCycle=std::max(kickCycle,transfers->kicks[i].cycle+2*transfers->kicks[i].qwords-1);
            emit(out.packetStart,kickCycle);
        }
        out.kickCycles = kickCycle;
        out.totalCycles = std::max(kickCycle + 5, kickCycle + 2 * out.packetQwords - 1);
        std::memcpy(out.state.vf, vf.data(), sizeof(entry.vf));
        std::memcpy(out.state.acc, acc.data(), sizeof(entry.acc));
        out.state.q = std::bit_cast<float>(q); out.state.clip = clip; out.state.mac = mac;
        out.state.status = (entry.status & 0xfc0) | current | (sticky << 6);
        out.state.pc = 0x1618; out.state.cycles = entry.cycles + out.totalCycles;
        out.state.ebit = out.state.haltAfterDelaySlot = out.state.branchPending = false;
        out.state.branchTarget = 0x1608; out.state.branchDelay = 0;
        return valid || reject(__LINE__);
    }

    // local: native-versus-interpreter comparison totals (PS2_VU_PROFILE).
    void printMatches()
    {
        for (uint32_t pc : {0x1618u, 0xb38u, 0x400u, 0x840u, 0xdb0u, 0x24c0u, 0x20u})
        {
            auto &stats = clipStats(pc, false);
            std::fprintf(stderr, "[vumatch] pc %x matched %llu mismatched %llu word %llu data %llu%c", pc,
                (unsigned long long)stats.matched.load(), (unsigned long long)stats.mismatched.load(),
                (unsigned long long)stats.firstStateWord.load(), (unsigned long long)stats.firstDataWord.load(), 10);
        }
#if defined(PS2_RUMBLE_NEON)
        for (int i = 0; i < 5; ++i) std::fprintf(stderr, "[vumatch] vertices %s fast %llu slow %llu%c", i == 0 ? "lit" : i == 1 ? "reflectlit" : i == 2 ? "reflect" : i == 3 ? "clip" : "plain",
            (unsigned long long)rumble_neon::fastVertices[i], (unsigned long long)rumble_neon::slowVertices[i], 10);
#endif
        std::fprintf(stderr, "[vumatch] pc 1428 matched %llu mismatched %llu / multi %llu %llu%c",
            (unsigned long long)comparisonStats.matched.load(), (unsigned long long)comparisonStats.mismatched.load(),
            (unsigned long long)multiGroupComparisonStats[0].matched.load(), (unsigned long long)multiGroupComparisonStats[0].mismatched.load(), 10);
    }

    bool clipNativeEnabled(uint32_t entryPc)
    {
        static const bool enabled = [] {
            const char *value = std::getenv("PS2_RUMBLE_NATIVE_VU_CLIP");
            return value && std::strcmp(value, "1") == 0;
        }();
        static const bool reflectionEnabled = [] {
            const char *value = std::getenv("PS2_RUMBLE_NATIVE_VU_REFLECT");
            return value && std::strcmp(value, "1") == 0;
        }();
        static const bool lightingEnabled = [] {
            const char *value = std::getenv("PS2_RUMBLE_NATIVE_VU_LIT");
            return value && std::strcmp(value, "1") == 0;
        }();
        static const bool reflectLitEnabled = [] {
            const char *value = std::getenv("PS2_RUMBLE_NATIVE_VU_REFLECT_LIT");
            return value && std::strcmp(value, "1") == 0;
        }();
        static const bool dualBasisEnabled = [] {
            const char *value = std::getenv("PS2_RUMBLE_NATIVE_VU_DUAL_BASIS");
            return value && std::strcmp(value, "1") == 0;
        }();
        static const bool quadEnabled = [] {
            const char *value = std::getenv("PS2_RUMBLE_NATIVE_VU_QUAD");
            return value && std::strcmp(value, "1") == 0;
        }();
        static const bool debrisEnabled = [] {
            const char *value = std::getenv("PS2_RUMBLE_NATIVE_VU_DEBRIS");
            return !value || std::strcmp(value, "0") != 0;
        }();
        if (resultsNativeStats[clipIndex(entryPc)].mismatched.load(std::memory_order_relaxed)) return false;
        if (entryPc == 0x20) return debrisEnabled && debrisNativeStats.mismatched.load(std::memory_order_relaxed) == 0;
        if (entryPc == 0x24c0) return quadEnabled && quadNativeStats.mismatched.load(std::memory_order_relaxed) == 0;
        if (entryPc == 0xdb0) return dualBasisEnabled && dualBasisNativeStats.mismatched.load(std::memory_order_relaxed) == 0;
        if (entryPc == 0x840) return reflectLitEnabled && reflectLitNativeStats.mismatched.load(std::memory_order_relaxed) == 0;
        if (entryPc == 0x1618) return enabled && clipNativeStats.mismatched.load(std::memory_order_relaxed) == 0;
        if (entryPc == 0x400) return lightingEnabled && litNativeStats.mismatched.load(std::memory_order_relaxed) == 0;
        return entryPc == 0xb38 && reflectionEnabled && reflectNativeStats.mismatched.load(std::memory_order_relaxed) == 0;
    }

    const ClipPacket *prepareClipNative(const VU1State &state, const uint8_t *code, uint32_t codeSize,
        const uint8_t *data, uint32_t dataSize, PS2Memory *memory, uint32_t maxCycles, bool &compare)
    {
        compare = false;
        if (!clipNativeEnabled(state.pc) || dataSize != 16384 || !memory || !memory->getRDRAM()) return nullptr;
        const uint32_t phase = word(memory->getRDRAM(), 0x1f21e4 / 4);
        if ((phase != 4 && phase != 13) || !matchesProgram(code, codeSize, memory)) return nullptr;
        clipWorkNative.results = phase == 13;
        const bool reflection = state.pc == 0xb38;
        const bool lighting = state.pc == 0x400;
        const bool reflectLighting = state.pc == 0x840;
        const bool dualBasis = state.pc == 0xdb0;
        const bool quadGeometry = state.pc == 0x24c0;
        // PS2_TEST_LIT=n: the light matrix (VF13-16) and tint (VF21) of the cars' programs after n calls, and where the RAM holds each row.
        if (static const int seeLit = [] { const char *e = std::getenv("PS2_TEST_LIT"); return e ? std::atoi(e) : 0; }(); seeLit && (lighting || reflectLighting))
            if (static int calls = 0, told = 0; ++calls >= seeLit && calls % 37 == 0 && told++ < 10)
                for (int r : {13, 14, 15, 16, 21})
                {
                    float f[4]; std::memcpy(f, &state.vf[r], 16); std::fprintf(stderr, "[lit] pc %x vf%d %.4g %.4g %.4g %.4g in the RAM at", state.pc, r, f[0], f[1], f[2], f[3]);
                    const uint8_t *ram = memory->getRDRAM(); int found = 0;
                    if (f[0] || f[1] || f[2]) for (uint32_t at = 0x100000; at < 0x2000000 && found < 24; at += 4) if (!std::memcmp(ram + at, f, 12)) { std::fprintf(stderr, " %x", at); ++found; }
                    std::fputc(10, stderr);
                }
        auto &stats = clipStats(state.pc, clipWorkNative.results);
        auto &lastCheck = clipWorkNative.lastCheckExecution[(clipWorkNative.results ? 7 : 0) + clipIndex(state.pc)];
        const uint64_t executed = stats.executed.load(std::memory_order_relaxed);
        const bool checking = stats.matched.load() < 128 ||
            (stats.compared.load() < 256 && executed - lastCheck >= (reflection || lighting || reflectLighting || dualBasis || quadGeometry ? 256u : 1024u));
        stats.attempted.fetch_add(1, std::memory_order_relaxed);
        const auto start = checking ? Clock::now() : Clock::time_point{};
        clipWorkNative.hasTransfers = state.pc == 0x1618;
        clipUndo.begin();
        const bool accepted = state.pc == 0x20 ? buildDebrisPacket(data, state, clipWorkNative.output) : quadGeometry ? buildQuadPacket(data, state, clipWorkNative.output) :
            dualBasis ? buildDualBasisPacket(data, state, clipWorkNative.output) :
            reflectLighting ? buildReflectLitPacket(data, state, clipWorkNative.output) :
            lighting ? buildLitPacket(data, state, clipWorkNative.output) :
            reflection ? buildReflectPacket(data, state, clipWorkNative.output) :
            buildClipPacket(data, state, clipWorkNative.output, false, &clipWorkNative.transfers);
        if (checking) stats.nativeNanoseconds.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start).count(),std::memory_order_relaxed);
        if (!accepted || clipWorkNative.output.totalCycles > maxCycles)
        {
            clipUndo.undo();
            stats.rejected.fetch_add(1,std::memory_order_relaxed);
            if (state.pc==0x1618)
            {
                if (!accepted)
                {
                    clipRejectionStats.builder.fetch_add(1,std::memory_order_relaxed);
                    uint32_t unset=0;
                    clipRejectionStats.firstLine.compare_exchange_strong(unset,clipBuildRejectLine);
                }
                else
                {
                    if (clipRejectionStats.budget.fetch_add(1,std::memory_order_relaxed)==0)
                    {
                        clipRejectionStats.firstCycles.store(clipWorkNative.output.totalCycles);
                        clipRejectionStats.firstLimit.store(maxCycles);
                    }
                }
                // Opt-in rejection sampling reuses the same immutable sixteen
                // slots. It does not alter the execution decision or budget.
                clipCaptureRejected=true;
                beginClipSample(state,code,codeSize,data,dataSize,memory,true,maxCycles);
                clipCaptureRejected=false;
            }
            return nullptr;
        }
        const bool split=clipWorkNative.hasTransfers && clipWorkNative.transfers.count>1;
        if (checking || (split && splitNativeStats.matched.load(std::memory_order_relaxed)<64))
        {
            if (split) splitNativeStats.compared.fetch_add(1,std::memory_order_relaxed);
            std::memcpy(clipExpected.data(), data, clipExpected.size());
            clipUndo.undo();
            compare = true;
            clipWorkNative.owner = &state;
            lastCheck = executed;
            clipWorkNative.start = Clock::now();
            stats.compared.fetch_add(1,std::memory_order_relaxed);
        }
        return &clipWorkNative.output;
    }

    const ClipTransfers *preparedClipTransfers()
    { return clipWorkNative.hasTransfers ? &clipWorkNative.transfers : nullptr; }

    void endClipComparison(const VU1State &state, const uint8_t *data, bool idle)
    {
        if (clipWorkNative.owner != &state) return;
        clipWorkNative.owner = nullptr;
        const auto entryPc = clipWorkNative.output.state.pc;
        auto &stats = clipStats(entryPc, clipWorkNative.results);
        stats.interpreterNanoseconds.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-clipWorkNative.start).count(),std::memory_order_relaxed);
        bool equal = idle;
        const auto &expected = clipWorkNative.output;
        for (uint32_t i=0;i<sizeof(VU1State)/4;++i)
            if (i != offsetof(VU1State, status) / 4 && i != offsetof(VU1State, mac) / 4 && // dead flags
                word(reinterpret_cast<const uint8_t *>(&state),i) != word(reinterpret_cast<const uint8_t *>(&expected.state),i))
            {
                equal = false; uint64_t unset=sizeof(VU1State)/4;
                stats.firstStateWord.compare_exchange_strong(unset,i);
            }
        for (uint32_t i=0;i<4096;++i) if (word(data,i) != word(clipExpected.data(),i))
        {
            equal=false; uint64_t unset=4096;
            stats.firstDataWord.compare_exchange_strong(unset,i);
        }
        (equal ? stats.matched : stats.mismatched).fetch_add(1,std::memory_order_relaxed);
        if (clipWorkNative.hasTransfers && clipWorkNative.transfers.count>1)
            (equal ? splitNativeStats.matched : splitNativeStats.mismatched).fetch_add(1,std::memory_order_relaxed);
    }

    void recordClipNativeExecution(uint32_t cycles, uint32_t entryPc)
    {
        if (entryPc==0x1618 && clipWorkNative.hasTransfers && clipWorkNative.transfers.count>1)
            splitNativeStats.executed.fetch_add(1,std::memory_order_relaxed);
        auto &stats = clipStats(entryPc, clipWorkNative.results);
        stats.executed.fetch_add(1,std::memory_order_relaxed);
        stats.cycles.fetch_add(cycles,std::memory_order_relaxed);
    }

    namespace
    {
        bool comparisonsReady(const ComparisonStats &stats)
        {
            return stats.matched.load() >= 128 && stats.mismatched.load() == 0 &&
                stats.contractMismatches.load() == 0;
        }
    }

    bool nativeReady()
    {
        // Each phase/layout must independently pass its reference gate.
        // Preparation checks the exact current phase/layout before applying.
        return nativeEnabled() && (comparisonsReady(comparisonStats) || comparisonsReady(resultsComparisonStats) ||
            comparisonsReady(multiGroupComparisonStats[0]) || comparisonsReady(multiGroupComparisonStats[1]));
    }

    const Packet *prepareNative(const VU1State &state, const uint8_t *code, uint32_t codeSize,
                               const uint8_t *data, uint32_t dataSize, PS2Memory *memory, uint32_t maxCycles)
    {
        if (!nativeReady() || state.pc != 0x1428 || !data || state.top>=1024 || dataSize != 16384 ||
            !memory || !memory->getRDRAM()) return nullptr;
        const uint32_t phase = word(memory->getRDRAM(), 0x1f21e4 / 4);
        if ((phase != 4 && phase != 13) || !matchesProgram(code, codeSize, memory)) return nullptr;
        work.results = phase == 13;
        work.multiGroup=(word(data,state.top*4)&65535u)>1;
        if (!comparisonsReady(packetComparisonStats(work.results,work.multiGroup))) return nullptr;
        auto &stats = work.results ? resultsExecutionStats : nativeStats;
        stats.attempted.fetch_add(1, std::memory_order_relaxed);
        auto &groupStats=multiGroupNativeStats[work.results ? 1 : 0];
        if (work.multiGroup) groupStats.attempted.fetch_add(1,std::memory_order_relaxed);
        if (!buildPacket(data, state.top, state, work.output) ||
            !validateTransfer(work.output, state.top, false) || work.output.totalCycles > maxCycles)
        {
            stats.rejected.fetch_add(1, std::memory_order_relaxed);
            if (work.multiGroup) groupStats.rejected.fetch_add(1,std::memory_order_relaxed);
            return nullptr;
        }
        return &work.output;
    }

    void applyRegisters(const Packet &packet, VU1State &state)
    {
        std::memcpy(state.vf, packet.vf.data(), sizeof(state.vf));
        std::memcpy(state.vi, packet.vi.data(), sizeof(state.vi));
        std::memcpy(state.acc, packet.scalar.data(), sizeof(state.acc));
        state.q = std::bit_cast<float>(packet.scalar[4]);
        state.p = std::bit_cast<float>(packet.scalar[5]);
        state.i = std::bit_cast<float>(packet.scalar[6]);
        state.r = packet.scalar[7]; state.mac = packet.scalar[8];
        state.clip = packet.scalar[9]; state.status = packet.scalar[10];
    }

    void recordNativeExecution(uint32_t cycles)
    {
        auto &stats = work.results ? resultsExecutionStats : nativeStats;
        stats.executed.fetch_add(1, std::memory_order_relaxed);
        stats.cycles.fetch_add(cycles, std::memory_order_relaxed);
        if (work.multiGroup)
        {
            auto &groupStats=multiGroupNativeStats[work.results ? 1 : 0];
            groupStats.executed.fetch_add(1,std::memory_order_relaxed);
            groupStats.cycles.fetch_add(cycles,std::memory_order_relaxed);
        }
    }

    bool beginClipSample(const VU1State &state, const uint8_t *code, uint32_t codeSize,
                         const uint8_t *data, uint32_t dataSize, PS2Memory *memory,
                         bool pipelinesIdle, uint32_t maxCycles)
    {
        static const bool enabled = [] {
            const char *value = std::getenv("PS2_RUMBLE_VU_CLIP_SAMPLE");
            return value && std::strcmp(value, "1") == 0;
        }();
        static const bool rejectedOnly = [] {
            const char *value=std::getenv("PS2_RUMBLE_VU_SAMPLE_REJECTED");
            return value && std::strcmp(value,"1")==0;
        }();
        if (rejectedOnly != clipCaptureRejected) return false;
        // Reuse the same sixteen immutable slots for one selected routine.
        // An invalid override disables sampling, never selects arbitrary code.
        static const uint32_t entryPc = [] {
            const char *value = std::getenv("PS2_RUMBLE_VU_SAMPLE_PC");
            if (!value) return uint32_t(0x1618);
            char *end = nullptr;
            const unsigned long parsed = std::strtoul(value, &end, 0);
            return end != value && *end == '\0' && parsed <= 0x3ff8 && !(parsed & 7)
                ? uint32_t(parsed) : UINT32_MAX;
        }();
        if (!enabled || clipWork || state.pc != entryPc || !data || dataSize != 16384 ||
            clipSampleReserved.load(std::memory_order_relaxed) >= clipSamples.size() ||
            !memory || !memory->getRDRAM() || word(memory->getRDRAM(), 0x1f21e4 / 4) != 4 ||
            !matchesProgram(code, codeSize, memory)) return false;
        const uint64_t ordinal = clipSampleCalls.fetch_add(1, std::memory_order_relaxed);
        // First eight, then eight spaced samples. Fixed memory only, no
        // capture files, and no ongoing copy overhead after the cap.
        if (!rejectedOnly && ordinal >= 8 && (ordinal - 8) % 4096 != 0) return false;
        const uint64_t index = clipSampleReserved.fetch_add(1, std::memory_order_relaxed);
        if (index >= clipSamples.size()) return false;
        clipWork = &clipSamples[index];
        clipOwner = &state;
        clipWork->entry = state;
        std::memcpy(clipWork->before.data(), data, dataSize);
        clipWork->ordinal = ordinal;
        clipWork->maxCycles = maxCycles;
        clipWork->entryIdle = pipelinesIdle;
        return true;
    }

    void endClipSample(const VU1State &state, const uint8_t *data, bool pipelinesIdle)
    {
        if (!clipWork || clipOwner != &state) return;
        clipWork->actual = state;
        std::memcpy(clipWork->after.data(), data, clipWork->after.size());
        clipWork->exitIdle = pipelinesIdle;
        clipWork->ready.store(1, std::memory_order_release);
        clipWork = nullptr;
        clipOwner = nullptr;
    }

    bool beginComparison(const VU1State &state, const uint8_t *code, uint32_t codeSize,
                         const uint8_t *data, uint32_t dataSize, PS2Memory *memory)
    {
        static const bool enabled = [] {
            const char *value = std::getenv("PS2_RUMBLE_VU_COMPARE");
            return (value && std::strcmp(value, "1") == 0) || nativeEnabled();
        }();
        if (!enabled || state.pc != 0x1428 || !data || state.top>=1024 || codeSize != 16384 || dataSize != 16384 ||
            !memory || !memory->getRDRAM()) return false;
        const uint32_t phase = word(memory->getRDRAM(), 0x1f21e4 / 4);
        if (phase != 4 && phase != 13) return false;
        work.results = phase == 13;
        work.multiGroup=(word(data,state.top*4)&65535u)>1;
        auto &stats=packetComparisonStats(work.results,work.multiGroup);
        auto &execution=work.multiGroup ? multiGroupNativeStats[work.results ? 1 : 0] :
            work.results ? resultsExecutionStats : nativeStats;
        auto &lastChecked=work.lastCheckedNativeCalls[(work.results ? 2 : 0)+(work.multiGroup ? 1 : 0)];
        if (stats.attempted.load() >= 256) return false;
        // First128 form the startup gate. Up to128 more checks are spread
        // over real native execution, covering changing scene/input layouts.
        const uint64_t executed = execution.executed.load();
        if (stats.attempted.load() >= 128 &&
            (!nativeEnabled() || executed - lastChecked < 1024)) return false;
        uint64_t hash = UINT64_C(14695981039346656037);
        for (uint32_t i = 0; i < codeSize; ++i) hash = (hash ^ code[i]) * UINT64_C(1099511628211);
        if (hash != UINT64_C(0xa1a24307237d2123)) return false;
        work.index = static_cast<uint32_t>(stats.attempted.fetch_add(1));
        if (work.index >= 128) lastChecked = executed;
        work.entry = state;
        const auto start = Clock::now();
        const bool accepted = buildPacket(data, state.top, state, work.output);
        stats.nativeNanoseconds.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count());
        if (!accepted) { stats.rejected.fetch_add(1); return false; }
        work.owner = &state;
        work.start = Clock::now();
        return true;
    }

    void endComparison(const VU1State &state, const uint8_t *data)
    {
        if (work.owner != &state) return;
        auto &stats=packetComparisonStats(work.results,work.multiGroup);
        stats.interpreterNanoseconds.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - work.start).count());
        work.owner = nullptr;
        bool equal = state.pc == 0x1428;
        const bool contract = validateTransfer(work.output, work.entry.top, true) &&
            state.cycles - work.entry.cycles == work.output.totalCycles &&
            !state.ebit && !state.haltAfterDelaySlot && !state.branchPending &&
            !state.stoppedByD && !state.stoppedByT && state.branchTarget == 0x1418 && state.branchDelay == 0 &&
            state.top == work.entry.top && state.itop == work.entry.itop &&
            state.dBitEnabled == work.entry.dBitEnabled && state.tBitEnabled == work.entry.tBitEnabled;
        if (!contract) { equal = false; stats.contractMismatches.fetch_add(1); }
        uint64_t compared = 0;
        for (uint32_t i = 0; i < work.output.words.size(); ++i)
        {
            if (!work.output.compared[i]) continue;
            ++compared;
            if (word(data, i) != work.output.words[i])
            {
                equal = false;
                uint64_t unset = 4096;
                stats.firstMismatchWord.compare_exchange_strong(unset, i);
            }
        }
        stats.comparedWords.fetch_add(compared);
        const auto registerMismatch = firstRegisterMismatch(work.output, state);
        stats.registerChecks.fetch_add(1);
        if (registerMismatch != 155)
        {
            equal = false;
            stats.registerMismatches.fetch_add(1);
            uint64_t unset = 155;
            stats.firstMismatchRegister.compare_exchange_strong(unset, registerMismatch);
        }
        if (!work.multiGroup && work.index < boundaryRecords.size())
            boundaryRecords[work.index] = {state.cycles - work.entry.cycles, state.top,
                work.output.groups, work.output.prefix, work.output.vertices, work.output.packetQwords,
                work.entry.status, state.status, registerMismatch};
        if (stats.mismatched.load() == 0)
        {
            boundarySample.entry = work.entry;
            boundarySample.actual = state;
            boundarySample.expected = work.output;
        }
        (equal ? stats.matched : stats.mismatched).fetch_add(1);
    }
}
