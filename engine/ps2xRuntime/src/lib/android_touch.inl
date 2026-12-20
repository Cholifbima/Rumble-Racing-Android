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
#include <random>
#include <vector>
#include <jni.h>
#include <android/sensor.h>
#include <sys/system_properties.h>
#include <cstdarg>
#include <deque>
#include <GLES2/gl2.h>
#include "android_native_app_glue.h"
#include "rr_pack_make.h" // LZMA, for the GS capture of a Visual report
extern "C" struct android_app *GetAndroidApp(void);
extern ALooper *gRumbleUiLooper; // main.cpp
#include <fcntl.h>
#include <dlfcn.h>
#include <pthread.h>
#include <csignal>
#include <ucontext.h>
#include <sys/syscall.h>
#include <chrono>
#include <filesystem>
#include <functional>
#include <mutex>
#include <condition_variable>
#include <optional>
#include <set>
#include <thread>
#include <atomic>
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
    static std::vector<uint8_t> findResource(const char *tag, uint32_t index, const std::string &file = discFile(), size_t limit = 8u << 20)
    {
        const auto d = readFile(file.c_str(), limit);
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
        auto f = readFile((menuDir() + "font.sfn").c_str(), 1u << 18);
        if (f.size() < 64) f = findResource(" nfs", 3, rr_path::file("disc/DATA/FEND/FE2.TRK"), 4u << 20); // the same font, from the disc itself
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
    enum Icon { iDrift, iBrake, iStunt, iGas, iPause, iLeft, iBack, iDisc, iRing, iRear, iLock, iUnlock, iReset, iCamera, iHorn, iAuto };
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
        // Pressed: it glows (a tester's wish, like racing games' HUDs) instead of filling yellow.
        const float l = std::clamp(lit, 0.0f, 1.0f); const uint8_t k = uint8_t(255 * l);
        if (l > 0)
        {
            BeginBlendMode(BLEND_ADDITIVE);
            DrawCircleGradient(int(cx), int(cy), size * 0.66f, dim(Color{90, 170, 255, uint8_t(170 * l)}), Color{0, 0, 0, 0});
            EndBlendMode();
        }
        icon(iDisc, cx, cy, size, Color{12, 14, 20, uint8_t(120 + 50 * l)});
        icon(iRing, cx, cy, size, l > 0 ? Color{uint8_t(255 - 55 * l), 235, 255, uint8_t(190 + 65 * l)} : Color{255, 255, 255, 190});
        icon(i, cx, cy, size * part, Color{255, 255, 255, uint8_t(235 + 20 * l)}, mirror);
        if (l > 0)
        {
            BeginBlendMode(BLEND_ADDITIVE);
            icon(iRing, cx, cy, size * 1.05f, Color{80, 160, 255, k}); icon(i, cx, cy, size * part * 1.04f, Color{90, 170, 255, uint8_t(150 * l)}, mirror);
            EndBlendMode();
        }
    }

    // ---- what the game is doing ---------------------------------------------
    struct Game { bool racing = false, paused = false; uint32_t clock = 0; uint8_t held[2]{0xff, 0xff}; float left[2]{}; struct { uint8_t kind; float left; int count; } work[4]{}; int works = 0; float speed = 0, airTime = 0, height = 0, airLeft = 0; bool wheels = true; uint32_t masks[13]{}; };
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
        g.paused = g.racing && (rr_touch::pausedOnline || peek<int8_t>(0x1f2145) >= 0);
        if (g.racing) { g.held[0] = peek<uint8_t>(car + 0x134); g.held[1] = peek<uint8_t>(car + 0x135); g.speed = peek<float>(car + 0xd8); }
        if (const uint32_t body = g.racing ? peek<uint32_t>(car + 0xec) : 0; body >= 0x100000 && body < 0x1fff000) // wheels touching, seconds without any, height
            { g.wheels = peek<uint8_t>(body + 0x6b0) != 0; g.airTime = peek<float>(body + 0x8ec); g.height = peek<float>(body + 0xa0c);
              const float up = peek<float>(peek<uint32_t>(body + 0xc) + 0x64), pull = 4.0230584f; g.airLeft = (up + std::sqrt(std::max(0.0f, up * up + 2 * pull * g.height))) / pull; } // gravity as in 145E40
        for (int i = 0; g.racing && i < 2; ++i)
            if (g.held[i] <= 11) g.left[i] = std::clamp(float(peek<int32_t>(car + 0x124 + i * 4)) / float(std::max(1, peek<int32_t>(0x1eb7e4 + g.held[i] * 12))), 0.0f, 1.0f);
        for (int i = 0; g.racing && i < std::min<int>(peek<uint8_t>(car + 0x136), 4); ++i)
            if (const uint8_t kind = peek<uint8_t>(car + 0x138 + i * 8); kind <= 11)
            {
                // More than one whole time left: the same power-up stacked (a stunt can give 2 boosts). Shown as 2x, 3x beside the
                // icon (the PS2 writes the number), the ring timing the one at work.
                const float whole = float(peek<int32_t>(car + 0x13c + i * 8)) / float(std::max(1, peek<int32_t>(0x1eb7e0 + kind * 12)));
                const int count = std::max(1, int(std::ceil(whole - 0.1f))); // a stunt adds part of one (seen: 1.4, 1.7, 2.0, 2.2); 1.08 is still one
                g.work[g.works++] = {kind, std::clamp(whole - float(count - 1), 0.0f, 1.0f), count};
            }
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
    enum Role { kNone, kDead, kSteer, kDrift, kBrake, kStunt, kGas, kSkill1, kSkill2, kPause, kRear, kLook, kReset, kCamera, kHorn, kAuto, kNitro, kKept, kPanel, kRoles }; // kNitro: the cheat Nitro button (pause > Cheats); kPanel: drags the full FPS panel
    struct Finger { int id; Role role; Vector2 start, now; double since; bool seen; int kind = -1; };
    static std::vector<Finger> fingers;
    static float H = 1080, W = 2400;
    struct Button { Role role; float x, y, size; bool on; int e; };

    struct Race { bool parked = false, stopped = false, braked = false, rear = false, gasLock = false, air = false; double airSince = 0, rearUntil = 0, rearAt = -10, lastGas = -10, pulse[kRoles]{}; } race;
    // The whole view turned back, not the small mirror: the game's own choice (Settings > Rear View), 228880: 0 mirror, 1 look back.
    static bool lookingBack() { return race.rear && peek<uint8_t>(0x228880) == 1; }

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
        static int tier = -1; static std::string gpu; static long memory = 0;
        if (tier < 0)
        {
            const char *r = reinterpret_cast<const char *>(glGetString(GL_RENDERER)); gpu = r ? r : "";
            memory = long(sysconf(_SC_PHYS_PAGES) / 256); tier = phoneTier(gpu, memory); rr_gfx::tier = tier;
        }
        if (!rr_gfx::fresh.exchange(false)) return;
        if (tier <= 0) rr_gfx::value[rr_gfx::gFps] = 1; // the weakest (a PowerVR GE8320 with 3 GB) start at 30 FPS: half the GPU work and memory
        rr_gfx::choose(tier);
        RUNTIME_LOG("[gfx] first start: " << gpu << ", " << memory << " MB -> tier " << tier << std::endl);
    }
    // Auto resolution (option, on by default): testers' slow phones (Adreno 610 #140/#149, Mali-G72 #114) ran 2048x1344 and
    // waited for the GPU in most frames (CPU done early). Over a race (mode 1, pauses left out) the frames paced and the frames
    // that waited for the GPU are counted; back in the menus, a race of 20 s or more with 30% or more frames waiting and under
    // 95% of the frame rate asked lowers the resolution one step (not under 1024x896), never during a race (the targets are
    // remade at a new size) and never up. PS2_AUTO_RES_TEST=1: decides after 5 s of race, whatever the counts (a test).
    static std::string autoNote; static double autoNoteAt = -10;
    static void autoResolution(int mode)
    {
        using namespace rr_gfx;
        static uint64_t lastFrames = 0, lastWaits = 0, frames = 0, waits = 0; static double lastTime = 0, raced = 0;
        static const bool test = [] { const char *e = std::getenv("PS2_AUTO_RES_TEST"); return e && *e == '1'; }();
        const uint64_t f = rr_touch::gpuFrames.load(std::memory_order_relaxed), w = rr_touch::gpuWaits.load(std::memory_order_relaxed); const double t = GetTime();
        if (mode == 1 && t - lastTime < 0.5) { frames += f - lastFrames; waits += w - lastWaits; raced += t - lastTime; }
        lastFrames = f; lastWaits = w; lastTime = t;
        if (mode != 0 || raced < (test ? 5 : 20)) { if (mode == 0) frames = waits = 0, raced = 0; return; }
        static constexpr int kTarget[5] = {60, 30, 90, 120, 45};
        const double fps = frames / raced, share = frames ? double(waits) / frames : 0; const int target = kTarget[get(gFps)], res = get(gRes);
        const bool slow = test || (share >= 0.30 && fps < target * 0.95);
        RUNTIME_LOG("[gfx] auto resolution: race " << int(raced) << " s, " << int(share * 100) << "% frames waited for the GPU, " << int(fps) << " of " << target << " fps"
                    << (slow && get(gAutoRes) && res > 1 ? ", lowered" : ", kept") << " (res " << res << (test ? ", test" : "") << ")" << std::endl);
        // Slow without waiting for the GPU: the CPU cannot make the world in time, and a lower resolution does not help (#288,
        // Mali-G52 MC2: 28 of 60 fps with 3% of the frames waiting, world detail Original by hand; the same chip runs 57-59 on
        // Low and Medium). So the world detail goes down: to Low when far too slow, else one step.
        const int detail = get(gDetail); const double want = std::min(target, 60);
        const bool cpu = get(gAutoRes) && detail > 0 && (test ? res <= 1 : share < 0.30 && fps < want * 0.85);
        frames = waits = 0; raced = 0;
        if (cpu)
        {
            const int to = fps < want * 0.6 ? 0 : std::min(1, detail - 1); value[gDetail] = to; save();
            const std::string name = rr_lang::tr(kOption[gDetail].names[to]);
            RUNTIME_LOG("[gfx] the CPU was too slow: world detail " << detail << " -> " << to << std::endl);
            autoNote = (rr_lang::indonesian() ? "Detail dunia diturunkan ke " : "World detail lowered to ") + name + (rr_lang::indonesian() ? " supaya lancar. Bisa diubah di Pengaturan." : " for smoother play. Change it in Settings.");
            autoNoteAt = t; return;
        }
        if (!slow || !get(gAutoRes) || res <= 1) return;
        value[gRes] = res - 1; save();
        autoNote = std::string(rr_lang::indonesian() ? "Resolusi diturunkan ke " : "Resolution lowered to ") + kOption[gRes].names[res - 1] + (rr_lang::indonesian() ? " supaya lancar. Bisa diubah di Pengaturan." : " for smoother play. Change it in Settings.");
        autoNoteAt = t;
    }
    // Auto steer (option): the car follows the game's own racing line, the path its drivers use (from an AI driver's brain,
    // car+158, path at +10: nodes of 32 bytes, x y z at +4, the next node in the low half of +14, the count in the high half
    // of the first word; seen on the phone, True Grits: 425 nodes). It aims a little way ahead along the line; stunts,
    // power-ups and the brake stay the player's, and a steering hand takes over until it has been still for 1.5 s.
    struct AutoSteer { uint32_t path = 0, node = ~0u; float x = 0, z = 0, speed = 0; double handsOn = -10; bool engaged = true; }; // engaged: the HUD button's on/off
    static AutoSteer autoSteer;
    static bool autoSteerAim(float &out, double t)
    {
        auto &s = autoSteer;
        const auto inRam = [](uint32_t a) { return a >= 0x100000 && a < 0x1fff000; };
        const uint32_t me = peek<uint32_t>(0x1f22a0), ai = peek<uint32_t>(0x1f2868);
        if (!inRam(me) || !inRam(ai)) return false;
        const uint32_t brain = peek<uint32_t>(ai + 0x158); if (!inRam(brain)) return false;
        const uint32_t path = peek<uint32_t>(brain + 0x10); if (!inRam(path)) return false;
        const uint32_t count = peek<uint32_t>(path) >> 16; if (count < 8 || count > 4000) return false;
        const auto nx = [&](uint32_t i) { return peek<float>(path + i * 32 + 4); };
        const auto nz = [&](uint32_t i) { return peek<float>(path + i * 32 + 12); };
        const auto next = [&](uint32_t i) { const uint32_t n = peek<uint16_t>(path + i * 32 + 0x14); return n < count ? n : (i + 1) % count; };
        const float x = peek<float>(me + 0x40), z = peek<float>(me + 0x48);
        const auto far = [&](uint32_t i) { const float dx = nx(i) - x, dz = nz(i) - z; return dx * dx + dz * dz; };
        const float vx = x - s.x, vz = z - s.z; s.x = x; s.z = z;
        const float step = std::sqrt(vx * vx + vz * vz);
        if (step > 20) { s.node = ~0u; return false; } // a reset or a new race: the car jumped
        s.speed += (step * 60 - s.speed) * 0.1f;
        if (path != s.path || s.node >= count || far(s.node) > 45 * 45)
        {
            s.path = path; s.node = 0;
            for (uint32_t i = 1; i < count; ++i) if (far(i) < far(s.node)) s.node = i;
        }
        for (int k = 0; k < 12; ++k) { const uint32_t n = next(s.node); if (far(n) < far(s.node)) s.node = n; else break; }
        // The point ahead: further at speed (units a second; a race car does about 60).
        float look = 9 + s.speed * 0.35f, gone = 0; uint32_t i = s.node, j = next(i);
        for (int k = 0; k < 40 && gone < look; ++k) { gone += std::hypot(nx(j) - nx(i), nz(j) - nz(i)); i = j; j = next(j); }
        const float tx = nx(i) - x, tz = nz(i) - z;
        // The car's heading: where it is moving, or while slow the orientation (1F1CA8, the same matrix the stunt assist reads).
        float hx = vx, hz = vz;
        if (step < 0.05f)
        {
            const uint32_t o = peek<uint32_t>(0x1f1ca8); if (!inRam(o)) return false;
            hx = peek<float>(o + 2 * 16 + 0); hz = peek<float>(o + 2 * 16 + 8);
        }
        float err = std::atan2(tx, tz) - std::atan2(hx, hz);
        while (err > PI) err -= 2 * PI; while (err < -PI) err += 2 * PI;
        static const float sign = [] { const char *e = std::getenv("PS2_AUTOSTEER_SIGN"); return e && *e == '+' ? 1.0f : -1.0f; }(); // the game's x runs the other way: seen on the phone, a right turn grew the error
        out = std::clamp(sign * err * 2.2f, -1.0f, 1.0f);
        return true;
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

    // ry: the right stick up/down, which the game itself reads as gas (up) and brake (down), as on the PS2 (tried on the PC with
    // PS2_TEST_PAD=5=00: 140 mph with no gas button).
    static void publish(uint32_t mask, float lx = 0, float ly = 0, float ry = 0)
    {
        rr_lag::publish();
        static uint32_t before = 0; rr_lag::unread.fetch_or(mask & 0xffff & ~before, std::memory_order_relaxed); before = mask & 0xffff;
        rr_touch::state.store(uint64_t(mask & 0xffff) | uint64_t(wheel(lx)) << 16 | uint64_t(axis(ly)) << 24 | 0x80ull << 32 | uint64_t(ry == 0 ? 0x80 : axis(ry)) << 40, std::memory_order_relaxed);
    }

    // Android's back, counted as it comes in (padEvent): the back swipe sends press and release together, which raylib's
    // IsKeyPressed never sees.
    static int backDowns = 0; static bool backNow = false;
    static bool backKey() { return backNow || IsKeyPressed(KEY_BACK); }
    // A quick tap on a slow phone (or at 30 FPS) can begin and end between two pictures, and raylib shows no finger at all: it counts as down for one picture.
    static int tapDowns = 0; static bool tapNow = false; static Vector2 tapAt{};
    static int touchHere(Vector2 &p) { const int n = GetTouchPointCount(); if (n) p = GetTouchPosition(0); else if (tapNow) p = tapAt; return n ? n : tapNow; }
    static Vector2 panelFrom{}; static bool panelMoved = false; // the full FPS panel being dragged; saved once let go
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

    static Button at(Role role, int e, bool on) { const auto &p = rr_hud::place[e]; return {role, p.x * W, p.y * H, rr_hud::kBase[e].w * p.s * H, on && !p.off, e}; } // hidden: not drawn, not touched
    // The power-up list (Endless Power-Ups, rr_touch::kept): the oldest (the next into a slot) at the element's place, each newer one
    // to its left, five a row, then a row below. Each one is a button of its own.
    static Vector2 keptSpot(int i, float &size)
    {
        const auto &at = rr_hud::place[rr_hud::eKept]; size = rr_hud::kBase[rr_hud::eKept].w * at.s * H;
        return Vector2{at.x * W - (i % 5) * size * 1.1f, at.y * H + (i / 5) * size * 1.1f};
    }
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
#include "android_ime.inl"
#include "android_pad.inl"
    // The race's replay (its config +2C, as in rumble_dev.cpp): only the game's own HUD stays, to watch it (#675). A touch brings
    // pause and camera out for 3 seconds; a drag turns the camera as in the race; the back gesture pauses.
    static double replayShown = 0;
    static bool replaying() { const uint32_t config = peek<uint32_t>(0x1f21c0); return config >= 0x100000 && config < 0x1fff000 && peek<uint32_t>(config + 0x2c); }
    // "Press any button for results menu..." (1B0370-1B03A0: a replay, its time left 1F21DC used up): then a touch anywhere is that button.
    static bool replayOver() { return peek<uint8_t>(0x1f21b1) == 1 && peek<int32_t>(0x1f21dc) <= 0; }
    static bool replayClean() { return replaying() && GetTime() > replayShown; }
    static void raceControls(const Game &g, bool onlyInput = false) // onlyInput: between two pictures, for an event that just came in
    {
        const double t = GetTime();
        // The stunt pad is there only in the air. The game itself wants 0.1 s and 0.25 of height.
        // A real jump shows itself at takeoff: the time left in the air (from the climb speed) is long,
        // so the pad comes out at once; a bump has little left and waits for the plain rule.
        const bool jump = g.airTime > 0.03f && g.airLeft > 0.6f;
        if (race.air ? g.wheels || (g.height < 0.25f && g.airLeft < 0.2f)
                     : !g.wheels && (jump || (g.airTime > 0.2f && g.height > 0.4f)))
        {
            race.air = !race.air; race.airSince = t;
            if (std::getenv("PS2_TOUCH_LOG"))
                RUNTIME_LOG("[touch] stunt pad " << (race.air ? "out" : "in") << " time=" << g.airTime << " left=" << g.airLeft << " height=" << g.height << " jump=" << jump << std::endl);
        }
        const bool replay = replaying(), live = !replay, over = replay && replayOver(), shown = live || (t < replayShown && !over);
        const Button buttons[] = {
            at(kDrift, rr_hud::eDrift, live), at(kGas, rr_hud::eGas, live && (!autoGas || race.parked)), at(kRear, rr_hud::eRear, live), at(kBrake, rr_hud::eBrake, live), at(kStunt, rr_hud::eStunt, live),
            at(kSkill1, rr_hud::eSkill1, live && g.held[0] != 0xff), at(kSkill2, rr_hud::eSkill2, live && g.held[1] != 0xff), at(kPause, rr_hud::ePause, shown),
            at(kReset, rr_hud::eReset, live), at(kCamera, rr_hud::eCamera, shown), at(kHorn, rr_hud::eHorn, live), at(kAuto, rr_hud::eAuto, live && rr_gfx::get(rr_gfx::gAutoSteer) != 0),
            at(kNitro, rr_hud::eNitro, live && ((rr_touch::cheats.load() & rr_touch::cNitro) || rr_touch::nitros.load() > 0))}; // the Nitro slot: picked-up Nitros (rr_touch::nitros), endless with the cheat
        const auto &pad = rr_hud::place[rr_hud::eSteer]; const float padX = pad.x * W, padY = pad.y * H, padS = pad.s * H;
        // Analog stick (option): one thumb steers and, while the stunt button is held in the air, picks the stunt way, as on the PS2.
        // A thumb landing on the stick's ring uses its middle; anywhere else on the left the stick starts under the thumb.
        // Fixed stick (option): the middle is always the stick's own place, wherever the thumb lands.
        // Steering hidden in the layout: the left side is the camera's; the tilt (gyro) or a gamepad still steers.
        const bool fixedStick = rr_gfx::get(rr_gfx::gFixedStick) != 0, steerShown = live && !pad.off;
        // PS2 + arrows (#337): arrows on the ground; in the air they turn into the stick and the hold-to-stunt button comes out. A thumb
        // that was on an arrow keeps its place on the stick, so the steering goes on and only the stunt button starts a stunt.
        const bool mixed = rr_gfx::get(rr_gfx::gStick) == 2 && !padMode, analog = (rr_gfx::get(rr_gfx::gStick) == 1 && !padMode) || (mixed && race.air); const float ring = 0.12f * padS; // (ring was a bool: a 1 px stick)
        const auto stickMiddle = [&](const Finger &f) { return fixedStick || (mixed && std::abs(f.start.x - padX) < 0.27f * padS && std::abs(f.start.y - padY) < 0.20f * padS) || std::hypot(f.start.x - padX, f.start.y - padY) < ring * 1.5f ? Vector2{padX, padY} : f.start; };
        track([&](Vector2 p) {
            if (over) { race.pulse[kGas] = t + 0.12; return kDead; }
            if (live && !rr_hud::place[rr_hud::eKept].off && !padMode)
                for (int i = rr_touch::keptCount(rr_touch::kept.load()) - 1; i >= 0; --i)
                    if (float size; std::hypot(p.x - keptSpot(i, size).x, p.y - keptSpot(i, size).y) < size * 0.55f)
                        { rr_touch::keptUse = i + 1; rr_touch::throwBack = 0; rr_touch::throwFront = rr_touch::now() + 400; race.pulse[kKept] = t + 0.12; return kKept; } // used in rumble_dev.cpp cheatUpdate
            const Button *best = nullptr; float reach = 1.35f;
            for (const auto &b : buttons)
                if (b.on)
                    if (const float d = std::hypot(p.x - b.x, p.y - b.y) / (b.size * 0.5f); d < reach && (b.role != kStunt || d < 1.1f)) { reach = d; best = &b; }
            Role role = best ? best->role : !steerShown ? kLook : std::abs(p.x - padX) < 0.25f * padS && std::abs(p.y - padY) < 0.16f * padS ? kSteer : p.x < W * 0.42f && p.y > H * 0.22f ? kSteer : kLook;
            // The full FPS panel is dragged from anywhere on it, but a button or the steering pad under it comes first.
            const bool onPad = steerShown && std::abs(p.x - padX) < 0.25f * padS && std::abs(p.y - padY) < 0.16f * padS;
            if (!best && !onPad && CheckCollisionPointRec(p, android_overlay::box))
            {
                for (const auto &f : fingers) if (f.role == kPanel) return kDead; // one finger moves it
                panelFrom = {android_overlay::box.x, android_overlay::box.y};
                return kPanel;
            }
            if (role == kPause || role == kReset || (role == kCamera && !lookingBack())) race.pulse[role] = t + 0.12;
            // Looking back stays on until the mirror is tapped again. A player took it for a broken camera that the camera button
            // could not put right (#634): that button leaves it too, and a line says how.
            if (role == kCamera && lookingBack()) race.rear = false;
            if (role == kRear && !rr_gfx::get(rr_gfx::gRearHold) && (race.rear = !race.rear)) { race.rearAt = t; } // Hold: down[kRear] below
            if (role == kNitro) rr_touch::nitroTaps = std::min(rr_touch::nitroTaps.load() + 1, 2); // used in rumble_dev.cpp cheatUpdate
            if (role == kAuto) { autoSteer.engaged = !autoSteer.engaged; autoSteer.handsOn = -10; }
            if (role == kGas) race.gasLock = false; // any touch unlocks; the finger itself still gives gas
            if (role == kGas) { if (t - race.lastGas < 0.4) race.parked = false; race.lastGas = t; }
            return role;
        });
        if (replay && !over && GetTouchPointCount() > 0) replayShown = t + 3; // after the pick: the first tap only brings them out
        for (const auto &f : fingers)
        {
            if (f.role != kPanel || !android_overlay::box.width) continue;
            const float dx = f.now.x - f.start.x, dy = f.now.y - f.start.y;
            if (!panelMoved && std::hypot(dx, dy) < 0.015f * H) continue; // only a tap
            panelMoved = true;
            android_overlay::panelX = std::clamp(panelFrom.x + dx, 0.0f, std::max(W - android_overlay::box.width, 0.0f)) / W;
            android_overlay::panelY = std::clamp(panelFrom.y + dy, 0.0f, std::max(H - android_overlay::box.height, 0.0f)) / H;
        }
        // Slide gas, brake and drift (option, on by default): a thumb on one that slides onto another takes over that one's job, so
        // one thumb rocks between them without lifting. Every other finger keeps the job it started with.
        if (rr_gfx::get(rr_gfx::gPedalSlide))
        {
            const auto of = [&](Role r) -> const Button & { for (const auto &b : buttons) if (b.role == r) return b; return buttons[0]; };
            static constexpr Role kPedals[3] = {kGas, kBrake, kDrift};
            for (auto &f : fingers)
                if (f.seen && (f.role == kGas || f.role == kBrake || f.role == kDrift))
                {
                    const Button &own = of(f.role);
                    float best = std::hypot(f.now.x - own.x, f.now.y - own.y) / (own.size * 0.5f); Role to = f.role;
                    for (Role r : kPedals)
                        if (const Button &other = of(r); r != f.role && other.on && other.role == r)
                            if (const float near = std::hypot(f.now.x - other.x, f.now.y - other.y) / (other.size * 0.5f); near < 1.0f && near < best) { best = near; to = r; }
                    if (to != f.role) { f.role = to; if (to == kGas) race.gasLock = false; }
                }
        }
        // The pad's place always belongs to it, drawn or not: a thumb waiting there on the ground starts the stunt on take-off and
        // keeps its place for the next jump. In the air a steering or camera finger that slides onto it joins too.
        if (race.air)
            for (auto &f : fingers)
                if (const Button b = at(kStunt, rr_hud::eStunt, live); b.on && f.seen && (f.role == kLook || (f.role == kSteer && !analog) || f.role == kDead) &&
                    (std::hypot(f.now.x - b.x, f.now.y - b.y) < b.size * 0.5f ||
                     (f.role == kLook && f.since >= race.airSince && std::hypot(f.start.x - b.x, f.start.y - b.y) < b.size * 1.6f))) // landed beside it: not the camera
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

        const float padX2 = padSteer(padNow), padY2 = padDown[bUp] && (padMap[bUp] == aNone || padMap[bUp] == aHorn) ? -1.0f : padDown[bDown] && (padMap[bDown] == aNone || padMap[bDown] == aHorn) ? 1.0f : padNow[bLY]; // as on the PS2: up is the horn and, with the stunt button, the flip
        const bool padStunt = race.air && !stunt && padDoes(padNow, aStunt);
        {
            static bool was[aActions]{};
            for (int a = 1; a < aActions; ++a)
            {
                const bool on = padDoes(padNow, a), hit = on && !was[a]; was[a] = on;
                if (a == aGas && on) { down[kGas] = true; race.gasLock = race.parked = false; }
                if (a == aBrake && (on || (!padStickJobs() && padNow[bRY] > 0.5f))) down[kBrake] = true; // right stick down brakes, as up gives gas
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
            // Between the arrows and the screen's edge is the arrow too: a thumb that landed there did nothing until it slid (#600).
            const float from = padX - 0.27f * padS, to = padX + 0.27f * padS, at = steer->start.x;
            const bool arrows = (at > from || from < 0.10f * W) && (at < to || to > 0.90f * W) && std::abs(steer->start.y - padY) < 0.20f * padS;
// For "the left arrow answers badly" (#600, #726: in the game both sides turn alike, measured): how the thumbs come down, for the reports.
            static int last = -1, side[2]{}, quick[2]{}, count = 0, was = 0; static double since = 0, held = 0; static float far[2]{};
            if (steer->id != last || steer->since != since)
            {
                if (was && held < 0.06) ++quick[was - 1];
                last = steer->id; since = steer->since; was = !arrows ? 0 : at < padX ? 1 : 2;
                if (was) { ++side[was - 1]; far[was - 1] += at / W; }
                if (++count % 40 == 0) std::fprintf(stderr, "[touch] steering: left %d (%d very short, at %.3f), right %d (%d, at %.3f), beside the arrows %d%c", side[0], quick[0], side[0] ? double(far[0] / side[0]) : 0.0, side[1], quick[1], side[1] ? double(far[1] / side[1]) : 0.0, count - side[0] - side[1], 10);
            }
            held = t - since;
            // An arrow is a full turn, like the d-pad; the drag is analog.
            if (analog)
            {
                const Vector2 m = stickMiddle(*steer); const float d = (steer->now.x - m.x) / ring;
                lx = std::abs(d) < 0.08f ? 0.0f : std::clamp(d, -1.0f, 1.0f);
            }
            else if (arrows) { const float d = (steer->now.x - padX) / padS; lx = std::abs(d) < 0.015f ? 0.0f : d < 0 ? -1.0f : 1.0f; }
            else lx = std::clamp((steer->now.x - steer->start.x) / (0.11f * padS), -1.0f, 1.0f);
        }
        else if (!padStunt) { lx = padX2; if (lx == 0 && !stunt) lx = gyro::steer(padMode); } // the tilt does not fight the stunt
        const bool autoOn = rr_gfx::get(rr_gfx::gAutoSteer) && autoSteer.engaged && rr_hud::racing;
        if (autoOn)
        {
            if (std::abs(lx) > 0.12f || stunt || padStunt) autoSteer.handsOn = t; // the player steers: hands off for now
            if (float a; !race.air && t - autoSteer.handsOn > 1.5 && autoSteerAim(a, t)) lx = a;
        }
        // The game's own driver steers instead (rumble_dev.cpp, steering only; #1235): the racing line above stays as the fallback.
        rr_touch::aiSteerWanted = autoOn && !race.air && t - autoSteer.handsOn > 1.5;
        if (down[kBrake]) press(5);
        else if (autoOn && g.clock >= 3600) press(3); // after the countdown
        else if (!autoGas || race.parked ? down[kGas] || (race.gasLock && !down[kDrift]) : g.clock >= 3600) press(3);
        if (down[kDrift]) press(4);
        bool aiming = false, backward = false;
        for (const auto &f : fingers) if (f.role == kSkill1 || f.role == kSkill2) { aiming = true; backward = backward || aim(f) == aBack; }
        if (race.rear || (down[kRear] && rr_gfx::get(rr_gfx::gRearHold)) || padDoes(padNow, aRear) || backward || (!aiming && t < race.rearUntil)) press(9); // look back
        for (Role r : {kSkill1, kSkill2})
            if (t < race.pulse[r]) press(r == kSkill1 ? 7 : 8);
        if ((replay || rr_hud::place[rr_hud::ePause].off) && backKey()) race.pulse[kPause] = t + 0.12; // pause hidden: the back gesture pauses
        if (t < race.pulse[kPause]) mask |= 0x800;
        if (t < race.pulse[kReset]) press(6);
        if (t < race.pulse[kCamera]) press(11);
        if (down[kHorn]) press(0);
        int roll = 0, flip = 0;
        // Stunt assist (off by default): on a jump long enough it spins the car one way, one whole turn at a time.
        // One axis only: a roll changed into a flip before the roll is round turns the car across its path (wrong way).
        // Measured on the phone (60 and 30 FPS alike): a roll turns about 360 degrees a second; a forward flip starts slow
        // and needs 1.25 to 1.4 s for a whole turn. Let go, the car keeps the angle it has, so the button is held until the
        // car's own orientation (1F1CA8) has truly gone round, and a turn starts only if it can end before the wheels touch.
        struct Assist { bool done = false; double start = 0; int turns = 0, want = 0; int8_t roll = 0, flip = 0; float len = 0, spun = 0, last[9]{}; };
        static Assist helper; bool assisting = false;
        static constexpr float kSettle = 0.35f; // free air left after the last turn
        const auto facing = [](float m[9]) {
            const uint32_t o = peek<uint32_t>(0x1f1ca8); if (o < 0x100000 || o >= 0x1fff000) return false;
            for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) m[r * 3 + c] = peek<float>(o + r * 16 + c * 4);
            return true;
        };
        if (!race.air) helper = {};
        else if (stunt || padStunt)
        {
            if (helper.want && !helper.done) RUNTIME_LOG("[touch] stunt assist: the player took over" << std::endl);
            helper.done = true;
        }
        else if (live && rr_gfx::get(rr_gfx::gStuntAssist) && !helper.done && !helper.want && g.airTime > 0.1f && g.height > 0.25f)
        {
            static std::mt19937 dice{std::random_device{}()};
            const float room = g.airLeft - kSettle;
            const int rolls = std::min(3, int(room / 1.05f)), flips = std::min(2, int(room / 1.4f));
            if (rolls < 1 || !facing(helper.last)) helper.done = true;
            else
            {
                const bool flipIt = flips >= 1 && dice() % 3 == 0; // a forward flip now and then, a roll most times
                helper.roll = flipIt ? 0 : (dice() & 1 ? 1 : -1); helper.flip = flipIt ? -1 : 0; helper.len = flipIt ? 1.4f : 1.05f;
                const int most = flipIt ? flips : rolls; helper.want = 1 + int(dice() % most); if (helper.want < most && dice() & 1) helper.want = most;
                helper.start = t; helper.turns = 0; helper.spun = 0;
                RUNTIME_LOG("[touch] stunt assist: " << helper.want << (flipIt ? " flip" : " roll") << " side " << int(helper.roll) << ", air left " << g.airLeft << std::endl);
            }
        }
        if (helper.want && !helper.done)
        {
            if (float m[9]; facing(m))
            {
                float trace = 0; for (int i = 0; i < 9; ++i) trace += helper.last[i] * m[i];
                helper.spun += std::acos(std::clamp((trace - 1) * 0.5f, -1.0f, 1.0f)) * RAD2DEG; std::copy(m, m + 9, helper.last);
            }
            const int turn = int((helper.spun + 8) / 360); // a whole turn, give or take a few degrees
            if (turn > helper.turns)
            {
                helper.turns = turn;
                if (turn >= helper.want || g.airLeft < helper.len + kSettle) { helper.done = true; RUNTIME_LOG("[touch] stunt assist: done after " << turn << " in " << float(t - helper.start) << " s, air left " << g.airLeft << std::endl); }
            }
            else if (t - helper.start > helper.len * (helper.turns + 1) * 1.6f) { helper.done = true; RUNTIME_LOG("[touch] stunt assist: stuck, let go" << std::endl); }
            if (!helper.done) { roll = helper.roll; flip = helper.flip; assisting = true; press(10); }
        }
        static int keptRoll = 0, keptFlip = 0; // the stunt way being held
        if (stunt || padStunt)
        {
            press(10);
            float x = stunt ? stunt->now.x - stunt->start.x : padX2 * 0.1f * H, y = stunt ? stunt->now.y - stunt->start.y : padY2 * 0.1f * H;
            bool fromStick = false; // PS2 style: the left stick says the way; the stunt button is only held (a slide on it does nothing)
            if (analog && stunt) { x = 0; y = 0; }
            if (analog && steer && stunt)
                if (const Vector2 m = stickMiddle(*steer); std::hypot(steer->now.x - m.x, steer->now.y - m.y) > 0.25f * ring)
                    { x = (steer->now.x - m.x) / ring * 0.1f * H; y = (steer->now.y - m.y) / ring * 0.1f * H; fromStick = true; }
            // Sideways rolls, up and down flip. A slant counts as a flip (thumbs drift sideways on the way up or down),
            // and once chosen a way holds while the thumb stays down, even back near the middle: a flip only ends round if held.
            // All eight ways on every jump (the owner's choice, 2026-12-10). Before, the slants were there only on jumps of 2.2 s
            // and more, as the game's own drivers use flip and roll together (175AC0; on a shorter jump the car can land
            // sideways), so a thumb on a short jump sometimes got four ways. Easy stunts (finishing a turn let go) are gone too.
            const float edge = 0.42f, reach = std::hypot(x, y), dead = 0.04f * H;
            if (reach > dead)
            {
                int r = 0, f = 0;
                if (std::abs(y) > 0.6f * edge * std::abs(x)) f = y < 0 ? 1 : -1;
                if (std::abs(x) > edge * std::abs(y)) r = x < 0 ? -1 : 1;
                // a held way changes only on a clear move elsewhere, not on a wobble
                const bool clear = fromStick || reach > 1.6f * dead || (!keptRoll && !keptFlip);
                if (clear || (r == keptRoll && f == keptFlip)) { keptRoll = r; keptFlip = f; }
            }
            else if (!stunt || analog) keptRoll = keptFlip = 0; // a stick back in the middle lets go, as on the PS2
            roll = keptRoll; flip = keptFlip;
        }
        else keptRoll = keptFlip = 0; // forgotten when the thumb lifts or the car lands
        const bool stunting = stunt || padStunt || assisting;
        rr_touch::stunt = stunting ? 0x100u | uint32_t(roll + 1) << 4 | uint32_t(flip + 1) : 0u;
        // The way reaches the game as the PS2 has it: the d-pad held with the stunt button. 173F60 makes the car's roll and
        // flip (+A14 left/right, +A15 up/down) from it, and the replay keeps the pad (1C80A0 records the action buttons, up/down
        // and the sticks; 1C7C80 plays them back over the live pad). Written straight into the car, a stunt was missing from
        // the replay and a thumb on the buttons during a replay spun the replayed car (reports #72, #74). The sticks rest in
        // the middle meanwhile (with the stunt button held a tilted stick is a roll or a flip too), and Square, the brake, is let
        // go during a roll: Square with left/right is the game's sideways slide (+A16), not a roll.
        if (stunting)
        {
            lx = 0; ly = 0;
            if (roll) mask = (mask & ~0x80u) | (roll < 0 ? 0x8000u : 0x2000u);
            if (flip) mask |= flip > 0 ? 0x1000u : 0x4000u;
        }
        rr_touch::nitroSlot = !padMode; // a gamepad has no Nitro button: picked-up Nitros stay in the game's slots
        if (replay) { if (!over || !padMode) mask &= 0x800u | g.masks[11] | g.masks[9]; if (over && t < race.pulse[kGas]) press(3); lx = ly = 0; rr_touch::stunt = 0; } // the recorded pad drives: here only pause, camera, look back
        publish(mask, lx, ly, replay || padStickJobs() ? 0.0f : padNow[bRY]); // jobs of its own: the right stick does only those
        if (onlyInput) { drop(); return; }

        float yaw = rr_touch::lookYaw, pitch = rr_touch::lookPitch;
        static bool stickLook = false;
        // Up/down of the right stick is gas and brake (as on the PS2), so only a stick held mostly sideways turns the camera.
        if (!down[kLook] && !padStickJobs() && padNow[bRX] != 0 && std::abs(padNow[bRX]) > std::abs(padNow[bRY]) * 1.5f) // a right stick with jobs leaves the camera alone
        {
            const float k = 1 - std::exp(-9.0f * GetFrameTime()); stickLook = true;
            yaw += (padNow[bRX] * 2.8f * (invertX ? 1 : -1) - yaw) * k; pitch += (0 - pitch) * k;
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
        for (int i = 0; i < (replay || rr_hud::place[rr_hud::eEffects].off ? 0 : g.works); ++i) // power-ups at work, newest to the left
        {
            const auto &at = rr_hud::place[rr_hud::eEffects]; const float size = rr_hud::kBase[rr_hud::eEffects].w * at.s * H, x = at.x * W - i * size * 1.1f;
            timer(x, at.y * H, size, g.work[i].left); show(skillPicture(g.work[i].kind), {}, x, at.y * H, size * 0.82f, 0, 255);
            if (g.work[i].count > 1) { char n[8]; std::snprintf(n, sizeof n, "%dx", g.work[i].count); word(n, x + size * 0.34f, at.y * H + size * 0.40f, size * 0.44f, Color{255, 220, 40, 255}); }
        }
        if (const uint64_t list = rr_touch::kept.load(); live && !rr_hud::place[rr_hud::eKept].off && rr_touch::keptCount(list) > 0)
        {
            fade = rr_hud::place[rr_hud::eKept].a; const int chosen = rr_touch::keptUse.load() - 1;
            for (int i = 0; i < rr_touch::keptCount(list); ++i)
            {
                float size; const Vector2 c = keptSpot(i, size);
                const float r = size * 0.5f; // drawn as Skill 1 and 2 are: the same size, a ring (yellow: the one tapped) and the picture
                DrawRing(c, r * 0.90f, r, 0, 360, 64, dim(i == chosen ? Color{255, 212, 0, 255} : Color{12, 14, 20, 150}));
                show(skillPicture(rr_touch::keptAt(list, i)), {}, c.x, c.y, size * 0.84f, 0, 255);
            }
        }
        // PS2_SHOW_AI_INPUT=1 (rumble.cfg, filming only): the buttons light up with what the game's own AI drives (PS2_RUMBLE_DEV_AI).
        // After publish(): only the picture changes, not what reaches the game.
        static const bool showAi = [] { const char *v = std::getenv("PS2_SHOW_AI_INPUT"); return v && *v == '1'; }();
        if (showAi && live && g.racing && peek<uint32_t>(0x1f22b8) - rr_touch::aiClock.load() < 240)
        {
            const int m = rr_touch::aiMode;
            lx = std::clamp(rr_touch::aiSteer.load(), -1.0f, 1.0f); if (std::abs(lx) < 0.12f) lx = 0;
            down[kGas] = m == 0 && rr_touch::aiAmount > 0.05f; down[kBrake] = m == 1; down[kDrift] = m == 2; down[kStunt] = race.air;
            static uint8_t was[2] = {0xff, 0xff}; static double used[2] = {-10, -10};
            for (int i = 0; i < 2; ++i) { if (was[i] != 0xff && g.held[i] == 0xff) used[i] = t; was[i] = g.held[i]; }
            down[kSkill1] = t - used[0] < 0.3; down[kSkill2] = t - used[1] < 0.3;
        }
        const float turn = stunt ? 0 : lx;
        fade = pad.a;
        const bool arrowsShown = steerShown && !padMode && !analog && (!gyro::wanted || steer);
        if (analog && steerShown && (!gyro::wanted || steer || mixed))
        {
            const Vector2 m = steer ? stickMiddle(*steer) : Vector2{padX, padY};
            float kx = 0, ky = 0;
            if (steer) { kx = steer->now.x - m.x; ky = steer->now.y - m.y; const float l = std::hypot(kx, ky); if (l > ring) { kx *= ring / l; ky *= ring / l; } }
            icon(iDisc, m.x, m.y, ring * 2.5f, Color{12, 14, 20, 120}); icon(iRing, m.x, m.y, ring * 2.5f, Color{255, 255, 255, 200});
            button(iDisc, m.x + kx, m.y + ky, ring * 1.15f, steer ? 1.0f : 0.0f, 0.5f);
            if (stunt) // the stunt ways on the stick: left/right roll, up/down flip
                for (int i = 0; i < 4; ++i)
                {
                    static constexpr int sx[4] = {-1, 0, 1, 0}, sy[4] = {0, 1, 0, -1};
                    const float a = (180 + 90 * i) * DEG2RAD, far = ring * 1.55f; const bool on = roll == sx[i] && flip == sy[i];
                    turned(iLeft, m.x + std::cos(a) * far, m.y + std::sin(a) * far, ring * (on ? 0.62f : 0.46f), 90.0f * i, on ? Color{255, 212, 0, 255} : Color{255, 255, 255, 210});
                }
        }
        if (arrowsShown) button(iLeft, padX - 0.115f * padS, padY, 0.20f * padS, std::max(0.0f, -turn), 0.56f);
        if (arrowsShown) button(iLeft, padX + 0.115f * padS, padY, 0.20f * padS, std::max(0.0f, turn), 0.56f, true);
        for (const auto &b : buttons)
        {
            if (!b.on || (padMode && b.role != kSkill1 && b.role != kSkill2 && b.role != kNitro)) continue; // a gamepad needs no buttons on the screen
            fade = rr_hud::place[b.e].a * (replay ? std::clamp(float(replayShown - t) / 0.4f, 0.0f, 1.0f) : 1.0f);
            const float lit = down[b.role] ? 1.0f : 0.0f;
            float x = b.x, y = b.y;
            switch (b.role)
            {
            case kDrift: button(iDrift, x, y, b.size, lit, 0.78f); break;
            case kStunt:
            {
                if (mixed && !race.air) break; // PS2 + arrows: only in the air (#337)
                if (analog) { button(iStunt, x, y, b.size * 0.42f, stunt ? 1.0f : race.air ? 0.35f : 0.0f, 0.74f); break; } // PS2 style: hold it, lean the left stick
                if (!race.air) break;
                const float age = float(t - race.airSince), grow = 1 - std::min(age / 0.16f, 1.0f), size = b.size * (1 - 0.45f * grow * grow);
                constexpr Color yellow{255, 212, 0, 255};
                icon(iDisc, x, y, size, Color{12, 14, 20, 120}); icon(iRing, x, y, size, yellow);
                if (!stunt) { const float beat = std::fmod(age, 0.6f) / 0.6f; icon(iRing, x, y, size * (1 + 0.16f * beat), Color{255, 212, 0, uint8_t(220 * (1 - beat))}); } // now!
                for (int i = 0; i < 8; ++i)
                {
                    static constexpr int sx[8] = {-1, -1, 0, 1, 1, 1, 0, -1}, sy[8] = {0, 1, 1, 1, 0, -1, -1, -1}; // from the left, clockwise; up = 1
                    const float a = (180 + 45 * i) * DEG2RAD, far = size * 0.39f; const bool on = roll == sx[i] && flip == sy[i];
                    if (i & 1) icon(iDisc, x + std::cos(a) * far, y + std::sin(a) * far, size * (on ? 0.085f : 0.045f), on ? yellow : Color{255, 255, 255, 170});
                    else
                    {
                        turned(iLeft, x + std::cos(a) * far, y + std::sin(a) * far, size * (on ? 0.19f : 0.14f), 45.0f * i, on ? yellow : Color{255, 255, 255, 230});
                    }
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
            case kNitro:
            {
                const bool endless = rr_touch::cheats.load() & rr_touch::cNitro; const int n = rr_touch::nitros.load();
                if (!endless && n <= 0) break; // an empty slot is not drawn
                show(skillPicture(6), {}, x, y, b.size * 0.84f, 0, 255);
                char t[8]; std::snprintf(t, sizeof t, endless ? "MAX" : "x%d", n); const float r = b.size * 0.5f;
                DrawCircleV(Vector2{x + r * 0.72f, y + r * 0.72f}, r * 0.36f, Color{200, 40, 30, 230}); word(t, x + r * 0.72f, y + r * 0.72f, r * (endless ? 0.26f : 0.34f), WHITE, true);
                break;
            }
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
            case kRear: button(iRear, x, y, b.size, race.rear || (rr_gfx::get(rr_gfx::gRearHold) && std::any_of(fingers.begin(), fingers.end(), [](const Finger &f) { return f.seen && f.role == kRear; })), 0.74f); break;
            case kReset: button(iReset, x, y, b.size, lit, 0.72f); break;
            case kCamera: button(iCamera, x, y, b.size, lit, 0.60f); break;
            case kHorn: button(iHorn, x, y, b.size, lit, 0.62f); break;
            case kAuto: button(iAuto, x, y, b.size, autoSteer.engaged ? 1.0f : 0.0f, 0.66f); break; // glows while it drives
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
    // The settings' pages over the front menus (settingsList in android_front.inl); setTop: the page it was opened at, where Back closes it.
    enum SetPage { spRoot, spDisplay, spQuality, spEffects, spControls, spGameplay, spMabar, spOnline, spMods, spRoom, spAccount, spJoin, spBoard, spMe, spLan, spLanFind };
    static SetPage setPage = spRoot, setTop = spRoot;
    static void openSettings(SetPage at) { frontSettings = true; setPage = setTop = at; }
    // Our own pages change as the game's screens do: dark, the change, light again. The game's fade (183C10) took 14 of its 60 a
    // second each way on the PC (2026-12-19: 233 ms). way: -1 going dark (taps do not count), -2 dark until `until` says so (4 s at most), 1 light again.
    static constexpr double kFade = 0.233;
    static struct PageFade { int way = 0; double at = 0; bool in = true; std::function<void()> then; std::function<bool()> until; } pageFade;
    static bool fadeMenus = false; // at the front menus; the pause menu's pages change at once, as the game's own there
    static float fadeDark() { const float t = std::clamp(float((GetTime() - pageFade.at) / kFade), 0.0f, 1.0f); return pageFade.way == -1 ? t : pageFade.way == -2 ? 1.0f : pageFade.way == 1 ? 1 - t : 0.0f; }
    static void fadeIn() { pageFade = {}; pageFade.way = 1; pageFade.at = GetTime(); } // the page is changed already
    static bool fadeTo(std::function<void()> then, std::function<bool()> until = {}, bool in = true) // in false: the game lights its own screen again
    {
        if (!fadeMenus) { then(); return true; }
        if (pageFade.way < 0) return false; // one at a time
        const double dark = fadeDark(); pageFade = {-1, GetTime() - dark * kFade, in, std::move(then), std::move(until)}; return true;
    }
    static void fadeTick(bool menus)
    {
        fadeMenus = menus; if (!menus) { pageFade = {}; return; }
        auto &f = pageFade; if (!f.way) return;
        const double now = GetTime(); rr_touch::busy = rr_touch::now();
        if (f.way == -1 && now - f.at >= kFade) { const auto then = std::move(f.then); f.then = {}; f.way = -2; f.at = now; if (then) then(); }
        else if (f.way == -2 && (!f.until || f.until() || now - f.at > 4)) { if (f.in || frontSettings) fadeIn(); else pageFade = {}; }
        else if (f.way == 1 && now - f.at >= kFade) f.way = 0;
        if (f.way < 0) { backNow = false; std::fill(std::begin(padHit), std::end(padHit), false); std::fill(std::begin(padStep), std::end(padStep), false); }
    }
    static void fadeDraw() { if (const float d = fadeDark(); d > 0) DrawRectangle(0, 0, GetScreenWidth(), GetScreenHeight(), Color{0, 0, 0, uint8_t(255 * d)}); }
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
            if (list && std::hypot(p.x - (W - bx), p.y - by) < 0.12f * H) { openSettings(spRoot); return kPause; }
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
        if (rr_touch::skipFilm.exchange(false) && !rr_touch::fresh(m.frontTime)) { held = fe ? 0x40 : 0x840; until = t + 0.15; RUNTIME_LOG("[touch] the film is pressed away" << std::endl); } // as a tap would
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
        char row[128]; int version = 1; unsigned hidden = 0;
        while (std::fgets(row, sizeof(row), f))
        {
            int e; float x, y, s, a = 1;
            if (std::sscanf(row, "version=%d", &e) == 1) version = e;
            else if (std::sscanf(row, "auto_gas=%d", &e) == 1) autoGas = e != 0;
            else if (std::sscanf(row, "invert_camera=%d", &e) == 1) invertX = e != 0;
            else if (std::sscanf(row, "fps_panel=%f %f", &x, &y) == 2) { if (x >= 0 && x <= 1 && y >= 0 && y <= 1) { android_overlay::panelX = x; android_overlay::panelY = y; } }
            else if (unsigned bits; std::sscanf(row, "hidden=%u", &bits) == 1) hidden = bits; // one bit a piece
            else if (std::sscanf(row, "%d %f %f %f %f", &e, &x, &y, &s, &a) >= 4 && e >= 0 && e < rr_hud::eCount && x >= 0 && x <= 1 && y >= 0 && y <= 1 && s >= 0.4f && s <= 2.5f && !(version < 2 && (e == rr_hud::eGauge || e == rr_hud::eDrift)) && !(version < 4 && e == rr_hud::eStunt)) // version 1 had no gas button
                { rr_hud::place[e].x = x; rr_hud::place[e].y = y; rr_hud::place[e].s = s; rr_hud::place[e].a = std::clamp(a, 0.1f, 1.0f); }
        }
        std::fclose(f);
        for (int e = 0; e < rr_hud::eCount; ++e) rr_hud::place[e].off = rr_hud::hideable(e) && (hidden >> e & 1);
    }
    static void saveLayout()
    {
        FILE *f = std::fopen(layoutFile().c_str(), "w");
        if (!f) return;
        unsigned hidden = 0; for (int e = 0; e < rr_hud::eCount; ++e) if (rr_hud::place[e].off) hidden |= 1u << e;
        std::fprintf(f, "version=4\nauto_gas=%d\ninvert_camera=%d\nhidden=%u\n", int(autoGas), int(invertX), hidden);
        if (android_overlay::panelX >= 0) std::fprintf(f, "fps_panel=%.4f %.4f\n", android_overlay::panelX, android_overlay::panelY);
        for (int e = 0; e < rr_hud::eCount; ++e) std::fprintf(f, "%d %.4f %.4f %.3f %.2f\n", e, rr_hud::place[e].x.load(), rr_hud::place[e].y.load(), rr_hud::place[e].s.load(), rr_hud::place[e].a.load());
        std::fclose(f);
    }
    static bool editing = false, editorSample = false; // sample: opened from the menus, no race behind to show the HUD
    // Stand-ins for the game's HUD pieces while no race is drawn behind the editor: only a picture of where each one goes.
    static void sampleHud(int e, float cx, float cy, float w, float h, float a)
    {
        using namespace rr_hud;
        const auto tone = [&](Color c) { c.a = uint8_t(c.a * a); return c; };
        const Color white = tone(WHITE), gold = tone(Color{255, 212, 0, 255}), dim = tone(Color{0, 0, 0, 110});
        const float k = h; italic = true;
        if (e != eMap && e != eGauge) DrawRectangleRounded(Rectangle{cx - w / 2, cy - h / 2, w, h}, 0.3f, 6, dim);
        if (e == eTimes) { word("TIME  0:42.18", cx - w * 0.44f, cy - k * 0.22f, k * 0.34f, white, false); word("LAP   0:13.52", cx - w * 0.44f, cy + k * 0.20f, k * 0.30f, gold, false); }
        else if (e == eLaps) word("2/3", cx, cy, k * 0.62f, white);
        else if (e == ePosition) { word("2", cx - w * 0.18f, cy, k * 0.80f, gold); word("/6", cx + w * 0.18f, cy + k * 0.08f, k * 0.46f, white); }
        else if (e == eGap) word("+0.84", cx, cy, k * 0.62f, white);
        else if (e == eGauge)
        {
            const float r = std::min(w, h * 1.6f) * 0.46f; const Vector2 o{cx, cy + h * 0.28f};
            DrawCircleSector(o, r, 180, 360, 32, dim); DrawRing(o, r * 0.86f, r, 180, 360, 32, tone(Color{255, 255, 255, 150}));
            DrawRing(o, r * 0.86f, r, 180, 290, 32, gold);
            const float t = 290 * DEG2RAD; DrawLineEx(o, Vector2{o.x + std::cos(t) * r * 0.8f, o.y + std::sin(t) * r * 0.8f}, std::max(2.0f, r * 0.05f), tone(Color{255, 80, 40, 255}));
            word("142", cx, o.y - r * 0.28f, r * 0.42f, white);
        }
        else if (e == eMap)
        {
            DrawRectangleRounded(Rectangle{cx - w / 2, cy - h / 2, w, h}, 0.2f, 6, dim);
            const Rectangle loop{cx - w * 0.38f, cy - h * 0.32f, w * 0.76f, h * 0.64f};
            DrawRectangleRoundedLinesEx(loop, 0.9f, 12, std::max(2.0f, h * 0.035f), tone(Color{255, 255, 255, 200}));
            DrawCircleV(Vector2{loop.x + loop.width * 0.70f, loop.y}, h * 0.055f, gold);
            DrawCircleV(Vector2{loop.x + loop.width, loop.y + loop.height * 0.55f}, h * 0.045f, tone(Color{255, 70, 60, 255}));
            DrawCircleV(Vector2{loop.x + loop.width * 0.25f, loop.y + loop.height}, h * 0.045f, tone(Color{80, 160, 255, 255}));
        }
        italic = false;
    }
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
        // As big as the race draws it: PS2 style shows the stunt button at 0.42 of its place (the touch reaches further).
        const auto drawn = [](int e) { return e == eStunt && rr_gfx::get(rr_gfx::gStick) ? 0.42f : 1.0f; };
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
                    if (e == eAuto && !rr_gfx::get(rr_gfx::gAutoSteer)) continue;
                    const float k = drawn(e) * place[e].s * H, d = std::max(std::abs(p.x - left0(e) - place[e].x * span(e)) / (kBase[e].w * k / 2), std::abs(p.y - place[e].y * H) / (kBase[e].h * k / 2));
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
            if (e == eAuto && !rr_gfx::get(rr_gfx::gAutoSteer)) continue; // shown only with the option
            const float w = kBase[e].w * place[e].s * drawn(e) * H, h = kBase[e].h * place[e].s * drawn(e) * H, cx = left0(e) + place[e].x * span(e), cy = place[e].y * H;
            const bool off = place[e].off;
            const Color c = e == chosen ? Color{255, 212, 0, 255} : off ? Color{255, 90, 70, 200} : Color{255, 255, 255, 190};
            static constexpr int pictures[eCount] = {-1, -1, -1, -1, -1, -1, iLeft, iDrift, iBrake, iStunt, -1, -1, iPause, iGas, iRear, -1, iReset, iCamera, iHorn, iAuto, -1, -1};
            fade = place[e].a * (off ? 0.3f : 1.0f);
            if (e == eSteer && rr_gfx::get(rr_gfx::gStick) == 1) { const float r = 0.12f * place[e].s * H; icon(iDisc, cx, cy, r * 2.5f, Color{12, 14, 20, 120}); icon(iRing, cx, cy, r * 2.5f, Color{255, 255, 255, 200}); button(iDisc, cx, cy, r * 1.15f, 0, 0.5f); }
            else if (e == eSteer) { const float k = place[e].s * H; button(iLeft, cx - 0.115f * k, cy, 0.20f * k, 0, 0.56f); button(iLeft, cx + 0.115f * k, cy, 0.20f * k, 0, 0.56f, true); }
            else if (pictures[e] >= 0) button(Icon(pictures[e]), cx, cy, w, 0);
            else if (e == eSkill1 || e == eSkill2 || e == eEffects || e == eNitro || e == eKept) show(find(e == eNitro ? 73 : e == eSkill1 ? 70 : e == eKept ? 65 : 68), {}, cx, cy, w, 0, 255);
            else if (editorSample) sampleHud(e, cx, cy, w, h, place[e].a);
            fade = 1;
            DrawRectangleLinesEx(Rectangle{cx - w / 2, cy - h / 2, w, h}, e == chosen ? 5 : 2, c);
            if (off) DrawLineEx(Vector2{cx - w / 2, cy + h / 2}, Vector2{cx + w / 2, cy - h / 2}, e == chosen ? 4 : 2, c); // hidden in the race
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
            const float hideX = right - inner - 0.15f * H - 0.04f * H - 0.44f * H; // the Hide button: text before it stays clear of it
            const float named = left + inner + wordWidth(rr_lang::tr(chosen < 0 ? "All" : kBase[chosen].name), 0.048f * H) + 0.03f * H;
            if (chosen < 0) { const char *t = rr_lang::tr("tap a piece to choose it"); float size = 0.032f * H; if (const float w = wordWidth(t, size), room = hideX - 0.03f * H - named; w > room && room > 0) size *= room / w; word(t, named, 0.057f * H, size, Color{200, 200, 200, 255}, false); }
            editSlider("Size", size0, size1, rowY, 0.5f, 2.0f, chosen < 0 ? 1.0f : place[chosen].s.load(), chosen >= 0);
            float all = 0; for (int e = 0; e < eCount; ++e) all += place[e].a / eCount;
            editSlider("Opacity", fade0, fade1, rowY, 0.1f, 1.0f, chosen < 0 ? all : place[chosen].a.load(), true);
            const auto key = [&](const char *label, float x, float y, float w, bool lit, bool on = true) {
                const Rectangle r{x, y - 0.033f * H, w, 0.066f * H};
                DrawRectangleRounded(r, 0.4f, 6, lit ? Color{255, 212, 0, 255} : Color{52, 56, 66, 255});
                float size = 0.034f * H; if (const float tw = wordWidth(rr_lang::tr(label), size); tw > w - 0.03f * H) size *= (w - 0.03f * H) / tw; // longer words (Indonesian) get smaller
                word(label, x + w / 2, y, size, lit ? Color{16, 16, 16, 255} : Color{255, 255, 255, uint8_t(on ? 255 : 80)});
                return on && editPress(r, pressed, p);
            };
            const float y = 0.245f * H, gap = 0.02f * H;
            if (key("Reset this", left + inner, y, 0.26f * H, false, chosen >= 0)) reset(chosen);
            if (key("Reset all", left + inner + 0.26f * H + gap, y, 0.26f * H, false)) { for (int e = 0; e < eCount; ++e) reset(e); android_overlay::panelX = android_overlay::panelY = -1; }
            if (key(invertX ? "Camera: inverted" : "Camera: normal", left + inner + 0.52f * H + gap * 2, y, 0.42f * H, false)) invertX = !invertX;
            if (const bool can = chosen >= 0 && hideable(chosen); key(can && place[chosen].off ? "Show" : "Hide", right - inner - 0.15f * H - gap * 2 - 0.44f * H, 0.051f * H, 0.20f * H, false, can))
                place[chosen].off = !place[chosen].off;
            if (chosen == ePause && place[ePause].off)
                { const char *t = rr_lang::tr("Back pauses the race"); float size = 0.030f * H; if (const float w = wordWidth(t, size), room = hideX - 0.03f * H - named; w > room && room > 0) size *= room / w; word(t, named, 0.057f * H, size, Color{200, 200, 200, 255}, false); }
            if (key("Gamepad", right - inner - 0.15f * H - gap - 0.24f * H, 0.051f * H, 0.24f * H, false)) { saveLayout(); chosen = -1; down = true; fadeTo([] { editing = false; padPage = true; }); return; }
            if (padBack() || key("Done", right - inner - 0.24f * H, y, 0.24f * H, true)) { saveLayout(); chosen = -1; down = true; fadeTo([] { editing = false; }); return; }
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
#include "android_update.inl"
#include "android_account.inl"
    // A touch or a gamepad event reaches the game at once, not with the next picture.
    static bool racingNow = false; static uint32_t inputsSeen = 0;
    static void refresh()
    {
        if (rr_lag::inputs.load() == inputsSeen) return;
        inputsSeen = rr_lag::inputs;
        if (!racingNow || !ram) return;
        const Game g = look();
        if (!g.racing || g.paused) return;
        padTick(g); raceControls(g, true);
    }
    static void draw(uint8_t *memory, Rectangle picture)
    {
        static const bool off = [] { const char *v = std::getenv("PS2_TOUCH"); return v && *v == '0'; }();
        if (off) return;
        backNow = std::exchange(backDowns, 0) > 0; tapNow = std::exchange(tapDowns, 0) > 0;
        ram = memory; screen = whole = picture;
        if (const float w = picture.height * 4 / 3; w < picture.width - 1 && rr_gfx::get(rr_gfx::gScreen) != 4) { screen.x += (picture.width - w) / 2; screen.width = w; } // the flat menus sit in the middle
        W = float(GetScreenWidth()); H = float(GetScreenHeight());
        double subAt = GetTime(); const auto sub = [&](int i) { const double n = GetTime(); rr_touch::slowSub[i] = (n - subAt) * 1000; subAt = n; };
        prepare(); sub(0);
        if (static bool once = false; !once) { once = true; loadLayout(); findMenuPictures(); startSaves(); }
        static int lastMode = -1;
        const Game g = look(); sub(1);
        saveTick(g); sub(2); markTick(); sub(3);
        {
            const auto &s = rr_hud::place[rr_hud::eSteer]; const float x = s.x * W, half = 0.27f * s.s * H, tall = 0.20f * s.s * H;
            const bool l = x - half < 0.10f * W, r = x + half > 0.90f * W;
            if (g.racing && !g.paused && !padMode && !s.off && !replaying() && (l || r)) android_display::edge::keep(l ? 0 : int(x), std::max(0, int(s.y * H - tall)), l ? int(x) : int(W), std::min(int(H), int(s.y * H + tall)));
            else android_display::edge::keep(0, 0, 0, 0);
        }
        padTick(g); fadeTick(!g.racing); focusMove(); sub(4); reportTick(g); sub(5);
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
        if (mode == 1) editing = false; // the layout editor opens from the pause menu, the settings or the front menus
        if (mode != 2 && !frontSettings) pausePage = pMain;
        if (g.racing || rr_touch::fresh(rr_touch::menu.listTime)) rr_lang::loading = 0;
        if (static int shown = -1; shown != rr_gfx::get(rr_gfx::gCounter)) android_overlay::mode = shown = rr_gfx::get(rr_gfx::gCounter);
        if (mode != 1) rr_touch::stunt = 0;
        if (panelMoved && std::none_of(fingers.begin(), fingers.end(), [](const Finger &f) { return f.role == kPanel; })) { panelMoved = false; saveLayout(); }
        autoGraphics(); autoResolution(mode); sub(6);
        gyro::tick((mode == 1 || mode == 2) && rr_gfx::get(rr_gfx::gGyro));
        gyro::settle(mode == 1 && g.clock < 3600, mode == 2, padMode);
        racingNow = false; inputsSeen = rr_lag::inputs;
        if (mode == 0) roomTick();
        sub(7);
        // this phone lost the internet in an online race (rumble_net.inl): pause, then the pause list's Quit Race (row 4) with its yes
        if (const int q = rr_net::autoQuit.load(); q == 1 && mode == 1) { race.pulse[kPause] = GetTime() + 0.12; rr_net::autoQuit = 2; }
        else if (q == 2 && mode == 2) { ask(3, 4u | 2u << 4, 0x40); rr_net::autoQuit = 0; }
        else if (q && mode == 0) rr_net::autoQuit = 0;
        if (reportPage && (mode != 1 || GetTime() - reportSince > 1.5)) reportScreen();
        else if (gpuNote()) {}
        else if (mode == 1) { raceControls(g); racingNow = true; }
        else if (editing) editor();
        else if (padPage) padScreen();
        else if (mode == 2) { broad = 1.16f; pauseMenu(); broad = 1; } // the game's pixels are wider than high
        else if (frontSettings)
        {
            // over the main menu the game's own words stay hidden (as when opened from there), also when the page came back by itself (left a room, a race over)
            if (const uint32_t fe = peek<uint32_t>(0x1f28fc) & 0x1ffffff; fe >= 0x100000 && fe < 0x1fff000 && peek<uint16_t>(fe) == 100) rr_touch::front = 2;
            broad = 1.10f; italic = true; settingsList(); broad = 1; italic = false;
        }
        else if (sub(8), reportQuestion() || updateQuestion() || introMenu() || (sub(8), frontMenu()) || resultMenu()) { sub(9); } // the question first: a game stuck at the opening can still send its freeze
        else
        {
            broad = 1.10f; loadingWords(); broad = 1;
            if (rr_touch::front != 1) rr_touch::front = 0;
            menuControls(false);
        }
        if (mode) rr_touch::front = 0;
        if (mode == 1 && lookingBack() && GetTime() - race.rearAt < 3)
        {
            const char *note = rr_lang::indonesian() ? "Melihat ke belakang. Ketuk spion atau kamera untuk kembali." : "Looking back. Tap the mirror or the camera to return.";
            const float size = 0.040f * H, wide = wordWidth(note, size) + 0.06f * H;
            DrawRectangleRounded({W / 2 - wide / 2, 0.20f * H, wide, size * 1.8f}, 0.4f, 6, Color{4, 4, 16, 190});
            say(note, W / 2, 0.20f * H + size * 0.9f, size, kYellow, true);
        }
        if (static double since = -10; mode == 1 && replaying()) // where the buttons went
        {
            if (since < 0) since = GetTime();
            if (!padMode && GetTime() - since < 3 && GetTime() > replayShown)
            {
                const char *note = rr_lang::indonesian() ? "Ketuk layar untuk tombol jeda dan kamera." : "Tap the screen for the pause and camera buttons.";
                const float size = 0.036f * H, wide = wordWidth(note, size) + 0.06f * H;
                DrawRectangleRounded({W / 2 - wide / 2, 0.20f * H, wide, size * 1.8f}, 0.4f, 6, Color{4, 4, 16, 150});
                say(note, W / 2, 0.20f * H + size * 0.9f, size, Color{255, 255, 255, 230}, true);
            }
        }
        else if (mode != 2) since = -10;
        if (mode == 0 && GetTime() - autoNoteAt < 6) // above the result screen's buttons, on its own dark strip (they were under it)
        {
            const float size = 0.040f * H, wide = wordWidth(autoNote.c_str(), size) + 0.06f * H;
            DrawRectangleRounded({W / 2 - wide / 2, 0.035f * H, wide, size * 1.6f}, 0.4f, 8, Color{0, 0, 0, 200});
            say(autoNote.c_str(), W / 2, 0.035f * H + size * 0.3f, size, kYellow, true);
        }
        focusDone(); reportButton(g); watermark();
        if (static double next = 0; mode == 1 && std::getenv("PS2_TOUCH_LOG") && GetTime() > next)
        {
            next = GetTime() + 0.25;
            RUNTIME_LOG("[touch] masks=" << std::hex << g.masks[0] << "," << g.masks[6] << "," << g.masks[11] << std::dec << " view=" << peek<uint32_t>(0x1f1c6c) << " speed=" << g.speed << " clock=" << g.clock << " air=" << race.air << " wheels=" << g.wheels << " time=" << g.airTime << " left=" << g.airLeft << " height=" << g.height << " stunt=" << rr_touch::stunt.load() << " parked=" << race.parked << " fingers=" << fingers.size() << " heading=" << [] { const uint32_t o = peek<uint32_t>(0x1f1ca8); return o >= 0x100000 && o < 0x1fff000 ? std::atan2(peek<float>(o + 0x20), peek<float>(o + 0x28)) : 0.0f; }() << " state=" << std::hex << rr_touch::state.load() << std::dec << std::endl);
        }
    }
}
#endif
