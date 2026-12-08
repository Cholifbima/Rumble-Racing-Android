#pragma once

#include "ps2_stubs.h"
#include <span>
#include <string>
#include <vector>

namespace ps2_ipu
{
    struct Picture
    {
        uint32_t width = 0;
        uint32_t height = 0;
        // Row-major 16x16 blocks, each containing 256 RGBA pixels, alpha 0x80.
        std::vector<uint8_t> macroblocks;
    };

    // Single-frame, flags-zero IPUM with default matrices and no thresholds.
    // This is a native asset decoder, not an emulation of IPU registers/DMA.
    // Failure leaves output unchanged. No device or filesystem access.
    bool decodePicture(std::span<const uint8_t> input, Picture &output, std::string &error);
}

namespace ps2_stubs
{
    void sceIpuInit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
    void sceIpuRestartDMA(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
    void sceIpuStopDMA(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
    void sceIpuSync(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
}
