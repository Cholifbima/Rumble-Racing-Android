// local: the first start. The game's data is not part of the app: the player puts an image of their own disc (.bin, .iso or .chd, USA SLUS-20174)
// in the app's folder, and its files are unpacked to files/disc. Included by ps2_runtime.cpp after android_touch.inl; called by main().
#if defined(__ANDROID__)
#include <functional>
#include "rr_path.h"
#include <sys/system_properties.h>
#include <android/api-level.h>
// Android 8 has no iconv in its libc and libavcodec.so asks for it (subtitles only, never used here): found in this library.
extern "C"
{
    __attribute__((visibility("default"), used)) void *iconv_open(const char *, const char *) { return reinterpret_cast<void *>(-1); }
    __attribute__((visibility("default"), used)) size_t iconv(void *, char **, size_t *, char **, size_t *) { return size_t(-1); }
    __attribute__((visibility("default"), used)) int iconv_close(void *) { return 0; }
}
#include <map>
#include <thread>
#include "rr_pack_make.h"
#include "libchdr/chd.h"
namespace android_setup
{
    // A .bin (2352-byte sectors), an .iso (2048) or a .chd (MAME's compressed image, chdman createcd or createdvd; read with
    // libchdr): a CD frame holds 2448 bytes (2352 + subcode), raw with its sync and header or the 2048 data alone; a DVD unit 2048.
    struct Disc
    {
        static constexpr uint8_t sync[12] = {0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0};
        FILE *f = nullptr; int sector = 2048, skip = 0;
        chd_file *chd = nullptr; std::vector<uint8_t> hunk; uint32_t unit = 0, perHunk = 0, hunks = 0, held = UINT32_MAX;
        ~Disc() { if (chd) chd_close(chd); if (f) std::fclose(f); }
        bool read(uint32_t lba, uint8_t *to)
        {
            if (!chd) return !fseeko(f, off_t(lba) * sector + skip, SEEK_SET) && std::fread(to, 1, 2048, f) == 2048;
            const uint32_t h = lba / perHunk;
            if (h >= hunks) return false;
            if (h != held) { held = UINT32_MAX; if (chd_read(chd, h, hunk.data()) != CHDERR_NONE) return false; held = h; }
            const uint8_t *frame = hunk.data() + size_t(lba % perHunk) * unit;
            std::memcpy(to, frame + (unit >= 2352 && !std::memcmp(frame, sync, 12) ? (frame[15] == 2 ? 24 : 16) : 0), 2048);
            return true;
        }
        bool openChd()
        {
            if (chd_open_file(f, CHD_OPEN_READ, nullptr, &chd) != CHDERR_NONE) { chd = nullptr; return false; }
            const chd_header *h = chd_get_header(chd);
            unit = h->unitbytes ? h->unitbytes : 2448; perHunk = h->hunkbytes / std::max<uint32_t>(unit, 1); hunks = h->totalhunks;
            if (unit < 2048 || !perHunk) return false;
            hunk.resize(h->hunkbytes);
            RUNTIME_LOG("[setup] CHD version " << h->version << ", " << hunks << " hunks of " << h->hunkbytes << " bytes, " << unit << " a sector" << std::endl);
            return true;
        }
        bool open(const std::string &path)
        {
            f = android_pick::openFile(path); if (!f) return false;
            uint8_t h[16]{}, d[2048];
            if (std::fread(h, 1, 16, f) != 16) return false;
            if (!std::memcmp(h, "MComprHD", 8)) { std::rewind(f); if (!openChd()) return false; }
            else if (!std::memcmp(h, sync, 12)) { sector = 2352; skip = h[15] == 2 ? 24 : 16; }
            return read(16, d) && !std::memcmp(d + 1, "CD001", 5);
        }
    };
    struct Item { std::string name; uint32_t lba, size; };
    static uint32_t u32(const uint8_t *p) { uint32_t v; std::memcpy(&v, p, 4); return v; }
    static bool walk(Disc &disc, uint32_t lba, uint32_t size, const std::string &base, std::vector<Item> &out, int depth = 0)
    {
        if (depth > 6 || size > 1u << 20) return false;
        uint8_t d[2048];
        for (uint32_t s = 0; s < (size + 2047) / 2048; ++s)
        {
            if (!disc.read(lba + s, d)) return false;
            for (uint32_t p = 0; p + 34 < 2048 && d[p];)
            {
                const uint32_t n = d[p], length = d[p + 32];
                if (n < 34 || p + n > 2048 || 33 + length > n) return false;
                std::string name(reinterpret_cast<char *>(d + p + 33), length); name = name.substr(0, name.find(';'));
                if (length > 1 || (d[p + 33] > 1))
                {
                    if (name.empty() || name == "." || name == ".." || name.find_first_of("/\\:") != name.npos || out.size() > 5000) return false;
                    if (d[p + 25] & 2) { if (!walk(disc, u32(d + p + 2), u32(d + p + 10), base + name + "/", out, depth + 1)) return false; }
                    else out.push_back({base + name, u32(d + p + 2), u32(d + p + 10)});
                }
                p += n;
            }
        }
        return true;
    }
    // The look of the game's own menus (yellow on dark blue, framed boxes), before any of its pictures or fonts exist: the phone's font.
    static bool indo()
    {
        static int v = -1; std::error_code ec;
        if (v < 0)
        {
            if (std::filesystem::exists(rr_path::file("graphics.cfg"), ec)) v = rr_lang::indonesian();
            else v = rr_gfx::phoneIndonesian();
        }
        return v == 1;
    }
    static const char *T(const char *en)
    {
        static const std::pair<const char *, const char *> table[] = {
            {"Preparing the game", "Menyiapkan game"}, {"This happens only once. Keep the app open.", "Hanya sekali. Biarkan aplikasi tetap terbuka."},
            {"Moving the game's files", "Memindahkan file game"}, {"To the folder RumbleRacing. This happens only once.", "Ke folder RumbleRacing. Hanya sekali."},
            {"The game keeps its files in the folder RumbleRacing on this phone, so you can see them.", "Game menyimpan filenya di folder RumbleRacing di penyimpanan HP, supaya bisa kamu lihat."},
            {"Android asks you to allow \"All files access\" for that.", "Untuk itu Android meminta izin \"Akses semua file\"."},
            {"Choose your disc", "Pilih file disk"}, {"Choose from a folder", "Pilih dari Folder"}, {"This file cannot be read. Copy it to the phone's storage first.", "File ini tidak bisa dibaca. Salin dulu ke penyimpanan HP."}, {"Looking for disc images", "Mencari file disk"}, {"still being copied", "masih disalin"}, {"not Rumble Racing USA", "bukan Rumble Racing USA"},
            {"Put the .bin, .iso or .chd of your own disc (USA, SLUS-20174) in the folder RumbleRacing or Download on this phone, then choose it here.", "Taruh file .bin, .iso atau .chd dari disk milikmu (USA, SLUS-20174) di folder RumbleRacing atau Download di HP ini, lalu pilih di sini."},
            {"Copy the .bin, .iso or .chd of your own disc (USA, SLUS-20174) with a USB cable to Android / data / com.rumble.port / files, then choose it here.", "Salin file .bin, .iso atau .chd dari disk milikmu (USA, SLUS-20174) lewat kabel USB ke Android / data / com.rumble.port / files, lalu pilih di sini."},
            {"How to install", "Cara memasang"}, {"Compressed: about 310 MB on the phone, takes a few minutes.", "Dikompres: sekitar 310 MB di HP, butuh beberapa menit."},
            {"Plain: about 520 MB, faster.", "Biasa: sekitar 520 MB, lebih cepat."}, {"Compressed", "Kompres"}, {"Plain", "Biasa"}, {"Back", "Kembali"},
            {"Compressing the game", "Mengompres game"}, {"The game is installed", "Game sudah terpasang"},
            {"The disc image is no longer needed. Delete it to free space?", "File disk sudah tidak diperlukan. Hapus supaya hemat ruang?"}, {"Delete", "Hapus"}, {"Keep", "Simpan"},
            {"Android asks you to allow access to the storage for that.", "Untuk itu Android meminta izin penyimpanan. Pilih \"Izinkan\"."},
            {"Allow", "Izinkan"}, {"Open settings again", "Buka pengaturan lagi"}, {"Keep it hidden", "Biarkan tersembunyi"},
            {"The game's data is not included. Use your own disc (USA, SLUS-20174).", "Data game tidak disertakan. Pakai disk milikmu sendiri (USA, SLUS-20174)."},
            {"Put its .bin, .iso or .chd in the folder RumbleRacing or Download on this phone.", "Taruh file .bin, .iso atau .chd-nya di folder RumbleRacing atau Download di HP ini."},
            {"Copy its .bin, .iso or .chd with a USB cable from a computer to this folder:", "Salin file .bin, .iso atau .chd lewat kabel USB dari komputer ke folder ini:"},
            {"Internal storage / RumbleRacing", "Penyimpanan internal / RumbleRacing"},
            {"The game starts by itself when the copy is complete.", "Game mulai sendiri setelah file selesai disalin."},
            {"Waiting for the file", "Menunggu file"}, {"This file is not a disc image.", "File ini bukan image disk."},
            {"The disc image is damaged.", "Image disk rusak."}, {"This is not Rumble Racing USA (SLUS-20174).", "Ini bukan Rumble Racing USA (SLUS-20174)."},
            {"Cannot write. Is the storage full?", "Tidak bisa menulis. Penyimpanan penuh?"}, {"Copying failed. Is the storage full?", "Gagal menyalin. Penyimpanan penuh?"},
            {"This is a different version of the game.", "Ini versi game yang berbeda."},
            {"Checking for a new version", "Mengecek versi baru"}, {"A new version is out", "Versi baru tersedia"}, {"Later", "Nanti"}, {"Cancel", "Batal"}, {"Open", "Buka"},
            {"Downloading", "Mengunduh"}, {"Checking the file", "Memeriksa file"}, {"Open the release page on GitHub to download the APK.", "Buka halaman rilis di GitHub untuk mengunduh APK."},
            {"Tap Update on Android's screen, then open the game again.", "Ketuk Update di layar Android. Setelah selesai, buka lagi gamenya."},
            {"The download failed. Try later or use GitHub.", "Unduhan gagal. Coba lagi nanti atau unduh lewat GitHub."},
            {"The file was not right and was not installed. Try GitHub.", "File unduhan tidak cocok, jadi tidak dipasang. Coba lewat GitHub."},
            {"Android could not install it. Try GitHub.", "Android tidak bisa memasangnya. Coba lewat GitHub."}};
        if (indo()) for (const auto &p : table) if (!std::strcmp(p.first, en)) return p.second;
        return en;
    }
    static constexpr Color kGold{255, 230, 0, 255}, kWords{240, 240, 240, 255}, kWarn{255, 150, 70, 255};
    // LoadFontFromMemory, with an atlas that always fits. raylib's own one is too small for Roboto at 96 px (1024x512, full at
    // '}'), and the place of the first letter left out stays uninitialised memory: ImageFromImage then read anywhere, a crash
    // by luck on any phone (#235, Xiaomi). Here rows are laid out first and the height follows; every place is set.
    static Font loadFont(const unsigned char *data, int size)
    {
        constexpr int px = 96, count = 95, pad = 4, width = 1024;
        Font f{}; f.baseSize = px; f.glyphCount = count; f.glyphPadding = pad;
        f.glyphs = LoadFontData(data, size, px, nullptr, count, FONT_DEFAULT);
        if (!f.glyphs) return Font{};
        f.recs = static_cast<Rectangle *>(MemAlloc(count * sizeof(Rectangle)));
        int x = pad, y = pad, row = 0;
        for (int i = 0; i < count; ++i)
        {
            const Image &g = f.glyphs[i].image; const bool drawn = g.data && g.width > 0 && g.height > 0 && g.width <= width - 2 * pad;
            const int w = drawn ? g.width : 0, h = drawn ? g.height : 0;
            if (x + w + pad > width) { x = pad; y += row + 2 * pad; row = 0; }
            f.recs[i] = Rectangle{float(x), float(y), float(w), float(h)};
            x += w + 2 * pad; row = std::max(row, h);
        }
        int height = 64; while (height < y + row + pad) height *= 2;
        std::vector<unsigned char> atlas(size_t(width) * height * 2); // white, the letter in alpha
        for (size_t i = 0; i < atlas.size(); i += 2) atlas[i] = 255;
        for (int i = 0; i < count; ++i)
            for (int v = 0; v < int(f.recs[i].height); ++v)
                for (int u = 0; u < int(f.recs[i].width); ++u)
                    atlas[((size_t(f.recs[i].y) + v) * width + size_t(f.recs[i].x) + u) * 2 + 1] = static_cast<const unsigned char *>(f.glyphs[i].image.data)[v * f.glyphs[i].image.width + u];
        f.texture = LoadTextureFromImage(Image{atlas.data(), width, height, 1, PIXELFORMAT_UNCOMPRESSED_GRAY_ALPHA});
        return f;
    }
    static Font uiFont()
    {
        static Font f{}; static bool tried = false;
        if (!tried)
        {
            tried = true;
            for (const char *p : {"/system/fonts/RobotoStatic-Regular.ttf", "/system/fonts/Roboto-Regular.ttf", "/system/fonts/DroidSans.ttf"})
                if (FILE *in = std::fopen(p, "rb")) // raylib's own file reading looks inside the APK only
                {
                    std::vector<unsigned char> d; unsigned char part[65536];
                    while (const size_t n = std::fread(part, 1, sizeof part, in)) d.insert(d.end(), part, part + n);
                    std::fclose(in);
                    if (!d.empty() && (f = loadFont(d.data(), int(d.size()))).texture.id) { GenTextureMipmaps(&f.texture); SetTextureFilter(f.texture, TEXTURE_FILTER_TRILINEAR); break; }
                }
            if (!f.texture.id) f = GetFontDefault();
        }
        return f;
    }
    static float textWidth(const char *t, float size) { return MeasureTextEx(uiFont(), t, size, size * 0.02f).x; }
    static void text(const char *t, float x, float y, float size, Color c, bool centred = true, bool bold = true)
    {
        if (centred) x -= textWidth(t, size) / 2;
        const float d = size * 0.06f;
        DrawTextEx(uiFont(), t, {x + d, y + d}, size, size * 0.02f, Color{0, 0, 0, uint8_t(c.a * 0.8f)});
        DrawTextEx(uiFont(), t, {x, y}, size, size * 0.02f, c);
        if (bold) DrawTextEx(uiFont(), t, {x + size * 0.025f, y}, size, size * 0.02f, c);
    }
    static std::vector<std::string> wrapText(const std::string &t, float size, float width)
    {
        std::vector<std::string> rows; std::string row, word;
        const auto flush = [&] { if (!word.empty()) { const std::string tryRow = row.empty() ? word : row + " " + word; if (!row.empty() && textWidth(tryRow.c_str(), size) > width) { rows.push_back(row); row = word; } else row = tryRow; word.clear(); } };
        for (const char c : t) if (c == ' ') flush(); else word += c;
        flush(); if (!row.empty()) rows.push_back(row);
        return rows;
    }
    static void frame(Rectangle b, float k) // dark glass in a silver frame with the game's yellow corners
    {
        DrawRectangleRec(b, Color{4, 4, 10, 215});
        DrawRectangleLinesEx({b.x - 3 * k, b.y - 3 * k, b.width + 6 * k, b.height + 6 * k}, 2 * k, Color{70, 76, 92, 255});
        DrawRectangleLinesEx(b, 1.5f * k, Color{205, 212, 224, 255});
        DrawRectangleGradientV(int(b.x), int(b.y), int(b.width), int(b.height * 0.35f), Color{255, 255, 255, 18}, Color{255, 255, 255, 0});
        const float c = 14 * k, r = b.x + b.width, d = b.y + b.height;
        DrawTriangle({r - c, b.y - 3 * k}, {r + 3 * k, b.y + c}, {r + 3 * k, b.y - 3 * k}, kGold);
        DrawTriangle({b.x - 3 * k, d - c}, {b.x - 3 * k, d + 3 * k}, {b.x + c, d + 3 * k}, kGold);
    }
    static float panelBottom = 0;
    static bool button(Rectangle r, const char *label, bool bright)
    {
        const float h = float(GetScreenHeight()); const bool inside = CheckCollisionPointRec(GetMousePosition(), r), down = inside && IsMouseButtonDown(MOUSE_BUTTON_LEFT);
        frame(r, h / 720);
        if (down) DrawRectangleRec(r, Color{30, 30, 120, 220});
        float size = h * 0.048f; label = T(label);
        if (const float w = textWidth(label, size); w > r.width * 0.86f) size *= r.width * 0.86f / w;
        text(label, r.x + r.width / 2, r.y + (r.height - size) / 2, size, bright || down ? kGold : kWords);
        return inside && IsMouseButtonReleased(MOUSE_BUTTON_LEFT);
    }
    // lines[0] is the title; a line starting with '!' is a warning; part >= 0 draws a progress bar.
    static void show(const std::vector<std::string> &lines, float part = -1, const std::function<void()> &more = {})
    {
        BeginDrawing();
        const float W = float(GetScreenWidth()), H = float(GetScreenHeight()), k = H / 720;
        DrawRectangleGradientV(0, 0, int(W), int(H), Color{6, 8, 24, 255}, Color{20, 24, 64, 255});
        for (int i = -4; i < 14; ++i) { const float x = W * float(i) / 9; DrawLineEx({x, H}, {x + H * 0.6f, 0}, 28 * k, Color{255, 255, 255, 6}); }
        DrawRectangle(0, int(H * 0.235f), int(W), int(3 * k), Color{255, 230, 0, 160});
        float my = H * 0.50f; // the open-test mark, as in the game, behind everything else
        for (const char *t : std::initializer_list<const char *>{}) { const float sz = my < H * 0.51f ? H * 0.11f : H * 0.07f; DrawTextEx(uiFont(), t, {W / 2 - textWidth(t, sz) / 2, my}, sz, sz * 0.02f, Color{255, 255, 255, 22}); my += sz * 1.15f; }
        text("RUMBLE RACING", W / 2, H * 0.045f, H * 0.095f, kGold);
        if (!lines.empty()) text(T(lines[0].c_str()), W / 2, H * 0.155f, H * 0.055f, kWords);
        const float size = H * 0.046f, gap = size * 1.35f, wide = std::min(W * 0.86f, H * 1.55f);
        std::vector<std::pair<std::string, Color>> rows;
        for (size_t i = 1; i < lines.size(); ++i)
        {
            const bool warn = !lines[i].empty() && lines[i][0] == '!'; const char *t = T(warn ? lines[i].c_str() + 1 : lines[i].c_str());
            if (!*t) continue;
            for (auto &r : wrapText(t, size, wide - H * 0.12f)) rows.emplace_back(std::move(r), warn ? kWarn : kWords);
            rows.emplace_back("", BLANK);
        }
        if (!rows.empty()) rows.pop_back();
        float high = H * 0.09f + gap * 0.62f * float(std::count_if(rows.begin(), rows.end(), [](auto &r) { return r.first.empty(); })) + gap * float(std::count_if(rows.begin(), rows.end(), [](auto &r) { return !r.first.empty(); }));
        if (part >= 0) high += H * 0.12f;
        const Rectangle box{(W - wide) / 2, H * 0.30f, wide, high}; frame(box, k);
        float y = box.y + H * 0.045f;
        for (const auto &r : rows) { if (r.first.empty()) { y += gap * 0.62f; continue; } text(r.first.c_str(), W / 2, y, size, r.second, true, false); y += gap; }
        if (part >= 0)
        {
            const Rectangle bar{box.x + H * 0.06f, y + H * 0.03f, wide - H * 0.12f, H * 0.035f};
            DrawRectangleRec(bar, Color{30, 34, 60, 255}); DrawRectangleRec({bar.x, bar.y, bar.width * std::clamp(part, 0.0f, 1.0f), bar.height}, kGold);
            DrawRectangleLinesEx(bar, 1.5f * k, Color{205, 212, 224, 255});
            char pct[8]; std::snprintf(pct, sizeof pct, "%d%%", int(part * 100)); text(pct, W / 2, bar.y + bar.height + H * 0.008f, H * 0.035f, kWords);
        }
        panelBottom = box.y + box.height;
        if (more) more();
        EndDrawing();
    }
    static bool isRumble(const std::string &image) // for images found outside the game's folder: only this game
    {
        if (std::string x = std::filesystem::path(image).extension().string(); x == ".rrpk" || x == ".RRPK")
        {
            FILE *f = android_pick::openFile(image); if (!f) return false;
            std::vector<std::pair<std::string, uint64_t>> names; char magic[8]; uint32_t n = 0; bool found = false;
            if (std::fread(magic, 1, 8, f) == 8 && !std::memcmp(magic, "RRPA1\0\0\0", 8) && std::fread(&n, 4, 1, f) == 1 && n < 5000)
                for (uint32_t i = 0; i < n; ++i)
                {
                    uint16_t length = 0; std::string name; uint64_t size;
                    if (std::fread(&length, 2, 1, f) != 1 || !length || length > 255) break;
                    name.resize(length); if (std::fread(name.data(), 1, length, f) != length || std::fread(&size, 8, 1, f) != 1) break;
                    found = found || name == "SLUS_201.74";
                }
            std::fclose(f); return found;
        }
        Disc disc; uint8_t d[2048]; std::vector<Item> all;
        if (!disc.open(image) || !disc.read(16, d) || !walk(disc, u32(d + 158), u32(d + 166), "", all)) return false;
        for (const auto &i : all) if (i.name == "SLUS_201.74") return true;
        return false;
    }
    // Copies (or packs, like tools/rrpack.py) every file of the image into files/disc.part, then renames it to files/disc.
    struct Progress { std::atomic<uint64_t> done{0}, total{1}; std::atomic<bool> finished{false}; std::string error; };
    static uint32_t crc32(const uint8_t *d, size_t n, uint32_t crc = ~0u)
    {
        for (size_t k = 0; k < n; ++k) { crc ^= d[k]; for (int b = 0; b < 8; ++b) crc = crc >> 1 ^ (crc & 1 ? 0xedb88320u : 0); }
        return crc;
    }
    static bool readItem(Disc &disc, const Item &i, std::vector<uint8_t> &out)
    {
        out.resize(i.size); uint8_t d[2048];
        for (uint32_t at = 0, lba = i.lba; at < i.size; at += 2048, ++lba) { if (!disc.read(lba, d)) return false; std::memcpy(out.data() + at, d, std::min<uint32_t>(2048, i.size - at)); }
        return true;
    }
    // A .rrpk (tools/rrpk.py): an already packed disc folder in one file, copied as it is.
    // Names starting with '@' go beside the disc folder instead (the wide menu pictures: @menu/..).
    struct Entry { std::string name; uint64_t size; };
    static bool readArchive(FILE *f, std::vector<Entry> &out)
    {
        char magic[8]; uint32_t n = 0;
        if (std::fread(magic, 1, 8, f) != 8 || std::memcmp(magic, "RRPA1\0\0\0", 8) || std::fread(&n, 4, 1, f) != 1 || n > 5000) return false;
        for (uint32_t i = 0; i < n; ++i)
        {
            uint16_t length = 0; Entry e;
            if (std::fread(&length, 2, 1, f) != 1 || !length || length > 255) return false;
            e.name.resize(length); if (std::fread(e.name.data(), 1, length, f) != length || std::fread(&e.size, 8, 1, f) != 1) return false;
            if (e.name[0] == '/' || e.name.find("..") != e.name.npos || e.name.find('\\') != e.name.npos) return false;
            out.push_back(std::move(e));
        }
        return true;
    }
    static bool isArchive(const std::string &path) { std::string x = std::filesystem::path(path).extension().string(); for (char &c : x) c = char(std::tolower(uint8_t(c))); return x == ".rrpk"; }
    static std::string installArchive(const std::string &image, const std::string &files, Progress &p)
    {
        namespace fs = std::filesystem; FILE *f = android_pick::openFile(image); if (!f) return "This file is not a disc image.";
        std::vector<Entry> all; bool game = false; uint64_t total = 0;
        if (!readArchive(f, all)) { std::fclose(f); return "The disc image is damaged."; }
        for (const auto &e : all) { total += e.size; game = game || e.name == "SLUS_201.74"; }
        if (!game) { std::fclose(f); return "This is not Rumble Racing USA (SLUS-20174)."; }
        p.total = std::max<uint64_t>(total, 1);
        const fs::path part = files + "/disc.part"; std::error_code ec; fs::remove_all(part, ec);
        std::vector<uint8_t> buffer(1 << 20);
        for (const auto &e : all)
        {
            const auto to = e.name[0] == '@' ? fs::path(files) / e.name.substr(1) : part / e.name; fs::create_directories(to.parent_path(), ec);
            FILE *o = std::fopen(to.c_str(), "wb"); if (!o) { std::fclose(f); return "Cannot write. Is the storage full?"; }
            uint32_t crc = ~0u; bool ok = true;
            for (uint64_t left = e.size; left && ok;)
            {
                const size_t n = size_t(std::min<uint64_t>(left, buffer.size()));
                ok = std::fread(buffer.data(), 1, n, f) == n && std::fwrite(buffer.data(), 1, n, o) == n; left -= n; p.done += n;
                if (e.name == "SLUS_201.74") crc = crc32(buffer.data(), n, crc);
            }
            ok = std::fclose(o) == 0 && ok;
            if (!ok) { std::fclose(f); return "Copying failed. Is the storage full?"; }
            if (e.name == "SLUS_201.74" && ~crc != 0x5720d8d8u) { std::fclose(f); return "This is a different version of the game."; }
        }
        std::fclose(f);
        fs::rename(part, files + "/disc", ec);
        return ec ? "Cannot finish: " + ec.message() : "";
    }
    static std::string installNow(const std::string &image, const std::string &files, bool compress, Progress &p)
    {
        if (isArchive(image)) return installArchive(image, files, p);
        namespace fs = std::filesystem; Disc disc; if (!disc.open(image)) return "This file is not a disc image.";
        uint8_t d[2048]; std::vector<Item> all; disc.read(16, d);
        if (!walk(disc, u32(d + 158), u32(d + 166), "", all)) return "The disc image is damaged.";
        uint64_t total = 0; bool game = false; for (const auto &i : all) { total += i.size; game = game || i.name == "SLUS_201.74"; }
        if (!game) return "This is not Rumble Racing USA (SLUS-20174).";
        p.total = std::max<uint64_t>(total, 1);
        const fs::path part = files + "/disc.part"; std::error_code ec; fs::remove_all(part, ec);
        std::vector<uint8_t> data, base;
        for (const auto &i : all)
        {
            const auto to = part / i.name; fs::create_directories(to.parent_path(), ec);
            const std::string leaf = fs::path(i.name).filename().string();
            if (compress)
            {
                if (!readItem(disc, i, data)) return "The disc image is damaged.";
                if (i.name == "SLUS_201.74" && ~crc32(data.data(), data.size()) != 0x5720d8d8u) return "This is a different version of the game.";
                std::string upper = leaf; for (char &c : upper) c = char(std::toupper(uint8_t(c)));
                const Item *partner = nullptr; // an .AV2 shares chunks with the .AV beside it
                if (upper.size() > 4 && upper.compare(upper.size() - 4, 4, ".AV2") == 0)
                    for (const auto &j : all) if (j.name == i.name.substr(0, i.name.size() - 1)) partner = &j;
                if (partner && !readItem(disc, *partner, base)) return "The disc image is damaged.";
                if (!rr_pack_make::pack(data, leaf, partner ? &base : nullptr, partner ? leaf.substr(0, leaf.size() - 1) : "", to.string(), p.done)) return "Cannot write. Is the storage full?";
                continue;
            }
            FILE *o = std::fopen(to.c_str(), "wb"); if (!o) return "Cannot write. Is the storage full?";
            uint32_t crc = ~0u; bool ok = true;
            for (uint32_t left = i.size, lba = i.lba; left && ok; ++lba)
            {
                const uint32_t n = std::min(left, 2048u); ok = disc.read(lba, d) && std::fwrite(d, 1, n, o) == n; left -= n; p.done += n;
                if (i.name == "SLUS_201.74") crc = crc32(d, n, crc);
            }
            ok = std::fclose(o) == 0 && ok;
            if (!ok) return "Copying failed. Is the storage full?";
            if (i.name == "SLUS_201.74" && ~crc != 0x5720d8d8u) return "This is a different version of the game.";
        }
        fs::rename(part, files + "/disc", ec);
        return ec ? "Cannot finish: " + ec.message() : "";
    }
}
namespace android_setup
{
    // Android 8 to 10 (a tester's Samsung, 1.0): "All files access" is only there from Android 11 on, and the page opened for it was the
    // app's empty permission list, so the player was stuck. There the storage permission is asked for (the phone's own question);
    // once that was refused for good, the app's page in the settings is opened. debug.rumble.sdk=29 tries this way on a newer phone.
    static bool oldStorage()
    {
        static const int sdk = [] { char v[PROP_VALUE_MAX] = {}; const int n = __system_property_get("debug.rumble.sdk", v) > 0 ? std::atoi(v) : 0; return n > 0 ? n : android_get_device_api_level(); }();
        return sdk < 30;
    }
    static void askStorage(bool again)
    {
        android_app *app = GetAndroidApp(); JNIEnv *env = nullptr; JavaVM *vm = app->activity->vm; const bool attached = vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6) == JNI_OK;
        if (!attached && vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return;
        env->PushLocalFrame(16);
        jobject activity = app->activity->clazz; jclass type = env->GetObjectClass(activity); jstring write = env->NewStringUTF("android.permission.WRITE_EXTERNAL_STORAGE");
        const bool may = !again || env->CallBooleanMethod(activity, env->GetMethodID(type, "shouldShowRequestPermissionRationale", "(Ljava/lang/String;)Z"), write);
        if (env->ExceptionCheck()) env->ExceptionClear();
        if (may)
        {
            jobjectArray names = env->NewObjectArray(2, env->FindClass("java/lang/String"), write); env->SetObjectArrayElement(names, 1, env->NewStringUTF("android.permission.READ_EXTERNAL_STORAGE"));
            env->CallVoidMethod(activity, env->GetMethodID(type, "requestPermissions", "([Ljava/lang/String;I)V"), names, jint(1));
        }
        else
        {
            jclass uriClass = env->FindClass("android/net/Uri"), intentClass = env->FindClass("android/content/Intent");
            jobject uri = env->CallStaticObjectMethod(uriClass, env->GetStaticMethodID(uriClass, "parse", "(Ljava/lang/String;)Landroid/net/Uri;"), env->NewStringUTF("package:com.rumble.port"));
            jobject intent = env->NewObject(intentClass, env->GetMethodID(intentClass, "<init>", "(Ljava/lang/String;Landroid/net/Uri;)V"), env->NewStringUTF("android.settings.APPLICATION_DETAILS_SETTINGS"), uri);
            env->CallVoidMethod(activity, env->GetMethodID(type, "startActivity", "(Landroid/content/Intent;)V"), intent);
        }
        if (env->ExceptionCheck()) env->ExceptionClear();
        RUNTIME_LOG("[setup] storage permission: " << (may ? "asked" : "settings opened") << std::endl);
        env->PopLocalFrame(nullptr); if (!attached) vm->DetachCurrentThread();
    }
    // Settings > "All files access" for this app; Android has no other way to share a folder the player can see.
    static void askAllFiles()
    {
        android_app *app = GetAndroidApp(); JNIEnv *env = nullptr; JavaVM *vm = app->activity->vm; const bool attached = vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6) == JNI_OK;
        if (!attached && vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return;
        env->PushLocalFrame(16);
        jclass uriClass = env->FindClass("android/net/Uri"), intentClass = env->FindClass("android/content/Intent");
        jobject uri = env->CallStaticObjectMethod(uriClass, env->GetStaticMethodID(uriClass, "parse", "(Ljava/lang/String;)Landroid/net/Uri;"), env->NewStringUTF("package:com.rumble.port"));
        jobject intent = env->NewObject(intentClass, env->GetMethodID(intentClass, "<init>", "(Ljava/lang/String;Landroid/net/Uri;)V"), env->NewStringUTF("android.settings.MANAGE_APP_ALL_FILES_ACCESS_PERMISSION"), uri);
        jobject activity = app->activity->clazz;
        env->CallVoidMethod(activity, env->GetMethodID(env->GetObjectClass(activity), "startActivity", "(Landroid/content/Intent;)V"), intent);
        if (env->ExceptionCheck()) // some phones have no page for one app: the list of all apps
        {
            env->ExceptionClear();
            jobject all = env->NewObject(intentClass, env->GetMethodID(intentClass, "<init>", "(Ljava/lang/String;)V"), env->NewStringUTF("android.settings.MANAGE_ALL_FILES_ACCESS_PERMISSION"));
            env->CallVoidMethod(activity, env->GetMethodID(env->GetObjectClass(activity), "startActivity", "(Landroid/content/Intent;)V"), all);
            if (env->ExceptionCheck()) env->ExceptionClear();
        }
        env->PopLocalFrame(nullptr); if (!attached) vm->DetachCurrentThread();
    }
    static const char *movingTo = "To the folder RumbleRacing. This happens only once."; static bool replacing = false;
    // Everything in the app's own folder goes to the visible one: renamed where the phone allows it, copied where it does not.
    static bool move(const std::filesystem::path &from, const std::filesystem::path &to, uint64_t &done, uint64_t total)
    {
        namespace fs = std::filesystem; std::error_code ec;
        if (fs::exists(to, ec)) // already there: keep the newer one (a storage move: the one moved is the newer)
        {
            if (!replacing) return true;
            if (!fs::is_directory(from, ec)) fs::remove(to, ec);
        }
        fs::rename(from, to, ec); if (!ec) return true;
        if (fs::is_directory(from, ec))
        {
            fs::create_directories(to, ec);
            for (fs::directory_iterator i(from, ec), end; !ec && i != end; i.increment(ec)) if (!move(i->path(), to / i->path().filename(), done, total)) return false;
            fs::remove(from, ec); return true;
        }
        FILE *in = std::fopen(from.c_str(), "rb"), *out = in ? std::fopen((to.string() + ".part").c_str(), "wb") : nullptr; bool ok = in && out;
        static std::vector<char> buffer(1 << 20);
        while (ok) { const size_t n = std::fread(buffer.data(), 1, buffer.size(), in); if (!n) break; ok = std::fwrite(buffer.data(), 1, n, out) == n; done += n;
            if (static double next = 0; GetTime() > next) { next = GetTime() + 0.1; show({"Moving the game's files", movingTo}, float(done) / float(std::max<uint64_t>(total, 1))); } }
        if (in) std::fclose(in);
        if (out) ok = std::fclose(out) == 0 && ok;
        if (ok) fs::rename(to.string() + ".part", to, ec);
        if (!ok || ec) { fs::remove(to.string() + ".part", ec); return false; }
        fs::remove(from, ec); return true;
    }
    static void moveAll()
    {
        namespace fs = std::filesystem; std::error_code ec; uint64_t total = 0, done = 0;
        for (fs::recursive_directory_iterator i(rr_path::kOld, ec), end; !ec && i != end; i.increment(ec)) if (i->is_regular_file(ec)) total += i->file_size(ec);
        if (!total) return;
        for (fs::directory_iterator i(rr_path::kOld, ec), end; !ec && i != end; i.increment(ec))
            if (const auto name = i->path().filename(); name != "stay-here" && !move(i->path(), fs::path(rr_path::kNew) / name, done, total))
                RUNTIME_ERROR("[setup] could not move " << i->path() << std::endl);
    }
    // The SD card (#1242): Android makes the app's folder on every card when asked for it (getExternalFilesDirs); with "all files
    // access" a folder RumbleRacing at the card's top is used instead, which stays when the game is uninstalled.
    static std::string cardFolder()
    {
        if (JNIEnv *env = nullptr; true)
        {
            JavaVM *vm = GetAndroidApp()->activity->vm; const bool had = vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6) == JNI_OK;
            if (had || vm->AttachCurrentThread(&env, nullptr) == JNI_OK)
            {
                env->PushLocalFrame(8); jobject a = GetAndroidApp()->activity->clazz;
                env->CallObjectMethod(a, env->GetMethodID(env->GetObjectClass(a), "getExternalFilesDirs", "(Ljava/lang/String;)[Ljava/io/File;"), nullptr);
                if (env->ExceptionCheck()) env->ExceptionClear();
                env->PopLocalFrame(nullptr); if (!had) vm->DetachCurrentThread();
            }
        }
        namespace fs = std::filesystem; std::error_code ec;
        for (fs::directory_iterator i("/storage", ec), end; !ec && i != end; i.increment(ec))
        {
            const std::string name = i->path().filename().string();
            if (name == "emulated" || name == "self" || name.empty() || name[0] == '.') continue;
            for (const std::string d : {"/storage/" + name + "/RumbleRacing/", "/storage/" + name + "/Android/data/com.rumble.port/files/"})
                if (rr_path::writable(d)) return d;
        }
        return {};
    }
    // Settings > Data storage asks for a move (.move-to: "sd" or "phone"); it happens here at the next start, before any file is open.
    static void moveStorage()
    {
        namespace fs = std::filesystem; std::error_code ec;
        const std::string want = rr_path::noted(".move-to"); if (want.empty()) return;
        rr_path::note(".move-to", "");
        const std::string from = rr_path::dir(), to = want == "sd" ? cardFolder() : rr_path::base();
        RUNTIME_LOG("[setup] data storage: " << from << " -> " << (to.empty() ? "no SD card" : to) << std::endl);
        if (to.empty() || to == from) { if (to.empty()) { show({"No SD card", "No card that takes files was found. The files stay on the phone."}); WaitTime(3); } return; }
        uint64_t total = 0, done = 0;
        for (fs::recursive_directory_iterator i(from, ec), end; !ec && i != end; i.increment(ec)) if (i->is_regular_file(ec)) total += i->file_size(ec);
        const auto room = fs::space(to, ec);
        if (!ec && room.available < total + (64u << 20)) { show({"Not enough room", want == "sd" ? "The SD card has too little free space. The files stay on the phone." : "The phone has too little free space. The files stay on the SD card."}); WaitTime(4); return; }
        movingTo = want == "sd" ? "To the SD card. Keep the game open." : "Back to the phone. Keep the game open.";
        bool ok = true; replacing = true;
        for (fs::directory_iterator i(from, ec), end; !ec && i != end; i.increment(ec))
            if (const auto name = i->path().filename().string(); name != "stay-here" && name != ".sdcard" && name != ".move-to" && name != ".nomedia")
                if (!move(i->path(), fs::path(to) / name, done, total)) { ok = false; RUNTIME_ERROR("[setup] could not move " << i->path() << std::endl); }
        replacing = false;
        if (!ok) { show({"The move stopped", "Some files could not be moved. The game uses the place it moved to; try again in Settings."}); WaitTime(4); }
        rr_path::note(".sdcard", want == "sd" ? to : ""); rr_path::sd = want == "sd" ? to : "";
        RUNTIME_LOG("[setup] data storage now " << rr_path::dir() << (ok ? "" : " (some files failed)") << std::endl);
    }
    // A newer version, told before anything of the game runs: a version that crashes or stays black before its main menu could
    // not be replaced from inside the app. A normal start does not wait: a release found last time is offered at once, a new
    // answer over the opening (updateQuestion). Only when the last start never reached the main menu does it wait for GitHub, 6 s
    // at most. Without an answer (no internet) the game just starts.
    static bool updateGate() // false: the window was closed
    {
        namespace t = android_touch; rr_gfx::load();
        const std::string mark = t::startingPath(); std::error_code ec; const bool stuck = std::filesystem::exists(mark, ec);
        if (FILE *f = std::fopen(mark.c_str(), "w")) std::fclose(f);
        if (!rr_gfx::get(rr_gfx::gUpdate)) return true;
        if (t::updateState == 0) { t::updateState = 1; std::thread(t::checkUpdate).detach(); }
        const double since = GetTime(), limit = stuck ? 6.0 : 0.0;
        while (t::updateState != 2 && GetTime() - since < limit) { if (WindowShouldClose()) return false; if (GetTime() - since > 0.8) show({"Checking for a new version"}); else { BeginDrawing(); ClearBackground(BLACK); EndDrawing(); } }
        t::Update u;
        if (t::updateState == 2) { std::lock_guard lock(t::updateMutex); u = t::updateFound; }
        else
        {
            auto m = t::updateRead(); const std::string mine = t::updateMine();
            if (t::newer(m["tag"], mine.c_str())) u = {m["tag"], m["url"], "", m["pre"] == "1", m["apk"], m["sha"], std::atoll(m["size"].c_str())};
        }
        const bool off = !u.tag.empty() && t::updatePutOff(u.tag);
        RUNTIME_LOG("[update] at the start: " << (u.tag.empty() ? "none" : u.tag) << " after " << int((GetTime() - since) * 1000) << " ms" << (t::updateState != 2 ? ", no answer yet" : t::updateFailed ? ", no internet" : "") << (stuck ? ", the last start never reached the menu" : "") << (off ? ", put off" : "") << std::endl);
        if (u.tag.empty() || off) return true;
        const std::string line = u.tag + (u.pre ? " (pre-release)" : "") + (indo() ? ", kamu memakai " : ", you have ") + t::updateMine(), size = std::to_string((u.size + 500000) / 1000000) + " MB";
        const std::string offer = u.apk.empty() ? "Open the release page on GitHub to download the APK." : indo() ? "Unduh " + size + " dan pasang dari sini. Save tetap ada." : "Download " + size + " and install from here. Saves stay.";
        for (bool done = false; !done; )
        {
            if (WindowShouldClose()) return false;
            int percent = 0; const int job = u.apk.empty() ? 0 : t::updateJob(percent); const bool busy = job == 1 || job == 2, wait = job == 3;
            const char *words = job == 1 ? "Downloading" : job == 2 ? "Checking the file" : job == 3 ? "Tap Update on Android's screen, then open the game again." : job == 4 ? "The download failed. Try later or use GitHub."
                              : job == 5 ? "The file was not right and was not installed. Try GitHub." : job == 6 ? "Android could not install it. Try GitHub." : offer.c_str();
            const bool web = u.apk.empty() || (job >= 4 && job <= 6); bool no = false, yes = false;
            show({"A new version is out", line, words}, busy ? (job == 2 ? 1.0f : percent / 100.0f) : -1, [&] {
                const float w = float(GetScreenWidth()), h = float(GetScreenHeight()), bw = h * 0.5f, bh = h * 0.11f, y = panelBottom + h * 0.06f;
                if (busy || wait) no = button({w / 2 - bw / 2, y, bw, bh}, busy ? "Cancel" : "Later", false);
                else { no = button({w / 2 - bw - h * 0.03f, y, bw, bh}, "Later", false); yes = button({w / 2 + h * 0.03f, y, bw, bh}, web ? "GitHub" : "Update", true); }
            });
            no = no || IsKeyPressed(KEY_BACK) || IsGamepadButtonPressed(0, GAMEPAD_BUTTON_RIGHT_FACE_RIGHT); yes = yes || (!busy && !wait && IsGamepadButtonPressed(0, GAMEPAD_BUTTON_RIGHT_FACE_DOWN));
            if (no) { t::updateCancel(); done = !busy; } // a stopped download goes back to the offer
            else if (yes && (web || !t::updateStart(u))) { OpenURL(u.url.c_str()); t::updateCancel(); done = true; }
        }
        t::updateShown = true; t::updateWrite(u, std::time(nullptr));
        return !WindowShouldClose();
    }
}
bool RumbleSetup() // false: the window was closed
{
    namespace fs = std::filesystem; using namespace android_setup; std::error_code ec;
    const std::string stay = std::string(rr_path::kOld) + "stay-here"; // the player chose the hidden folder
    if (!rr_path::pick() && !fs::exists(stay, ec))
    {
        double next = 0; bool asked = false;
        while (!rr_path::visible)
        {
            if (WindowShouldClose()) return false;
            if (GetTime() > next) { next = GetTime() + 0.5; if (rr_path::pick()) break; }
            bool allow = false, hidden = false;
            show({"Rumble Racing", "The game keeps its files in the folder RumbleRacing on this phone, so you can see them.", oldStorage() ? "Android asks you to allow access to the storage for that." : "Android asks you to allow \"All files access\" for that."}, -1, [&] {
                const float w = float(GetScreenWidth()), h = float(GetScreenHeight()), bw = h * 0.62f, bh = h * 0.11f, y = panelBottom + h * 0.07f;
                allow = button({w / 2 + h * 0.03f, y, bw, bh}, asked ? "Open settings again" : "Allow", true);
                hidden = button({w / 2 - bw - h * 0.03f, y, bw, bh}, "Keep it hidden", false);
            });
            if (allow) { if (oldStorage()) askStorage(asked); else askAllFiles(); asked = true; }
            if (hidden) { fs::create_directories(rr_path::kOld, ec); if (FILE *f = std::fopen(stay.c_str(), "w")) std::fclose(f); break; }
        }
    }
    if (rr_path::visible) moveAll();
    moveStorage();
    if (!updateGate()) return false;
    const std::string files = rr_path::dir().substr(0, rr_path::dir().size() - 1);
    // Disc images anywhere the player is likely to put them; each one checked once.
    struct Found { std::string path; uint64_t size = 0; bool rumble = false, growing = false; };
    std::vector<Found> found; std::map<std::string, std::pair<uint64_t, bool>> checked; std::string wrong; double next = 0;
    const auto scan = [&] {
        std::vector<std::string> where{files};
        if (rr_path::visible) for (const char *d : {"/storage/emulated/0/Download", "/storage/emulated/0/Documents", "/storage/emulated/0"}) where.emplace_back(d);
        std::vector<Found> now;
        for (const auto &w : where)
            for (fs::directory_iterator i(w, ec), end; !ec && i != end; i.increment(ec))
            {
                std::string x = i->path().extension().string(); for (char &c : x) c = char(std::tolower(uint8_t(c)));
                if ((x != ".bin" && x != ".iso" && x != ".chd" && x != ".rrpk") || !i->is_regular_file(ec)) continue;
                Found f{i->path().string(), i->file_size(ec)}; if (f.size < 50u << 20) continue;
                auto &c = checked[f.path];
                f.growing = c.first != f.size; // still being copied: wait until the size stops changing
                if (f.growing) c = {f.size, false};
                else if (!c.second) c.second = true, checked[f.path + "?"] = {isRumble(f.path), true};
                f.rumble = !f.growing && checked[f.path + "?"].first;
                now.push_back(f);
            }
        found = now;
    };
    while (!fs::exists(files + "/disc/SLUS_201.74", ec))
    {
        if (WindowShouldClose()) return false;
        if (GetTime() > next) { next = GetTime() + 2; scan(); }
        // 1. which image
        static const char *dots[] = {"", ".", "..", "..."}; std::string chosen; bool browse = false;
        show({"Choose your disc", rr_path::visible ? "Put the .bin, .iso or .chd of your own disc (USA, SLUS-20174) in the folder RumbleRacing or Download on this phone, then choose it here."
                                                  : "Copy the .bin, .iso or .chd of your own disc (USA, SLUS-20174) with a USB cable to Android / data / com.rumble.port / files, then choose it here.",
              wrong.empty() ? "" : "!" + std::string(T(wrong.c_str()))}, -1, [&] {
            const float w = float(GetScreenWidth()), h = float(GetScreenHeight()), wide = std::min(w * 0.86f, h * 1.55f), rh = h * 0.105f; float y = panelBottom + h * 0.04f;
            const float pw = h * 0.62f, py = h * 0.885f; browse = button({(w - pw) / 2, py, pw, h * 0.09f}, "Choose from a folder", found.empty()); // the phone's own file picker
            if (found.empty()) { text((std::string(T("Looking for disc images")) + dots[int(GetTime() * 2) % 4]).c_str(), w / 2, y + h * 0.02f, h * 0.042f, kWords); return; }
            for (size_t i = 0; i < found.size() && i < 4 && y + rh < py; ++i, y += rh + h * 0.02f)
            {
                const auto &f = found[i]; const Rectangle r{(w - wide) / 2, y, wide, rh};
                char size[32]; std::snprintf(size, sizeof size, "%.0f MB", double(f.size) / 1e6);
                const std::string name = fs::path(f.path).filename().string(), folder = fs::path(f.path).parent_path().filename().string();
                const std::string note = f.growing ? T("still being copied") : !f.rumble ? T("not Rumble Racing USA") : "";
                if (f.rumble) { if (button(r, "", false)) chosen = f.path; } else frame(r, h / 720);
                text(name.c_str(), r.x + h * 0.04f, r.y + h * 0.016f, h * 0.040f, f.rumble ? kGold : Color{150, 150, 160, 255}, false);
                text((std::string(size) + "  -  " + (folder == "0" ? "/" : folder) + (note.empty() ? "" : "  -  " + note)).c_str(), r.x + h * 0.04f, r.y + h * 0.060f, h * 0.030f, note.empty() ? kWords : kWarn, false, false);
            }
        });
        if (browse && !android_pick::open()) wrong = "This file cannot be read. Copy it to the phone's storage first.";
        if (chosen.empty())
        {
            std::string picked; const int got = android_pick::take(picked);
            if (got == -2) wrong = "This file cannot be read. Copy it to the phone's storage first.";
            if (got != 1) continue;
            RUNTIME_LOG("[setup] chosen in the file picker" << std::endl);
            if (!isRumble(picked)) { Disc d; wrong = d.open(picked) ? "This is not Rumble Racing USA (SLUS-20174)." : "This file is not a disc image."; continue; }
            wrong.clear(); chosen = picked;
        }
        // 2. packed or plain
        int how = isArchive(chosen) ? 2 : 0; // 1 packed, 2 plain, -1 back; an .rrpk is packed already
        while (!how)
        {
            if (WindowShouldClose()) return false;
            show({"How to install", "Compressed: about 310 MB on the phone, takes a few minutes.", "Plain: about 520 MB, faster.", fs::path(chosen).filename().string()}, -1, [&] {
                const float w = float(GetScreenWidth()), h = float(GetScreenHeight()), bw = h * 0.5f, bh = h * 0.11f, y = panelBottom + h * 0.06f;
                if (button({w / 2 - bw * 1.5f - h * 0.04f, y, bw, bh}, "Back", false)) how = -1;
                if (button({w / 2 - bw / 2, y, bw, bh}, "Plain", false)) how = 2;
                if (button({w / 2 + bw / 2 + h * 0.04f, y, bw, bh}, "Compressed", true)) how = 1;
            });
        }
        if (how < 0) continue;
        // 3. install, the screen kept alive while a thread works
        Progress p; std::thread work([&] { p.error = installNow(chosen, files, how == 1, p); p.finished = true; });
        while (!p.finished) show({how == 1 ? "Compressing the game" : "Preparing the game", "This happens only once. Keep the app open."}, float(double(p.done) / double(p.total)));
        work.join(); wrong = p.error;
        if (!wrong.empty()) { RUNTIME_ERROR("[setup] " << wrong << std::endl); fs::remove_all(files + "/disc.part", ec); continue; }
        // 4. the image is not needed any more
        int keep = 0;
        while (!keep && fs::exists(chosen, ec))
        {
            if (WindowShouldClose()) return false;
            show({"The game is installed", "The disc image is no longer needed. Delete it to free space?", fs::path(chosen).filename().string()}, -1, [&] {
                const float w = float(GetScreenWidth()), h = float(GetScreenHeight()), bw = h * 0.5f, bh = h * 0.11f, y = panelBottom + h * 0.06f;
                if (button({w / 2 - bw - h * 0.03f, y, bw, bh}, "Keep", false)) keep = 1;
                if (button({w / 2 + h * 0.03f, y, bw, bh}, "Delete", true)) keep = 2;
            });
        }
        if (keep == 2) fs::remove(chosen, ec);
    }
    return !WindowShouldClose();
}
#endif
