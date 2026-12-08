#pragma once
#include <array>
#include <cstdint>
#include "runtime/ps2_vu1.h"

class PS2Memory;
struct VU1State;

namespace rumble_vu
{
    // Candidate math is pure; the interpreter owns application and GIF timing.
    struct Packet
    {
        std::array<uint32_t, 4096> words{};
        std::array<uint8_t, 4096> compared{};
        std::array<uint32_t, 128> vf{};
        std::array<uint8_t, 128> vfCompared{};
        std::array<int32_t, 16> vi{};
        // ACC.xyzw,Q,P,I,R,MAC,CLIP,STATUS (raw words).
        std::array<uint32_t, 11> scalar{};
        uint32_t groups = 0, prefix = 0, vertices = 0, packetQwords = 0;
        uint32_t kickCycles = 0, totalCycles = 0;
    };
    // Reference transform remains available for numeric/performance comparisons.
    bool buildPacket(const uint8_t *data, uint32_t top, const VU1State &entry, Packet &out, bool referenceTransform = false);
    struct ClipPacket
    {
        VU1State state{};
        // local: the builders write VU memory in place (16 KB); undoClip() takes the writes back.
        uint8_t *data = nullptr;
        uint32_t kickCycles = 0, totalCycles = 0, packetStart = 0, packetQwords = 0, kickPc = 0;
    };
    // Research output for the full clipping boundary. The input bank has at
    // most224 qwords: at most72 split triangles, one prefix and one main kick.
    // Own intermediate bytes because the guest reuses its two packet buffers.
    struct ClipTransfers
    {
        struct Kick { uint32_t cycle=0, start=0, qwords=0, offset=0; };
        std::array<Kick,74> kicks{};
        std::array<uint8_t,32768> bytes{};
        uint32_t count=0, size=0;
    };
    using PolygonVector = std::array<uint32_t, 4>;
    // Raw float-word colour, texture and object position, in that order.
    using PolygonVertex = std::array<PolygonVector, 3>;
    struct Polygon
    {
        std::array<PolygonVertex, 8> vertices{};
        uint32_t count = 0;
    };
    // Research candidate only: attribute interpolation, NOT a complete VU
    // boundary. The caller must separately preserve scratch-buffer aliasing,
    // register/flag state, guest timing and every intermediate GIF packet.
    bool buildClippedPolygon(const Polygon &input, const std::array<PolygonVector, 4> &matrix,
        uint32_t planeMask, const PolygonVector &normal, const PolygonVector &planePoint, Polygon &out);
    // Complete idle 1C68 helper boundary returning through 1608. Research
    // candidate only; no GIF kicks, and not connected to runtime execution.
    bool buildPolygonBoundary(const uint8_t *data, const VU1State &entry, ClipPacket &out);
    // Pure direct-dataflow candidate; application remains disabled until live
    // state/data/timing comparisons and interpreter entry contracts pass.
    bool buildClipPacket(const uint8_t *data, const VU1State &entry, ClipPacket &out, bool referenceFlags = false,
        ClipTransfers *transfers = nullptr);
    bool buildReflectPacket(const uint8_t *data, const VU1State &entry, ClipPacket &out, bool referenceArithmetic = false);
    bool buildDebrisPacket(const uint8_t *data, const VU1State &entry, ClipPacket &out);
    bool buildQuadPacket(const uint8_t *data, const VU1State &entry, ClipPacket &out);
    bool buildDualBasisPacket(const uint8_t *data, const VU1State &entry, ClipPacket &out);
    bool buildReflectLitPacket(const uint8_t *data, const VU1State &entry, ClipPacket &out, bool referenceArithmetic = false);
    bool buildLitPacket(const uint8_t *data, const VU1State &entry, ClipPacket &out, bool referenceArithmetic = false);
    bool clipNativeEnabled(uint32_t entryPc = 0x1618);
    const ClipPacket *prepareClipNative(const VU1State &state, const uint8_t *code, uint32_t codeSize,
        const uint8_t *data, uint32_t dataSize, PS2Memory *memory, uint32_t maxCycles, bool &compare);
    const ClipTransfers *preparedClipTransfers();
    void undoClip();
    void endClipComparison(const VU1State &state, const uint8_t *data, bool idle);
    void recordClipNativeExecution(uint32_t cycles, uint32_t entryPc = 0x1618);
    // VF words0..127, VI128..143, scalar144..154; 155 means equal.
    uint32_t firstRegisterMismatch(const Packet &expected, const VU1State &actual);
    bool validateTransfer(Packet &packet, uint32_t top);
    bool nativeReady();
    const Packet *prepareNative(const VU1State &state, const uint8_t *code, uint32_t codeSize,
                                const uint8_t *data, uint32_t dataSize, PS2Memory *memory,
                                uint32_t maxCycles);
    void applyRegisters(const Packet &packet, VU1State &state);
    void recordNativeExecution(uint32_t cycles);
    bool beginComparison(const VU1State &state, const uint8_t *code, uint32_t codeSize,
                         const uint8_t *data, uint32_t dataSize, PS2Memory *memory);
    void endComparison(const VU1State &state, const uint8_t *data);
    // Optional bounded research snapshots; these never replace execution.
    bool beginClipSample(const VU1State &state, const uint8_t *code, uint32_t codeSize,
                         const uint8_t *data, uint32_t dataSize, PS2Memory *memory,
                         bool pipelinesIdle, uint32_t maxCycles);
    void endClipSample(const VU1State &state, const uint8_t *data, bool pipelinesIdle);
}
