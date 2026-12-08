#ifndef PS2_VU1_DETAIL_H
#define PS2_VU1_DETAIL_H

#include "runtime/ps2_vu1.h"
#include <cstdint>
#include <cstring>

// Shared inline definitions let each VU translation unit eliminate unused
// operand preparation without changing the bit-level normalization rules.
inline float VU1Interpreter::normalizeOperand(float value) const
{
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const uint32_t exponent = (bits >> 23) & 0xFFu;
    if (exponent == 0u)
    {
        bits &= 0x80000000u;
    }
    else if (exponent == 0xFFu)
    {
        bits = (bits & 0x80000000u) | 0x7F7FFFFFu;
    }
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

inline float VU1Interpreter::broadcast(const float *vf, uint8_t bc)
{
    return normalizeOperand(vf[bc & 3u]);
}

// Instruction field extraction helpers
static constexpr uint8_t DEST(uint32_t i) { return (uint8_t)((i >> 21) & 0xF); }
static constexpr uint8_t FT(uint32_t i) { return (uint8_t)((i >> 16) & 0x1F); }
static constexpr uint8_t FS(uint32_t i) { return (uint8_t)((i >> 11) & 0x1F); }
static constexpr uint8_t FD(uint32_t i) { return (uint8_t)((i >> 6) & 0x1F); }
static constexpr uint8_t BC(uint32_t i) { return (uint8_t)(i & 0x3); }

// Lower instruction field helpers
static constexpr uint8_t LIT(uint32_t i) { return (uint8_t)((i >> 16) & 0x1F); }
static constexpr uint8_t LIS(uint32_t i) { return (uint8_t)((i >> 11) & 0x1F); }
static constexpr uint8_t LID(uint32_t i) { return (uint8_t)((i >> 6) & 0x1F); }
static constexpr uint8_t VIT(uint32_t i) { return (uint8_t)((i >> 16) & 0xF); }
static constexpr uint8_t VIS(uint32_t i) { return (uint8_t)((i >> 11) & 0xF); }
static constexpr uint8_t VID(uint32_t i) { return (uint8_t)((i >> 6) & 0xF); }
static constexpr int16_t IMM11(uint32_t i) { return (int16_t)(int32_t)((int32_t)(i << 21) >> 21); }
static constexpr int16_t IMM15(uint32_t i)
{
    uint32_t lo11 = i & 0x7FF;
    uint32_t hi4 = (i >> 21) & 0xF;
    uint32_t raw = (hi4 << 11) | lo11;
    return (int16_t)(int32_t)((int32_t)(raw << 17) >> 17);
}

#endif
