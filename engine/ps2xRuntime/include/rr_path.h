#pragma once
// local: where the game keeps its files on Android. The visible folder RumbleRacing on the phone's storage once the player
// allows "all files access" (Android hides Android/data from file managers); the app's own folder before that, or if they say no.
#include <atomic>
#include <cstdio>
#include <string>
#include <sys/stat.h>
#if defined(_WIN32) // PC builds include this too; the paths are only used on Android
#include <direct.h>
#include <io.h>
#define mkdir(path, mode) _mkdir(path)
#define access _access
#define F_OK 0
#else
#include <unistd.h>
#endif

namespace rr_path
{
    inline constexpr const char *kOld = "/storage/emulated/0/Android/data/com.rumble.port/files/", *kNew = "/storage/emulated/0/RumbleRacing/";
    inline std::atomic<bool> visible{false};
    inline bool canUseVisible() // writing a file is the only sure test: without the permission the folder may exist and still refuse
    {
        mkdir(kNew, 0775);
        const std::string probe = std::string(kNew) + ".probe";
        FILE *f = std::fopen(probe.c_str(), "w"); if (!f) return false;
        std::fclose(f); std::remove(probe.c_str());
        // Keep the menu pictures and save pictures out of the phone's gallery.
        const std::string hide = std::string(kNew) + ".nomedia";
        if (access(hide.c_str(), F_OK) != 0) if (FILE *h = std::fopen(hide.c_str(), "w")) std::fclose(h);
        return true;
    }
    // The SD card (#1242): the player may keep everything there instead (Settings > Data storage). The phone's folder keeps a
    // note, .sdcard, with the card's folder; without the card (taken out) the phone's folder serves again.
    inline std::string sd; // "" = the phone
    inline std::string base() { return visible ? kNew : kOld; }
    inline bool writable(const std::string &d) // makes the folders on the way, then a file is the only sure test
    {
        for (size_t at = 1; (at = d.find('/', at)) != std::string::npos; ++at) mkdir(d.substr(0, at).c_str(), 0775);
        const std::string probe = d + ".probe";
        FILE *f = std::fopen(probe.c_str(), "w"); if (!f) return false;
        std::fclose(f); std::remove(probe.c_str()); return true;
    }
    inline std::string noted(const std::string &name) // the first line of a small file in the phone's folder
    {
        char line[512]{}; FILE *f = std::fopen((base() + name).c_str(), "r"); if (!f) return {};
        if (!std::fgets(line, sizeof line, f)) line[0] = 0; std::fclose(f);
        std::string v = line; while (!v.empty() && (v.back() == 10 || v.back() == 13)) v.pop_back(); return v;
    }
    inline void note(const std::string &name, const std::string &v) // empty: removed
    {
        if (v.empty()) { std::remove((base() + name).c_str()); return; }
        if (FILE *f = std::fopen((base() + name).c_str(), "w")) { std::fputs(v.c_str(), f); std::fclose(f); }
    }
    inline bool pick()
    {
        visible = canUseVisible(); sd.clear();
        if (const std::string card = noted(".sdcard"); !card.empty() && access(card.c_str(), F_OK) == 0 && writable(card)) sd = card;
        return visible;
    }
    inline std::string dir() { return !sd.empty() ? sd : base(); }
    inline std::string file(const char *name) { return dir() + name; }
}
