// local: the first start. The game's data is not part of the app: the player puts an image of their own disc (.bin or .iso, USA SLUS-20174)
// in the app's folder, and its files are unpacked to files/disc. Included by ps2_runtime.cpp after android_touch.inl; called by main().
#if defined(__ANDROID__)
namespace android_setup
{
    struct Disc
    {
        FILE *f = nullptr; int sector = 2048, skip = 0;
        ~Disc() { if (f) std::fclose(f); }
        bool read(uint32_t lba, uint8_t *to) { return !fseeko(f, off_t(lba) * sector + skip, SEEK_SET) && std::fread(to, 1, 2048, f) == 2048; }
        bool open(const std::string &path)
        {
            f = std::fopen(path.c_str(), "rb"); if (!f) return false;
            static constexpr uint8_t sync[12] = {0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0}; uint8_t h[16]{}, d[2048];
            if (std::fread(h, 1, 16, f) != 16) return false;
            if (!std::memcmp(h, sync, 12)) { sector = 2352; skip = h[15] == 2 ? 24 : 16; }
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
    static void show(const std::vector<std::string> &lines, float part = -1)
    {
        BeginDrawing(); ClearBackground(Color{8, 10, 24, 255}); const int w = GetScreenWidth(), h = GetScreenHeight(), size = h / 24; int y = h / 2 - int(lines.size()) * size;
        for (size_t i = 0; i < lines.size(); ++i, y += size * 2) DrawText(lines[i].c_str(), (w - MeasureText(lines[i].c_str(), i ? size : size * 3 / 2)) / 2, y, i ? size : size * 3 / 2, i ? WHITE : Color{255, 216, 59, 255});
        if (part >= 0) { DrawRectangle(w / 5, h * 4 / 5, w * 3 / 5, h / 40, Color{50, 54, 80, 255}); DrawRectangle(w / 5, h * 4 / 5, int(w * 0.6f * part), h / 40, Color{255, 216, 59, 255}); }
        EndDrawing();
    }
    // An empty answer: done.
    static std::string unpack(const std::string &image, const std::string &files)
    {
        Disc disc; if (!disc.open(image)) return "This file is not a disc image.";
        uint8_t d[2048]; std::vector<Item> all; disc.read(16, d);
        if (!walk(disc, u32(d + 158), u32(d + 166), "", all)) return "The disc image is damaged.";
        uint64_t total = 0, done = 0; bool game = false; for (const auto &i : all) { total += i.size; game = game || i.name == "SLUS_201.74"; }
        if (!game) return "This is not Rumble Racing USA (SLUS-20174).";
        const std::filesystem::path part = files + "/disc.part"; std::error_code ec;
        for (const auto &i : all)
        {
            const auto to = part / i.name; std::filesystem::create_directories(to.parent_path(), ec);
            FILE *o = std::fopen(to.c_str(), "wb"); if (!o) return "Cannot write. Is the storage full?";
            uint32_t crc = ~0u; bool ok = true;
            for (uint32_t left = i.size, lba = i.lba; left && ok; ++lba)
            {
                const uint32_t n = std::min(left, 2048u); ok = disc.read(lba, d) && std::fwrite(d, 1, n, o) == n; left -= n; done += n;
                if (i.name == "SLUS_201.74") for (uint32_t k = 0; k < n; ++k) { crc ^= d[k]; for (int b = 0; b < 8; ++b) crc = crc >> 1 ^ (crc & 1 ? 0xedb88320u : 0); }
                if (static double next = 0; GetTime() > next) { next = GetTime() + 0.1; show({"Preparing the game", "This happens only once. Keep the app open."}, float(done) / float(std::max<uint64_t>(total, 1))); }
            }
            ok = std::fclose(o) == 0 && ok;
            if (!ok) return "Copying failed. Is the storage full?";
            if (i.name == "SLUS_201.74" && ~crc != 0x5720d8d8u) return "This is a different version of the game.";
        }
        std::filesystem::rename(part, files + "/disc", ec);
        return ec ? "Cannot finish: " + ec.message() : "";
    }
}
bool RumbleSetup() // false: the window was closed
{
    namespace fs = std::filesystem; using namespace android_setup;
    const std::string files = "/storage/emulated/0/Android/data/com.rumble.port/files"; std::error_code ec;
    std::string wrong, tried; uint64_t last = 0; double next = 0;
    while (!fs::exists(files + "/disc/SLUS_201.74", ec))
    {
        if (WindowShouldClose()) return false;
        if (GetTime() > next)
        {
            next = GetTime() + 1.5; std::string image; uint64_t size = 0;
            for (fs::directory_iterator i(files, ec), end; !ec && i != end; i.increment(ec))
            {
                std::string x = i->path().extension().string(); for (char &c : x) c = char(std::tolower(uint8_t(c)));
                if ((x == ".bin" || x == ".iso") && i->file_size(ec) > 50u << 20) { image = i->path().string(); size = i->file_size(ec); break; }
            }
            if (image.empty()) wrong.clear();
            const std::string key = image + std::to_string(size);
            if (!image.empty() && size == last && key != tried) { tried = key; wrong = unpack(image, files); if (wrong.empty()) break; RUNTIME_ERROR("[setup] " << wrong << std::endl); }
            last = size; // still being copied while it grows
        }
        show({"Rumble Racing", wrong.empty() ? "The game's data is not included. Use your own disc (USA, SLUS-20174)." : wrong, "Copy its .bin or .iso with a USB cable from a computer to this folder:", "Android / data / com.rumble.port / files", "The game starts by itself when the copy is complete."});
    }
    return !WindowShouldClose();
}
#endif
