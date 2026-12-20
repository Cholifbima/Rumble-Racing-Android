#if defined(__aarch64__)
#include <arm_neon.h>
#endif
#include "runtime/gs/gs_diligent_device.h"
#include "runtime/gs/ps2_gs_memory.h"
#include "runtime/gs/ps2_gs_psmct32.h"
#include "runtime/gs/ps2_gs_psmct16.h"
#include "runtime/gs/ps2_gs_psmt8.h"
#include "runtime/gs/ps2_gs_psmt4.h"

#include "Common/interface/RefCntAutoPtr.hpp"
#include "Graphics/GraphicsEngine/interface/RenderDevice.h"
#include "Graphics/GraphicsEngine/interface/DeviceContext.h"
#include "Graphics/GraphicsEngine/interface/Buffer.h"
#include "Graphics/GraphicsEngine/interface/Fence.h"
#include "Graphics/GraphicsEngine/interface/Shader.h"
#include "Graphics/GraphicsEngine/interface/PipelineState.h"
#include "Graphics/GraphicsEngine/interface/ShaderResourceBinding.h"
#if PS2X_GPU_D3D11
#include "Graphics/GraphicsEngineD3D11/interface/EngineFactoryD3D11.h"
#endif
#if PS2X_GPU_D3D12
#include "Graphics/GraphicsEngineD3D12/interface/EngineFactoryD3D12.h"
#endif
#if PS2X_GPU_Vk
#include "Graphics/GraphicsEngineVulkan/interface/EngineFactoryVk.h"
#endif
#if PS2X_GPU_OpenGL
#include "Graphics/GraphicsEngineOpenGL/interface/EngineFactoryOpenGL.h"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <bit>
#include <cfenv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <thread>

void gsTexCount(const GSPrimitiveBatch &, uint32_t); // gs_frontend.cpp, a test log
namespace gs_prefetch_diagnostics
{
std::atomic<uint64_t> earlyFenceWaitReturns{0};
}

namespace
{
using namespace Diligent;
constexpr uint32_t VramBytes = 4u * 1024u * 1024u;
constexpr uint32_t BatchCapacity = 1024; // local: was 128; fewer dispatches and barriers
// Together with |S|,|T| <= 64 and texture dimensions <= 1024, this keeps
// projected texel coordinates below 6.57e8 (including edge extrapolation),
// safely inside signed 32-bit sampling coordinates and far from the shader's
// 1e-8 zero-Q rule. Distant geometry may legitimately have Q below 0.001.
constexpr float MinimumTextureQ = 0.0001f;
static_assert(BatchCapacity <= 65536 && BatchCapacity % 2 == 0); // Two 16-bit indices per GPU word.
constexpr uint32_t MaxTiles = 128 * 128; // 2048 x 2048, 16-pixel tiles.
// CT32/CT24 non-aliasing scissor footprints span at most 512 GS pages;
// each page contains eight 16x16 tiles. Aliasing clears are isolated, so
// their larger logical rectangle contributes at most MaxTiles references.
constexpr uint32_t MaxUniqueTiles = VramBytes / (16 * 16 * sizeof(uint32_t));
constexpr uint32_t MaxTileReferences = std::max(MaxTiles, BatchCapacity * MaxUniqueTiles);

// The same shader is compiled for each API. Keep GS storage in a uint buffer:
// treating it as an ordinary RGBA texture loses aliasing and masked-write rules.
constexpr char ShaderSource[] = R"hlsl(
struct DrawParams
{
    uint4 Frame; // page base, width in pages, PSM, operation (0 clear, 1 triangle)
    uint4 Rect;
    uint4 ColorMask;
    float4 V0;
    float4 V1;
    float4 V2;
    uint4 Texture; // base block, buffer width, texture width, height
    uint4 Mode; // texture PSM, flags, TFX, TCC
    uint4 Wrap; // U mode, V mode, U region min/max
    uint4 WrapMore; // V region min/max, TEXA.TA0, TEXA.AEM
    float4 T0;
    float4 T1;
    float4 T2;
    uint4 Colors; // packed vertex RGBA, flags: IIP/FOG/ABE/PABE
    uint4 PixelState; // TEST, ALPHA selectors, ALPHA.FIX, packed FOGCOL
    uint4 Palette; // CBP, CPSM, CSM, packed CLUT bank/mask
    uint4 PaletteLayout; // CBW, COU, COV, TEXA.TA1
    uint4 Depth0; // Double bit patterns for vertex Z0/Z1.
    uint4 Depth1; // Double Z2 bits, ZBP, PSM | WRITE(64) | ACTIVE(128).
};
StructuredBuffer<DrawParams> Commands;
#if GS_ENTRY == 0
StructuredBuffer<uint2> TileHeaders;
StructuredBuffer<uint> TileIndices;
#endif
StructuredBuffer<uint> PageOffsets;
RWStructuredBuffer<uint> Vram;
#if GS_ENTRY == 2 || GS_ENTRY == 4 || GS_ENTRY == 5
RWStructuredBuffer<uint> DisplayPixels; // Aliases idle tile-index scratch.
#endif
#if GS_ENTRY == 3 || GS_ENTRY == 4
RWStructuredBuffer<uint2> DisplayFlags; // Aliases idle tile-header scratch.
#endif
uint PageOffset(uint index)
{
    return (PageOffsets[index >> 1] >> ((index & 1) * 16)) & 65535;
}
#if GS_ENTRY == 0
uint DrawIndex(uint index)
{
    return (TileIndices[index >> 1] >> ((index & 1) * 16)) & 65535;
}
#endif

// Raw transfer addressing: word address, bit shift, unshifted value mask.
// Color/depth conversion here is raw integer truncation, not RGBA conversion.
uint3 TransferAddress(uint psm, uint base, uint width, uint x, uint y)
{
    if (psm == 2 || psm == 10 || psm == 50 || psm == 58)
    {
        uint table = (psm == 10 || psm == 58) ? 6144 : 2048;
        uint offset = PageOffset(table + (y & 63) * 64 + (x & 63));
        if (psm >= 48) offset ^= 6144u;
        uint addr = (base << 8) + (((y >> 6) * width + (x >> 6)) << 13) + offset;
        return uint3((addr >> 2) & 0xfffff, (addr & 2) * 8, 65535);
    }
    if (psm == 19)
    {
        uint addr = (base << 8) + (((y >> 6) * (width >> 1) + (x >> 7)) << 13) +
            PageOffset(10240 + (y & 63) * 128 + (x & 127));
        return uint3((addr >> 2) & 0xfffff, (addr & 3) * 8, 255);
    }
    if (psm == 20)
    {
        uint addr = (base << 9) + (((y >> 7) * (width >> 1) + (x >> 7)) << 14) +
            PageOffset(18432 + (y & 127) * 128 + (x & 127));
        return uint3((addr >> 3) & 0xfffff, (addr & 7) * 4, 15);
    }
    uint offset = PageOffset((y & 31) * 64 + (x & 63));
    if (psm == 48 || psm == 49) offset ^= 1536u;
    uint addr = ((base << 6) + (((y >> 5) * width + (x >> 6)) << 11) + offset) & 0xfffff;
    uint shift = psm == 27 || psm == 36 ? 24 : psm == 44 ? 28 : 0;
    uint mask = psm == 1 || psm == 49 ? 0xffffff : psm == 27 ? 255 :
        psm == 36 || psm == 44 ? 15 : 0xffffffff;
    return uint3(addr, shift, mask);
}

#if GS_ENTRY >= 2
uint DisplayColor(DrawParams d, uint x, uint y)
{
    uint3 address = TransferAddress(d.Frame.z, d.Frame.x, d.Frame.y,
                                   d.Rect.x + x, d.Rect.y + y);
    uint color = (Vram[address.x] >> address.y) & address.z;
    if (d.Frame.z == 2 || d.Frame.z == 10)
    {
        uint3 rgb = uint3(color & 31, (color >> 5) & 31, (color >> 10) & 31);
        rgb = (rgb << 3) | (rgb >> 2);
        uint a = (color & 32768) != 0 ? 128 : 0;
        color = rgb.x | (rgb.y << 8) | (rgb.z << 16) | (a << 24);
    }
    else if (d.Frame.z == 1) color |= 0xff000000u;
    return color;
}
#endif
#if GS_ENTRY == 2
[numthreads(8, 8, 1)]
void displayMain(uint3 id : SV_DispatchThreadID)
{
    DrawParams d = Commands[0];
    if (id.x >= d.Rect.z || id.y >= d.Rect.w) return;
    uint color = DisplayColor(d, id.x, id.y);
    if (d.Mode.x == 0) color |= 0xff000000u;
    DisplayPixels[id.y * d.Rect.z + id.x] = color;
}
#endif

#if GS_ENTRY == 5
[numthreads(64, 1, 1)]
void readLocal(uint3 id : SV_DispatchThreadID)
{
    DrawParams d = Commands[0];
    if (id.x >= d.Rect.z * d.Rect.w) return;
    uint3 address = TransferAddress(d.Frame.z, d.Frame.x, d.Frame.y,
        d.Rect.x + id.x % d.Rect.z, d.Rect.y + id.x / d.Rect.z);
    DisplayPixels[id.x] = (Vram[address.x] >> address.y) & address.z;
}
#endif

#if GS_ENTRY == 3
groupshared uint NonBlack;
[numthreads(8, 8, 1)]
void scanDisplay(uint3 id : SV_DispatchThreadID, uint3 lane : SV_GroupThreadID)
{
    DrawParams source = Commands[id.z + 1];
    if (lane.x == 0 && lane.y == 0) NonBlack = 0;
    GroupMemoryBarrierWithGroupSync();
    // Keep barriers unconditional for FXC as well as DXC/GLSL compilers.
    if (source.Mode.x != 0 && id.x < source.Rect.z && id.y < source.Rect.w &&
        (DisplayColor(source, id.x, id.y) & 0xffffffu) != 0)
        InterlockedOr(NonBlack, 1u);
    GroupMemoryBarrierWithGroupSync();
    if (lane.x == 0 && lane.y == 0 && NonBlack != 0)
        InterlockedOr(DisplayFlags[id.z].x, 1u);
}
#endif

#if GS_ENTRY == 4
uint DisplaySource(uint first, uint count)
{
    for (uint i = 0; i < count; ++i)
        if (DisplayFlags[first + i].x != 0) return first + i;
    return first;
}
uint3 DisplayRGB(uint color)
{ return uint3(color & 255, (color >> 8) & 255, (color >> 16) & 255); }
[numthreads(8, 8, 1)]
void composeDisplay(uint3 id : SV_DispatchThreadID)
{
    DrawParams plan = Commands[0];
    if (id.x >= plan.Frame.x || id.y >= plan.Wrap.y) return;
    uint y = id.y + plan.Wrap.x;
    if ((plan.Rect.w & 1) != 0 && plan.Frame.y >= 2)
        y = min((y & ~1u) + ((plan.Rect.w >> 1) & 1), plan.Frame.y - 1);
    DrawParams first = Commands[DisplaySource(plan.Frame.z, plan.Frame.w) + 1];
    uint3 rgb;
    if (plan.Rect.z == 0) rgb = DisplayRGB(DisplayColor(first, id.x, y));
    else
    {
        rgb = DisplayRGB(plan.Mode.w);
        DrawParams second = Commands[DisplaySource(plan.Rect.x, plan.Rect.y) + 1];
        if (plan.Mode.z == 0 && id.x < second.Rect.z && y < second.Rect.w)
            rgb = DisplayRGB(DisplayColor(second, id.x, y));
        if (id.x < first.Rect.z && y < first.Rect.w)
        {
            uint color = DisplayColor(first, id.x, y);
            uint factor = plan.Mode.y != 0 ? plan.Mode.x : min(255u, (color >> 24) * 2u);
            int3 delta = int3(DisplayRGB(color)) - int3(rgb);
            rgb = uint3(clamp(int3(rgb) + (delta * int(factor)) / 255, 0, 255));
        }
    }
    DisplayPixels[id.y * plan.Frame.x + id.x] = rgb.x | (rgb.y << 8) | (rgb.z << 16) | 0xff000000u;
}
#endif

#if GS_ENTRY == 1
[numthreads(1, 1, 1)]
void copyLocal()
{
    DrawParams copy = Commands[0];
    // One invocation preserves exact sequential feedback, even when a later
    // source aliases an earlier destination or pixels share bytes/nibbles.
    // The host bounds this path to small transfers; no large serial GPU loop.
    [loop] for (uint i = 0; i < copy.Mode.x * copy.Mode.y; ++i)
    {
        uint x = i % copy.Mode.x, y = i / copy.Mode.x;
        if ((copy.Mode.z & 2) != 0) x = copy.Mode.x - x - 1;
        if ((copy.Mode.z & 1) != 0) y = copy.Mode.y - y - 1;
        uint3 src = TransferAddress(copy.Frame.z, copy.Frame.x, copy.Frame.y,
                                   x + copy.Rect.x, y + copy.Rect.y);
        uint3 dst = TransferAddress(copy.Texture.z, copy.Texture.x, copy.Texture.y,
                                   x + copy.Rect.z, y + copy.Rect.w);
        uint value = (Vram[src.x] >> src.y) & src.z;
        uint mask = dst.z << dst.y;
        Vram[dst.x] = (Vram[dst.x] & ~mask) | ((value & dst.z) << dst.y);
    }
}

#endif

#if GS_ENTRY == 0
uint4 Unpack(uint value)
{
    return uint4(value & 255, (value >> 8) & 255, (value >> 16) & 255, value >> 24);
}
float RoundedReciprocal(float value)
{
    // Hardware rcp can differ by an ULP and cross a bilinear rounding boundary.
    // Refine its 24-bit mantissa with an exact integer remainder. The product
    // wraps modulo 2^32; the small signed residual around 2^47 is still exact.
    // Validated host input guarantees a finite, normal reciprocal here.
    uint raw = asuint(value);
    uint divisor = (raw & 0x7fffff) | 0x800000;
    float normalized = asfloat(0x3f800000 | (raw & 0x7fffff));
    uint mantissa = uint((1.0 / normalized) * 16777216.0);
    int remainder = int(0u - mantissa * divisor);
    while (remainder < 0) { --mantissa; remainder += int(divisor); }
    while (remainder >= int(divisor)) { ++mantissa; remainder -= int(divisor); }
    uint twice = uint(remainder) * 2;
    if (twice > divisor || (twice == divisor && (mantissa & 1) != 0)) ++mantissa;
    uint exponent = 253 - ((raw >> 23) & 255);
    if (mantissa >= 0x1000000) { mantissa >>= 1; ++exponent; }
    return asfloat((raw & 0x80000000) | (exponent << 23) | (mantissa & 0x7fffff));
}
float PixelRatio(uint pixel, uint span)
{
    // Exactly rounded (pixel + 0.5)/span for bounded integer sprite spans.
    // Correct an approximate float quotient using its small integer residual,
    // avoiding shader double division and an extra hardware requirement.
    uint numerator = pixel * 2 + 1, divisor = span * 2;
    int exponent = int(firstbithigh(numerator)) - int(firstbithigh(divisor));
    uint normalized = numerator << uint(-exponent);
    if (normalized < divisor) { normalized <<= 1; --exponent; }
    uint mantissa = uint((float(normalized) / float(divisor)) * 8388608.0);
    int remainder = int((normalized << 23) - mantissa * divisor);
    while (remainder < 0) { --mantissa; remainder += int(divisor); }
    while (remainder >= int(divisor)) { ++mantissa; remainder -= int(divisor); }
    uint twice = uint(remainder) * 2;
    if (twice > divisor || (twice == divisor && (mantissa & 1) != 0)) ++mantissa;
    if (mantissa >= 0x1000000) { mantissa >>= 1; ++exponent; }
    return asfloat((uint(exponent + 127) << 23) | (mantissa & 0x7fffff));
}
int WrapCoordinate(int value, uint size, uint mode, uint lo, uint hi)
{
    int result = int((uint(value) & lo) | hi);
    if (mode == 0) result = int(uint(value) & (size - 1));
    else if (mode == 1) result = clamp(value, 0, int(size) - 1);
    else if (mode == 2) result = min(max(value, int(lo)), int(hi));
    return result;
}
uint ReadTexel(uint psm, uint base, uint width, uint x, uint y, bool atomicHigh)
{
    uint value = 0;
    if (psm == 2 || psm == 10)
    {
        uint page = (y >> 6) * width + (x >> 6);
        uint table = psm == 2 ? 2048 : 6144;
        uint addr = (base << 8) + (page << 13) + PageOffset(table + (y & 63) * 64 + (x & 63));
        value = (Vram[(addr >> 2) & 0xfffff] >> ((addr & 2) * 8)) & 65535;
    }
    else if (psm == 19)
    {
        uint page = (y >> 6) * max(width >> 1, 1u) + (x >> 7);
        uint addr = (base << 8) + (page << 13) + PageOffset(10240 + (y & 63) * 128 + (x & 127));
        value = (Vram[(addr >> 2) & 0xfffff] >> ((addr & 3) * 8)) & 255;
    }
    else if (psm == 20)
    {
        uint page = (y >> 7) * max(width >> 1, 1u) + (x >> 7);
        // T4 table and address are in nibbles, not bytes.
        uint addr = (base << 9) + (page << 14) + PageOffset(18432 + (y & 127) * 128 + (x & 127));
        value = (Vram[(addr >> 3) & 0xfffff] >> ((addr & 7) * 4)) & 15;
    }
    else
    {
        uint page = (y >> 5) * width + (x >> 6);
        uint addr = ((base << 6) + (page << 11) + PageOffset((y & 31) * 64 + (x & 63))) & 0xfffff;
        // Z24 and a high indexed texture may share a word. Both participants
        // use atomics in that batch, even though the sampled bits are immutable.
        if (atomicHigh && (psm == 27 || psm == 36 || psm == 44)) InterlockedOr(Vram[addr], 0u, value);
        else value = Vram[addr];
        if (psm == 1) value &= 0xffffff;
        else if (psm == 27) value >>= 24;
        else if (psm == 36) value = (value >> 24) & 15;
        else if (psm == 44) value >>= 28;
    }
    return value;
}
uint4 DecodeColor(DrawParams draw, uint psm, uint value)
{
    uint4 color = Unpack(value);
    if (psm == 1)
        color.a = draw.WrapMore.w != 0 && value == 0 ? 0 : draw.WrapMore.z;
    else if (psm == 2 || psm == 10)
    {
        color.rgb = uint3((value & 31) << 3, ((value >> 5) & 31) << 3, ((value >> 10) & 31) << 3);
        color.a = (value & 32768) != 0 ? draw.PaletteLayout.w :
            (draw.WrapMore.w != 0 && (value & 32767) == 0 ? 0 : draw.WrapMore.z);
    }
    return color;
}
uint4 SamplePoint(DrawParams draw, int u, int v)
{
    uint x = uint(WrapCoordinate(u, draw.Texture.z, draw.Wrap.x, draw.Wrap.z, draw.Wrap.w));
    uint y = uint(WrapCoordinate(v, draw.Texture.w, draw.Wrap.y, draw.WrapMore.x, draw.WrapMore.y));
    uint psm = draw.Mode.x;
    uint value = ReadTexel(psm, draw.Texture.x, draw.Texture.y, x, y, (draw.Mode.y & (32 | 128)) != 0);
    if (psm == 27 && (draw.Mode.y & 64) != 0) value &= 127;
    if (psm == 19 || psm == 20 || psm == 27 || psm == 36 || psm == 44)
    {
        uint index = value;
        psm = draw.Palette.y;
        if (draw.Palette.z == 0)
        {
            index = (index + (draw.Palette.w >> 16)) & (draw.Palette.w & 65535);
            index = (index & ~24u) | ((index & 8) << 1) | ((index & 16) >> 1);
        }
        uint px = draw.PaletteLayout.y + (index & 15);
        uint py = draw.PaletteLayout.z + (index >> 4);
        value = ReadTexel(psm, draw.Palette.x, draw.PaletteLayout.x, px, py, false);

    }
    return DecodeColor(draw, psm, value);
}
uint RoundChannel(float value)
{
    value = clamp(value, 0.0, 255.0);
    uint whole = uint(value);
    return min(whole + ((value - float(whole)) >= 0.5 ? 1u : 0u), 255u);
}
)hlsl"
R"hlsl(uint4 SampleTexture(DrawParams draw, float2 uv)
{
    uint4 color = uint4(0, 0, 0, 0);
    if ((draw.Mode.y & 4) == 0)
        color = SamplePoint(draw, int(uv.x), int(uv.y));
    else
    {
        precise float2 samplePos = uv - 0.5;
        int2 low = int2(floor(samplePos));
        precise float2 f = samplePos - float2(low);
        float4 a = float4(SamplePoint(draw, low.x, low.y));
        // Zero-weight neighbors cannot affect integer color channels. Avoid
        // reading them: the host sprite footprint uses these exact tap rules
        // to keep adjacent render targets disjoint at texel-center edges.
        precise float4 top = a;
        if (f.x != 0.0)
        {
            float4 b = float4(SamplePoint(draw, low.x + 1, low.y));
            top = a + (b - a) * f.x;
        }
        precise float4 result = top;
        if (f.y != 0.0)
        {
            float4 c = float4(SamplePoint(draw, low.x, low.y + 1));
            precise float4 bottom = c;
            if (f.x != 0.0)
            {
                float4 d = float4(SamplePoint(draw, low.x + 1, low.y + 1));
                bottom = c + (d - c) * f.x;
            }
            result = top + (bottom - top) * f.y;
        }
        // Match CPU lround without rounding a value just below 0.5 up during a
        // float + 0.5 operation, and without requiring shader float64 support.
        color = uint4(RoundChannel(result.r), RoundChannel(result.g), RoundChannel(result.b), RoundChannel(result.a));
    }
    return color;
}
uint4 Combine(DrawParams draw, uint4 shade, uint4 texel)
{
    uint4 color = texel;
    color.a = draw.Mode.w != 0 ? texel.a : shade.a;
    if (draw.Mode.z == 0)
    {
        color.rgb = min((texel.rgb * shade.rgb) >> 7, 255);
        color.a = draw.Mode.w != 0 ? min((texel.a * shade.a) >> 7, 255) : shade.a;
    }
    else if (draw.Mode.z == 2 || draw.Mode.z == 3)
    {
        color.rgb = min(((texel.rgb * shade.rgb) >> 7) + shade.a, 255);
        if (draw.Mode.z == 2 && draw.Mode.w != 0) color.a = min(texel.a + shade.a, 255);
    }
    return color;
}

uint Pack(uint4 color)
{
    return color.r | (color.g << 8) | (color.b << 16) | (color.a << 24);
}
bool AlphaPass(uint test, uint alpha)
{
    uint method = (test >> 1) & 7, reference = (test >> 4) & 255;
    bool accepted = false;
    if (method == 1) accepted = true;
    else if (method == 2) accepted = alpha < reference;
    else if (method == 3) accepted = alpha <= reference;
    else if (method == 4) accepted = alpha == reference;
    else if (method == 5) accepted = alpha >= reference;
    else if (method == 6) accepted = alpha > reference;
    else if (method == 7) accepted = alpha != reference;
    return (test & 1) == 0 || accepted;
}
int3 BlendRGB(uint selector, int3 source, int3 destination)
{
    int3 result = int3(0, 0, 0);
    if (selector == 0) result = source;
    else if (selector == 1) result = destination;
    return result;
}
void ShadePixel(DrawParams draw, uint x, uint y, inout uint pixel, inout bool touched,
                inout uint depth, inout bool depthTouched)
{
    if (x < draw.Rect.x || y < draw.Rect.y || x > draw.Rect.z || y > draw.Rect.w) return;
    uint mask = draw.ColorMask.y | (draw.Frame.z == 1 ? 0xff000000 : 0);
    uint source = draw.ColorMask.x;
    if (draw.Frame.w != 0)
    {
        const bool sprite = draw.Frame.w == 2;
        precise float px = float(x) + 0.5;
        precise float py = float(y) + 0.5;
        precise float winding = draw.V0.w;
        precise float invDenom = draw.V0.z;
        precise float w0 = (((draw.V1.y - draw.V2.y) * (px - draw.V2.x) + (draw.V2.x - draw.V1.x) * (py - draw.V2.y)) * winding) * invDenom;
        precise float w1 = (((draw.V2.y - draw.V0.y) * (px - draw.V2.x) + (draw.V0.x - draw.V2.x) * (py - draw.V2.y)) * winding) * invDenom;
        precise float w2 = 1.0 - w0 - w1;
        if (!sprite && (w0 < -0.0001 || w1 < -0.0001 || w2 < -0.0001)) return;
        uint method = (draw.PixelState.x >> 17) & 3;
        if (method == 0) return;
        uint fragmentZ = 0;
        if ((draw.Depth1.w & 128) != 0)
        {
            if (sprite) fragmentZ = draw.Depth0.x;
            else
            {
#if GS_DEPTH_FP64
                precise double z0 = asdouble(draw.Depth0.x, draw.Depth0.y) * double(w0);
                precise double z1 = asdouble(draw.Depth0.z, draw.Depth0.w) * double(w1);
                precise double z2 = asdouble(draw.Depth1.x, draw.Depth1.y) * double(w2);
                precise double partial = z0 + z1;
                precise double z = partial + z2;
                precise double roundedZ = z + double(0.5);
                fragmentZ = uint(roundedZ);
#else
                // local: no shader doubles (mobile GPUs). Integer depth of vertex 2
                // plus a float offset; exact to the vertex-2 anchor.
                precise float offset = asfloat(draw.Depth0.x) * w0 + asfloat(draw.Depth0.z) * w1;
                uint magnitude = uint(min(abs(offset) + 0.5, 4294967040.0));
                if (offset < 0.0) fragmentZ = draw.Depth1.x > magnitude ? draw.Depth1.x - magnitude : 0;
                else fragmentZ = draw.Depth1.x + min(magnitude, 0xffffffffu - draw.Depth1.x);
#endif
            }
            uint storedZ = depth & ((draw.Depth1.w & 63) == 49 ? 0xffffffu : 0xffffffffu);
            if (method >= 2 && (fragmentZ < storedZ || (method == 3 && fragmentZ == storedZ))) return;
        }
        uint4 color = Unpack(source);
        if ((draw.Colors.w & 1) != 0)
        {
            precise float4 interpolated = float4(Unpack(draw.Colors.x)) * w0 +
                float4(Unpack(draw.Colors.y)) * w1 + float4(Unpack(draw.Colors.z)) * w2;
            color = uint4(clamp(int4(interpolated), 0, 255));
        }
        if ((draw.Mode.y & 1) != 0)
        {
            precise float3 coord = draw.T0.xyz * w0 + draw.T1.xyz * w1 + draw.T2.xyz * w2;
            precise float2 uv = float2(0.0, 0.0);
            if (sprite)
            {
                precise float tx = PixelRatio(uint(int(x) - int(draw.V0.x)), uint(draw.V1.x));
                precise float ty = PixelRatio(uint(int(y) - int(draw.V0.y)), uint(draw.V1.y));
                precise float u = draw.T0.x + (draw.T1.x - draw.T0.x) * tx;
                precise float v = draw.T0.y + (draw.T1.y - draw.T0.y) * ty;
                if ((draw.Mode.y & 2) != 0)
                {
                    precise float fu = u * 16.0 + 0.5, fv = v * 16.0 + 0.5;
                    uv = float2(clamp(int2(fu, fv), 0, 65535)) / 16.0;
                }
                else
                {
                    // Texture dimensions are powers of two. Preserve the CPU's
                    // normalization then sampling operations, including rounding.
                    precise float2 normalized = float2(u, v) / float2(draw.Texture.zw);
                    uv = normalized * float2(draw.Texture.zw);
                }
            }
            else if ((draw.Mode.y & 2) != 0)
                uv = float2(int2(coord.xy) & 65535) / 16.0;
            else
            {
                precise float invQ = RoundedReciprocal(abs(coord.z) > 0.00000001 ? coord.z : 1.0);
                uv = coord.xy * invQ * float2(draw.Texture.zw);
            }
            color = Combine(draw, color, SampleTexture(draw, uv));

        }
        if ((draw.Colors.w & 2) != 0)
        {
            precise float interpolatedFog = draw.T0.w * w0 + draw.T1.w * w1 + draw.T2.w * w2;
            uint fog = uint(clamp(int(sprite ? draw.T1.w : interpolatedFog), 0, 255));
            color.rgb = ((fog * color.rgb) >> 8) + (((255 - fog) * Unpack(draw.PixelState.w).rgb) >> 8);
        }
        bool writeAlpha = true;
        bool writeColor = true;
        bool writeDepth = (draw.Depth1.w & 64) != 0;
        if (!AlphaPass(draw.PixelState.x, color.a))
        {
            uint failure = (draw.PixelState.x >> 12) & 3;
            if (failure == 0) return;
            if (failure == 2) writeColor = false;
            else writeDepth = false;
            if (failure == 3 && draw.Frame.z == 0) writeAlpha = false;
        }
        uint destination = pixel;
        if (draw.Frame.z == 0 && (draw.PixelState.x & (1u << 14)) != 0 &&
            (destination >> 31) != ((draw.PixelState.x >> 15) & 1)) return;
        if (writeDepth)
        {
            uint depthMask = (draw.Depth1.w & 63) == 49 ? 0xff000000u : 0u;
            depth = (depth & depthMask) | (fragmentZ & ~depthMask);
            if ((draw.Depth1.w & 63) == 50 || (draw.Depth1.w & 63) == 58) depth &= 65535;
            depthTouched = true;
        }
        if (!writeColor) return;
        if ((draw.Colors.w & 4) != 0 && !((draw.Colors.w & 8) != 0 && (color.a & 128) == 0))
        {
            uint4 dest = Unpack(destination);
            if (draw.Frame.z == 1) dest.a = 128;
            uint selectors = draw.PixelState.y, c = (selectors >> 4) & 3;
            int alpha = int(c == 0 ? color.a : c == 1 ? dest.a : draw.PixelState.z);
            int3 a = BlendRGB(selectors & 3, int3(color.rgb), int3(dest.rgb));
            int3 b = BlendRGB((selectors >> 2) & 3, int3(color.rgb), int3(dest.rgb));
            int3 d = BlendRGB((selectors >> 6) & 3, int3(color.rgb), int3(dest.rgb));
            color.rgb = uint3(clamp((((a - b) * alpha) >> 7) + d, 0, 255));
        }
        if (writeAlpha && (draw.Mode.y & 16) != 0 && draw.Frame.z != 1) color.a |= 128;
        if (!writeAlpha) mask |= 0xff000000;
        source = Pack(color);
    }
    pixel = (pixel & mask) | (source & ~mask);
    touched = true;
}

[numthreads(16, 16, 1)]
void drawMain(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
    uint2 tile = TileHeaders[group.x];
    uint x = (tile.x & 127) * 16 + thread.x;
    uint y = ((tile.x >> 7) & 127) * 16 + thread.y;
    uint count = tile.x >> 14;
    DrawParams first = Commands[DrawIndex(tile.y)];
    uint page = first.Frame.x + (y >> 5) * first.Frame.y + (x >> 6);
    uint addr = ((page << 11) + PageOffset((y & 31) * 64 + (x & 63))) & 0xfffff;
    if ((first.Mode.y & 8) == 0)
    {
        // Only isolated constant clears may alias physical addresses. Retain
        // the atomic masked update for those; triangles cannot enter here.
        if (x < first.Rect.x || y < first.Rect.y || x > first.Rect.z || y > first.Rect.w) return;
        uint mask = first.ColorMask.y | (first.Frame.z == 1 ? 0xff000000 : 0);
        uint old = Vram[addr];
        for (;;)
        {
            uint expected = old;
            uint value = (expected & mask) | (first.ColorMask.x & ~mask);
            InterlockedCompareExchange(Vram[addr], expected, value, old);
            if (old == expected) break;
        }
    }
    else
    {
        // Host batching guarantees identical address mapping, unique pixel
        // ownership and no texture/CLUT feedback for the entire batch. Keep
        // intermediate blends in registers and store once after all commands.
        uint pixel;
        if ((first.Mode.y & 128) != 0) InterlockedOr(Vram[addr], 0u, pixel);
        else pixel = Vram[addr];
        bool touched = false;
        uint depthAddr = 0, depth = 0, depthShift = 0;
        bool depthTouched = false;
        uint depthPsm = first.Depth1.w & 63;
        bool depth16 = depthPsm == 50 || depthPsm == 58;
        if ((first.Depth1.w & 128) != 0)
        {
            if (depth16)
            {
                uint depthPage = first.Depth1.z + (y >> 6) * first.Frame.y + (x >> 6);
                uint table = depthPsm == 50 ? 2048 : 6144;
                uint offset = PageOffset(table + (y & 63) * 64 + (x & 63)) ^ 6144u;
                depthAddr = ((depthPage << 11) + (offset >> 2)) & 0xfffff;
                depthShift = (offset & 2) * 8;
                depth = (Vram[depthAddr] >> depthShift) & 65535;
            }
            else
            {
                uint depthPage = first.Depth1.z + (y >> 5) * first.Frame.y + (x >> 6);
                depthAddr = ((depthPage << 11) + (PageOffset((y & 31) * 64 + (x & 63)) ^ 1536u)) & 0xfffff;
                if ((first.Mode.y & 32) != 0) InterlockedOr(Vram[depthAddr], 0u, depth);
                else depth = Vram[depthAddr];
            }
        }
        for (uint i = 0; i < count; ++i)
        {
            // local: reject before loading the 304-byte command.
            uint draw = DrawIndex(tile.y + i);
            uint4 rect = Commands[draw].Rect;
            if (x < rect.x || y < rect.y || x > rect.z || y > rect.w) continue;
            if (Commands[draw].Frame.w == 1)
            {
                precise float4 v0 = Commands[draw].V0;
                precise float2 v1 = Commands[draw].V1.xy;
                precise float2 v2 = Commands[draw].V2.xy;
                precise float px = float(x) + 0.5;
                precise float py = float(y) + 0.5;
                precise float w0 = (((v1.y - v2.y) * (px - v2.x) + (v2.x - v1.x) * (py - v2.y)) * v0.w) * v0.z;
                precise float w1 = (((v2.y - v0.y) * (px - v2.x) + (v0.x - v2.x) * (py - v2.y)) * v0.w) * v0.z;
                if (w0 < -0.0001 || w1 < -0.0001 || 1.0 - w0 - w1 < -0.0002) continue;
            }
            ShadePixel(Commands[draw], x, y, pixel, touched, depth, depthTouched);
        }
        if (touched)
        {
            if ((first.Mode.y & 128) != 0) { uint ignored; InterlockedExchange(Vram[addr], pixel, ignored); }
            else Vram[addr] = pixel;
        }
        if (depthTouched)
        {
            if (depth16)
            {
                // Two pixel owners can occupy different halves of one word.
                // Merge atomically so neither overwrites its neighbor's Z16.
                uint mask = 65535u << depthShift;
                uint old = Vram[depthAddr];
                for (;;)
                {
                    uint expected = old;
                    uint value = (expected & ~mask) | (depth << depthShift);
                    InterlockedCompareExchange(Vram[depthAddr], expected, value, old);
                    if (old == expected) break;
                }
            }
            else if ((first.Mode.y & 32) != 0)
            {
                // Batch flag implies Z24: preserve its texture index byte.
                uint old;
                InterlockedOr(Vram[depthAddr], 0u, old);
                for (;;)
                {
                    uint expected = old;
                    uint value = (expected & 0xff000000u) | (depth & 0xffffffu);
                    InterlockedCompareExchange(Vram[depthAddr], expected, value, old);
                    if (old == expected) break;
                }
            }
            else Vram[depthAddr] = depth;
        }
    }
}

#endif
)hlsl";

struct alignas(16) DrawParams
{
    uint32_t frame[4]{};
    uint32_t rect[4]{};
    uint32_t colorMask[4]{};
    float vertices[3][4]{};
    uint32_t texture[4]{};
    uint32_t mode[4]{};
    uint32_t wrap[4]{};
    uint32_t wrapMore[4]{};
    float texcoords[3][4]{};
    uint32_t colors[4]{};
    uint32_t pixelState[4]{};
    uint32_t palette[4]{};
    uint32_t paletteLayout[4]{};
    uint32_t depth0[4]{};
    uint32_t depth1[4]{};
};
static_assert(sizeof(DrawParams) == 304);

template<class Factory, class CI>
void ChooseAdapter(Factory *factory, CI &ci)
{
    if (!factory) throw std::runtime_error("Diligent graphics factory unavailable");
    Uint32 count = 0;
    factory->EnumerateAdapters(ci.GraphicsAPIVersion, count, nullptr);
    std::vector<GraphicsAdapterInfo> adapters(count);
    if (count) factory->EnumerateAdapters(ci.GraphicsAPIVersion, count, adapters.data());
    for (Uint32 i = 0; i < count; ++i)
        if (adapters[i].Type == ADAPTER_TYPE_DISCRETE)
        {
            ci.AdapterId = i;
            break;
        }
    ci.Features.ComputeShaders = DEVICE_FEATURE_STATE_ENABLED;
    ci.Features.ShaderFloat64 = std::getenv("PS2_GPU_DISABLE_FLOAT64") ? DEVICE_FEATURE_STATE_DISABLED : DEVICE_FEATURE_STATE_OPTIONAL;
    if (const char *validation = std::getenv("PS2_GPU_VALIDATION"); validation && std::strcmp(validation, "1") == 0)
        ci.SetValidationLevel(VALIDATION_LEVEL_1);
}

bool SupportedFrame(const GSContext &ctx)
{
    return ctx.frame.fbw > 0 && ctx.frame.fbw <= 63 && ctx.frame.fbp <= 511 &&
        (ctx.frame.psm == GS_PSM_CT32 || ctx.frame.psm == GS_PSM_CT24) &&
        ctx.scissor.x0 <= ctx.scissor.x1 && ctx.scissor.y0 <= ctx.scissor.y1 &&
        ctx.scissor.x1 <= 2047 && ctx.scissor.y1 <= 2047;
}

bool NonAliasingFrame(const GSContext &ctx)
{
    const uint32_t firstPage = (ctx.scissor.y0 / 32) * ctx.frame.fbw + ctx.scissor.x0 / 64;
    const uint32_t lastPage = (ctx.scissor.y1 / 32) * ctx.frame.fbw + ctx.scissor.x1 / 64;
    return ctx.scissor.x1 < ctx.frame.fbw * 64 && lastPage - firstPage < 512;
}

bool IsPalette(uint32_t psm)
{
    return psm == GS_PSM_T8 || psm == GS_PSM_T4 || psm == GS_PSM_T8H ||
        psm == GS_PSM_T4HL || psm == GS_PSM_T4HH;
}

bool SupportedColorTexture(uint32_t psm)
{
    return psm == GS_PSM_CT32 || psm == GS_PSM_CT24 || psm == GS_PSM_CT16 || psm == GS_PSM_CT16S;
}

bool ColorDepthDisjoint(const GSContext &ctx)
{
    std::bitset<512> colors;
    for (uint32_t y = ctx.scissor.y0 / 32; y <= ctx.scissor.y1 / 32; ++y)
        for (uint32_t x = ctx.scissor.x0 / 64; x <= ctx.scissor.x1 / 64; ++x)
            colors.set((ctx.frame.fbp + y * ctx.frame.fbw + x) & 511);
    const uint32_t depthPageHeight = ctx.zbuf.psm == GS_PSM_Z16 || ctx.zbuf.psm == GS_PSM_Z16S ? 64 : 32;
    for (uint32_t y = ctx.scissor.y0 / depthPageHeight; y <= ctx.scissor.y1 / depthPageHeight; ++y)
        for (uint32_t x = ctx.scissor.x0 / 64; x <= ctx.scissor.x1 / 64; ++x)
            if (colors[(ctx.zbuf.zbp + y * ctx.frame.fbw + x) & 511]) return false;
    return true;
}

bool TextureMayAliasFrame(const GSDrawState &s, bool depthActive, const std::array<uint32_t, 4> *sampled = nullptr,
    bool ignoreT8HighBit = false)
{
    // Conservative format-specific page footprints, including palette reads,
    // region modes, unaligned block bases and wrap at 4 MiB. Texture/palette
    // feedback must not race the GPU threads writing framebuffer pixels.
    const auto &ctx = s.context;
    std::bitset<512> frame, depth;
    for (uint32_t y = ctx.scissor.y0 / 32; y <= ctx.scissor.y1 / 32; ++y)
        for (uint32_t x = ctx.scissor.x0 / 64; x <= ctx.scissor.x1 / 64; ++x)
            frame.set((ctx.frame.fbp + y * ctx.frame.fbw + x) & 511);
    if (depthActive)
    {
        const uint32_t pageH = ctx.zbuf.psm == GS_PSM_Z16 || ctx.zbuf.psm == GS_PSM_Z16S ? 64 : 32;
        for (uint32_t y = ctx.scissor.y0 / pageH; y <= ctx.scissor.y1 / pageH; ++y)
            for (uint32_t x = ctx.scissor.x0 / 64; x <= ctx.scissor.x1 / 64; ++x)
                depth.set((ctx.zbuf.zbp + y * ctx.frame.fbw + x) & 511);
    }
    auto overlaps = [&](uint32_t psm, uint32_t base, uint32_t width,
                        uint32_t minX, uint32_t maxX, uint32_t minY, uint32_t maxY)
    {
        // High indexed formats read only bits 24..31. Z24 preserves those
        // bits on every write, including across the whole queued batch (the
        // depth format is part of its compatibility key). No framebuffer
        // mask inference: color and CLUT overlap remain conservative.
        const bool highOnly = psm == GS_PSM_T8H || psm == GS_PSM_T4HL || psm == GS_PSM_T4HH;
        const bool depthHazard = !highOnly || ctx.zbuf.psm != GS_PSM_Z24;
        const bool frameHazard = !(ignoreT8HighBit && psm == GS_PSM_T8H);
        const auto used = [&](uint32_t page) { return (frameHazard && frame[page]) || (depthHazard && depth[page]); };
        const bool indexed = psm == GS_PSM_T8 || psm == GS_PSM_T4;
        const uint32_t pageW = indexed ? 128 : 64;
        const uint32_t pageH = psm == GS_PSM_T4 ? 128 :
            (psm == GS_PSM_T8 || psm == GS_PSM_CT16 || psm == GS_PSM_CT16S) ? 64 : 32;
        const uint32_t row = indexed ? std::max(width >> 1, 1u) : width;
        for (uint32_t y = minY / pageH; y <= maxY / pageH; ++y)
            for (uint32_t x = minX / pageW; x <= maxX / pageW; ++x)
            {
                const uint32_t page = ((base >> 5) + y * row + x) & 511;
                if (used(page) || ((base & 31) && used((page + 1) & 511))) return true;
            }
        return false;
    };
    auto limit = [](uint32_t mode, uint32_t size, uint32_t lo, uint32_t hi)
    { return mode < 2 ? size - 1 : mode == 2 ? hi : lo | hi; };
    const uint64_t c = ctx.clamp;
    const uint32_t maxU = limit(c & 3, s.textureWidth, (c >> 4) & 1023, (c >> 14) & 1023);
    const uint32_t maxV = limit((c >> 2) & 3, s.textureHeight, (c >> 24) & 1023, (c >> 34) & 1023);
    const auto &tex = ctx.tex0;
    if (overlaps(tex.psm, tex.tbp0, tex.tbw,
        sampled ? (*sampled)[0] : 0, sampled ? (*sampled)[1] : maxU,
        sampled ? (*sampled)[2] : 0, sampled ? (*sampled)[3] : maxV)) return true;
    if (IsPalette(tex.psm))
    {
        // Include all possible resolved entries, not only the first CSA bank.
        const uint32_t lastRow = tex.csm == 0 && (tex.cpsm == GS_PSM_CT16 || tex.cpsm == GS_PSM_CT16S) ? 31 : 15;
        return overlaps(tex.cpsm, tex.cbp, std::max(uint32_t(s.texclut.cbw), 1u),
            s.texclut.cou, s.texclut.cou + 15, s.texclut.cov, s.texclut.cov + lastRow);
    }
    return false;
}

uint32_t PreservedIndexBits(const GSContext &ctx)
{
    return (ctx.frame.fbmsk | (ctx.frame.psm == GS_PSM_CT24 ? 0xff000000u : 0u)) & 0x7f000000u;
}

bool T8PaletteIgnoresHighBit(const GSDrawState &s, std::span<const uint8_t> memory)
{
    const auto &c = s.context; const auto &t = c.tex0;
    if (memory.size() != VramBytes || t.psm != GS_PSM_T8H || t.cpsm != GS_PSM_CT32 ||
        t.csm != 0 || PreservedIndexBits(c) != 0x7f000000u) return false;
    // Check the complete CSM1 CT32 palette, including any CSA rotation. Bit7
    // commutes with that rotation and the bits3/4 swap. Actual RGBA equality
    // preserves every texture function, alpha policy and filter result.
    for (uint32_t i = 0; i < 128; ++i)
    {
        const uint32_t index = (i & ~24u) | ((i & 8u) << 1u) | ((i & 16u) >> 1u);
        const uint32_t x = s.texclut.cou + (index & 15), y = s.texclut.cov + (index >> 4);
        const auto width = std::max(uint32_t(s.texclut.cbw), 1u);
        auto *bytes = const_cast<uint8_t *>(memory.data()); // GSMem read API is non-const, but does not write.
        if (GSMem::ReadCT32(bytes, t.cbp, width, x, y) != GSMem::ReadCT32(bytes, t.cbp, width, x, y + 8)) return false;
    }
    return true;
}

bool SpriteTextureDisjoint(const GSDrawState &s, const DrawParams &draw, bool depthActive)
{
    // Only refine direct-color sprites after their coordinates and rectangle
    // have passed normal validation. Palette/region-wrap hazards retain the
    // conservative path. Compare against the ENTIRE shared scissor footprint,
    // not just this sprite, so batching remains safe for every queued draw.
    if (!SupportedColorTexture(s.context.tex0.psm) || std::fegetround() != FE_TONEAREST) return false;
    std::array<uint32_t, 4> sampled{};
    for (unsigned axis = 0; axis < 2; ++axis)
    {
        const uint32_t size = axis ? s.textureHeight : s.textureWidth;
        const uint32_t mode = uint32_t(s.context.clamp >> (axis * 2)) & 3;
        if (mode > 1) return false;
        const float start = draw.texcoords[0][axis], end = draw.texcoords[1][axis];
        if (!std::isfinite(start) || !std::isfinite(end) || std::abs(start) > 8192 || std::abs(end) > 8192 ||
            std::fpclassify(start) == FP_SUBNORMAL || std::fpclassify(end) == FP_SUBNORMAL) return false;
        const int origin = int(draw.vertices[0][axis]), span = int(draw.vertices[1][axis]);
        // Separate float stores match the shader's precise operations and
        // correctly rounded PixelRatio; no fused multiply/add at boundaries.
        const auto coordinate = [&](uint32_t pixel) {
            volatile float ratio = (float(int(pixel) - origin) + 0.5f) / float(span);
            volatile float delta = end - start;
            volatile float product = delta * ratio;
            volatile float value = start + product;
            if (s.prim.fst)
            {
                volatile float scaled = value * 16.0f;
                volatile float rounded = scaled + 0.5f;
                return float(std::clamp(int(rounded), 0, 65535)) / 16.0f;
            }
            volatile float normalized = value / float(size);
            volatile float restored = normalized * float(size);
            return float(restored);
        };
        const float first = coordinate(draw.rect[axis]), last = coordinate(draw.rect[axis + 2]);
        if (!std::isfinite(first) || !std::isfinite(last) ||
            std::fpclassify(first) == FP_SUBNORMAL || std::fpclassify(last) == FP_SUBNORMAL) return false;
        float low = std::min(first, last), high = std::max(first, last);
        int lo, hi;
        if (s.linearFilter)
        {
            low -= 0.5f; high -= 0.5f;
            lo = int(std::floor(low)); hi = int(std::floor(high));
            if (high != float(hi)) ++hi; // Nonzero upper tap only, matching SampleTexture.
        }
        else { lo = int(low); hi = int(high); }
        if (mode == 0 && (lo < 0 || hi >= int(size))) return false; // Repeat crosses a boundary.
        lo = std::clamp(lo, 0, int(size) - 1); hi = std::clamp(hi, 0, int(size) - 1);
        sampled[axis * 2] = uint32_t(lo); sampled[axis * 2 + 1] = uint32_t(hi);
    }
    return !TextureMayAliasFrame(s, depthActive, &sampled);
}
}

struct GSDiligentDevice::Impl
{
    // These checks depend only on register layout, never VRAM contents or
    // vertices. Reuse the last exact result across a packet's triangles and
    // the adapter's validate/submit pair. Explicit keys avoid struct padding.
    template<size_t N> struct FootprintMemo
    {
        std::array<uint32_t, N> key{};
        bool valid = false, value = false;
        template<class F> bool Get(const std::array<uint32_t, N> &next, F compute)
        {
            if (!valid || !gs_detail::EqualRegisterKey(key, next))
            {
                value = compute(); key = next; valid = true;
            }
            return value;
        }
    };
    FootprintMemo<8> depthFootprint;
    FootprintMemo<22> textureFootprint;
    static_assert(sizeof(depthFootprint) + sizeof(textureFootprint) <= 136);

    bool DepthDisjoint(const GSContext &c)
    {
        return depthFootprint.Get({c.frame.fbp, c.frame.fbw,
            c.scissor.x0, c.scissor.x1, c.scissor.y0, c.scissor.y1,
            c.zbuf.zbp, c.zbuf.psm}, [&] { return ColorDepthDisjoint(c); });
    }
    bool TextureAliases(const GSDrawState &s, bool depthActive)
    {
        const auto &c = s.context; const auto &t = c.tex0;
        return textureFootprint.Get({c.frame.fbp, c.frame.fbw,
            c.scissor.x0, c.scissor.x1, c.scissor.y0, c.scissor.y1,
            c.zbuf.zbp, c.zbuf.psm, uint32_t(depthActive),
            uint32_t(c.clamp), uint32_t(c.clamp >> 32),
            t.psm, t.tbp0, t.tbw, t.cbp, t.cpsm, t.csm,
            s.textureWidth, s.textureHeight, s.texclut.cbw, s.texclut.cou, s.texclut.cov},
            [&] { return TextureMayAliasFrame(s, depthActive); });
    }

    RefCntAutoPtr<IRenderDevice> device;
    RefCntAutoPtr<IDeviceContext> context;
    RefCntAutoPtr<IBuffer> vram, staging, offsets, commands, tileHeaders, tileIndices;
    // Separate from VRAM/FINISH staging: those operations may run while this
    // immutable display copy is pending. Allocated only for deferred output.
    RefCntAutoPtr<IBuffer> displayStaging;
    RefCntAutoPtr<IFence> displayFence;
    RefCntAutoPtr<IBuffer> pageStaging;
    RefCntAutoPtr<IFence> pageFence;
    uint64_t pageSerial = 0;
    uint16_t pageFirst = 512;
    uint64_t displaySerial = 0;
    bool displayPending = false;
    struct PendingDisplay
    {
        uint32_t width = 0, height = 0, displayFbp = 0, first = 0, count = 0;
        std::array<uint32_t, 6> sourceFbp{};
        bool preferred = false;
    } pendingDisplay;
    RefCntAutoPtr<IPipelineState> pipeline;
    RefCntAutoPtr<IShaderResourceBinding> resources;
    std::string adapter;
    bool blockingReadbackMap = false;
    bool depthSupported = false;
    bool depthFloat64 = false;
    bool uploaded = false;
    std::vector<DrawParams> queued;
    RefCntAutoPtr<IPipelineState> copyPipeline;
    RefCntAutoPtr<IShaderResourceBinding> copyResources;
    RefCntAutoPtr<IPipelineState> displayPipeline;
    RefCntAutoPtr<IShaderResourceBinding> displayResources;
    RefCntAutoPtr<IPipelineState> scanPipeline, composePipeline;
    RefCntAutoPtr<IShaderResourceBinding> scanResources, composeResources;
    RefCntAutoPtr<IPipelineState> readPipeline;
    RefCntAutoPtr<IShaderResourceBinding> readResources;
    GSContext batchContext{};
    uint32_t batchPreservedIndexBits = 0;
    bool batchIndexFeedback = false;
    BatchStats stats{};

    explicit Impl(Api api)
    {
        switch (api)
        {
#if PS2X_GPU_D3D11
        case Api::D3D11:
        {
            auto *factory = GetEngineFactoryD3D11();
            EngineD3D11CreateInfo ci;
            ChooseAdapter(factory, ci);
            factory->CreateDeviceAndContextsD3D11(ci, &device, &context);
            break;
        }
#endif
#if PS2X_GPU_D3D12
        case Api::D3D12:
        {
            auto *factory = GetEngineFactoryD3D12();
            if (!factory || !factory->LoadD3D12()) throw std::runtime_error("D3D12 unavailable");
            EngineD3D12CreateInfo ci;
            ChooseAdapter(factory, ci);
            factory->CreateDeviceAndContextsD3D12(ci, &device, &context);
            break;
        }
#endif
#if PS2X_GPU_Vk
        case Api::Vulkan:
        {
            auto *factory = GetEngineFactoryVk();
            EngineVkCreateInfo ci;
            ChooseAdapter(factory, ci);
            factory->CreateDeviceAndContextsVk(ci, &device, &context);
            break;
        }
#endif
#if PS2X_GPU_OpenGL
        case Api::OpenGL:
        {
            auto *factory = GetEngineFactoryOpenGL();
            EngineGLCreateInfo ci;
            ci.Features.ComputeShaders = DEVICE_FEATURE_STATE_ENABLED;
            ci.Features.ShaderFloat64 = std::getenv("PS2_GPU_DISABLE_FLOAT64") ? DEVICE_FEATURE_STATE_DISABLED : DEVICE_FEATURE_STATE_OPTIONAL;
            factory->AttachToActiveGLContext(ci, &device, &context);
            break;
        }
#endif
        default: throw std::runtime_error("Requested Diligent API was not compiled");
        }
        if (!device || !context) throw std::runtime_error("Diligent device creation failed");
        blockingReadbackMap = api == Api::D3D11;
        adapter = device->GetAdapterInfo().Description;
        // Some APIs report always-enabled hardware features even when their
        // request was DISABLED. Keep the diagnostic capability override explicit.
        depthSupported = true;
        depthFloat64 = device->GetDeviceInfo().Features.ShaderFloat64 == DEVICE_FEATURE_STATE_ENABLED &&
            !std::getenv("PS2_GPU_DISABLE_FLOAT64");

        BufferDesc desc;
        desc.Name = "PS2 GPU VRAM";
        desc.Size = VramBytes;
        desc.Mode = BUFFER_MODE_STRUCTURED;
        desc.ElementByteStride = 4;
        desc.BindFlags = BIND_UNORDERED_ACCESS;
        device->CreateBuffer(desc, nullptr, &vram);
        desc.Name = "PS2 GPU readback";
        desc.Mode = BUFFER_MODE_UNDEFINED;
        desc.ElementByteStride = 0;
        desc.BindFlags = BIND_NONE;
        desc.Usage = USAGE_STAGING;
        desc.CPUAccessFlags = CPU_ACCESS_READ;
        device->CreateBuffer(desc, nullptr, &staging);

        // Every page offset fits in 14 bits, including T4 nibble offsets.
        // Pack two into each word without changing shader address arithmetic.
        std::vector<uint32_t> page(34816 / 2);
        auto offset = [&](uint32_t index, uint32_t value)
        { page[index >> 1] |= value << ((index & 1) * 16); };
        for (uint32_t y = 0; y < 32; ++y)
            for (uint32_t x = 0; x < 64; ++x)
                offset(y * 64 + x, GSPSMCT32::addrPSMCT32(0, 1, x, y) / 4);
        for (uint32_t y = 0; y < 64; ++y)
            for (uint32_t x = 0; x < 64; ++x)
            {
                offset(2048 + y * 64 + x, GSPSMCT16::addrPSMCT16(0, 1, x, y));
                offset(6144 + y * 64 + x, GSPSMCT16::addrPSMCT16S(0, 1, x, y));
            }
        for (uint32_t y = 0; y < 128; ++y)
            for (uint32_t x = 0; x < 128; ++x)
            {
                if (y < 64) offset(10240 + y * 128 + x, GSPSMT8::addrPSMT8(0, 2, x, y));
                offset(18432 + y * 128 + x, GSPSMT4::addrPSMT4(0, 2, x, y));
            }
        desc = {};
        desc.Name = "PS2 color/indexed page swizzles";
        desc.Size = page.size() * sizeof(uint32_t);
        desc.Mode = BUFFER_MODE_STRUCTURED;
        desc.ElementByteStride = 4;
        desc.BindFlags = BIND_SHADER_RESOURCE;
        desc.Usage = USAGE_IMMUTABLE;
        BufferData data{page.data(), desc.Size};
        device->CreateBuffer(desc, &data, &offsets);

        desc = {};
        desc.Name = "PS2 draw commands";
        desc.Size = sizeof(DrawParams) * BatchCapacity;
        desc.BindFlags = BIND_SHADER_RESOURCE;
        desc.Mode = BUFFER_MODE_STRUCTURED;
        desc.ElementByteStride = sizeof(DrawParams);
        device->CreateBuffer(desc, nullptr, &commands);
        desc.Name = "PS2 tile headers";
        desc.BindFlags |= BIND_UNORDERED_ACCESS;
        desc.Size = 8 * MaxTiles;
        desc.ElementByteStride = 8;
        device->CreateBuffer(desc, nullptr, &tileHeaders);
        desc.Name = "PS2 ordered tile references";
        desc.BindFlags |= BIND_UNORDERED_ACCESS;
        desc.Size = MaxTileReferences * 2; // 16-bit indices, packed two per uint.
        desc.ElementByteStride = sizeof(uint32_t);
        device->CreateBuffer(desc, nullptr, &tileIndices);
        if (!vram || !staging || !offsets || !commands || !tileHeaders || !tileIndices)
            throw std::runtime_error("GPU buffer creation failed");
        queued.reserve(BatchCapacity);

        ShaderCreateInfo shaderCI;
        shaderCI.Desc.Name = "PS2 shared GS compute";
        shaderCI.Desc.ShaderType = SHADER_TYPE_COMPUTE;
        shaderCI.Desc.UseCombinedTextureSamplers = true; // Required by Diligent's HLSL -> GLSL path.
        shaderCI.SourceLanguage = SHADER_SOURCE_LANGUAGE_HLSL;
        shaderCI.Source = ShaderSource;
        // Keep entry names distinct: the GL translator generates its own
        // parameterless main wrapper for whichever entry is selected.
        shaderCI.EntryPoint = "drawMain";
        if (api == Api::D3D12) { shaderCI.ShaderCompiler = SHADER_COMPILER_DXC; shaderCI.HLSLVersion = {6, 0}; }

        ShaderMacro macros[] = {{"GS_DEPTH_FP64", depthFloat64 ? "1" : "0"}, {"GS_ENTRY", "0"}};
        shaderCI.Macros = ShaderMacroArray{macros, 2};
        RefCntAutoPtr<IShader> shader;
        device->CreateShader(shaderCI, &shader);
        if (!shader) throw std::runtime_error("PS2 GPU shader compilation failed");
        ComputePipelineStateCreateInfo pipelineCI;
        pipelineCI.PSODesc.Name = "PS2 GS compute";
        pipelineCI.PSODesc.PipelineType = PIPELINE_TYPE_COMPUTE;
        pipelineCI.pCS = shader;
        device->CreateComputePipelineState(pipelineCI, &pipeline);
        if (!pipeline) throw std::runtime_error("PS2 GPU pipeline creation failed");
        pipeline->GetStaticVariableByName(SHADER_TYPE_COMPUTE, "Commands")->Set(commands->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE));
        pipeline->GetStaticVariableByName(SHADER_TYPE_COMPUTE, "TileHeaders")->Set(tileHeaders->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE));
        pipeline->GetStaticVariableByName(SHADER_TYPE_COMPUTE, "TileIndices")->Set(tileIndices->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE));
        pipeline->GetStaticVariableByName(SHADER_TYPE_COMPUTE, "PageOffsets")->Set(offsets->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE));
        pipeline->GetStaticVariableByName(SHADER_TYPE_COMPUTE, "Vram")->Set(vram->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS));
        pipeline->CreateShaderResourceBinding(&resources, true);

        shaderCI.Desc.Name = "PS2 ordered small local copy";
        shaderCI.EntryPoint = "copyLocal";
        macros[1].Definition = "1";
        shader.Release();
        device->CreateShader(shaderCI, &shader);
        if (!shader) throw std::runtime_error("PS2 GPU copy shader compilation failed");
        pipelineCI.PSODesc.Name = "PS2 local copy";
        pipelineCI.pCS = shader;
        device->CreateComputePipelineState(pipelineCI, &copyPipeline);
        if (!copyPipeline) throw std::runtime_error("PS2 GPU copy pipeline creation failed");
        copyPipeline->GetStaticVariableByName(SHADER_TYPE_COMPUTE, "Commands")->Set(commands->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE));
        copyPipeline->GetStaticVariableByName(SHADER_TYPE_COMPUTE, "PageOffsets")->Set(offsets->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE));
        copyPipeline->GetStaticVariableByName(SHADER_TYPE_COMPUTE, "Vram")->Set(vram->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS));
        copyPipeline->CreateShaderResourceBinding(&copyResources, true);

        shaderCI.Desc.Name = "PS2 display extraction";
        shaderCI.EntryPoint = "displayMain";
        macros[1].Definition = "2";
        shader.Release();
        device->CreateShader(shaderCI, &shader);
        if (!shader) throw std::runtime_error("PS2 GPU display shader compilation failed");
        pipelineCI.PSODesc.Name = "PS2 display extraction";
        pipelineCI.pCS = shader;
        device->CreateComputePipelineState(pipelineCI, &displayPipeline);
        if (!displayPipeline) throw std::runtime_error("PS2 GPU display pipeline creation failed");
        displayPipeline->GetStaticVariableByName(SHADER_TYPE_COMPUTE, "Commands")->Set(commands->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE));
        displayPipeline->GetStaticVariableByName(SHADER_TYPE_COMPUTE, "PageOffsets")->Set(offsets->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE));
        displayPipeline->GetStaticVariableByName(SHADER_TYPE_COMPUTE, "Vram")->Set(vram->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS));
        displayPipeline->GetStaticVariableByName(SHADER_TYPE_COMPUTE, "DisplayPixels")->Set(tileIndices->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS));
        displayPipeline->CreateShaderResourceBinding(&displayResources, true);

        for (unsigned stage = 0; stage < 3; ++stage)
        {
            auto &target = stage == 2 ? readPipeline : stage ? composePipeline : scanPipeline;
            auto &binding = stage == 2 ? readResources : stage ? composeResources : scanResources;
            shaderCI.Desc.Name = stage == 2 ? "PS2 small raw readback" : stage ? "PS2 display composition" : "PS2 display source scan";
            shaderCI.EntryPoint = stage == 2 ? "readLocal" : stage ? "composeDisplay" : "scanDisplay";
            macros[1].Definition = stage == 2 ? "5" : stage ? "4" : "3";
            shader.Release();
            device->CreateShader(shaderCI, &shader);
            if (!shader) throw std::runtime_error("PS2 GPU presentation shader compilation failed");
            pipelineCI.PSODesc.Name = shaderCI.Desc.Name;
            pipelineCI.pCS = shader;
            device->CreateComputePipelineState(pipelineCI, &target);
            if (!target) throw std::runtime_error("PS2 GPU presentation pipeline creation failed");
            target->GetStaticVariableByName(SHADER_TYPE_COMPUTE, "Commands")->Set(commands->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE));
            target->GetStaticVariableByName(SHADER_TYPE_COMPUTE, "PageOffsets")->Set(offsets->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE));
            target->GetStaticVariableByName(SHADER_TYPE_COMPUTE, "Vram")->Set(vram->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS));
            if (stage != 2) target->GetStaticVariableByName(SHADER_TYPE_COMPUTE, "DisplayFlags")->Set(tileHeaders->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS));
            if (stage) target->GetStaticVariableByName(SHADER_TYPE_COMPUTE, "DisplayPixels")->Set(tileIndices->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS));
            target->CreateShaderResourceBinding(&binding, true);
        }
    }

    ~Impl()
    {
        if (context) context->WaitForIdle();
    }

    void Enqueue(const DrawParams &draw, const GSContext &ctx)
    {
        if (!uploaded) throw std::logic_error("Upload GS VRAM before drawing");
        const auto &a = batchContext.scissor;
        const auto &b = ctx.scissor;
        const uint32_t preserved = PreservedIndexBits(ctx);
        const bool feedback = (draw.mode[1] & 64u) != 0;
        // Ordinary mask changes may share a batch. A palette-proven feedback
        // draw requires EVERY draw in that dispatch to preserve its index bits,
        // including earlier draws with different masks and later non-textured ones.
        const bool indexCompatible = (!feedback || batchPreservedIndexBits == 0x7f000000u) &&
            (!batchIndexFeedback || preserved == 0x7f000000u);
        const bool compatible = batchContext.frame.fbp == ctx.frame.fbp && batchContext.frame.fbw == ctx.frame.fbw &&
            indexCompatible &&
            a.x0 == b.x0 && a.x1 == b.x1 && a.y0 == b.y0 && a.y1 == b.y1 &&
            (queued.empty() || (queued.front().depth1[2] == draw.depth1[2] &&
                (queued.front().depth1[3] & ~64u) == (draw.depth1[3] & ~64u)));
        const bool isolated = !NonAliasingFrame(ctx);
        if (!compatible || isolated || queued.size() == BatchCapacity) Flush();
        if (queued.empty())
        {
            batchContext = ctx;
            batchPreservedIndexBits = preserved;
            batchIndexFeedback = feedback;
        }
        else
        {
            batchPreservedIndexBits &= preserved;
            batchIndexFeedback |= feedback;
        }
        queued.push_back(draw); // Owned packet; callers may immediately reuse theirs.
        ++stats.submitted;
        stats.peakQueued = std::max(stats.peakQueued, uint32_t(queued.size()));
        if (isolated) Flush(); // Constant clear remains safe even when addresses alias.
    }

    void Flush()
    {
        if (queued.empty()) return;
        // Each tile has its own first command. Mark every command so every
        // tile uses atomic Z24 access if any draw in this dispatch reads its
        // upper byte, including tiles containing only untextured depth writes.
        uint32_t atomicDepth = 0;
        for (const auto &draw : queued) atomicDepth |= (draw.mode[1] & 32u) | ((draw.mode[1] & 64u) ? 128u : 0u);
        if (atomicDepth) for (auto &draw : queued) draw.mode[1] |= atomicDepth;
        uint32_t minX = 127, minY = 127, maxX = 0, maxY = 0;
        for (const auto &draw : queued)
        {
            minX = std::min(minX, draw.rect[0] / 16); minY = std::min(minY, draw.rect[1] / 16);
            maxX = std::max(maxX, draw.rect[2] / 16); maxY = std::max(maxY, draw.rect[3] / 16);
        }
        const uint32_t columns = maxX - minX + 1;
        const uint32_t rows = maxY - minY + 1;
        std::vector<uint16_t> counts(columns * rows, 0); // At most 128 commands per tile.
        std::vector<uint32_t> cursor(counts.size());
        auto visit = [&](const DrawParams &draw, auto fn)
        {
            const uint32_t tx0 = draw.rect[0] / 16, ty0 = draw.rect[1] / 16, tx1 = draw.rect[2] / 16, ty1 = draw.rect[3] / 16;
            // local: large triangles skip bounding-box tiles that are clearly
            // outside an edge. The margin covers shader float error.
            const double inverse = draw.vertices[0][2];
            if (draw.frame[3] == 1 && (tx1 - tx0 + 1) * (ty1 - ty0 + 1) > 4 && inverse > 0 && inverse < 1.0 / 64)
            {
                const auto &v = draw.vertices;
                const double scale = inverse * v[0][3], margin = 0.001 + 4.0 * inverse;
                const double a0 = (double(v[1][1]) - v[2][1]) * scale, b0 = (double(v[2][0]) - v[1][0]) * scale;
                const double a1 = (double(v[2][1]) - v[0][1]) * scale, b1 = (double(v[0][0]) - v[2][0]) * scale;
                const auto extent = [](double a, double b) { return std::max(a, 0.0) * 16 + std::max(b, 0.0) * 16; };
                const double e0 = extent(a0, b0), e1 = extent(a1, b1), e2 = extent(-a0 - a1, -b0 - b1);
                for (uint32_t y = ty0; y <= ty1; ++y)
                    for (uint32_t x = tx0; x <= tx1; ++x)
                    {
                        const double px = x * 16.0 - v[2][0], py = y * 16.0 - v[2][1];
                        const double w0 = a0 * px + b0 * py, w1 = a1 * px + b1 * py;
                        if (w0 + e0 < -margin || w1 + e1 < -margin || 1 - w0 - w1 + e2 < -margin) continue;
                        fn((y - minY) * columns + x - minX);
                    }
                return;
            }
            for (uint32_t y = ty0; y <= ty1; ++y)
                for (uint32_t x = tx0; x <= tx1; ++x)
                    fn((y - minY) * columns + x - minX);
        };
        for (const auto &draw : queued) visit(draw, [&](uint32_t tile) { ++counts[tile]; });
        std::vector<std::array<uint32_t, 2>> headers;
        headers.reserve(counts.size());
        uint32_t total = 0;
        for (uint32_t tile = 0; tile < counts.size(); ++tile)
        {
            cursor[tile] = total;
            // 7 bits per tile coordinate and 8 bits for the command count.
            if (counts[tile]) headers.push_back({(minX + tile % columns) |
                ((minY + tile / columns) << 7) | (uint32_t(counts[tile]) << 14), total});
            total += counts[tile];
        }
        if (total > MaxTileReferences) throw std::logic_error("GS tile reference capacity invariant violated");
        std::vector<uint32_t> indices((total + 1) / 2, 0);
        // Append in original GS order within EVERY tile. One thread owns a
        // physical framebuffer pixel through the batch; textures cannot alias it.
        for (uint32_t i = 0; i < queued.size(); ++i)
            visit(queued[i], [&](uint32_t tile)
            {
                const uint32_t position = cursor[tile]++;
                indices[position >> 1] |= i << ((position & 1) * 16);
            });
        context->UpdateBuffer(commands, 0, queued.size() * sizeof(DrawParams), queued.data(), RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        context->UpdateBuffer(tileHeaders, 0, headers.size() * sizeof(headers[0]), headers.data(), RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        context->UpdateBuffer(tileIndices, 0, indices.size() * sizeof(uint32_t), indices.data(), RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        // UAV -> UAV explicitly orders overlapping successive GS operations.
        StateTransitionDesc barrier{vram, RESOURCE_STATE_UNKNOWN, RESOURCE_STATE_UNORDERED_ACCESS, STATE_TRANSITION_FLAG_UPDATE_STATE};
        context->TransitionResourceStates(1, &barrier);
        context->SetPipelineState(pipeline);
        context->CommitShaderResources(resources, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        DispatchComputeAttribs dispatch;
        dispatch.ThreadGroupCountX = uint32_t(headers.size());
        context->DispatchCompute(dispatch);
        ++stats.dispatches;
        stats.tiles += headers.size();
        stats.references += total;
        queued.clear();
    }
};

GSDiligentDevice::GSDiligentDevice(Api api) : m_impl(std::make_unique<Impl>(api)) {}
GSDiligentDevice::~GSDiligentDevice() = default;
const std::string &GSDiligentDevice::AdapterName() const { return m_impl->adapter; }
bool GSDiligentDevice::SupportsDepth() const { return m_impl->depthSupported; }
GSDiligentDevice::BufferMemory GSDiligentDevice::GetBufferMemory() const
{
    const auto &p = *m_impl;
    return {p.vram->GetDesc().Size, p.staging->GetDesc().Size + (p.displayStaging ? p.displayStaging->GetDesc().Size : 0) +
        (p.pageStaging ? p.pageStaging->GetDesc().Size : 0), p.offsets->GetDesc().Size,
        p.commands->GetDesc().Size, p.tileHeaders->GetDesc().Size, p.tileIndices->GetDesc().Size};
}
GSDiligentDevice::BatchStats GSDiligentDevice::GetBatchStats() const { return m_impl->stats; }
void GSDiligentDevice::Flush() { m_impl->Flush(); }

void GSDiligentDevice::WaitForCompletion()
{
    auto &p = *m_impl;
    p.Flush();
    if (!p.uploaded) return;
    if (p.blockingReadbackMap)
    {
        // D3D11 orders this tiny copy after prior UAV writes. Blocking Map
        // waits in the driver, avoiding sleep-based query polling. The copied
        // word is discarded; host VRAM ownership/coherence does not change.
        p.context->CopyBuffer(p.vram, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION,
            p.staging, 0, sizeof(uint32_t), RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        void *mapped = nullptr;
        p.context->MapBuffer(p.staging, MAP_READ, MAP_FLAG_NONE, mapped);
        if (!mapped) throw std::runtime_error("GPU completion mapping failed");
        p.context->UnmapBuffer(p.staging, MAP_READ);
    }
    else p.context->WaitForIdle();
    p.context->FinishFrame();
    p.device->ReleaseStaleResources();
}

bool GSDiligentDevice::CopyLocal(const GSTransferCommand &command, bool validateOnly)
{
    const auto &b = command.bitbltbuf; const auto &r = command.trxreg; const auto &p = command.trxpos;
    const auto supported = [](uint32_t psm)
    {
        switch (psm)
        {
        case GS_PSM_CT32: case GS_PSM_CT24: case GS_PSM_CT16: case GS_PSM_CT16S:
        case GS_PSM_Z32: case GS_PSM_Z24: case GS_PSM_Z16: case GS_PSM_Z16S:
        case GS_PSM_T8: case GS_PSM_T4: case GS_PSM_T8H: case GS_PSM_T4HL: case GS_PSM_T4HH: return true;
        default: return false;
        }
    };
    if (command.direction != 2 || !supported(b.spsm) || !supported(b.dpsm) ||
        b.sbp > 16383 || b.dbp > 16383 || b.sbw > 63 || b.dbw > 63 ||
        p.ssax > 2047 || p.ssay > 2047 || p.dsax > 2047 || p.dsay > 2047 || p.dir > 3 ||
        r.rrw > 4095 || r.rrh > 4095 || uint32_t(r.rrw) * r.rrh > 4096) return false;
    if (validateOnly || !r.rrw || !r.rrh) return true;
    auto &impl = *m_impl;
    if (!impl.uploaded) throw std::logic_error("Upload GS VRAM before copying");
    impl.Flush();
    DrawParams copy{};
    copy.frame[0] = b.sbp; copy.frame[1] = std::max(uint32_t(b.sbw), 1u); copy.frame[2] = b.spsm;
    copy.texture[0] = b.dbp; copy.texture[1] = std::max(uint32_t(b.dbw), 1u); copy.texture[2] = b.dpsm;
    copy.rect[0] = p.ssax; copy.rect[1] = p.ssay; copy.rect[2] = p.dsax; copy.rect[3] = p.dsay;
    copy.mode[0] = r.rrw; copy.mode[1] = r.rrh; copy.mode[2] = p.dir;
    impl.context->UpdateBuffer(impl.commands, 0, sizeof(copy), &copy, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    StateTransitionDesc barrier{impl.vram, RESOURCE_STATE_UNKNOWN, RESOURCE_STATE_UNORDERED_ACCESS, STATE_TRANSITION_FLAG_UPDATE_STATE};
    impl.context->TransitionResourceStates(1, &barrier);
    impl.context->SetPipelineState(impl.copyPipeline);
    impl.context->CommitShaderResources(impl.copyResources, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    impl.context->DispatchCompute(DispatchComputeAttribs{1, 1, 1});
    return true;
}

bool GSDiligentDevice::ReadLocalToHost(const GSTransferCommand &command, std::vector<uint8_t> &bytes, bool validateOnly)
{
    const auto &b = command.bitbltbuf; const auto &r = command.trxreg; const auto &pos = command.trxpos;
    uint32_t bits;
    switch (b.spsm)
    {
    case GS_PSM_CT32: case GS_PSM_Z32: bits = 32; break;
    case GS_PSM_CT24: case GS_PSM_Z24: bits = 24; break;
    case GS_PSM_CT16: case GS_PSM_CT16S: case GS_PSM_Z16: case GS_PSM_Z16S: bits = 16; break;
    case GS_PSM_T8: case GS_PSM_T8H: bits = 8; break;
    case GS_PSM_T4: case GS_PSM_T4HL: case GS_PSM_T4HH: bits = 4; break;
    default: return false;
    }
    const uint32_t count = uint32_t(r.rrw) * r.rrh;
    if (command.direction != 1 || b.sbp > 16383 || b.sbw > 63 || pos.ssax > 2047 || pos.ssay > 2047 ||
        r.rrw > 4095 || r.rrh > 4095 || count > 4096) return false;
    if (validateOnly) return true;
    bytes.assign((count * bits + 7) / 8, 0);
    if (!count) return true;
    auto &p = *m_impl;
    if (!p.uploaded) throw std::logic_error("Upload GS VRAM before reading");
    p.Flush();
    DrawParams read{};
    read.frame[0] = b.sbp; read.frame[1] = std::max(uint32_t(b.sbw), 1u); read.frame[2] = b.spsm;
    read.rect[0] = pos.ssax; read.rect[1] = pos.ssay; read.rect[2] = r.rrw; read.rect[3] = r.rrh;
    p.context->UpdateBuffer(p.commands, 0, sizeof(read), &read, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    StateTransitionDesc barrier{p.vram, RESOURCE_STATE_UNKNOWN, RESOURCE_STATE_UNORDERED_ACCESS, STATE_TRANSITION_FLAG_UPDATE_STATE};
    p.context->TransitionResourceStates(1, &barrier);
    p.context->SetPipelineState(p.readPipeline);
    p.context->CommitShaderResources(p.readResources, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    p.context->DispatchCompute(DispatchComputeAttribs{(count + 63) / 64, 1, 1});
    p.context->CopyBuffer(p.tileIndices, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION,
        p.staging, 0, count * 4, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    if (!p.blockingReadbackMap) p.context->WaitForIdle();
    void *mapped = nullptr;
    p.context->MapBuffer(p.staging, MAP_READ, p.blockingReadbackMap ? MAP_FLAG_NONE : MAP_FLAG_DO_NOT_WAIT, mapped);
    if (!mapped) throw std::runtime_error("GPU raw readback mapping failed");
    for (uint32_t i = 0; i < count; ++i)
    {
        uint32_t value; std::memcpy(&value, static_cast<const uint8_t *>(mapped) + i * 4, 4);
        if (bits == 4) bytes[i / 2] |= uint8_t((value & 15) << ((i & 1) * 4));
        else for (uint32_t byte = 0; byte < bits / 8; ++byte) bytes[i * (bits / 8) + byte] = uint8_t(value >> (byte * 8));
    }
    p.context->UnmapBuffer(p.staging, MAP_READ);
    p.context->FinishFrame(); p.device->ReleaseStaleResources();
    return true;
}

void GSDiligentDevice::UploadVram(std::span<const uint8_t> bytes)
{
    if (bytes.size() != VramBytes) throw std::invalid_argument("GS VRAM must be exactly 4 MiB");
    m_impl->Flush();
    m_impl->context->UpdateBuffer(m_impl->vram, 0, VramBytes, bytes.data(), RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    m_impl->uploaded = true;
}

void GSDiligentDevice::DownloadVram(std::span<uint8_t> bytes)
{
    if (bytes.size() != VramBytes) throw std::invalid_argument("GS readback must be exactly 4 MiB");
    if (!m_impl->uploaded) throw std::logic_error("GS VRAM has not been initialized");
    auto &p = *m_impl;
    p.Flush();
    p.context->CopyBuffer(p.vram, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION,
        p.staging, 0, VramBytes, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    // D3D11's blocking staging Map waits for this copy in the driver. Avoid
    // WaitForIdle's sleep-based query polling: a 1-us sleep can become an
    // entire Windows scheduler tick. Other APIs require explicit completion
    // before mapping; never apply the D3D11 implicit-sync rule to them.
    if (!p.blockingReadbackMap) p.context->WaitForIdle();
    void *mapped = nullptr;
    p.context->MapBuffer(p.staging, MAP_READ,
        p.blockingReadbackMap ? MAP_FLAG_NONE : MAP_FLAG_DO_NOT_WAIT, mapped);
    if (!mapped) throw std::runtime_error("GPU readback mapping failed");
    std::memcpy(bytes.data(), mapped, VramBytes);
    p.context->UnmapBuffer(p.staging, MAP_READ);
    p.context->FinishFrame();
    p.device->ReleaseStaleResources();
}

void GSDiligentDevice::DownloadVramPages(std::span<uint8_t> bytes, std::span<const uint16_t> pages)
{
    if (bytes.size() != VramBytes || pages.size() > 512 ||
        std::any_of(pages.begin(), pages.end(), [](uint16_t page) { return page >= 512; }))
        throw std::invalid_argument("Invalid GS page readback");
    if (pages.empty()) return;
    auto &p = *m_impl;
    if (!p.uploaded) throw std::logic_error("Upload GS VRAM before reading pages");
    p.Flush();
    for (size_t i = 0; i < pages.size();)
    {
        size_t count = 1;
        while (i + count < pages.size() && pages[i + count] == uint32_t(pages[i]) + count) ++count;
        p.context->CopyBuffer(p.vram, uint32_t(pages[i]) * 8192, RESOURCE_STATE_TRANSITION_MODE_TRANSITION,
            p.staging, i * 8192, count * 8192, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        i += count;
    }
    if (!p.blockingReadbackMap) p.context->WaitForIdle();
    void *mapped = nullptr;
    p.context->MapBuffer(p.staging, MAP_READ, p.blockingReadbackMap ? MAP_FLAG_NONE : MAP_FLAG_DO_NOT_WAIT, mapped);
    if (!mapped) throw std::runtime_error("GPU page readback mapping failed");
    for (size_t i = 0; i < pages.size(); ++i)
        std::memcpy(bytes.data() + uint32_t(pages[i]) * 8192, static_cast<const uint8_t *>(mapped) + i * 8192, 8192);
    p.context->UnmapBuffer(p.staging, MAP_READ);
    p.context->FinishFrame(); p.device->ReleaseStaleResources();
}

void GSDiligentDevice::PrefetchVramRegion(uint16_t firstPage)
{
    auto &p = *m_impl;
    if (firstPage >= 512 || (firstPage & 7)) throw std::invalid_argument("Invalid GS prefetch region");
    if (!p.uploaded) throw std::logic_error("Upload GS VRAM before prefetching");
    if (!p.pageStaging)
    {
        BufferDesc desc;
        desc.Name = "PS2 pending depth pages"; desc.Size = 65536;
        desc.Usage = USAGE_STAGING; desc.CPUAccessFlags = CPU_ACCESS_READ;
        p.device->CreateBuffer(desc, nullptr, &p.pageStaging);
        FenceDesc fence; fence.Name = "PS2 depth page completion";
        p.device->CreateFence(fence, &p.pageFence);
        if (!p.pageStaging || !p.pageFence) throw std::runtime_error("GPU page prefetch allocation failed");
    }
    p.Flush();
    p.context->CopyBuffer(p.vram, uint32_t(firstPage) * 8192, RESOURCE_STATE_TRANSITION_MODE_TRANSITION,
        p.pageStaging, 0, 65536, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    p.context->EnqueueSignal(p.pageFence, ++p.pageSerial);
    p.context->Flush(); // Start the copy while the CPU executes later guest work.
    p.pageFirst = firstPage;
}

bool GSDiligentDevice::ReadPrefetchedVramPages(std::span<uint8_t> bytes, std::span<const uint16_t> pages)
{
    auto &p = *m_impl;
    if (bytes.size() != VramBytes || pages.empty() || p.pageFirst >= 512 ||
        std::any_of(pages.begin(), pages.end(), [&](uint16_t page)
            { return page < p.pageFirst || page >= p.pageFirst + 8; })) return false;
    // Only the captured copy must finish, not all graphics submitted since it.
    // D3D11's staging Map avoids its fence implementation's sleep polling.
    if (!p.blockingReadbackMap)
    {
        p.pageFence->Wait(p.pageSerial);
        // The pinned Diligent D3D12 implementation uses a manual-reset event
        // without resetting it between waits. A later Wait can return before
        // this copy completes. The completed fence value is authoritative.
        // Retain the ordinary wait and sleep only on that premature-return
        // path; do not spin or idle unrelated work on the graphics queue.
        if (p.pageFence->GetCompletedValue() < p.pageSerial)
        {
            ++gs_prefetch_diagnostics::earlyFenceWaitReturns;
            do { std::this_thread::sleep_for(std::chrono::microseconds(50)); }
            while (p.pageFence->GetCompletedValue() < p.pageSerial);
        }
    }
    void *mapped = nullptr;
    p.context->MapBuffer(p.pageStaging, MAP_READ, p.blockingReadbackMap ? MAP_FLAG_NONE : MAP_FLAG_DO_NOT_WAIT, mapped);
    if (!mapped) throw std::runtime_error("GPU prefetched page mapping failed");
    for (const uint16_t page : pages)
        std::memcpy(bytes.data() + uint32_t(page) * 8192,
            static_cast<const uint8_t *>(mapped) + uint32_t(page - p.pageFirst) * 8192, 8192);
    p.context->UnmapBuffer(p.pageStaging, MAP_READ);
    return true;
}

void GSDiligentDevice::DiscardPendingPresentation()
{
    // The buffer stays alive. Later queued copies remain ordered after any
    // cancelled copy; cancellation does not pretend guest work has completed.
    m_impl->displayPending = false;
}

PresentationFrame GSDiligentDevice::PollPresentation(std::vector<uint8_t> *recycled)
{
    auto &p = *m_impl;
    if (!p.displayPending) return {};
    PresentationFrame result;
    result.pending = true;
    if (p.displayFence->GetCompletedValue() < p.displaySerial) return result;
    constexpr uint32_t HostBytes = 640u * 512u * 4u;
    const auto &d = p.pendingDisplay;
    void *mapped = nullptr;
    p.context->MapBuffer(p.displayStaging, MAP_READ, MAP_FLAG_DO_NOT_WAIT, mapped);
    if (!mapped) return result;
    struct UnmapDisplay
    {
        IDeviceContext *context;
        IBuffer *buffer;
        ~UnmapDisplay() { context->UnmapBuffer(buffer, MAP_READ); }
    } unmap{p.context.RawPtr(), p.displayStaging.RawPtr()};
    if (recycled) result.pixels.swap(*recycled);
    result.pixels.assign(HostBytes, 0);
    const auto *bytes = static_cast<const uint8_t *>(mapped);
    for (uint32_t y = 0; y < d.height; ++y)
        std::memcpy(result.pixels.data() + y * 640u * 4u, bytes + y * d.width * 4u, d.width * 4u);
    unsigned selected = d.first;
    for (unsigned i = d.first; i < d.first + d.count; ++i)
    {
        uint32_t nonBlack; std::memcpy(&nonBlack, bytes + HostBytes + i * 8, 4);
        if (nonBlack) { selected = i; break; }
    }
    result.width = d.width; result.height = d.height;
    result.displayFbp = d.displayFbp; result.sourceFbp = d.sourceFbp[selected];
    result.usedPreferred = d.preferred; result.pending = false;
    p.displayPending = false;
    return result;
}

PresentationFrame GSDiligentDevice::Present(const GSPresentationRequest &request, bool deferred, std::vector<uint8_t> *recycled)
{
    constexpr uint32_t HostBytes = 640u * 512u * 4u;
    struct Circuit { GSFrameReg frame{}; uint32_t x, y, width, height; bool valid; };
    const auto circuit = [](uint64_t fb, uint64_t display, bool enabled)
    {
        Circuit c{};
        c.frame = {uint32_t(fb & 511), uint32_t((fb >> 9) & 63), uint8_t((fb >> 15) & 31), 0};
        c.x = uint32_t((fb >> 32) & 2047); c.y = uint32_t((fb >> 43) & 2047);
        const uint32_t dw = uint32_t((display >> 32) & 4095), dh = uint32_t((display >> 44) & 2047);
        const uint32_t magh = uint32_t((display >> 23) & 15);
        c.width = (dw + 1) / (magh + 1); c.height = dh + 1;
        if (c.width < 64 || c.height < 64) { c.width = 640; c.height = 448; }
        c.width = std::min(c.width, 640u); c.height = std::min(c.height, 512u);
        c.valid = enabled && (c.frame.fbw || dw || dh || magh);
        return c;
    };
    const auto supported = [](const GSFrameReg &f)
    { return f.psm == GS_PSM_CT32 || f.psm == GS_PSM_CT24 || f.psm == GS_PSM_CT16 || f.psm == GS_PSM_CT16S; };
    const auto sameFrame = [](const GSFrameReg &a, const GSFrameReg &b)
    { return a.fbp == b.fbp && a.fbw == b.fbw && a.psm == b.psm; };
    const auto a = circuit(request.dispfb1, request.display1, (request.pmode & 1) != 0);
    const auto b = circuit(request.dispfb2, request.display2, (request.pmode & 2) != 0);
    if (!a.valid && !b.valid) { DiscardPendingPresentation(); return {}; }
    bool dual = a.valid && b.valid && supported(a.frame) && supported(b.frame);
    bool allowPreferred = !dual;
    if (dual && !(request.pmode & 128) && sameFrame(a.frame, b.frame) && a.x == b.x && a.y == b.y &&
        a.width == b.width && a.height == b.height) dual = false;
    const auto &first = a.valid ? a : b;
    std::array<DrawParams, 7> commands{};
    unsigned sources = 0;
    bool preferred = false;
    const auto add = [&](const GSFrameReg &frame, const Circuit &c, bool pages, uint32_t x, uint32_t y)
    {
        if (sources >= 6) throw std::logic_error("Display source bound violated");
        auto &d = commands[++sources];
        d.frame[0] = pages ? frame.fbp * 32u : frame.fbp;
        d.frame[1] = frame.fbw ? frame.fbw : 10;
        d.frame[2] = frame.psm; d.frame[3] = frame.fbp;
        d.rect[0] = x; d.rect[1] = y; d.rect[2] = c.width; d.rect[3] = c.height;
    };
    const auto addCircuit = [&](const Circuit &c, bool allow, uint32_t &start, uint32_t &count)
    {
        start = sources;
        if (allow && request.hasPreferredSource && request.preferredDestFbp == c.frame.fbp &&
            (request.preferredSource.fbw || request.preferredSource.fbp != c.frame.fbp) && supported(request.preferredSource))
        { add(request.preferredSource, c, false, 0, 0); preferred = true; }
        else
        {
            if (!supported(c.frame)) return false;
            add(c.frame, c, true, c.x, c.y);
            if (c.frame.fbp == 0)
                for (const auto &candidate : request.contextFrames)
                    if (supported(candidate) && !sameFrame(candidate, c.frame)) add(candidate, c, true, 0, 0);
        }
        count = sources - start;
        if (count > 1)
            for (unsigned i = start; i < start + count; ++i) commands[i + 1].mode[0] = 1;
        return true;
    };
    auto &control = commands[0];
    if (!addCircuit(first, allowPreferred, control.frame[2], control.frame[3])) { DiscardPendingPresentation(); return {}; }
    if (dual && !addCircuit(b, false, control.rect[0], control.rect[1])) { DiscardPendingPresentation(); return {}; }
    const uint32_t width = dual ? std::max(a.width, b.width) : first.width;
    const uint32_t height = dual ? std::max(a.height, b.height) : first.height;
    control.frame[0] = width; control.frame[1] = height; control.rect[2] = dual;
    control.rect[3] = uint32_t((request.smode2 & 3) == 1 && !request.progressiveFieldPresentation) |
        (uint32_t(request.vsyncTick & 1) << 1);
    control.mode[0] = uint32_t((request.pmode >> 8) & 255);
    control.mode[1] = uint32_t((request.pmode >> 5) & 1);
    control.mode[2] = uint32_t((request.pmode >> 7) & 1);
    control.mode[3] = uint32_t(request.bgcolor);
    auto &p = *m_impl;
    if (!p.uploaded) throw std::logic_error("Upload GS VRAM before presentation");
    PresentationFrame completed;
    if (deferred)
    {
        completed = PollPresentation(recycled);
        if (completed.pending)
        {
            // local: with graphics threads nothing else paces the GPU. Wait for
            // the previous picture instead of dropping this one.
            static const bool paced = [] { const char *v = std::getenv("PS2_GRAPHICS_THREADS"); return v && *v == '1'; }();
            if (!paced) return completed; // Never queue unbounded frames.
            p.displayFence->Wait(p.displaySerial);
            completed = PollPresentation(recycled);
            if (completed.pending) return completed;
        }
        if (!p.displayStaging)
        {
            BufferDesc desc;
            desc.Name = "PS2 pending display"; desc.Size = HostBytes + 48;
            desc.Usage = USAGE_STAGING; desc.CPUAccessFlags = CPU_ACCESS_READ;
            p.device->CreateBuffer(desc, nullptr, &p.displayStaging);
            FenceDesc fence; fence.Name = "PS2 display completion";
            p.device->CreateFence(fence, &p.displayFence);
            if (!p.displayStaging || !p.displayFence) throw std::runtime_error("GPU display readback allocation failed");
        }
    }
    else DiscardPendingPresentation();
    IBuffer *target = deferred ? p.displayStaging.RawPtr() : p.staging.RawPtr();
    p.Flush();
    p.context->UpdateBuffer(p.commands, 0, (sources + 1) * sizeof(DrawParams), commands.data(), RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    const std::array<uint32_t, 12> zero{};
    p.context->UpdateBuffer(p.tileHeaders, 0, sizeof(zero), zero.data(), RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    StateTransitionDesc vramBarrier{p.vram, RESOURCE_STATE_UNKNOWN, RESOURCE_STATE_UNORDERED_ACCESS, STATE_TRANSITION_FLAG_UPDATE_STATE};
    p.context->TransitionResourceStates(1, &vramBarrier);
    const bool scan = std::any_of(commands.begin() + 1, commands.begin() + sources + 1,
        [](const auto &d) { return d.mode[0] != 0; });
    if (scan)
    {
        p.context->SetPipelineState(p.scanPipeline);
        p.context->CommitShaderResources(p.scanResources, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        p.context->DispatchCompute(DispatchComputeAttribs{(width + 7) / 8, (height + 7) / 8, sources});
        StateTransitionDesc flagBarrier{p.tileHeaders, RESOURCE_STATE_UNKNOWN, RESOURCE_STATE_UNORDERED_ACCESS, STATE_TRANSITION_FLAG_UPDATE_STATE};
        p.context->TransitionResourceStates(1, &flagBarrier);
    }
    const uint32_t rowBytes = width * 4, rowsPerChunk = MaxTileReferences / rowBytes;
    for (uint32_t y = 0; y < height; y += rowsPerChunk)
    {
        const uint32_t rows = std::min(rowsPerChunk, height - y);
        control.wrap[0] = y; control.wrap[1] = rows;
        p.context->UpdateBuffer(p.commands, 0, sizeof(control), &control, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        p.context->SetPipelineState(p.composePipeline);
        p.context->CommitShaderResources(p.composeResources, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        p.context->DispatchCompute(DispatchComputeAttribs{(width + 7) / 8, (rows + 7) / 8, 1});
        p.context->CopyBuffer(p.tileIndices, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION,
            target, y * rowBytes, rows * rowBytes, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    }
    p.context->CopyBuffer(p.tileHeaders, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION,
        target, HostBytes, sizeof(zero), RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    if (deferred)
    {
        p.pendingDisplay = {width, height, first.frame.fbp, control.frame[2], control.frame[3], {}, preferred};
        for (unsigned i = 0; i < sources; ++i) p.pendingDisplay.sourceFbp[i] = commands[i + 1].frame[3];
        p.context->EnqueueSignal(p.displayFence, ++p.displaySerial);
        p.context->Flush(); // Submit before polling on a later emulated vsync.
        p.displayPending = true;
        p.context->FinishFrame(); p.device->ReleaseStaleResources();
        if (!completed) completed.pending = true;
        return completed;
    }
    PresentationFrame result;
    if (recycled) result.pixels.swap(*recycled);
    result.pixels.assign(HostBytes, 0); result.width = width; result.height = height;
    result.displayFbp = first.frame.fbp; result.usedPreferred = preferred;
    if (!p.blockingReadbackMap) p.context->WaitForIdle();
    void *mapped = nullptr;
    p.context->MapBuffer(p.staging, MAP_READ, p.blockingReadbackMap ? MAP_FLAG_NONE : MAP_FLAG_DO_NOT_WAIT, mapped);
    if (!mapped) throw std::runtime_error("GPU composed display mapping failed");
    const auto *bytes = static_cast<const uint8_t *>(mapped);
    for (uint32_t y = 0; y < height; ++y) std::memcpy(result.pixels.data() + y * 640u * 4u, bytes + y * rowBytes, rowBytes);
    unsigned selected = control.frame[2];
    for (unsigned i = selected; i < control.frame[2] + control.frame[3]; ++i)
    {
        uint32_t nonBlack; std::memcpy(&nonBlack, bytes + HostBytes + i * 8, 4);
        if (nonBlack) { selected = i; break; }
    }
    result.sourceFbp = commands[selected + 1].frame[3];
    p.context->UnmapBuffer(p.staging, MAP_READ);
    p.context->FinishFrame(); p.device->ReleaseStaleResources();
    return result;
}

bool GSDiligentDevice::ReadDisplay(const GSFrameReg &frame, uint32_t width, uint32_t height,
    std::vector<uint8_t> &pixels, bool preserveAlpha, bool frameBaseIsPages, uint32_t originX, uint32_t originY)
{
    pixels.clear();
    if (!width || width > 640 || !height || height > 512 ||
        (frame.psm != GS_PSM_CT32 && frame.psm != GS_PSM_CT24 &&
         frame.psm != GS_PSM_CT16 && frame.psm != GS_PSM_CT16S)) return false;
    auto &p = *m_impl;
    if (!p.uploaded) throw std::logic_error("Upload GS VRAM before presentation");
    p.Flush(); // Tile-index storage is now free until the next draw dispatch.
    DrawParams display{};
    display.frame[0] = frameBaseIsPages ? frame.fbp * 32u : frame.fbp;
    display.frame[1] = frame.fbw ? frame.fbw : 10u;
    display.frame[2] = frame.psm;
    display.mode[0] = preserveAlpha;
    display.rect[0] = originX; display.rect[2] = width;
    const uint32_t rowBytes = width * 4;
    const uint32_t rowsPerChunk = MaxTileReferences / rowBytes;
    // All chunks copy to disjoint staging ranges before the single map/wait.
    // Resource transitions order scratch reuse after each copy.
    for (uint32_t y = 0; y < height; y += rowsPerChunk)
    {
        const uint32_t rows = std::min(rowsPerChunk, height - y);
        display.rect[1] = originY + y; display.rect[3] = rows;
        p.context->UpdateBuffer(p.commands, 0, sizeof(display), &display, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        StateTransitionDesc barrier{p.vram, RESOURCE_STATE_UNKNOWN, RESOURCE_STATE_UNORDERED_ACCESS, STATE_TRANSITION_FLAG_UPDATE_STATE};
        p.context->TransitionResourceStates(1, &barrier);
        p.context->SetPipelineState(p.displayPipeline);
        p.context->CommitShaderResources(p.displayResources, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
        p.context->DispatchCompute(DispatchComputeAttribs{(width + 7) / 8, (rows + 7) / 8, 1});
        p.context->CopyBuffer(p.tileIndices, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION,
            p.staging, y * rowBytes, rows * rowBytes, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    }
    // Allocate before mapping so allocation failure cannot leave a mapped buffer.
    pixels.assign(640u * 512u * 4u, 0);
    if (!p.blockingReadbackMap) p.context->WaitForIdle();
    void *mapped = nullptr;
    p.context->MapBuffer(p.staging, MAP_READ,
        p.blockingReadbackMap ? MAP_FLAG_NONE : MAP_FLAG_DO_NOT_WAIT, mapped);
    if (!mapped) throw std::runtime_error("GPU display mapping failed");
    for (uint32_t y = 0; y < height; ++y)
        std::memcpy(pixels.data() + y * 640u * 4u, static_cast<const uint8_t *>(mapped) + y * rowBytes, rowBytes);
    p.context->UnmapBuffer(p.staging, MAP_READ);
    p.context->FinishFrame();
    p.device->ReleaseStaleResources();
    return true;
}

bool GSDiligentDevice::ClearFramebuffer(const GSContext &ctx, uint32_t rgba, bool validateOnly)
{
    if (!SupportedFrame(ctx)) return false;
    if (validateOnly) return true;
    DrawParams draw;
    draw.frame[0] = ctx.frame.fbp;
    draw.frame[1] = ctx.frame.fbw;
    draw.frame[2] = ctx.frame.psm;
    draw.mode[1] = NonAliasingFrame(ctx) ? 8u : 0u;
    draw.rect[0] = ctx.scissor.x0; draw.rect[1] = ctx.scissor.y0;
    draw.rect[2] = ctx.scissor.x1; draw.rect[3] = ctx.scissor.y1;
    draw.colorMask[0] = rgba | ((ctx.fba & 1) && ctx.frame.psm != GS_PSM_CT24 ? 0x80000000u : 0u);
    draw.colorMask[1] = ctx.frame.fbmsk;
    m_impl->Enqueue(draw, ctx);
    return true;
}

bool GSDiligentDevice::DrawPrimitive(const GSPrimitiveBatch &batch, bool validateOnly, const char **rejection,
    std::span<const uint8_t> coherentPaletteVram)
{
    if (rejection) *rejection = nullptr;
    const auto reject = [&](const char *reason) { if (rejection) *rejection = reason; return false; };
    const auto &s = batch.state;
    const auto &ctx = s.context;
    const bool sprite = s.prim.type == GS_PRIM_SPRITE;
    // Unsupported states retain ordered CPU handling.
    if (!SupportedFrame(ctx) || !NonAliasingFrame(ctx) || batch.vertexCount != (sprite ? 2 : 3) ||
        (!sprite && s.prim.type != GS_PRIM_TRIANGLE && s.prim.type != GS_PRIM_TRISTRIP && s.prim.type != GS_PRIM_TRIFAN) ||
        (!sprite && s.prim.aa1) || s.scanmsk || s.dthe)
        return reject("layout_or_raster_state");
    const uint32_t depthMethod = (ctx.test >> 17) & 3;
    if (depthMethod == 0) return true; // NEVER makes every pixel a no-op, as in the CPU renderer.
    const bool depthActive = depthMethod >= 2 || !ctx.zbuf.zmask;
    if (depthActive && (!m_impl->depthSupported || ctx.zbuf.zbp > 511 ||
        (ctx.zbuf.psm != GS_PSM_Z32 && ctx.zbuf.psm != GS_PSM_Z24 &&
         ctx.zbuf.psm != GS_PSM_Z16 && ctx.zbuf.psm != GS_PSM_Z16S) || !m_impl->DepthDisjoint(ctx))) return reject("depth_layout_or_overlap");
    DrawParams draw;
    bool refineSpriteFootprint = false;
    bool ignoreT8HighBit = false;
    if (depthActive)
    {
        double minZ = batch.vertices[sprite ? 1 : 0].z, maxZ = minZ;
        for (unsigned i = sprite ? 1 : 0; i < (sprite ? 2u : 3u); ++i)
        {
            const auto &v = batch.vertices[i];
            if (!std::isfinite(v.z) || v.z < 0 || v.z > 4294967295.0) return reject("depth_range");
            minZ = std::min(minZ, v.z); maxZ = std::max(maxZ, v.z);
        }
        // Edge epsilon admits slightly negative barycentric weights. Bound
        // their extrapolation and float weight-sum error before uint conversion.
        const double margin = 0.0002 * (maxZ - minZ) + 0.000001 * maxZ;
        if (!sprite && (minZ - margin < -0.5 || maxZ + margin >= 4294967295.5)) return reject("depth_edge_range");
        const auto z0 = std::bit_cast<uint64_t>(batch.vertices[0].z);
        const auto z1 = std::bit_cast<uint64_t>(batch.vertices[1].z);
        const auto z2 = std::bit_cast<uint64_t>(batch.vertices[2].z);
        draw.depth0[0] = sprite ? uint32_t(batch.vertices[1].z) : uint32_t(z0); draw.depth0[1] = sprite ? 0 : uint32_t(z0 >> 32);
        draw.depth0[2] = uint32_t(z1); draw.depth0[3] = uint32_t(z1 >> 32);
        draw.depth1[0] = uint32_t(z2); draw.depth1[1] = uint32_t(z2 >> 32);
        if (!sprite && !m_impl->depthFloat64)
        {
            const double base = batch.vertices[2].z;
            draw.depth0[0] = std::bit_cast<uint32_t>(float(batch.vertices[0].z - base)); draw.depth0[1] = 0;
            draw.depth0[2] = std::bit_cast<uint32_t>(float(batch.vertices[1].z - base)); draw.depth0[3] = 0;
            draw.depth1[0] = uint32_t(base); draw.depth1[1] = 0;
        }
        draw.depth1[2] = ctx.zbuf.zbp;
        draw.depth1[3] = ctx.zbuf.psm | 128u | (ctx.zbuf.zmask ? 0u : 64u);
    }
    draw.frame[0] = ctx.frame.fbp; draw.frame[1] = ctx.frame.fbw;
    draw.frame[2] = ctx.frame.psm; draw.frame[3] = sprite ? 2 : 1;
    draw.mode[1] = 8u | ((ctx.fba & 1) ? 16u : 0u);
    draw.colors[3] = (!sprite && s.prim.iip ? 1u : 0u) | (s.prim.fge ? 2u : 0u) |
        (s.prim.abe ? 4u : 0u) | (s.pabe ? 8u : 0u);
    draw.pixelState[0] = uint32_t(ctx.test);
    draw.pixelState[1] = uint32_t(ctx.alpha) & 255;
    draw.pixelState[2] = uint32_t(ctx.alpha >> 32) & 255;
    draw.pixelState[3] = uint32_t(s.fogR) | uint32_t(s.fogG) << 8 | uint32_t(s.fogB) << 16;
    if (s.prim.tme)
    {
        const auto &tex = ctx.tex0;
        if ((!SupportedColorTexture(tex.psm) && !IsPalette(tex.psm)) || tex.tbp0 > 16383 ||
            tex.tbw == 0 || tex.tbw > 63 || tex.tfx > 3 || tex.tcc > 1 ||
            s.textureWidth == 0 || s.textureWidth > 1024 || s.textureHeight == 0 || s.textureHeight > 1024 ||
            (s.textureWidth & (s.textureWidth - 1)) || (s.textureHeight & (s.textureHeight - 1)) ||
            (IsPalette(tex.psm) && (!SupportedColorTexture(tex.cpsm) || tex.cbp > 16383 ||
                tex.csm > 1 || tex.csa > 31 || s.texclut.cbw > 63 || s.texclut.cou > 63 || s.texclut.cov > 1023))) return reject("texture_layout");
        if (m_impl->TextureAliases(s, depthActive))
        {
            ignoreT8HighBit = T8PaletteIgnoresHighBit(s, coherentPaletteVram) &&
                !TextureMayAliasFrame(s, depthActive, nullptr, true);
            if (!ignoreT8HighBit)
            {
                if (!sprite) return reject("texture_or_palette_overlap");
                refineSpriteFootprint = true;
            }
        }
        draw.palette[0] = tex.cbp; draw.palette[1] = tex.cpsm;
        draw.palette[2] = tex.csm;
        const bool palette16 = tex.cpsm == GS_PSM_CT16 || tex.cpsm == GS_PSM_CT16S;
        draw.palette[3] = ((uint32_t(tex.csa) & (palette16 ? 31u : 15u)) << 20) | (palette16 ? 511u : 255u);
        draw.paletteLayout[0] = std::max(uint32_t(s.texclut.cbw), 1u);
        draw.paletteLayout[1] = s.texclut.cou; draw.paletteLayout[2] = s.texclut.cov;
        draw.paletteLayout[3] = s.texa.ta1;
        draw.texture[0] = tex.tbp0; draw.texture[1] = tex.tbw;
        draw.texture[2] = s.textureWidth; draw.texture[3] = s.textureHeight;
        draw.mode[0] = tex.psm;
        draw.mode[1] |= 1u | (s.prim.fst ? 2u : 0u) | (s.linearFilter ? 4u : 0u);
        if (ignoreT8HighBit) draw.mode[1] |= 64u;
        if (depthActive && ctx.zbuf.psm == GS_PSM_Z24 &&
            (tex.psm == GS_PSM_T8H || tex.psm == GS_PSM_T4HL || tex.psm == GS_PSM_T4HH))
            draw.mode[1] |= 32u;
        draw.mode[2] = tex.tfx; draw.mode[3] = tex.tcc;
        draw.wrap[0] = ctx.clamp & 3; draw.wrap[1] = (ctx.clamp >> 2) & 3;
        draw.wrap[2] = (ctx.clamp >> 4) & 1023; draw.wrap[3] = (ctx.clamp >> 14) & 1023;
        draw.wrapMore[0] = (ctx.clamp >> 24) & 1023; draw.wrapMore[1] = (ctx.clamp >> 34) & 1023;
        draw.wrapMore[2] = s.texa.ta0; draw.wrapMore[3] = s.texa.aem;
        // local: STQ is homogeneous, so one power-of-two scale per triangle
        // keeps S/Q and T/Q exact while fitting the bounds below. Near-camera
        // geometry otherwise fell back to the CPU with a full VRAM round trip.
        float stqScale = 1.0f;
        if (!sprite && !s.prim.fst)
        {
            float largest = 0.0f;
            bool finite = true;
            for (unsigned i = 0; i < 3; ++i)
            {
                const auto &v = batch.vertices[i];
                finite = finite && std::isfinite(v.s) && std::isfinite(v.t) && std::isfinite(v.q);
                largest = std::max({largest, std::abs(v.s), std::abs(v.t), std::abs(v.q) / 16.0f});
            }
            if (finite) while (largest * stqScale > 64.0f) stqScale *= 0.5f;
        }
        for (unsigned i = 0; i < (sprite ? 2u : 3u); ++i)
        {
            auto v = batch.vertices[i];
            v.s *= stqScale; v.t *= stqScale; v.q *= stqScale;
            if (s.prim.fst)
            {
                draw.texcoords[i][0] = float(sprite ? v.u >> 4 : v.u); draw.texcoords[i][1] = float(sprite ? v.v >> 4 : v.v);
            }
            else
            {
                // Bounded same-sign Q avoids pole crossings / undefined float
                // to integer conversion. Unsupported numbers retain CPU handling.
                if (!std::isfinite(v.s) || !std::isfinite(v.t) || !std::isfinite(v.q) ||
                    std::abs(v.s) > 64 || std::abs(v.t) > 64 || std::abs(v.q) < MinimumTextureQ ||
                    std::abs(v.q) > 1024 || (!sprite && std::signbit(v.q) != std::signbit(batch.vertices[0].q))) return reject("texture_coordinates");
                draw.texcoords[i][0] = sprite ? (v.s / v.q) * float(s.textureWidth) : v.s;
                draw.texcoords[i][1] = sprite ? (v.t / v.q) * float(s.textureHeight) : v.t;
                draw.texcoords[i][2] = v.q;
            }
        }
        if (!sprite && !s.prim.fst)
        {
            const float minQ = stqScale * std::min({std::abs(batch.vertices[0].q), std::abs(batch.vertices[1].q), std::abs(batch.vertices[2].q)});
            const float maxQ = stqScale * std::max({std::abs(batch.vertices[0].q), std::abs(batch.vertices[1].q), std::abs(batch.vertices[2].q)});
            if (minQ - 0.0002f * maxQ < MinimumTextureQ) return reject("texture_edge_range"); // Include edge epsilon extrapolation.
        }
    }
    for (unsigned i = 0; i < 3; ++i)
    {
        const auto &vertex = batch.vertices[sprite ? std::min(i, 1u) : i];
        const float x = vertex.x - float(ctx.xyoffset.ofx >> 4);
        const float y = vertex.y - float(ctx.xyoffset.ofy >> 4);
        if (!std::isfinite(x) || !std::isfinite(y) || std::abs(x) > 4096 || std::abs(y) > 4096) return reject("vertex_range");
        draw.vertices[i][0] = x; draw.vertices[i][1] = y;
        draw.colors[i] = uint32_t(vertex.r) | uint32_t(vertex.g) << 8 |
            uint32_t(vertex.b) << 16 | uint32_t(vertex.a) << 24;
        draw.texcoords[i][3] = float(vertex.fog);
    }
    if (sprite)
    {
        const auto &a = batch.vertices[0], &b = batch.vertices[1];
        int x0 = int(a.x) - int(ctx.xyoffset.ofx >> 4), y0 = int(a.y) - int(ctx.xyoffset.ofy >> 4);
        int x1 = int(b.x) - int(ctx.xyoffset.ofx >> 4), y1 = int(b.y) - int(ctx.xyoffset.ofy >> 4);
        if (x0 > x1) std::swap(x0, x1);
        if (y0 > y1) std::swap(y0, y1);
        const int spanX = std::max(1, x1 - x0), spanY = std::max(1, y1 - y0);
        x1 = x0 + spanX - 1; y1 = y0 + spanY - 1;
        if (x1 < ctx.scissor.x0 || x0 > ctx.scissor.x1 || y1 < ctx.scissor.y0 || y0 > ctx.scissor.y1) return true;
        draw.vertices[0][0] = float(x0); draw.vertices[0][1] = float(y0);
        draw.vertices[1][0] = float(spanX); draw.vertices[1][1] = float(spanY);
        draw.rect[0] = std::max(x0, int(ctx.scissor.x0)); draw.rect[1] = std::max(y0, int(ctx.scissor.y0));
        draw.rect[2] = std::min(x1, int(ctx.scissor.x1)); draw.rect[3] = std::min(y1, int(ctx.scissor.y1));
        draw.colorMask[0] = uint32_t(b.r) | uint32_t(b.g) << 8 | uint32_t(b.b) << 16 | uint32_t(b.a) << 24;
        draw.colorMask[1] = ctx.frame.fbmsk;
        if (refineSpriteFootprint && !SpriteTextureDisjoint(s, draw, depthActive)) return reject("sprite_texture_or_palette_overlap");
        if (!validateOnly) m_impl->Enqueue(draw, ctx);
        return true;
    }
    auto &v = draw.vertices;
    const float denom = (v[1][1] - v[2][1]) * (v[0][0] - v[2][0]) + (v[2][0] - v[1][0]) * (v[0][1] - v[2][1]);
    if (std::abs(denom) < 0.001f) return true;
    // Constant for the whole triangle. Precompute once using the same host
    // expression as the CPU reference instead of a GPU reciprocal per pixel.
    draw.vertices[0][2] = 1.0f / std::abs(denom);
    draw.vertices[0][3] = denom < 0 ? -1.0f : 1.0f;
    draw.rect[0] = std::clamp(int(std::floor(std::min({v[0][0], v[1][0], v[2][0]}))), int(ctx.scissor.x0), int(ctx.scissor.x1));
    draw.rect[1] = std::clamp(int(std::floor(std::min({v[0][1], v[1][1], v[2][1]}))), int(ctx.scissor.y0), int(ctx.scissor.y1));
    draw.rect[2] = std::clamp(int(std::ceil(std::max({v[0][0], v[1][0], v[2][0]}))), int(ctx.scissor.x0), int(ctx.scissor.x1));
    draw.rect[3] = std::clamp(int(std::ceil(std::max({v[0][1], v[1][1], v[2][1]}))), int(ctx.scissor.y0), int(ctx.scissor.y1));
    const auto &last = batch.vertices[2];
    draw.colorMask[0] = uint32_t(last.r) | uint32_t(last.g) << 8 | uint32_t(last.b) << 16 | uint32_t(last.a) << 24;
    draw.colorMask[1] = ctx.frame.fbmsk;
    if (validateOnly) return true;
    m_impl->Enqueue(draw, ctx);
    return true;
}

#include "gs_hw_backend.inl"
