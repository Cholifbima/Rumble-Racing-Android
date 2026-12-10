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
    inline bool pick() { visible = canUseVisible(); return visible; }
    inline std::string dir() { return visible ? kNew : kOld; }
    inline std::string file(const char *name) { return dir() + name; }
}
