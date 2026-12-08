// local: hot VU1 programs compiled ahead of time (included by ps2_vu1_core.cpp).
// Same arithmetic, flags and cycle counting as the interpreter; instruction decoding,
// operand selection and hazards are resolved by the compiler. tools/vu1gen.py emits the
// control flow. The first runs are repeated by the interpreter; a difference turns it off.
#if defined(__aarch64__) && __has_include("rumble_vu1_gen.inl")
#include <arm_neon.h>
#define RUMBLE_VU1_STATIC 1
#define RR_INLINE __attribute__((always_inline)) inline
#define execLower execLowerFast
#include "ps2_vu1_lower.cpp"
#undef execLower
#define execUpper execUpperFast
#include "ps2_vu1_upper.cpp"
#undef execUpper

namespace
{
#define RUMBLE_VU1_TABLES
#include "rumble_vu1_gen.inl"
#undef RUMBLE_VU1_TABLES
    constexpr uint32_t kQuietFlags = 1u << 25; // spare upper instruction bit: skip the flag pipeline
    RR_INLINE float32x4_t vuOperand(float32x4_t x)
    {
        const uint32x4_t bits = vreinterpretq_u32_f32(x), sign = vdupq_n_u32(0x80000000u);
        uint32x4_t magnitude = vminq_u32(vbicq_u32(bits, sign), vdupq_n_u32(0x7f7fffffu));
        magnitude = vandq_u32(magnitude, vcgeq_u32(magnitude, vdupq_n_u32(0x00800000u)));
        return vreinterpretq_f32_u32(vbslq_u32(sign, bits, magnitude));
    }
    template <unsigned Dest> RR_INLINE uint32x4_t vuLanes()
    {
        return uint32x4_t{Dest & 8 ? ~0u : 0u, Dest & 4 ? ~0u : 0u, Dest & 2 ? ~0u : 0u, Dest & 1 ? ~0u : 0u};
    }
    template <unsigned Dest> RR_INLINE void vuStore(float *target, float32x4_t value)
    {
        vst1q_f32(target, Dest == 15 ? value : vbslq_f32(vuLanes<Dest>(), value, vld1q_f32(target)));
    }
    constexpr int fmacMode(uint32_t a)
    {
        if (a <= 3) return 0;
        if (a <= 7) return 1;
        if (a <= 11) return 3;
        if (a <= 15) return 4;
        if ((a >= 0x18 && a <= 0x1c) || a == 0x1e || a == 0x2a) return 2;
        if (a >= 0x20 && a <= 0x27) return (a & 1) ? ((a & 4) ? 4 : 3) : ((a & 4) ? 1 : 0);
        return a == 0x28 ? 0 : a == 0x29 ? 3 : a == 0x2c ? 1 : a == 0x2d ? 4 : -1;
    }
}

template <uint32_t Coded> RR_INLINE void VU1Interpreter::upperFast()
{
    constexpr uint32_t I = Coded & ~kQuietFlags;
    constexpr bool quiet = (Coded & kQuietFlags) != 0;
    constexpr uint32_t op = I & 63, dest = (I >> 21) & 15, ft = (I >> 16) & 31, fs = (I >> 11) & 31, fd = (I >> 6) & 31;
    constexpr bool special = op >= 0x3c;
    constexpr uint32_t a = special ? (I & 3) | ((I >> 4) & 0x7c) : op;
    constexpr int mode = fmacMode(a);
    if constexpr (special && (a == 0x2f || a == 0x30)) return;
    else if constexpr (mode >= 0)
    {
        if constexpr (!dest) return;
        else
        {
            const float32x4_t x = vuOperand(vld1q_f32(m_state.vf[fs]));
            float32x4_t y;
            if constexpr (a >= 0x28) y = vuOperand(vld1q_f32(m_state.vf[ft]));
            else if constexpr (a < 0x1c) y = vuOperand(vld1q_dup_f32(&m_state.vf[ft][a & 3]));
            else y = vuOperand(vld1q_dup_f32((a & 2) ? &m_state.i : &m_state.q));
            const uint32x4_t none = vdupq_n_u32(0), chosen = vuLanes<dest>();
            constexpr uint32x4_t zeroBits = {8, 4, 2, 1}, signBits = {128, 64, 32, 16};
            const auto isZero = [](float32x4_t v) { return vceqq_u32(vshlq_n_u32(vreinterpretq_u32_f32(v), 1), vdupq_n_u32(0)); };
            // Exponent within [2, 253]: plain result, no underflow or overflow flag possible.
            const auto safe = [](float32x4_t v) {
                const uint32x4_t e = vandq_u32(vreinterpretq_u32_f32(v), vdupq_n_u32(0x7f800000u));
                return vandq_u32(vcgtq_u32(e, vdupq_n_u32(0x00800000u)), vcltq_u32(e, vdupq_n_u32(0x7f000000u)));
            };
            const auto negative = [](float32x4_t v) { return vreinterpretq_u32_s32(vshrq_n_s32(vreinterpretq_s32_f32(v), 31)); };
            float32x4_t value;
            uint32x4_t zero, good;
            uint32_t sticky = 0;
            [[maybe_unused]] uint32x4_t product4 = none;
            if constexpr (mode == 0) { value = vaddq_f32(x, y); zero = vceqq_f32(x, vnegq_f32(y)); good = none; }
            else if constexpr (mode == 1) { value = vsubq_f32(x, y); zero = vceqq_f32(x, y); good = none; }
            else
            {
                const float32x4_t product = vmulq_f32(x, y);
                zero = vorrq_u32(isZero(x), isZero(y));
                value = product;
                good = none;
                if constexpr (mode != 2)
                {
                    const float32x4_t acc = vuOperand(vld1q_f32(m_state.acc));
                    good = vbicq_u32(vbicq_u32(chosen, zero), safe(product)); // lanes whose product is not plain
                    product4 = vandq_u32(chosen, vorrq_u32(vandq_u32(zero, zeroBits), vandq_u32(negative(product), signBits)));
                    if constexpr (!quiet)
                    {
                    const uint32_t p = vaddvq_u32(product4);
                    sticky = ((p & 15) ? 1u : 0u) | ((p & 0xf0) ? 2u : 0u);
                    }
                    value = mode == 3 ? vaddq_f32(acc, product) : vsubq_f32(acc, product);
                    zero = vandq_u32(zero, isZero(acc));
                }
            }
            // "good" collects doubtful lanes; any of them takes the exact scalar path.
            good = vorrq_u32(good, vbicq_u32(vbicq_u32(chosen, safe(value)), vandq_u32(zero, isZero(value))));
            if (__builtin_expect(vmaxvq_u32(good) != 0 || m_flagSlots == kMaxFlagEntries, 0))
            {
                m_currentUpperInstruction = I;
                (void)executeFmacCombined(I);
                return;
            }
            const uint32x4_t mac4 = vandq_u32(chosen, vorrq_u32(vandq_u32(zero, zeroBits), vandq_u32(negative(value), signBits)));
            if constexpr (!quiet)
            {
            const uint32_t mac = vaddvq_u32(mac4);
            FlagPipelineEntry &entry = m_flagPipeline[(m_vfSlots + m_flagSlots++) % kMaxFlagEntries];
            entry.valid = true;
            entry.issueCycle = m_cycle;
            entry.readyCycle = m_cycle + kFmacLatency;
            entry.mac = mac;
            entry.status = ((mac & 15) ? 1u : 0u) | ((mac & 0xf0) ? 2u : 0u);
            entry.extraSticky = sticky;
            entry.clip = 0;
            entry.writesMac = entry.writesStatus = true;
            entry.writesSticky = entry.writesClip = false;
            }
            if constexpr (special) vuStore<dest>(m_state.acc, value);
            else if constexpr (fd != 0) vuStore<dest>(m_state.vf[fd], value);
        }
    }
    else if constexpr (special && a >= 0x10 && a <= 0x17)
    {
        constexpr int bits = (a & 3) == 0 ? 0 : (a & 3) == 1 ? 4 : (a & 3) == 2 ? 12 : 15;
        float32x4_t v = vld1q_f32(m_state.vf[fs]);
        if constexpr (a >= 0x14)
        {
            v = vuOperand(v);
            if constexpr (bits) v = vreinterpretq_f32_s32(vcvtq_n_s32_f32(v, bits ? bits : 1));
            else v = vreinterpretq_f32_s32(vcvtq_s32_f32(v));
        }
        else if constexpr (bits) v = vcvtq_n_f32_s32(vreinterpretq_s32_f32(v), bits ? bits : 1);
        else v = vcvtq_f32_s32(vreinterpretq_s32_f32(v));
        if constexpr (ft != 0) vuStore<dest>(m_state.vf[ft], v);
    }
    else execUpperFast(I);
}

RR_INLINE void VU1Interpreter::tickFast()
{
    ++m_cycle;
    while (m_flagSlots != 0u)
    {
        FlagPipelineEntry &entry = m_flagPipeline[m_vfSlots];
        if (entry.readyCycle > m_cycle) break;
        if (entry.writesMac) m_state.mac = entry.mac;
        if (entry.writesStatus)
        {
            const uint32_t current = entry.status & 0xFu;
            m_state.status = (m_state.status & 0xFF0u) | current | ((current | entry.extraSticky) << 6);
        }
        if (entry.writesSticky) m_state.status = (m_state.status & 0x03Fu) | (entry.status & 0xFC0u);
        if (entry.writesClip) m_state.clip = entry.clip;
        entry.valid = false;
        m_vfSlots = (m_vfSlots + 1u) % kMaxFlagEntries;
        --m_flagSlots;
    }
    if (__builtin_expect(m_fdiv.valid || (m_efuSlots | m_storeSlots) != 0u, 0)) commitReadyPipelines();
    if (__builtin_expect(m_xgkick.active, 0)) { m_state.cycles = m_cycle; progressXgkick(); }
}

template <uint32_t U, uint32_t L, uint32_t Coded>
RR_INLINE void VU1Interpreter::pairFast(uint8_t *data, uint32_t size, GS &gs, PS2Memory *memory)
{
    constexpr bool immediate = (U >> 31) != 0;
    static constexpr InstructionUsage up = upperUsage(U);
    static constexpr InstructionUsage low = immediate ? InstructionUsage{} : lowerUsage(L, Unit::VU1);
    static_assert(!up.reserved && !low.reserved);
    constexpr uint32_t Pc = Coded & 0xffffu;
    // What the neighbours in the same straight-line block make unnecessary. Pairs are at least a
    // cycle apart and register results take at most four, so only the next/last three pairs matter.
    struct Plan { bool quiet = false, read[4]{}, vi = false, upMark = true, lowMark = true, last = true; };
    static constexpr Plan plan = [] {
        Plan r;
        constexpr int k = int(Coded >> 16), b = kStaticPairs[k].begin, e = kStaticPairs[k].end;
        const auto upper = [](int j) { return upperUsage(kStaticPairs[j].upper); };
        const auto lower = [](int j) { return kStaticPairs[j].upper >> 31 ? InstructionUsage{} : lowerUsage(kStaticPairs[j].lower, Unit::VU1); };
        const auto hits = [](const auto &x, const auto &y) { return x.reg != 0 && x.reg == y.reg && (x.lanes & y.lanes) != 0; };
        const auto vfLat = [](const InstructionUsage &u) { return int(u.vfLatency ? u.vfLatency : u.latency); };
        const auto viLat = [](const InstructionUsage &u) { return int(u.viLatency ? u.viLatency : u.latency); };
        const InstructionUsage myUp = upper(k), myLow = lower(k);
        const auto needed = [&](const auto &read) {
            if (k - b < 3) return true;
            for (int p = k - 3; p < k; ++p) if (hits(upper(p).vfWrite, read) || hits(lower(p).vfWrite, read)) return true;
            return false;
        };
        for (int i = 0; i < myUp.vfReadCount; ++i) r.read[i] = needed(myUp.vfRead[i]);
        for (int i = 0; i < myLow.vfReadCount; ++i) r.read[2 + i] = needed(myLow.vfRead[i]);
        r.vi = k - b < 3;
        for (int p = std::max(b, k - 3); p < k && !r.vi; ++p) r.vi = (lower(p).viWrite & myLow.viRead & 0xFFFEu) != 0 && viLat(lower(p)) > k - p;
        const auto marked = [&](const InstructionUsage &u) {
            if (!u.vfWrite.reg) return false;
            if (vfLat(u) != 4 || k + 4 > e) return true;
            for (int j = k + 1; j < k + 4; ++j)
            {
                const InstructionUsage a = upper(j), c = lower(j);
                for (int i = 0; i < a.vfReadCount; ++i) if (hits(u.vfWrite, a.vfRead[i])) return true;
                for (int i = 0; i < c.vfReadCount; ++i) if (hits(u.vfWrite, c.vfRead[i])) return true;
            }
            return false;
        };
        r.upMark = marked(myUp); r.lowMark = marked(myLow);
        const auto longest = [&](const InstructionUsage &a, const InstructionUsage &c) {
            int n = a.accWrite ? int(kAccForwardLatency) : 0;
            if (a.vfWrite.reg) n = std::max(n, vfLat(a));
            if (c.vfWrite.reg) n = std::max(n, vfLat(c));
            if (c.viWrite & 0xFFFEu) n = std::max(n, viLat(c));
            return n;
        };
        const int mine = longest(myUp, myLow);
        for (int j = k + 1; j < e; ++j) if (longest(upper(j), lower(j)) + j - k >= mine) r.last = false;
        if (!mine) r.last = false;
        // MAC flags matter only just before an FMAND; nothing reads status flags (tools/vu1live.py).
        const auto writesFlags = [](uint32_t u) {
            const uint32_t op = u & 63;
            const bool special = op >= 0x3c;
            const uint32_t a = special ? (u & 3) | ((u >> 4) & 0x7c) : op;
            return ((u >> 21) & 15) != 0 && !(special && (a == 0x2f || a == 0x30)) && fmacMode(a) >= 0;
        };
        r.quiet = writesFlags(kStaticPairs[k].upper) && !kStaticPairs[k].flags;
        return r;
    }();
    constexpr uint32_t UQ = (U & ~kQuietFlags) | (plan.quiet ? kQuietFlags : 0u);
    static_assert(immediate || (L >> 25) < 0x14 || (L >> 25) > 0x17 || L == 0x8000033cu, "status flags are not tracked");
    // ---- wait for operands ----
    uint64_t ready = m_cycle;
    {
        const auto lanes = [&]<unsigned Reg, unsigned Mask>() {
            if constexpr (Reg != 0)
            {
                const auto &c = m_vfReady[Reg];
                if constexpr (Mask & 8) ready = std::max(ready, c[0]);
                if constexpr (Mask & 4) ready = std::max(ready, c[1]);
                if constexpr (Mask & 2) ready = std::max(ready, c[2]);
                if constexpr (Mask & 1) ready = std::max(ready, c[3]);
            }
        };
        if constexpr (up.vfReadCount > 0 && plan.read[0]) lanes.template operator()<up.vfRead[0].reg, up.vfRead[0].lanes>();
        if constexpr (up.vfReadCount > 1 && plan.read[1]) lanes.template operator()<up.vfRead[1].reg, up.vfRead[1].lanes>();
        if constexpr (low.vfReadCount > 0 && plan.read[2]) lanes.template operator()<low.vfRead[0].reg, low.vfRead[0].lanes>();
        if constexpr (low.vfReadCount > 1 && plan.read[3]) lanes.template operator()<low.vfRead[1].reg, low.vfRead[1].lanes>();
        if constexpr (plan.vi) for (uint32_t regs = low.viRead & 0xFFFEu; regs != 0u; regs &= regs - 1u)
            ready = std::max(ready, m_viReady[std::countr_zero(regs)]);
    }
    if constexpr (low.pipeline == PipelineFdiv || low.waitQ)
        if (m_fdiv.valid) ready = std::max(ready, m_fdiv.readyCycle);
    if constexpr (low.pipeline == PipelineEfu) ready = std::max(ready, m_efuResourceReady);
    if constexpr (low.waitP)
        for (const auto &entry : m_efu) if (entry.valid) ready = std::max(ready, entry.readyCycle);
    if (__builtin_expect(ready > m_cycle, 0)) advanceTo(ready);
    if constexpr (low.pipeline == PipelineXgkick)
        while (m_xgkick.active) advanceTo(m_cycle + 1u);

    // ---- execute ----
    constexpr uint32_t viWrites = low.viWrite & 0xFFFEu;
    constexpr uint32_t writtenVi = viWrites ? std::countr_zero(viWrites) : 0;
    [[maybe_unused]] const int32_t oldVi = m_state.vi[writtenVi];
    constexpr uint32_t upWrite = up.vfWrite.reg;
    constexpr bool shadow = upWrite != 0 && (low.vfWrite.reg == upWrite ||
        (low.vfReadCount > 0 && low.vfRead[0].reg == upWrite && low.vfRead[0].lanes) ||
        (low.vfReadCount > 1 && low.vfRead[1].reg == upWrite && low.vfRead[1].lanes));
    if constexpr (low.pipeline == PipelineBranch || low.pipeline == PipelineXgkick) { m_state.pc = Pc; m_state.cycles = m_cycle; }
    if constexpr (immediate)
    {
        upperFast<UQ>();
        m_state.i = normalizeOperand(std::bit_cast<float>(L));
    }
    else if constexpr (shadow)
    {
        const float32x4_t before = vld1q_f32(m_state.vf[upWrite]);
        upperFast<UQ>();
        const float32x4_t after = vld1q_f32(m_state.vf[upWrite]);
        vst1q_f32(m_state.vf[upWrite], before);
        execLowerFast(L, data, size, gs, memory, U);
        vst1q_f32(m_state.vf[upWrite], after);
    }
    else
    {
        upperFast<UQ>();
        execLowerFast(L, data, size, gs, memory, U);
    }
    m_viBranchBackupValid = false;

    // ---- record results ----
    if constexpr (writtenVi != 0) m_state.vi[writtenVi] = static_cast<int16_t>(m_state.vi[writtenVi]);
    const auto mark = [&]<unsigned Reg, unsigned Mask, unsigned Latency>() {
        if constexpr (Reg != 0)
        {
            const uint64_t done = m_cycle + Latency;
            auto &c = m_vfReady[Reg];
            if constexpr (Mask & 8) c[0] = done;
            if constexpr (Mask & 4) c[1] = done;
            if constexpr (Mask & 2) c[2] = done;
            if constexpr (Mask & 1) c[3] = done;
        }
    };
    if constexpr (plan.lowMark && (low.vfWrite.reg != upWrite || upWrite == 0))
        mark.template operator()<low.vfWrite.reg, low.vfWrite.lanes, (low.vfLatency ? low.vfLatency : low.latency)>();
    if constexpr (plan.upMark) mark.template operator()<up.vfWrite.reg, up.vfWrite.lanes, (up.vfLatency ? up.vfLatency : up.latency)>();
    for (uint32_t regs = viWrites; regs != 0u; regs &= regs - 1u)
    {
        const uint64_t done = m_cycle + (low.viLatency ? low.viLatency : low.latency);
        m_viReady[std::countr_zero(regs)] = done;
    }
    if constexpr (plan.last)
    {
        constexpr uint32_t longest = std::max({up.accWrite ? uint32_t(kAccForwardLatency) : 0u,
            up.vfWrite.reg ? uint32_t(up.vfLatency ? up.vfLatency : up.latency) : 0u,
            low.vfWrite.reg && low.vfWrite.reg != upWrite ? uint32_t(low.vfLatency ? low.vfLatency : low.latency) : 0u,
            viWrites ? uint32_t(low.viLatency ? low.viLatency : low.latency) : 0u});
        m_nextWriteSequence = std::max(m_nextWriteSequence, m_cycle + longest);
    }
    if constexpr (writtenVi != 0 && low.delaysNextBranchRead) recordViWriteForBranch(writtenVi, oldVi);
    if constexpr (up.vfWrite.reg == 0 || low.vfWrite.reg == 0) vst1q_f32(m_state.vf[0], (float32x4_t{0, 0, 0, 1}));
    m_state.vi[0] = 0;
    tickFast();
}

#include "rumble_vu1_gen.inl"

namespace
{
    struct StaticMap
    {
        std::array<uint64_t, 32> bits{};
        StaticMap() { for (uint32_t pc : kStaticLabels) bits[pc / 8 / 64] |= 1ull << (pc / 8 % 64); }
        bool has(uint32_t pc) const { return (bits[(pc / 8 / 64) & 31] >> (pc / 8 % 64)) & 1u; }
    };
    const StaticMap staticMap;
    bool staticOff = false;                    // VU thread only
    thread_local bool staticShadow = false;    // the repeat by the interpreter: no compiled code, no GIF output
    std::array<uint16_t, 2048> staticMatched{};
}

bool VU1Interpreter::staticKnown(const uint8_t *code, uint32_t codeSize, const PS2Memory *memory)
{
    static uint64_t seen = ~0ull;
    static bool known = false;
    static const bool enabled = [] { const char *v = std::getenv("PS2_VU1_STATIC"); return !v || std::strcmp(v, "0"); }();
    if (!enabled || staticOff || staticShadow || m_unit != Unit::VU1 || !memory || code != memory->getVU1Code()) return false;
    const uint64_t generation = memory->getVU1CodeGeneration();
    if (seen != generation)
    {
        uint64_t h = 1469598103934665603ull;
        for (uint32_t i = 0; i < codeSize; ++i) h = (h ^ code[i]) * 1099511628211ull;
        known = h == kStaticHash;
        seen = generation;
    }
    return known;
}

// Runs the interpreter on a copy first; returns the copy to compare with, or null.
VU1Interpreter *VU1Interpreter::beginStaticCheck(uint8_t *code, uint32_t codeSize, const uint8_t *data, uint32_t dataSize,
                                                 GS &gs, PS2Memory *memory, uint32_t maxCycles, uint8_t *&shadowData)
{
    if (!staticMap.has(m_state.pc) || dataSize != 16384u || staticMatched[m_state.pc / 8 % 2048] >= 128) return nullptr;
    static VU1Interpreter *shadow = new VU1Interpreter(Unit::VU1);
    static std::array<uint8_t, 16384> bytes;
    *shadow = *this;
    std::memcpy(bytes.data(), data, dataSize);
    staticShadow = true;
    shadow->run(code, codeSize, bytes.data(), dataSize, gs, memory, maxCycles);
    staticShadow = false;
    shadowData = bytes.data();
    return shadow;
}

void VU1Interpreter::endStaticCheck(const VU1Interpreter &shadow, const uint8_t *shadowData, const uint8_t *data, uint32_t entryPc)
{
    const auto *a = reinterpret_cast<const uint32_t *>(&m_state), *b = reinterpret_cast<const uint32_t *>(&shadow.m_state);
    uint32_t word = ~0u;
    const uint32_t pads = 0;
    (void)pads;
    for (uint32_t i = 0; i < sizeof(VU1State) / 4 && word == ~0u; ++i)
        if (a[i] != b[i] && i != offsetof(VU1State, branchTarget) / 4 && i != offsetof(VU1State, mac) / 4 && i != offsetof(VU1State, status) / 4) word = i;
    const bool sameData = !std::memcmp(data, shadowData, 16384);
    if (word == ~0u && sameData && m_cycle == shadow.m_cycle)
    {
        if (++staticMatched[entryPc / 8 % 2048] == 128) std::fprintf(stderr, "[vu1] %x compiled%c", entryPc, 10);
        return;
    }
    staticOff = true;
    std::fprintf(stderr, "[vu1] %x differs after %u: state word %d %08x/%08x data %s cycle %lld%c", entryPc, unsigned(staticMatched[entryPc / 8 % 2048]),
        int(word), word == ~0u ? 0 : a[word], word == ~0u ? 0 : b[word], sameData ? "same" : "differs", (long long)(m_cycle - shadow.m_cycle), 10);
}
#endif
