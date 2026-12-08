#pragma once
// local: the game's and our own texts in Indonesian. English is the key; a text without an entry stays as it is.
#include "rr_gfx.h"
#include <string_view>
#include <unordered_map>
namespace rr_lang
{
    inline std::atomic<int> loading{0}; // the loading picture last read from the disc (1 HELP1 .. 12, 0 another one)
    inline bool indonesian() { return rr_gfx::get(rr_gfx::gLang) == 1; }
    inline const char *find(std::string_view english)
    {
        static const std::unordered_map<std::string_view, const char *> table = {
#include "../src/lib/rumble_lang_table.inl"
        };
        const auto it = table.find(english);
        return it == table.end() ? nullptr : it->second;
    }
    inline const char *tr(const char *english)
    {
        if (!indonesian()) return english;
        const char *t = find(english);
        return t ? t : english;
    }
    inline void read(std::string_view path)
    {
        static constexpr std::string_view names[] = {"HELP1.LSC", "HELP2.LSC", "HELP3.LSC", "HELPX1.LSC", "HELPX2.LSC", "HELPX3.LSC", "HELPX4.LSC", "HELPX5.LSC", "HELPX6A.LSC", "HELPX6B.LSC", "HELPX6C.LSC", "HELPX7.LSC"};
        if (const size_t end = path.find(';'); end != path.npos) path = path.substr(0, end);
        if (path.size() < 4 || path.substr(path.size() - 4) != ".LSC") return;
        int which = 0;
        for (int i = 0; i < 12; ++i) if (path.size() >= names[i].size() && path.substr(path.size() - names[i].size()) == names[i]) which = i + 1;
        loading = which;
    }
}
