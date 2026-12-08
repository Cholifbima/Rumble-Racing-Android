// local: touch controls (Android); included by ps2_runtime.cpp after android_overlay.inl.
// Every picture is read at run time from the player's own disc files.
#if defined(__ANDROID__)
#include "rr_touch.h"
#include "rr_pack.h"
#include "rr_save.h"
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <ctime>
#include <map>
#include <jni.h>
#include <android/sensor.h>
#include <sys/system_properties.h>
#include <cstdarg>
#include <deque>
#include <GLES2/gl2.h>
#include "android_native_app_glue.h"
extern "C" struct android_app *GetAndroidApp(void);
extern ALooper *gRumbleUiLooper; // main.cpp
#include <fcntl.h>
namespace android_touch
{
#include "rumble_icons.inl"
    // ---- original pictures -------------------------------------------------
    struct Picture { int index = 0, x0 = 0, y0 = 0; Image image{}; Texture2D texture{}; };
    static std::vector<Picture> pictures;
    static std::atomic<int> loadState{0}; // 0 idle, 1 reading, 2 decoded, 3 uploaded, -1 failed
    static std::string discFile() { return rr_path::file("disc/GLBLDATA.PS2"); }

    struct Glyph { float w = 0, h = 0, u = 0, v = 0, advance = 0, a = 0, b = 0; };
    static Glyph glyphs[128];
    static Image fontImage{};
    static Texture2D font{};
    static bool italic = false; // the menus' own slanted font
    static Glyph slanted[128];
    static Image slantedImage{};
    static Texture2D slantedFont{};
    static std::string menuDir() { return rr_path::file("menu/"); }
    static std::vector<uint8_t> readFile(const char *path, size_t limit)
    {
        std::vector<uint8_t> out;
        uint64_t size = 0;
        if (rr_pack::size(path, size))
        {
            out.resize(size_t(std::min<uint64_t>(size, limit)));
            const auto got = rr_pack::read(path, 0, out.data(), out.size());
            out.resize(got > 0 ? size_t(got) : 0);
        }
        else if (FILE *f = std::fopen(path, "rb"))
        {
            out.resize(limit); out.resize(std::fread(out.data(), 1, limit, f)); std::fclose(f);
        }
        return out;
    }
    static uint32_t le(const std::vector<uint8_t> &d, size_t at, int bytes = 4)
    {
        uint32_t v = 0;
        for (int i = 0; i < bytes; ++i) v |= uint32_t(d.at(at + i)) << (8 * i);
        return v;
    }
    static void unpack(const std::vector<uint8_t> &s, size_t p, size_t size, std::vector<uint8_t> &out)
    {
        std::vector<uint8_t> o; o.reserve(size);
        while (o.size() < size)
        {
            const uint8_t a = s.at(p), b = s.at(p + 1); p += 2;
            if ((a & 0x88) == 0x88)
            {
                const int k = a >> 4 & 7;
                if (!k) for (int c = (a & 7) << 8 | b; c > 0; --c) o.push_back(s.at(p++));
                else { const uint8_t v = o.at(o.size() - (k | (a & 7) << 3)); o.insert(o.end(), b + 3, v); }
                continue;
            }
            int c = a >> 4 & 7;
            if (c == 7) c += s.at(p++);
            c += 3;
            size_t q = o.size() - ((a & 15) << 8 | b);
            if (a & 0x80) { q += 2; for (; c > 0; --c) { const uint8_t v = o.at(q--); o.push_back(v); } }
            else for (; c > 0; --c) { const uint8_t v = o.at(q++); o.push_back(v); }
        }
        out.insert(out.end(), o.begin(), o.end());
    }
    static std::vector<uint8_t> findResource(const char *tag, uint32_t index)
    {
        const auto d = readFile(discFile().c_str(), 8u << 20);
        std::vector<uint8_t> out; size_t want = 0; bool mine = false;
        for (size_t p = 0; p + 40 <= d.size();)
        {
            if (p % 0x6000 == 0x5ffc && (!std::memcmp(&d[p], "LLIF", 4) || !std::memcmp(&d[p], "DDAP", 4))) { p += 4; continue; }
            const size_t n = le(d, p + 4);
            if (n < 8 || p + n > d.size()) break;
            if (!std::memcmp(&d[p], "COHS", 4))
            {
                if (!std::memcmp(&d[p + 16], "RDHS", 4)) { mine = !std::memcmp(&d[p + 24], tag, 4) && le(d, p + 28) == index; want = le(d, p + 32); out.clear(); }
                else if (mine)
                {
                    if (!std::memcmp(&d[p + 16], "TADS", 4)) out.insert(out.end(), d.begin() + p + 20, d.begin() + p + n);
                    else unpack(d, p + 24, le(d, p + 20), out);
                    if (want && out.size() >= want) { out.resize(want); return out; }
                }
            }
            p += n;
        }
        return {};
    }
    // The menus' 20 pixel font, four times as large with clean edges. x/y in the sheet are kept in u/v.
    static void decodeSlanted()
    {
        const auto f = readFile((menuDir() + "font.sfn").c_str(), 1u << 18);
        if (f.size() < 64) return;
        const uint32_t n = le(f, 10, 2), o = le(f, 0x1c), w = le(f, o + 4, 2), h = le(f, o + 6, 2);
        constexpr int S = 1024, K = 4, P = 4;
        auto *pixels = static_cast<uint8_t *>(RL_CALLOC(S * S, 4)); int x = 0, y = 0, high = 0;
        for (uint32_t i = 0; i < n; ++i)
        {
            const size_t at = 0x20 + i * 11; const uint32_t c = le(f, at, 2);
            if (c >= 128) continue;
            Glyph g{float(f.at(at + 2)), float(f.at(at + 3)), float(le(f, at + 4, 2)), float(le(f, at + 6, 2)), float(f.at(at + 8)), float(int8_t(f.at(at + 9))), float(int8_t(f.at(at + 10)))};
            const int gw = int(g.w), gh = int(g.h), bw = gw * K + P * 2, bh = gh * K + P * 2, gu = int(g.u), gv = int(g.v);
            if (x + bw > S) { x = 0; y += high; high = 0; }
            if (y + bh > S) break;
            high = std::max(high, bh);
            const auto texel = [&](int tx, int ty) -> float {
                if (tx < 0 || ty < 0 || tx >= gw || ty >= gh || gu + tx >= int(w) || gv + ty >= int(h)) return 0;
                const uint32_t p = uint32_t((gv + ty) * int(w) + gu + tx); const size_t b = o + 16 + p / 2;
                return b < f.size() ? float(f[b] >> (p & 1 ? 4 : 0) & 15) / 15.0f : 0;
            };
            const auto cubic = [](float t, float *c) { // Catmull-Rom
                c[0] = t * (-0.5f + t * (1 - 0.5f * t)); c[1] = 1 + t * t * (-2.5f + 1.5f * t); c[2] = t * (0.5f + t * (2 - 1.5f * t)); c[3] = t * t * (-0.5f + 0.5f * t);
            };
            for (int py = 0; py < bh; ++py) for (int px = 0; px < bw; ++px)
            {
                const float sx = (px - P + 0.5f) / K - 0.5f, sy = (py - P + 0.5f) / K - 0.5f; const int ix = int(std::floor(sx)), iy = int(std::floor(sy));
                float cx[4], cy[4], a = 0; cubic(sx - ix, cx); cubic(sy - iy, cy);
                for (int j = 0; j < 4; ++j) for (int k = 0; k < 4; ++k) a += cx[k] * cy[j] * texel(ix - 1 + k, iy - 1 + j);
                a = std::clamp((a - 0.22f) / 0.40f, 0.0f, 1.0f); a = a * a * (3 - 2 * a);
                uint8_t *d = pixels + ((y + py) * S + x + px) * 4; d[0] = d[1] = d[2] = 255; d[3] = uint8_t(a * 255);
            }
            g.u = float(x + P); g.v = float(y + P); slanted[c] = g; x += bw;
        }
        slantedImage = Image{pixels, S, S, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
    }
    static void decode()
    {
        decodeSlanted();
        { // the HUD font: 4-bit picture, 11-byte glyph records
            const auto f = findResource(" nfs", 2);
            if (f.size() > 64)
            {
                const uint32_t n = le(f, 10, 2), o = le(f, 0x1c), w = le(f, o + 4, 2), h = le(f, o + 6, 2);
                for (uint32_t i = 0; i < n; ++i)
                {
                    const size_t at = 0x20 + i * 11; const uint32_t c = le(f, at, 2);
                    if (c < 128) glyphs[c] = {float(f.at(at + 2)), float(f.at(at + 3)), float(le(f, at + 4, 2)), float(le(f, at + 6, 2)), float(f.at(at + 8)), float(int8_t(f.at(at + 9))), float(int8_t(f.at(at + 10)))};
                }
                auto *pixels = static_cast<uint8_t *>(RL_MALLOC(size_t(w) * h * 4));
                for (uint32_t i = 0; i < w * h; ++i)
                {
                    const uint8_t v = uint8_t((f.at(o + 16 + i / 2) >> (i & 1 ? 4 : 0) & 15) * 17);
                    pixels[i * 4] = pixels[i * 4 + 1] = pixels[i * 4 + 2] = 255; pixels[i * 4 + 3] = v;
                }
                fontImage = Image{pixels, int(w), int(h), 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
            }
        }
        const auto d = findResource(" fxt", 0);
        if (d.size() < 16) throw std::runtime_error("pictures not found");
        std::vector<size_t> entries, palettes; size_t tx = 0, cl = 0;
        for (size_t p = 8; p + 8 <= d.size();)
        {
            const size_t n = le(d, p + 4), b = p + 8;
            if (!std::memcmp(&d[p], "ZTHE", 4)) for (uint32_t i = 0, c = le(d, b); i < c; ++i) entries.push_back(b + 4 + i * 72);
            else if (!std::memcmp(&d[p], "CLHE", 4)) for (size_t i = 0; i < n / 12; ++i) palettes.push_back(b + i * 12);
            else if (!std::memcmp(&d[p], "TXDA", 4)) tx = b;
            else if (!std::memcmp(&d[p], "CLDA", 4)) cl = b;
            p = b + n;
        }
        for (int index = 0; index < int(entries.size()); ++index)
        {
            const size_t e0 = entries[index];
            if (!(le(d, e0 + 54, 2) / 0x80 == 10 && le(d, e0 + 56, 2) / 0x80 == 7) && !(index >= 65 && index <= 81)) continue; // the silver frame; power-ups
            const size_t e = entries[index], at = tx + le(d, e);
            const int psm = d.at(e + 48), w = int(le(d, e + 62, 2)), h = int(le(d, e + 64, 2)), pal = d.at(e + 68);
            if ((psm != 0x13 && psm != 0x14) || w < 1 || h < 1 || w > 512 || h > 512 || palettes.empty()) continue;
            const size_t pe = palettes[pal < int(palettes.size()) ? pal : 0];
            const size_t po = cl + le(d, pe); const uint32_t pn = std::max(1u, le(d, pe + 8));
            Picture picture; picture.index = index; picture.x0 = int(le(d, e + 54, 2)); picture.y0 = int(le(d, e + 56, 2));
            auto *pixels = static_cast<uint8_t *>(RL_MALLOC(size_t(w) * h * 4));
            for (int i = 0; i < w * h; ++i)
            {
                uint32_t v = psm == 0x13 ? d.at(at + i) : (d.at(at + i / 2) >> (i & 1 ? 4 : 0)) & 15;
                v %= pn;
                if (pn == 256) v = (v & ~0x18u) | (v & 8) << 1 | (v & 16) >> 1;
                for (int c = 0; c < 4; ++c) pixels[i * 4 + c] = d.at(po + v * 4 + c);
                pixels[i * 4 + 3] = uint8_t(std::min(255, pixels[i * 4 + 3] * 2));
            }
            picture.image = Image{pixels, w, h, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
            pictures.push_back(picture);
        }
    }
    static void prepare()
    {
        if (loadState == 0)
        {
            loadState = 1;
            std::thread([] {
                try { decode(); loadState = 2; }
                catch (const std::exception &error) { RUNTIME_ERROR("[touch] " << error.what() << std::endl); loadState = -1; }
            }).detach();
        }
        if (loadState == 2)
        {
            for (auto &p : pictures)
            {
                p.texture = LoadTextureFromImage(p.image); UnloadImage(p.image); p.image = {};
                GenTextureMipmaps(&p.texture); SetTextureFilter(p.texture, TEXTURE_FILTER_TRILINEAR); SetTextureWrap(p.texture, TEXTURE_WRAP_CLAMP);
            }
            if (fontImage.data) { font = LoadTextureFromImage(fontImage); UnloadImage(fontImage); fontImage = {}; SetTextureFilter(font, TEXTURE_FILTER_BILINEAR); }
            if (slantedImage.data)
            {
                slantedFont = LoadTextureFromImage(slantedImage); UnloadImage(slantedImage); slantedImage = {};
                GenTextureMipmaps(&slantedFont); SetTextureFilter(slantedFont, TEXTURE_FILTER_TRILINEAR);
            }
            loadState = 3;
            RUNTIME_LOG("[touch] pictures ready: " << pictures.size() << std::endl);
        }
    }
    static const Picture *findAt(int x0, int y0)
    {
        if (loadState == 3) for (const auto &p : pictures) if (p.x0 == x0 && p.y0 == y0) return &p;
        return nullptr;
    }
    static const Picture *find(int index)
    {
        if (loadState == 3) for (const auto &p : pictures) if (p.index == index) return &p;
        return nullptr;
    }
    static float fade = 1; // opacity of what is being drawn
    static Color dim(Color c) { c.a = uint8_t(c.a * fade); return c; }
    static void show(const Picture *p, Rectangle source, float cx, float cy, float size, float angle, uint8_t alpha)
    {
        alpha = uint8_t(alpha * fade);
        // Without the pictures the button must still be visible.
        if (!p) { DrawCircleLinesV(Vector2{cx, cy}, size * 0.5f, Color{255, 255, 255, alpha}); return; }
        if (source.width <= 0) source = Rectangle{0, 0, float(p->texture.width), float(p->texture.height)};
        const float scale = size / std::max(source.width, source.height), w = source.width * scale, h = source.height * scale;
        DrawTexturePro(p->texture, source, Rectangle{cx, cy, w, h}, Vector2{w * 0.5f, h * 0.5f}, angle, Color{255, 255, 255, alpha});
    }

    static float broad = 1; // text width
    static float wordWidth(const char *t, float size) { float w = 0; const Glyph *all = italic && slantedFont.id ? slanted : glyphs; for (; *t; ++t) w += all[*t & 127].advance; return w * size / 24 * broad; }
    static void word(const char *t, float x, float y, float size, Color c, bool centred = true)
    {
        t = rr_lang::tr(t);
        if (centred) x -= wordWidth(t, size) / 2;
        const float k = size / 24;
        for (; *t && font.id; ++t)
        {
            const bool slant = italic && slantedFont.id; const auto &g = (slant ? slanted : glyphs)[*t & 127];
            const float s = slant ? 4.0f : 1.0f, e = slant ? 2.0f : 0.0f; // e: the soft edge around each letter
            if (slant) DrawTexturePro(slantedFont, Rectangle{g.u - e, g.v - e, g.w * s + 2 * e, g.h * s + 2 * e}, Rectangle{x + (g.a - e / s) * k * broad, y + (g.b - 12 - e / s) * k, (g.w + 2 * e / s) * k * broad, (g.h + 2 * e / s) * k}, Vector2{0, 0}, 0, c);
            else DrawTexturePro(font, Rectangle{g.u, g.v, g.w, g.h}, Rectangle{x + g.a * k * broad, y + (g.b - 12) * k, g.w * k * broad, g.h * k}, Vector2{0, 0}, 0, c);
            x += g.advance * k * broad;
        }
    }
    // ---- our own race buttons
    enum Icon { iDrift, iBrake, iStunt, iGas, iPause, iLeft, iBack, iDisc, iRing, iRear, iLock, iUnlock, iReset, iCamera, iHorn };
    static Texture2D icons{};
    static void icon(Icon i, float cx, float cy, float size, Color c, bool mirror = false)
    {
        if (!icons.id)
        {
            Image image = LoadImageFromMemory(".png", kIconsPng, int(sizeof(kIconsPng)));
            ImageFormat(&image, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
            icons = LoadTextureFromImage(image); UnloadImage(image);
            GenTextureMipmaps(&icons); SetTextureFilter(icons, TEXTURE_FILTER_TRILINEAR);
        }
        DrawTexturePro(icons, Rectangle{i * 256.0f + 2, 2, mirror ? -252.0f : 252.0f, 252}, Rectangle{cx - size / 2, cy - size / 2, size, size}, Vector2{0, 0}, 0, dim(c));
    }
    static void turned(Icon i, float cx, float cy, float size, float angle, Color c)
    {
        DrawTexturePro(icons, Rectangle{i * 256.0f + 2, 2, 252, 252}, Rectangle{cx, cy, size, size}, Vector2{size / 2, size / 2}, angle, dim(c));
    }
    static void button(Icon i, float cx, float cy, float size, float lit, float part = 0.70f, bool mirror = false)
    {
        constexpr Color yellow{255, 212, 0, 255}; // the game's own menu highlight
        icon(iDisc, cx, cy, size, Color{12, 14, 20, 120});
        if (lit > 0) icon(iDisc, cx, cy, size, Color{yellow.r, yellow.g, yellow.b, uint8_t(255 * std::min(lit, 1.0f))});
        icon(iRing, cx, cy, size, lit > 0.5f ? yellow : Color{255, 255, 255, 190});
        icon(i, cx, cy, size * part, lit > 0.5f ? Color{16, 16, 16, 255} : Color{255, 255, 255, 235}, mirror);
    }

    // ---- what the game is doing ---------------------------------------------
    struct Game { bool racing = false, paused = false; uint32_t clock = 0; uint8_t held[2]{0xff, 0xff}; float left[2]{}; struct { uint8_t kind; float left; } work[4]{}; int works = 0; float speed = 0, airTime = 0, height = 0, airLeft = 0; bool wheels = true; uint32_t masks[13]{}; };
    static uint8_t *ram = nullptr;
    template <typename T> static T peek(uint32_t at)
    {
        T v{}; at &= 0x1ffffff;
        if (at + sizeof(T) <= 0x2000000) std::memcpy(&v, ram + at, sizeof(T));
        return v;
    }
    static Game look()
    {
        Game g;
        if (!ram) return g;
        for (int i = 0; i < 13; ++i) g.masks[i] = peek<uint32_t>(0x1f2800 + i * 4);
        g.clock = peek<uint32_t>(0x1f22b8);
        const uint32_t car = peek<uint32_t>(0x1f22a0), players = peek<uint32_t>(0x1f21d0);
        g.racing = peek<uint8_t>(0x1f21e4) == 4 && car >= 0x200000 && car < 0x2000000 && !(car & 3) && players >= 1;
        g.paused = g.racing && peek<int8_t>(0x1f2145) >= 0;
        if (g.racing) { g.held[0] = peek<uint8_t>(car + 0x134); g.held[1] = peek<uint8_t>(car + 0x135); g.speed = peek<float>(car + 0xd8); }
        if (const uint32_t body = g.racing ? peek<uint32_t>(car + 0xec) : 0; body >= 0x100000 && body < 0x1fff000) // wheels touching, seconds without any, height
            { g.wheels = peek<uint8_t>(body + 0x6b0) != 0; g.airTime = peek<float>(body + 0x8ec); g.height = peek<float>(body + 0xa0c);
              const float up = peek<float>(peek<uint32_t>(body + 0xc) + 0x64), pull = 4.0230584f; g.airLeft = (up + std::sqrt(std::max(0.0f, up * up + 2 * pull * g.height))) / pull; } // gravity as in 145E40
        for (int i = 0; g.racing && i < 2; ++i)
            if (g.held[i] <= 11) g.left[i] = std::clamp(float(peek<int32_t>(car + 0x124 + i * 4)) / float(std::max(1, peek<int32_t>(0x1eb7e4 + g.held[i] * 12))), 0.0f, 1.0f);
        for (int i = 0; g.racing && i < std::min<int>(peek<uint8_t>(car + 0x136), 4); ++i)
            if (const uint8_t kind = peek<uint8_t>(car + 0x138 + i * 8); kind <= 11)
                g.work[g.works++] = {kind, std::clamp(float(peek<int32_t>(car + 0x13c + i * 8)) / float(std::max(1, peek<int32_t>(0x1eb7e0 + kind * 12))), 0.0f, 1.0f)};
        return g;
    }
    static const Picture *skillPicture(uint8_t kind)
    {
        if (kind > 11 || loadState != 3) return nullptr;
        const int x = int(peek<uint32_t>(0x1e5000 + kind * 0x80 + 0x60)), y = int(peek<uint32_t>(0x1e5000 + kind * 0x80 + 0x64));
        for (const auto &p : pictures) if (p.index >= 65 && p.index <= 81 && p.x0 == x && p.y0 == y) return &p;
        return find(70);
    }

    // ---- fingers -------------------------------------------------------------
    enum Role { kNone, kDead, kSteer, kDrift, kBrake, kStunt, kGas, kSkill1, kSkill2, kPause, kRear, kLook, kReset, kCamera, kHorn, kRoles };
    struct Finger { int id; Role role; Vector2 start, now; double since; bool seen; int kind = -1; };
    static std::vector<Finger> fingers;
    static float H = 1080, W = 2400;
    struct Button { Role role; float x, y, size; bool on; int e; };

    struct Race { bool parked = false, stopped = false, braked = false, rear = false, gasLock = false, air = false, both = false; double airSince = 0, rearUntil = 0, lastGas = -10, pulse[kRoles]{}; } race;

#include "android_gyro.inl"
    // First start: graphics from the phone's GPU and memory (the owner's Adreno 710 / 8 GB runs his own settings at 60 fps).
    static int phoneTier(const std::string &gpu, long memoryMB)
    {
        int tier = 2; // unknown: medium
        const auto number = [&](const char *after) { const size_t at = gpu.find(after); return at == gpu.npos ? -1 : std::atoi(gpu.c_str() + at + std::strlen(after)); };
        if (const int a = number("Adreno (TM) "); a > 0)
            tier = a >= 700 ? (a >= 710 ? 5 : 3) : a >= 650 ? 5 : a >= 640 ? 3 : a >= 618 ? 2 : a >= 600 ? 1 : a >= 530 ? 1 : 0;
        else if (gpu.find("Immortalis") != gpu.npos) tier = 5;
        else if (const int m = number("Mali-G"); m > 0)
            tier = m >= 710 ? 5 : m >= 610 ? 3 : m >= 100 ? 1 : m >= 78 ? 5 : m >= 76 ? 3 : m >= 68 ? 2 : m >= 57 ? (gpu.find("MC") != gpu.npos && number("MC") >= 5 ? 2 : 1) : m >= 52 ? 1 : 0;
        else if (gpu.find("PowerVR") != gpu.npos || gpu.find("Mali-T") != gpu.npos) tier = 0;
        if (memoryMB > 0 && memoryMB < 3800) tier = std::min(tier, 1);
        else if (memoryMB > 0 && memoryMB < 5800) tier = std::min(tier, 3);
        return tier;
    }
    static void autoGraphics()
    {
        if (!rr_gfx::fresh.exchange(false)) return;
        const char *r = reinterpret_cast<const char *>(glGetString(GL_RENDERER)); const std::string gpu = r ? r : "";
        const long memory = long(sysconf(_SC_PHYS_PAGES) / 256);
        const int tier = phoneTier(gpu, memory);
        rr_gfx::choose(tier);
        RUNTIME_LOG("[gfx] first start: " << gpu << ", " << memory << " MB -> tier " << tier << std::endl);
    }
    static bool invertX = false; // free camera
    static bool autoGas = false; // layout.cfg auto_gas=1: gas by itself; brake to a stop = parked, double tap gas = go again
    // The game squares the stick and ignores its middle (6C..94): undo that, so v is the steering it ends up with.
    static uint8_t wheel(float v)
    {
        v = std::clamp(v, -1.0f, 1.0f);
        if (std::abs(v) < 0.005f) return 0x80;
        return v < 0 ? uint8_t(std::max(1.0f, 108 * (1 - std::sqrt(-v)))) : uint8_t(std::min(255.0f, 148 + 107 * std::sqrt(v)));
    }
    static uint8_t axis(float v) { return uint8_t(std::clamp(128.0f + v * 127.0f, 1.0f, 255.0f)); }

    static void publish(uint32_t mask, float lx = 0, float ly = 0)
    {
        rr_touch::state.store(uint64_t(mask & 0xffff) | uint64_t(wheel(lx)) << 16 | uint64_t(axis(ly)) << 24 | 0x808000000000ull, std::memory_order_relaxed);
    }

    // The same finger keeps the job it started with, wherever it slides.
    template <typename Pick> static void track(Pick pick)
    {
        for (auto &f : fingers) f.seen = false;
        const int count = std::min(GetTouchPointCount(), 10);
        for (int i = 0; i < count; ++i)
        {
            const int id = GetTouchPointId(i); const Vector2 p = GetTouchPosition(i);
            auto f = std::find_if(fingers.begin(), fingers.end(), [&](const Finger &o) { return o.id == id; });
            if (f == fingers.end()) { fingers.push_back({id, pick(p), p, p, GetTime(), true}); continue; }
            f->now = p; f->seen = true;
        }
    }
    static void drop() { std::erase_if(fingers, [](const Finger &f) { return !f.seen; }); }

    static Button at(Role role, int e, bool on) { const auto &p = rr_hud::place[e]; return {role, p.x * W, p.y * H, rr_hud::kBase[e].w * p.s * H, on, e}; }
    static void timer(float x, float y, float size, float left)
    {
        const float r = size * 0.5f;
        DrawRing(Vector2{x, y}, r * 0.90f, r, 0, 360, 64, dim(Color{12, 14, 20, 150}));
        DrawRing(Vector2{x, y}, r * 0.90f, r, -90, -90 + 360 * left, 64, dim(left > 0.25f ? Color{255, 212, 0, 255} : Color{255, 70, 50, 255}));
    }
    // A power-up: tap or slide up = forward, slide down = look back and throw it there on release, sideways = keep it.
    enum Aim { aFront, aBack, aCancel };
    static bool aimed(int kind) { return kind == 0 || kind == 2 || kind == 3 || kind == 5 || kind == 7; } // the ones 17F500 can throw both ways
    static Aim aim(const Finger &f)
    {
        const float x = std::abs(f.now.x - f.start.x), y = f.now.y - f.start.y;
        if (std::max(x, std::abs(y)) < 0.07f * H) return aFront;
        return x > std::abs(y) ? aCancel : y > 0 && aimed(f.kind) ? aBack : aFront;
    }
#include "android_pad.inl"
#include "android_ime.inl"
    static void raceControls(const Game &g)
    {
        const double t = GetTime();
        // The stunt pad is there only in the air. The game itself wants 0.1 s and 0.25 of height.
        if (race.air ? g.wheels || g.height < 0.25f : !g.wheels && g.airTime > 0.2f && g.height > 0.4f)
        {
            race.air = !race.air; race.airSince = t; race.both = false;
        }
        const Button buttons[] = {
            at(kDrift, rr_hud::eDrift, true), at(kGas, rr_hud::eGas, !autoGas || race.parked), at(kRear, rr_hud::eRear, true), at(kBrake, rr_hud::eBrake, true), at(kStunt, rr_hud::eStunt, true),
            at(kSkill1, rr_hud::eSkill1, g.held[0] != 0xff), at(kSkill2, rr_hud::eSkill2, g.held[1] != 0xff), at(kPause, rr_hud::ePause, true),
            at(kReset, rr_hud::eReset, true), at(kCamera, rr_hud::eCamera, true), at(kHorn, rr_hud::eHorn, true)};
        const auto &pad = rr_hud::place[rr_hud::eSteer]; const float padX = pad.x * W, padY = pad.y * H, padS = pad.s * H;
        track([&](Vector2 p) {
            const Button *best = nullptr; float reach = 1.35f;
            for (const auto &b : buttons)
                if (b.on)
                    if (const float d = std::hypot(p.x - b.x, p.y - b.y) / (b.size * 0.5f); d < reach && (b.role != kStunt || d < 1.1f)) { reach = d; best = &b; }
            Role role = best ? best->role : std::abs(p.x - padX) < 0.25f * padS && std::abs(p.y - padY) < 0.16f * padS ? kSteer : p.x < W * 0.42f && p.y > H * 0.22f ? kSteer : kLook;
            if (role == kPause || role == kReset || role == kCamera) race.pulse[role] = t + 0.12;
            if (role == kRear) race.rear = !race.rear;
            if (role == kGas) race.gasLock = false; // any touch unlocks; the finger itself still gives gas
            if (role == kGas) { if (t - race.lastGas < 0.4) race.parked = false; race.lastGas = t; }
            return role;
        });
        // The pad's place always belongs to it, drawn or not: a thumb waiting there on the ground starts the stunt on take-off and
        // keeps its place for the next jump. In the air a steering or camera finger that slides onto it joins too.
        if (race.air)
            for (auto &f : fingers)
                if (const Button b = at(kStunt, rr_hud::eStunt, true); f.seen && (f.role == kLook || f.role == kSteer || f.role == kDead) && std::hypot(f.now.x - b.x, f.now.y - b.y) < b.size * 0.5f)
                    { f.role = kStunt; f.kind = -1; }
        for (auto &f : fingers) // which side of the pad's middle
            if (f.role == kStunt && f.kind < 0)
            {
                f.kind = 0;
                const Button b = at(kStunt, rr_hud::eStunt, true); f.start = Vector2{b.x, b.y};
            }
        for (auto &f : fingers)
            if (f.role == kSkill1 || f.role == kSkill2)
            {
                const int held = g.held[f.role == kSkill2]; // it may run out or move to the other slot under the finger
                if (f.kind < 0) f.kind = held;
                if (f.kind != held) { f.role = kDead; continue; }
                const Aim way = aim(f);
                if (way == aBack) race.rearUntil = t + 0.5;
                if (f.seen) continue;
                if (way != aCancel)
                {
                    rr_touch::throwBack = way == aBack ? rr_touch::now() + 400 : 0; rr_touch::throwFront = way == aFront ? rr_touch::now() + 400 : 0;
                    race.pulse[f.role] = t + 0.12;
                }
                else race.rearUntil = 0;
                f.role = kDead;
            }
        for (const auto &f : fingers) // a short slide up on the gas keeps it pressed
            if (f.role == kGas && f.start.y - f.now.y > std::max(0.06f * H, std::abs(f.now.x - f.start.x))) race.gasLock = true;
        bool down[kRoles]{}; float lx = 0, ly = 0; const Finger *steer = nullptr, *stunt = nullptr;
        for (const auto &f : fingers)
            if (f.seen) { down[f.role] = true; if (f.role == kSteer) steer = &f; if (f.role == kStunt && race.air) stunt = &f; }

        const float padX2 = padSteer(padNow), padY2 = padDown[bUp] && padMap[bUp] == aNone ? -1.0f : padDown[bDown] && padMap[bDown] == aNone ? 1.0f : padNow[bLY];
        const bool padStunt = race.air && !stunt && padDoes(padNow, aStunt);
        {
            static bool was[aActions]{};
            for (int a = 1; a < aActions; ++a)
            {
                const bool on = padDoes(padNow, a), hit = on && !was[a]; was[a] = on;
                if (a == aGas && on) { down[kGas] = true; race.gasLock = race.parked = false; }
                if (a == aBrake && on) down[kBrake] = true;
                if (a == aDrift && on) down[kDrift] = true;
                if (a == aHorn && on) down[kHorn] = true;
                if (hit && a == aPause) race.pulse[kPause] = t + 0.12;
                if (hit && a == aReset) race.pulse[kReset] = t + 0.12;
                if (hit && a == aCamera) race.pulse[kCamera] = t + 0.12;
                if (hit && (a == aSkill1 || a == aSkill2))
                {
                    const uint8_t kind = g.held[a == aSkill2]; const bool back = aimed(kind) && (padNow[bLY] > 0.6f || padDoes(padNow, aRear)); // stick down, or looking back: behind
                    if (kind == 0xff) continue;
                    rr_touch::throwBack = back ? rr_touch::now() + 400 : 0; rr_touch::throwFront = back ? 0 : rr_touch::now() + 400;
                    race.pulse[a == aSkill1 ? kSkill1 : kSkill2] = t + 0.12;
                }
            }
        }
        if (down[kBrake]) { race.braked = true; if (std::abs(g.speed) < 1.0f) race.stopped = true; }
        else if (race.braked) { race.parked = race.parked || race.stopped; race.braked = race.stopped = false; }

        uint32_t mask = 0; const auto press = [&](int slot) { mask |= g.masks[slot]; };
        // On the arrows: how far from the middle between them. Anywhere else on the left: how far from where the thumb landed.
        if (steer)
        {
            const bool arrows = std::abs(steer->start.x - padX) < 0.27f * padS && std::abs(steer->start.y - padY) < 0.20f * padS;
// An arrow is a full turn, like the d-pad; the drag is analog.
            if (arrows) { const float d = (steer->now.x - padX) / padS; lx = std::abs(d) < 0.015f ? 0.0f : d < 0 ? -1.0f : 1.0f; }
            else lx = std::clamp((steer->now.x - steer->start.x) / (0.11f * padS), -1.0f, 1.0f);
        }
        else if (!padStunt) { lx = padX2; if (lx == 0) lx = gyro::steer(); }
        if (down[kBrake]) press(5);
        else if (!autoGas || race.parked ? down[kGas] || (race.gasLock && !down[kDrift]) : g.clock >= 3600) press(3);
        if (down[kDrift]) press(4);
        bool aiming = false, backward = false;
        for (const auto &f : fingers) if (f.role == kSkill1 || f.role == kSkill2) { aiming = true; backward = backward || aim(f) == aBack; }
        if (race.rear || padDoes(padNow, aRear) || backward || (!aiming && t < race.rearUntil)) press(9); // look back
        for (Role r : {kSkill1, kSkill2})
            if (t < race.pulse[r]) press(r == kSkill1 ? 7 : 8);
        if (t < race.pulse[kPause]) mask |= 0x800;
        if (t < race.pulse[kReset]) press(6);
        if (t < race.pulse[kCamera]) press(11);
        if (down[kHorn]) press(0);
        // Flip and roll together make the game turn the car across its path first; its own drivers do that only
        // when they will fly for 2.2 s (175AC0). On a shorter jump the car lands sideways, so there: the nearer of the two.
        if (race.air && g.airTime + g.airLeft > 2.2f && g.airLeft > 1.6f) race.both = true;
        else if (!stunt && !padStunt) race.both = false;
        int roll = 0, flip = 0;
        if (stunt || padStunt)
        {
            press(10);
            const float x = stunt ? stunt->now.x - stunt->start.x : padX2 * 0.1f * H, y = stunt ? stunt->now.y - stunt->start.y : padY2 * 0.1f * H;
            const float edge = race.both ? 0.42f : 1.0f;
            if (std::hypot(x, y) > 0.04f * H) // sideways rolls, up and down flip
            {
                if (std::abs(x) > edge * std::abs(y)) roll = x < 0 ? -1 : 1;
                if (std::abs(y) > edge * std::abs(x)) flip = y < 0 ? 1 : -1;
            }
        }
        rr_touch::stunt = stunt || padStunt ? 0x100u | uint32_t(roll + 1) << 4 | uint32_t(flip + 1) : 0u;
        publish(mask, lx, ly);

        float yaw = rr_touch::lookYaw, pitch = rr_touch::lookPitch;
        static bool stickLook = false;
        if (!down[kLook] && (padNow[bRX] != 0 || padNow[bRY] != 0))
        {
            const float k = 1 - std::exp(-9.0f * GetFrameTime()); stickLook = true;
            yaw += (padNow[bRX] * 2.8f * (invertX ? 1 : -1) - yaw) * k; pitch += (std::clamp(padNow[bRY] * 0.7f, -0.25f, 0.7f) - pitch) * k;
        }
        else if (stickLook) { const float keep = std::exp(-7.0f * GetFrameTime()); yaw *= keep; pitch *= keep; if (std::abs(yaw) + std::abs(pitch) < 0.01f || down[kLook]) stickLook = false; }
        else
        if (down[kLook])
        {
            for (auto &f : fingers)
                if (f.seen && f.role == kLook)
                {
                    yaw += (f.now.x - f.start.x) / H * 3.2f * (invertX ? 1 : -1); pitch = std::clamp(pitch + (f.now.y - f.start.y) / H * 1.6f, -0.25f, 0.9f);
                    f.start = f.now;
                }
            yaw = std::remainder(yaw, 6.2831853f);
        }
        else if (std::abs(g.speed) > 2.0f) { const float keep = std::exp(-5.0f * GetFrameTime()); yaw *= keep; pitch *= keep; }
        rr_touch::lookYaw = yaw; rr_touch::lookPitch = pitch;

        // ---- drawing
        fade = rr_hud::place[rr_hud::eEffects].a;
        for (int i = 0; i < g.works; ++i) // power-ups at work, newest to the left
        {
            const auto &at = rr_hud::place[rr_hud::eEffects]; const float size = rr_hud::kBase[rr_hud::eEffects].w * at.s * H, x = at.x * W - i * size * 1.1f;
            timer(x, at.y * H, size, g.work[i].left); show(skillPicture(g.work[i].kind), {}, x, at.y * H, size * 0.82f, 0, 255);
        }
        const float turn = stunt ? 0 : lx;
        fade = pad.a;
        const bool arrowsShown = !padMode && (!gyro::wanted || steer);
        if (arrowsShown) button(iLeft, padX - 0.115f * padS, padY, 0.20f * padS, std::max(0.0f, -turn), 0.56f);
        if (arrowsShown) button(iLeft, padX + 0.115f * padS, padY, 0.20f * padS, std::max(0.0f, turn), 0.56f, true);
        for (const auto &b : buttons)
        {
            if (!b.on || (padMode && b.role != kSkill1 && b.role != kSkill2)) continue; // a gamepad needs no buttons on the screen
            fade = rr_hud::place[b.e].a;
            const float lit = down[b.role] ? 1.0f : 0.0f;
            float x = b.x, y = b.y;
            switch (b.role)
            {
            case kDrift: button(iDrift, x, y, b.size, lit, 0.78f); break;
            case kStunt:
            {
                if (!race.air) break;
                const float age = float(t - race.airSince), grow = 1 - std::min(age / 0.16f, 1.0f), size = b.size * (1 - 0.45f * grow * grow);
                constexpr Color yellow{255, 212, 0, 255};
                icon(iDisc, x, y, size, Color{12, 14, 20, 120}); icon(iRing, x, y, size, yellow);
                if (!stunt) { const float beat = std::fmod(age, 0.6f) / 0.6f; icon(iRing, x, y, size * (1 + 0.16f * beat), Color{255, 212, 0, uint8_t(220 * (1 - beat))}); } // now!
                for (int i = 0; i < 8; ++i)
                {
                    static constexpr int sx[8] = {-1, -1, 0, 1, 1, 1, 0, -1}, sy[8] = {0, 1, 1, 1, 0, -1, -1, -1}; // from the left, clockwise; up = 1
                    const float a = (180 + 45 * i) * DEG2RAD, far = size * 0.39f; const bool on = roll == sx[i] && flip == sy[i];
                    if ((i & 1) && !race.both) continue;
                    if (i & 1) icon(iDisc, x + std::cos(a) * far, y + std::sin(a) * far, size * (on ? 0.085f : 0.045f), on ? yellow : Color{255, 255, 255, 170});
                    else turned(iLeft, x + std::cos(a) * far, y + std::sin(a) * far, size * (on ? 0.19f : 0.14f), 45.0f * i, on ? yellow : Color{255, 255, 255, 230});
                }
                float kx = x, ky = y;
                if (stunt) { const float dx = stunt->now.x - stunt->start.x, dy = stunt->now.y - stunt->start.y, l = std::max(1.0f, std::hypot(dx, dy) / (size * 0.22f)); kx += dx / l; ky += dy / l; }
                button(iStunt, kx, ky, size * 0.40f, lit, 0.74f); break;
            }
            case kBrake: button(iBrake, x, y, b.size, lit, 0.76f); break;
            case kGas:
                button(race.gasLock && !down[kGas] ? iUnlock : iGas, x, y, b.size, race.gasLock ? (down[kDrift] || down[kBrake] ? 0.35f : 1.0f) : lit, race.gasLock && !down[kGas] ? 0.50f : 0.62f);
                if (down[kGas]) button(iLock, x, y - b.size * 0.68f, b.size * 0.34f, race.gasLock, 0.62f);
                break;
            case kSkill1: case kSkill2:
            {
                const int slot = b.role == kSkill2; const float r = b.size * 0.5f;
                timer(x, y, b.size, g.left[slot]);
                for (const auto &f : fingers) if (f.seen && f.role == b.role) y += std::clamp(f.now.y - f.start.y, 0.0f, 0.06f * H);
                show(skillPicture(g.held[slot]), {}, x, y, b.size * 0.84f, 0, 255);
                const float w = b.size * 0.10f, below = b.y + r + b.size * 0.07f; // slide down = throw it behind
                if (aimed(g.held[slot]) && !padMode) DrawTriangle(Vector2{x - w, below}, Vector2{x, below + w}, Vector2{x + w, below}, dim(Color{255, 255, 255, 210}));
                break;
            }
            case kRear: button(iRear, x, y, b.size, race.rear, 0.74f); break;
            case kReset: button(iReset, x, y, b.size, lit, 0.72f); break;
            case kCamera: button(iCamera, x, y, b.size, lit, 0.60f); break;
            case kHorn: button(iHorn, x, y, b.size, lit, 0.62f); break;
            case kPause: button(iPause, x, y, b.size, lit, 0.60f); break;
            default: break;
            }
        }
        fade = 1;
        for (const auto &f : fingers) // where the held power-up can go
            for (const auto &b : buttons)
            {
                if (b.role != f.role || (f.role != kSkill1 && f.role != kSkill2)) continue;
                const Aim way = aim(f);
                if (t - f.since < 0.15 && way == aFront) continue;
                const float size = b.size * 0.80f, far = b.size * 1.05f, cx = b.x - far;
                if (aimed(f.kind))
                {
                    icon(iDisc, b.x, std::max(size * 0.5f, b.y - far), size, Color{12, 14, 20, 200}); icon(iDisc, b.x, b.y + far, size, Color{12, 14, 20, 200});
                    button(iGas, b.x, std::max(size * 0.5f, b.y - far), size, way == aFront, 0.56f);
                    button(iRear, b.x, b.y + far, size, way == aBack, 0.70f);
                }
                icon(iDisc, cx, b.y, size, way == aCancel ? Color{225, 45, 35, 255} : Color{12, 14, 20, 170});
                icon(iRing, cx, b.y, size, Color{255, 255, 255, 220});
                const float k = size * 0.17f;
                DrawLineEx(Vector2{cx - k, b.y - k}, Vector2{cx + k, b.y + k}, size * 0.08f, WHITE);
                DrawLineEx(Vector2{cx - k, b.y + k}, Vector2{cx + k, b.y - k}, size * 0.08f, WHITE);
            }
        drop();
    }

    // Outside a race. Menu rows, questions and the pause list are tapped directly; every other screen:
    // tap = confirm, drag = d-pad. The picture in the corner (triangle, from the disc) = back.
    static Rectangle screen{}, whole{};
    static Vector2 toGame(Vector2 p) { return {(p.x - screen.x) / screen.width * 512, (p.y - screen.y) / screen.height * 448}; }
    static void ask(uint32_t kind, uint32_t row, uint32_t mask) { rr_touch::menu.request = kind << 24 | row << 16 | mask; }
    struct Entry { float x, y; bool on; };
    static Entry entry(uint32_t list, uint32_t i, uint32_t fe)
    {
        const uint32_t at = list + i * 0x20;
        return {float(peek<int16_t>(at + 4) - peek<int16_t>(fe + 10)), float(peek<int16_t>(at + 6)), true};
    }
    static int rowAt(Vector2 g, uint32_t fe)
    {
        const auto &m = rr_touch::menu; int best = -1; float reach = 21;
        for (uint32_t i = 0; i < m.count; ++i)
        {
            const auto e = entry(m.list, i, fe);
            if (g.x < e.x - 40 || g.x > e.x + 340) continue;
            if (const float d = std::abs(g.y - (e.y + 13)); d < reach) { reach = d; best = int(i); }
        }
        return best;
    }
    static bool frontSettings = false;
    static void gear(float x, float y, float size)
    {
        icon(iDisc, x, y, size, Color{12, 14, 20, 120}); icon(iRing, x, y, size, Color{255, 255, 255, 190});
        const float r = size * 0.20f; const Color c{255, 255, 255, 235};
        for (int i = 0; i < 8; ++i) DrawRectanglePro(Rectangle{x, y, r * 0.5f, r * 0.6f}, Vector2{r * 0.25f, r * 1.4f}, i * 45.0f, c);
        DrawRing(Vector2{x, y}, r * 0.5f, r * 1.05f, 0, 360, 40, c);
    }
    static void menuControls(bool paused)
    {
        auto &m = rr_touch::menu; const double t = GetTime();
        const uint32_t fe = peek<uint32_t>(0x1f28fc); const uint16_t id = fe ? peek<uint16_t>(fe) : 0;
        const bool popup = fe && rr_touch::fresh(m.popupTime), list = fe && !popup && rr_touch::fresh(m.listTime), pause = paused && rr_touch::fresh(m.pauseTime);
        static double until = 0; static uint32_t held = 0;
        const float bx = 0.13f * H, by = H - 0.15f * H;
        track([&](Vector2 p) {
            if (list && std::hypot(p.x - (W - bx), p.y - by) < 0.12f * H) { frontSettings = true; return kPause; }
            if (std::hypot(p.x - bx, p.y - by) < 0.12f * H) { held = 0x10; until = t + 0.1; return kPause; }
            if (list && id == 500)
            {
                const Vector2 g = toGame(p); const int row = rowAt(g, fe);
                if (row >= 0 && row < 4 && g.x > entry(m.list, row, fe).x + 0xc8) return kSkill1; // a volume slider
            }
            return kNone;
        });
        m.slider = -1;
        for (auto &f : fingers)
        {
            if (f.role == kSkill1)
            {
                const int row = rowAt(toGame(f.start), fe);
                if (f.seen && list && row >= 0)
                    m.slider = row << 8 | int(std::clamp((toGame(f.now).x - entry(m.list, row, fe).x - 0xde - 8) / 65.0f, 0.0f, 1.0f) * 127);
                continue;
            }
            if (f.role != kNone) continue;
            const float dx = f.now.x - f.start.x, dy = f.now.y - f.start.y;
            if (std::hypot(dx, dy) > 0.07f * H && t > until + 0.06)
            {
                held = std::abs(dx) > std::abs(dy) ? (dx < 0 ? 0x2000 : 0x8000) : (dy < 0 ? 0x4000 : 0x1000); // the content follows the finger
                until = t + 0.07; f.start = f.now; f.since = -1;
            }
            if (f.seen || f.since < 0 || t - f.since > 0.7) continue;
            const Vector2 g = toGame(f.now); // a tap
            if (pause)
            {
                const int row = int(std::floor((g.y - 182) / 18)), selected = peek<uint8_t>(0x1f2143), page = peek<uint8_t>(0x1f2144);
                if (row < 0 || row >= int(m.pauseRows) || g.x < 130 || g.x > 382) continue;
                const bool asking = page == 0 && row == selected && peek<int8_t>(0x1f2142) > 0, value = page == 1 ? row < 6 : row == 2;
                if (value) ask(3, row, g.x > 256 ? 0x2000 : 0x8000);
                else ask(3, row | (asking ? (g.x > 300 ? 2 : 1) << 4 : 0), 0x40);
            }
            else if (popup)
            {
                const uint32_t p = m.popup; const float cx = float(p & 0xfff) + 102, bottom = float(p >> 16 & 0xfff) + 126;
                if (!(p >> 31)) ask(2, 1, 0x40);
                else if (std::abs(g.y - (bottom - 42)) < 30 && std::abs(g.x - cx) < 90) ask(2, g.x < cx, 0x40);
            }
            else if (list)
            {
                const int row = rowAt(g, fe);
                if (row < 0) continue;
                const auto e = entry(m.list, row, fe);
                const bool value = m.values >> row & 1;
                ask(1, row, value && g.x > e.x + 0x80 ? (g.x < e.x + 0xb8 ? 0x8000 : 0x2000) : 0x40);
            }
            else { held = fe ? 0x40 : 0x840; until = t + 0.1; }
        }
        publish((t < until ? held : 0) | padNative());
        if (frontSettings) { fingers.clear(); m.slider = -1; held = 0; until = 0; publish(0); return; }
        if (paused) button(iBack, bx, by, 0.15f * H, t < until && held == 0x10, 0.62f);
        drop();
    }

    // ---- layout editor: opened from the pause menu. Drag = move, two fingers or - / + = size.
    static std::string layoutFile() { return rr_path::file("layout.cfg"); }
    static void loadLayout()
    {
        FILE *f = std::fopen(layoutFile().c_str(), "r");
        if (!f) return;
        char row[128]; int version = 1;
        while (std::fgets(row, sizeof(row), f))
        {
            int e; float x, y, s, a = 1;
            if (std::sscanf(row, "version=%d", &e) == 1) version = e;
            else if (std::sscanf(row, "auto_gas=%d", &e) == 1) autoGas = e != 0;
            else if (std::sscanf(row, "invert_camera=%d", &e) == 1) invertX = e != 0;
            else if (std::sscanf(row, "%d %f %f %f %f", &e, &x, &y, &s, &a) >= 4 && e >= 0 && e < rr_hud::eCount && x >= 0 && x <= 1 && y >= 0 && y <= 1 && s >= 0.4f && s <= 2.5f && !(version < 2 && (e == rr_hud::eGauge || e == rr_hud::eDrift)) && !(version < 4 && e == rr_hud::eStunt)) // version 1 had no gas button
                { rr_hud::place[e].x = x; rr_hud::place[e].y = y; rr_hud::place[e].s = s; rr_hud::place[e].a = std::clamp(a, 0.1f, 1.0f); }
        }
        std::fclose(f);
    }
    static void saveLayout()
    {
        FILE *f = std::fopen(layoutFile().c_str(), "w");
        if (!f) return;
        std::fprintf(f, "version=4\nauto_gas=%d\ninvert_camera=%d\n", int(autoGas), int(invertX));
        for (int e = 0; e < rr_hud::eCount; ++e) std::fprintf(f, "%d %.4f %.4f %.3f %.2f\n", e, rr_hud::place[e].x.load(), rr_hud::place[e].y.load(), rr_hud::place[e].s.load(), rr_hud::place[e].a.load());
        std::fclose(f);
    }
    static bool editing = false;
    // The layout editor, over the pause screen: everything is dragged and pinched in place; a bar at the top, which folds away, has the rest.
    static bool editPress(Rectangle r, bool pressed, Vector2 p) { return pressed && CheckCollisionPointRec(p, r); }
    static void editSlider(const char *label, float x0, float x1, float y, float low, float high, float value, bool on)
    {
        const uint8_t a = on ? 255 : 80; const float k = std::clamp((value - low) / (high - low), 0.0f, 1.0f), r = 0.022f * H, x = x0 + (x1 - x0) * k;
        char text[32]; std::snprintf(text, sizeof text, on ? "%d%%" : "-", int(value * 100 + 0.5f));
        word(label, x0, y - 0.044f * H, 0.034f * H, Color{235, 235, 235, a}, false);
        word(text, x1 - wordWidth(text, 0.034f * H), y - 0.044f * H, 0.034f * H, Color{255, 212, 0, a}, false);
        DrawRectangleRounded(Rectangle{x0, y - 0.006f * H, x1 - x0, 0.012f * H}, 1, 6, Color{255, 255, 255, uint8_t(a / 4)});
        if (!on) return;
        DrawRectangleRounded(Rectangle{x0, y - 0.006f * H, std::max(x - x0, 0.012f * H), 0.012f * H}, 1, 6, Color{255, 212, 0, 255});
        icon(iDisc, x, y, r * 2.1f, WHITE);
    }
    static void editor()
    {
        using namespace rr_hud;
        enum Grab { gNone, gPiece, gSize, gFade };
        static int chosen = -1; static bool down = true, open = true; static Vector2 last{}; static float spread = 0; static Grab grab = gNone;
        const int count = GetTouchPointCount(); const Vector2 p = GetTouchPosition(0);
        const bool pressed = count > 0 && !down;
        publish(0); fade = 1;
        const auto left0 = [](int e) { return e <= eMap ? whole.x : 0.0f; };
        const auto span = [](int e) { return e <= eMap ? whole.width : W; };
        DrawRectangle(0, 0, int(W), int(H), Color{0, 0, 0, 150});
        const float wide = 1.36f * H, left = (W - wide) / 2, right = left + wide;
        const Rectangle bar{left, 0, wide, 0.295f * H}, tab{W / 2 - 0.20f * H, 0, 0.40f * H, 0.085f * H};
        const float inner = 0.04f * H, rowY = 0.165f * H, half = (wide - inner * 3) / 2;
        const float size0 = left + inner, size1 = size0 + half, fade0 = size1 + inner, fade1 = fade0 + half;
        if (pressed)
        {
            grab = gNone;
            const bool onBar = CheckCollisionPointRec(p, open ? bar : tab);
            if (!open && onBar) { open = true; down = true; last = p; return; }
            if (onBar && std::abs(p.y - rowY) < 0.05f * H)
                grab = p.x < (size1 + fade0) / 2 ? (chosen >= 0 ? gSize : gNone) : gFade;
            else if (!onBar)
            {
                float best = 1.15f;
                chosen = -1;
                for (int e = 0; e < eCount; ++e)
                {
                    const float d = std::max(std::abs(p.x - left0(e) - place[e].x * span(e)) / (kBase[e].w * place[e].s * H / 2), std::abs(p.y - place[e].y * H) / (kBase[e].h * place[e].s * H / 2));
                    if (d < best) { best = d; chosen = e; grab = gPiece; }
                }
            }
        }
        if (!count) { grab = gNone; spread = 0; }
        if (grab == gSize) place[chosen].s = 0.5f + 1.5f * std::clamp((p.x - size0) / (size1 - size0), 0.0f, 1.0f);
        if (grab == gFade)
        {
            const float a = 0.1f + 0.9f * std::clamp((p.x - fade0) / (fade1 - fade0), 0.0f, 1.0f);
            for (int e = 0; e < eCount; ++e) if (chosen < 0 || chosen == e) place[e].a = a;
        }
        if (grab == gPiece && count == 1 && down && spread == 0)
        {
            place[chosen].x = std::clamp(place[chosen].x + (p.x - last.x) / span(chosen), 0.02f, 0.98f);
            place[chosen].y = std::clamp(place[chosen].y + (p.y - last.y) / H, 0.03f, 0.97f);
        }
        if (grab == gPiece && count >= 2)
        {
            const Vector2 q = GetTouchPosition(1); const float d = std::hypot(p.x - q.x, p.y - q.y);
            if (spread > 0) place[chosen].s = std::clamp(place[chosen].s * d / spread, 0.5f, 2.0f);
            spread = d;
        }

        for (int e = 0; e < eCount; ++e)
        {
            const float w = kBase[e].w * place[e].s * H, h = kBase[e].h * place[e].s * H, cx = left0(e) + place[e].x * span(e), cy = place[e].y * H;
            const Color c = e == chosen ? Color{255, 212, 0, 255} : Color{255, 255, 255, 190};
            static constexpr int pictures[eCount] = {-1, -1, -1, -1, -1, -1, iLeft, iDrift, iBrake, iStunt, -1, -1, iPause, iGas, iRear, -1, iReset, iCamera, iHorn};
            fade = place[e].a;
            if (e == eSteer) { const float k = place[e].s * H; button(iLeft, cx - 0.115f * k, cy, 0.20f * k, 0, 0.56f); button(iLeft, cx + 0.115f * k, cy, 0.20f * k, 0, 0.56f, true); }
            else if (pictures[e] >= 0) button(Icon(pictures[e]), cx, cy, w, 0);
            else if (e == eSkill1 || e == eSkill2 || e == eEffects) show(find(e == eSkill1 ? 70 : 68), {}, cx, cy, w, 0, 255);
            fade = 1;
            DrawRectangleLinesEx(Rectangle{cx - w / 2, cy - h / 2, w, h}, e == chosen ? 5 : 2, c);
        }

        const auto arrow = [&](float x, float y, bool up) {
            const float k = 0.018f * H;
            if (up) DrawTriangle(Vector2{x - k, y + k * 0.6f}, Vector2{x + k, y + k * 0.6f}, Vector2{x, y - k * 0.7f}, WHITE);
            else DrawTriangle(Vector2{x - k, y - k * 0.6f}, Vector2{x, y + k * 0.7f}, Vector2{x + k, y - k * 0.6f}, WHITE);
        };
        if (grab == gPiece) {} // nothing in the way while a piece moves
        else if (!open)
        {
            DrawRectangleRounded(tab, 0.45f, 8, Color{16, 18, 24, 240}); DrawRectangleRoundedLinesEx(tab, 0.45f, 8, 2, Color{255, 255, 255, 90});
            word("Edit layout", W / 2 - 0.02f * H, 0.042f * H, 0.038f * H, WHITE); arrow(W / 2 + 0.145f * H, 0.042f * H, false);
        }
        else
        {
            DrawRectangleRounded(bar, 0.12f, 8, Color{16, 18, 24, 250}); DrawRectangleRoundedLinesEx(bar, 0.12f, 8, 2, Color{255, 255, 255, 90});
            word(chosen < 0 ? "All" : kBase[chosen].name, left + inner, 0.055f * H, 0.048f * H, Color{255, 212, 0, 255}, false);
            if (chosen < 0) word("tap a piece to choose it", left + inner + 0.11f * H, 0.057f * H, 0.032f * H, Color{200, 200, 200, 255}, false);
            editSlider("Size", size0, size1, rowY, 0.5f, 2.0f, chosen < 0 ? 1.0f : place[chosen].s.load(), chosen >= 0);
            float all = 0; for (int e = 0; e < eCount; ++e) all += place[e].a / eCount;
            editSlider("Opacity", fade0, fade1, rowY, 0.1f, 1.0f, chosen < 0 ? all : place[chosen].a.load(), true);
            const auto key = [&](const char *label, float x, float y, float w, bool lit, bool on = true) {
                const Rectangle r{x, y - 0.033f * H, w, 0.066f * H};
                DrawRectangleRounded(r, 0.4f, 6, lit ? Color{255, 212, 0, 255} : Color{52, 56, 66, 255});
                word(label, x + w / 2, y, 0.034f * H, lit ? Color{16, 16, 16, 255} : Color{255, 255, 255, uint8_t(on ? 255 : 80)});
                return on && editPress(r, pressed, p);
            };
            const float y = 0.245f * H, gap = 0.02f * H;
            if (key("Reset this", left + inner, y, 0.26f * H, false, chosen >= 0)) reset(chosen);
            if (key("Reset all", left + inner + 0.26f * H + gap, y, 0.26f * H, false)) for (int e = 0; e < eCount; ++e) reset(e);
            if (key(invertX ? "Camera: inverted" : "Camera: normal", left + inner + 0.52f * H + gap * 2, y, 0.42f * H, false)) invertX = !invertX;
            if (key("Gamepad", right - inner - 0.15f * H - gap - 0.24f * H, 0.051f * H, 0.24f * H, false)) { saveLayout(); editing = false; padPage = true; chosen = -1; down = true; return; }
            if (padBack() || key("Done", right - inner - 0.24f * H, y, 0.24f * H, true)) { saveLayout(); editing = false; chosen = -1; down = true; return; }
            const Rectangle fold{right - inner - 0.15f * H, 0.015f * H, 0.15f * H, 0.072f * H};
            DrawRectangleRounded(fold, 0.4f, 6, Color{52, 56, 66, 255}); arrow(fold.x + fold.width / 2, fold.y + fold.height / 2, true);
            if (editPress(fold, pressed, p)) open = false;
        }
        down = count > 0; last = p;
    }

#include "android_pause.inl"
#include "android_loading.inl"
#include "android_front.inl"
#include "android_padpage.inl"
#include "android_report.inl"
    static void draw(uint8_t *memory, Rectangle picture)
    {
        static const bool off = [] { const char *v = std::getenv("PS2_TOUCH"); return v && *v == '0'; }();
        if (off) return;
        ram = memory; screen = whole = picture;
        if (const float w = picture.height * 4 / 3; w < picture.width - 1 && rr_gfx::get(rr_gfx::gScreen) != 4) { screen.x += (picture.width - w) / 2; screen.width = w; } // the flat menus sit in the middle
        W = float(GetScreenWidth()); H = float(GetScreenHeight());
        prepare();
        if (static bool once = false; !once) { once = true; loadLayout(); findMenuPictures(); startSaves(); }
        static int lastMode = -1;
        const Game g = look();
        saveTick(g);
        padTick(g); focusMove(); reportTick(g);
        if (frontPage != fpNone || reportPage || padPage || frontSettings || GetTouchPointCount() > 0 || padUsed) rr_touch::busy = rr_touch::now();
        const int mode = g.racing ? g.paused ? 2 : 1 : 0;
        if (mode != lastMode)
        {
            // Fingers already down must be lifted before they count in the new screen.
            for (auto &f : fingers) f.role = kDead;
            publish(0); rr_touch::menu.request = 0;
            if (mode == 1 && g.clock < 3700) race = {};
            if (mode == 0) rr_touch::lookYaw = rr_touch::lookPitch = 0;
            lastMode = mode;
        }
        if (mode == 1 || (mode == 0 && !peek<uint32_t>(0x1f28fc))) padPage = padWizard = false;
        if (mode != 0) frontSettings = false;
        if (mode != 2 && !frontSettings) { editing = false; pausePage = pMain; }
        if (g.racing || rr_touch::fresh(rr_touch::menu.listTime)) rr_lang::loading = 0;
        if (static int shown = -1; shown != rr_gfx::get(rr_gfx::gCounter)) android_overlay::mode = shown = rr_gfx::get(rr_gfx::gCounter);
        if (mode != 1) rr_touch::stunt = 0;
        autoGraphics();
        gyro::tick(mode == 1 && rr_gfx::get(rr_gfx::gGyro));
        if (reportPage && (mode != 1 || GetTime() - reportSince > 1.5)) reportScreen();
        else if (mode == 1) raceControls(g);
        else if (editing) editor();
        else if (padPage) padScreen();
        else if (mode == 2) { broad = 1.16f; pauseMenu(); broad = 1; } // the game's pixels are wider than high
        else if (frontSettings) { broad = 1.16f; pauseMenu(true); broad = 1; }
        else if (introMenu() || reportQuestion() || frontMenu() || resultMenu()) {}
        else
        {
            broad = 1.10f; loadingWords(); broad = 1;
            if (rr_touch::front != 1) rr_touch::front = 0;
            menuControls(false);
        }
        if (mode) rr_touch::front = 0;
        focusDone(); reportButton(g); watermark();
        if (static double next = 0; mode == 1 && std::getenv("PS2_TOUCH_LOG") && GetTime() > next)
        {
            next = GetTime() + 0.25;
            RUNTIME_LOG("[touch] masks=" << std::hex << g.masks[0] << "," << g.masks[6] << "," << g.masks[11] << std::dec << " view=" << peek<uint32_t>(0x1f1c6c) << " speed=" << g.speed << " clock=" << g.clock << " air=" << race.air << " wheels=" << g.wheels << " time=" << g.airTime << " left=" << g.airLeft << " height=" << g.height << " stunt=" << rr_touch::stunt.load() << " parked=" << race.parked << " fingers=" << fingers.size() << " heading=" << [] { const uint32_t o = peek<uint32_t>(0x1f1ca8); return o >= 0x100000 && o < 0x1fff000 ? std::atan2(peek<float>(o + 0x20), peek<float>(o + 0x28)) : 0.0f; }() << " state=" << std::hex << rr_touch::state.load() << std::dec << std::endl);
        }
    }
}
#endif
