#pragma once
// local: the player's graphics settings, kept in graphics.cfg. Read by the window, the GS and the guest threads.
#if defined(__ANDROID__)
#include <sys/system_properties.h>
#endif
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#if defined(__ANDROID__)
#include "rr_path.h"
#include <unistd.h>
#endif
#include <cstdint>
namespace rr_gfx
{
    enum Id { gRes, gScreen, gFps, gCounter, gDetail, gHd, gFilter, gAniso, gFog, gShadow, gSkid, gDust, gGlow, gSun, gBlur, gLang, gGyro, gTilt, gReport, gReportAsked, gStuntAssist, gStick, gAutoSteer, gFixedStick, gPedalSlide, gAutoRes, gVersion, gUpdate, gLoud, gFilms, gRearHold, gCount };
    struct Option { const char *key, *label; int count, first; const char *names[6]; };
    // Defaults: the owner's own settings for the open test (gyro and bug reports stay off until the player turns them on).
    inline constexpr Option kOption[gCount] = {
        {"resolution", "Resolution", 6, 5, {"512 x 448 (PS2)", "1024 x 896", "1536 x 896", "1536 x 1344", "2048 x 1344", "2560 x 1792"}},
        {"screen", "Screen", 5, 0, {"Widescreen", "21:9", "16:9", "4:3 original", "4:3 stretched"}},
        {"fps", "Frame rate", 5, 0, {"60 FPS", "30 FPS", "90 FPS", "120 FPS", "45 FPS"}}, // shown in the order of kFpsOrder
        {"counter", "FPS counter", 3, 1, {"Off", "FPS only", "Full"}},
        {"detail", "World detail", 4, 1, {"Low", "Medium", "Original", "Maximum"}},
        {"hd_textures", "HD textures", 2, 1, {"Off", "On"}},
        {"filter", "Texture filter", 2, 1, {"Pixels", "Smooth"}},
        {"anisotropic", "Road sharpness", 5, 2, {"Off", "2x", "4x", "8x", "16x"}},
        {"fog", "Fog", 2, 1, {"Off", "On"}},
        {"shadows", "Car shadows", 2, 1, {"Off", "On"}},
        {"skid_marks", "Skid marks", 2, 1, {"Off", "On"}},
        {"dust", "Dust, debris and fire", 2, 1, {"Off", "On"}},
        {"glow", "Light glow", 2, 1, {"Off", "On"}},
        {"sun", "Sun glare", 2, 1, {"Off", "On"}},
        {"motion_blur", "Motion blur", 2, 1, {"Off", "On"}},
        {"language", "Language", 2, 1, {"English", "Indonesia"}},
        {"gyro", "Gyro steering", 2, 0, {"Off", "On"}},
        {"gyro_sensitivity", "Gyro sensitivity", 5, 2, {"Very low", "Low", "Medium", "High", "Very high"}},
        {"bug_reports", "Bug reports", 2, 0, {"Off", "On"}},
        {"bug_reports_asked", "", 2, 0, {"No", "Yes"}},
        {"stunt_assist", "Stunt assist", 2, 0, {"Off", "On"}},
        {"steer_stick", "Steering", 3, 0, {"Arrows", "Analog stick", "Arrows + stick"}},
        {"auto_steer", "Auto steer", 2, 0, {"Off", "On"}},
        {"fixed_stick", "Fixed stick", 2, 0, {"Off", "On"}},
        {"slide_pedals", "Slide gas, brake and drift", 2, 1, {"Off", "On"}}, // was pedal_slide (off by default)
        {"auto_res", "Auto quality", 2, 1, {"Off", "On"}}, // lowers gRes after a race the GPU could not keep up with, gDetail after one the CPU could not
        {"build_version", "Build version", 2, 0, {"Off", "On"}}, // the version and build in the top left corner
        {"update_check", "Check for updates", 2, 1, {"Off", "On"}}, // a newer release on GitHub, told when the app opens (android_update.inl)
        {"loudness", "Loudness", 3, 1, {"PS2", "Loud", "Extra loud"}}, // the game's own sound is about 4 dB under other phone games (ps2_audio.cpp)
        {"films", "Films", 2, 1, {"4:3 original", "Full screen"}}, // the EA logo and the intro, stretched to the screen's shape (#386)
        {"rear_hold", "Look back button", 2, 0, {"Tap on, tap off", "Hold"}}}; // the mirror button: a switch, or only while held
    inline constexpr int kFpsOrder[5] = {1, 4, 0, 2, 3}; // 30, 45, 60, 90, 120 (45 came later: the numbers in graphics.cfg stay)
    inline int turned(Id id, int v, int d) // the value after a step of d
    {
        if (id != gFps) return (v + d + kOption[id].count) % kOption[id].count;
        int at = 0; for (int i = 0; i < 5; ++i) if (kFpsOrder[i] == v) at = i;
        return kFpsOrder[(at + d + 5) % 5];
    }
    struct Scale { unsigned x, y; };
    inline constexpr Scale kScale[6] = {{1, 1}, {2, 2}, {3, 2}, {3, 3}, {4, 3}, {5, 4}};
    // Dust and fire are on in every one: without them the wheels do not burn after a power-up (players took it for a bug).
    // Everything a preset decides; the screen shape, the fps limit and the counter stay the player's.
    inline constexpr int kPresets = 5;
    inline constexpr const char *kPresetName[kPresets] = {"Very low", "Low", "Medium", "High", "Ultra"};
    inline constexpr Id kPresetIds[] = {gRes, gDetail, gHd, gFilter, gAniso, gFog, gShadow, gSkid, gDust, gGlow, gSun, gBlur};
    inline constexpr int kPreset[kPresets][12] = {
{0, 0, 0, 1, 0, 1, 0, 0, 1, 0, 0, 0}, {1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 0}, {2, 2, 0, 1, 1, 1, 1, 1, 1, 1, 0, 0},
        {3, 2, 0, 1, 2, 1, 1, 1, 1, 1, 1, 1}, {4, 3, 1, 1, 4, 1, 1, 1, 1, 1, 1, 1}};

#if defined(__ANDROID__)
    inline std::string kFile_() { return rr_path::file("graphics.cfg"); }
#define RR_GFX_FILE kFile_().c_str()
#else
    inline constexpr const char *kFile = "graphics.cfg";
#define RR_GFX_FILE kFile
#endif
    inline std::atomic<int> value[gCount];
    // Under about 4.6 GB the game runs lean: Vulkan gives memory back sooner, fewer pictures stay, smaller wide menu pictures.
    inline bool smallRam()
    {
        static const bool small = [] { if (const char *e = std::getenv("PS2_SMALL_RAM")) return *e == '1';
#if defined(_WIN32)
            return false;
#else
            const long pages = sysconf(_SC_PHYS_PAGES), size = sysconf(_SC_PAGESIZE); return pages > 0 && size > 0 && (uint64_t(pages) * uint64_t(size) >> 20) < 4600;
#endif
        }();
        return small;
    }
    inline std::atomic<int> tier{-1}; // the phone's tier (android_touch.inl phoneTier, 0..5), -1 not known yet
    // The highest resolution the phone's tier would pick (choose(): the presets' index equals the tier, 5 the owner's).
    inline int tierRes() { const int t = tier.load(); return t < 0 ? 5 : t; }
#if defined(__ANDROID__)
    inline bool phoneIndonesian()
    {
        char l[PROP_VALUE_MAX]{}; __system_property_get("persist.sys.locale", l); if (!*l) __system_property_get("ro.product.locale", l);
        for (const char *t : {"in", "id", "ms", "jv", "su"}) if (!std::strncmp(l, t, 2) && (l[2] == '-' || l[2] == '_' || !l[2])) return true;
        return false;
    }
#endif
    inline std::atomic<bool> fresh{false}; // no settings file yet: the first start picks them from the phone
    inline void load()
    {
        static std::once_flag once;
        std::call_once(once, [] {
            for (int i = 0; i < gCount; ++i) value[i] = kOption[i].first;
            if (const char *p = std::getenv("PS2_HW_SCALE"))
            {
                unsigned a = 1, b = 0; const int n = std::sscanf(p, "%u,%u", &a, &b); if (n < 2) b = a;
                for (int i = 0; i < 6; ++i) if (kScale[i].x <= a && kScale[i].y <= b) value[gRes] = i;
            }
            FILE *f = std::fopen(RR_GFX_FILE, "r"); fresh = !f;
#if defined(__ANDROID__)
            // First start: Indonesian only on a phone set to it or to a language close to it, English on any other (#483: a Spanish
            // player got Indonesian). The setup screens ask the same question.
            if (fresh) value[gLang] = phoneIndonesian();
#endif
            if (f)
            {
                char row[96], key[48]; int v; bool dustKnown = false;
                while (std::fgets(row, sizeof row, f))
                    if (std::sscanf(row, "%47[^=]=%d", key, &v) == 2)
                    {
                        dustKnown = dustKnown || !std::strcmp(key, "dust_in_presets");
                        for (int i = 0; i < gCount; ++i)
                            if (!std::strcmp(key, kOption[i].key) && v >= 0 && v < kOption[i].count) value[i] = v;
                    }
                std::fclose(f);
                // Once: up to 1.0.2 the two lowest presets had dust and fire off. Where the rest is still one of them (the
                // resolution and the world detail may have been lowered by themselves), the player never chose that.
                if (!dustKnown && !value[gDust])
                    for (int p = 0; p < 2; ++p)
                    {
                        bool same = true;
                        for (int i = 2; i < 12; ++i) same = same && (kPresetIds[i] == gDust || value[kPresetIds[i]] == kPreset[p][i]);
                        if (same) value[gDust] = 1;
                    }
            }
        });
    }
    inline int get(Id id) { return value[id].load(std::memory_order_relaxed); }
    inline void save()
    {
        if (FILE *f = std::fopen(RR_GFX_FILE, "w"))
        {
            for (int i = 0; i < gCount; ++i) std::fprintf(f, "%s=%d\n", kOption[i].key, value[i].load());
            std::fprintf(f, "dust_in_presets=1\n");
            std::fclose(f);
        }
    }
    // The owner's own settings, the top of the automatic choice (above the Ultra preset in resolution only).
    inline constexpr int kOwner[12] = {5, 1, 1, 1, 2, 1, 1, 1, 1, 1, 1, 1};
    inline void choose(int tier) // 0..4 like the presets; 5 = the owner's
    {
        const int *row = tier >= 5 ? kOwner : kPreset[tier < 0 ? 0 : tier];
        for (int i = 0; i < 12; ++i) value[kPresetIds[i]] = row[i];
        save();
    }
    inline int preset()
    {
        for (int p = 0; p < kPresets; ++p)
        {
            bool same = true;
            for (int i = 0; i < 12; ++i) same = same && get(kPresetIds[i]) == kPreset[p][i];
            if (same) return p;
        }
        return -1;
    }
    inline void usePreset(int p) { for (int i = 0; i < 12; ++i) value[kPresetIds[i]] = kPreset[p][i]; }
}
