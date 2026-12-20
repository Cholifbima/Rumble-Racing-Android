    // local: the save files and their screen, and the code screen. Included by android_front.inl. files/saves holds NAME.sav (the PS2's own
    // save file) and NAME.png (a picture of the last race); a .zip or .psu put there is unpacked by itself.
    static std::string savesDir() { return rr_path::file("saves/"); }
    enum FrontPage { fpNone, fpSave, fpCode };
    static FrontPage frontPage = fpNone;
    static bool indo() { return rr_lang::indonesian(); }
    struct Mark { bool cheat = false, outside = false; }; // see "marks" below
    static Mark playing;
    static void writeMark(const std::string &id, Mark m);
    // The slot in play: what is played is saved by itself into it as well as into auto.sav, and the list shows the two as one.
    // Empty: the game in play has no slot of its own, only the autosave. Kept in saves/current.txt.
    static std::string currentId;
    static bool writeFile(const std::string &path, const void *data, size_t size)
    {
        const std::string fresh = path + ".new"; FILE *f = std::fopen(fresh.c_str(), "wb");
        if (!f) return false;
        bool ok = std::fwrite(data, 1, size, f) == size; ok = std::fflush(f) == 0 && ok; fsync(fileno(f)); ok = std::fclose(f) == 0 && ok;
        return ok && std::rename(fresh.c_str(), path.c_str()) == 0;
    }
    static void copyFile(const std::string &from, const std::string &to)
    {
        if (const auto d = readFile(from.c_str(), 4u << 20); !d.empty()) writeFile(to, d.data(), d.size()); else std::remove(to.c_str());
    }
    static std::string savePath(const std::string &id, const char *end) { return savesDir() + id + end; }
    // The picture: what the race looked like when it was paused or over.
    static Image lastShot{};
    static void takeShot()
    {
        rlDrawRenderBatchActive();
        unsigned char *full = rlReadScreenPixels(int(W), int(H));
        if (!full) return;
        const int w = 480, h = int(480 * H / W), sx = std::max(1, int(W) / w); auto *small = static_cast<uint8_t *>(RL_MALLOC(size_t(w) * h * 4));
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x)
        {
            int sum[3]{};
            for (int j = 0; j < sx; ++j) for (int i = 0; i < sx; ++i)
            {
                const size_t at = (size_t(std::min(int(y * H / h) + j, int(H) - 1)) * size_t(W) + size_t(std::min(int(x * W / w) + i, int(W) - 1))) * 4;
                for (int c = 0; c < 3; ++c) sum[c] += full[at + c];
            }
            for (int c = 0; c < 3; ++c) small[(y * w + x) * 4 + c] = uint8_t(sum[c] / (sx * sx));
            small[(y * w + x) * 4 + 3] = 255;
        }
        RL_FREE(full);
        if (lastShot.data) UnloadImage(lastShot);
        lastShot = Image{small, w, h, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
    }
    static void writeShot(const std::string &id)
    {
        if (!lastShot.data) return;
        int size = 0;
        if (unsigned char *png = ExportImageToMemory(lastShot, ".png", &size)) { writeFile(savePath(id, ".png"), png, size_t(size)); RL_FREE(png); }
    }
    static bool shotNew = false;
    static bool keepState(const std::vector<uint8_t> &d, const std::string &slot, Mark mark) // the game in play, into the autosave and its slot
    {
        const auto put = [&](const std::string &id) {
            if (const auto old = readFile(savePath(id, ".sav").c_str(), 1u << 16); old == d) return true;
            if (!writeFile(savePath(id, ".sav"), d.data(), d.size())) { RUNTIME_ERROR("[save] cannot write " << id << ".sav" << std::endl); return false; }
            writeMark(id, mark); return true;
        };
        const bool ok = put("auto");
        return (slot.empty() || put(slot)) && ok;
    }
    static bool keepState(const std::vector<uint8_t> &d) { return keepState(d, currentId, playing); }
    // The game writes its state when a car or a track is chosen in the menus: two files with fsync took 60-190 ms of the drawing
    // thread each time, the lag while leafing through the cars (the owner, 18 Dec, slow frame log). Written by a thread of its own.
    namespace keeper
    {
        struct Job { std::vector<uint8_t> d; std::string slot; Mark mark; };
        static std::mutex lock; static std::condition_variable wake; static std::optional<Job> next; static bool busy = false;
        static void later(std::vector<uint8_t> d)
        {
            static std::once_flag started;
            std::call_once(started, [] { std::thread([] {
                for (;;)
                {
                    std::unique_lock l(lock); wake.wait(l, [] { return next.has_value(); });
                    Job j = std::move(*next); next.reset(); busy = true; l.unlock();
                    keepState(j.d, j.slot, j.mark);
                    l.lock(); busy = false; wake.notify_all();
                }
            }).detach(); });
            std::lock_guard l(lock); next = Job{std::move(d), currentId, playing}; wake.notify_all();
        }
        static void settle() // what is on its way written before the files are read or the game closes
        {
            std::unique_lock l(lock); wake.wait_for(l, std::chrono::seconds(3), [] { return !next && !busy; });
        }
    }
    static void saveNow() // the game closes: what saveTick has not written yet
    {
        keeper::settle();
        std::vector<uint8_t> d; { std::lock_guard lock(rr_save::mutex); d = rr_save::state; }
        if (rr_save::good(d)) keepState(d);
    }
    static void saveTick(const Game &g) // every picture
    {
        static bool wasPaused = false, wasOver = false; const bool over = rr_touch::fresh(rr_touch::menu.resultTime);
        if ((g.paused && !wasPaused) || (over && !wasOver)) { takeShot(); shotNew = true; }
        wasPaused = g.paused; wasOver = over;
        static uint32_t written = 0; static double next = 0;
        if (const uint32_t v = rr_save::version; v != written && GetTime() > next)
        {
            written = v; next = GetTime() + 1;
            std::vector<uint8_t> d; { std::lock_guard lock(rr_save::mutex); d = rr_save::state; }
            if (rr_save::good(d))
            {
                keeper::later(d);
                if (shotNew) { writeShot("auto"); if (!currentId.empty()) writeShot(currentId); shotNew = false; }
            }
        }
    }
    // ---- foreign files
    static std::vector<std::vector<uint8_t>> unzip(const std::vector<uint8_t> &d)
    {
        std::vector<std::vector<uint8_t>> out;
        if (d.size() < 22) return out;
        size_t end = d.size() - 22;
        while (end && le(d, end) != 0x06054b50 && d.size() - end < 66000) --end;
        if (le(d, end) != 0x06054b50) return out;
        size_t at = le(d, end + 16); const uint32_t n = le(d, end + 10, 2);
        for (uint32_t i = 0; i < n && le(d, at) == 0x02014b50; ++i)
        {
            const uint32_t how = le(d, at + 10, 2), packed = le(d, at + 20), size = le(d, at + 24), name = le(d, at + 28, 2), local = le(d, at + 42);
            const size_t data = size_t(local) + 30 + le(d, size_t(local) + 26, 2) + le(d, size_t(local) + 28, 2);
            if (size == rr_save::kSize && data + packed <= d.size())
            {
                if (how == 0 && packed == size) out.emplace_back(d.begin() + long(data), d.begin() + long(data + size));
                else if (how == 8)
                {
                    int got = 0;
                    if (unsigned char *plain = DecompressData(d.data() + data, int(packed), &got)) { if (got == int(size)) out.emplace_back(plain, plain + got); RL_FREE(plain); }
                }
            }
            at += 46 + name + le(d, at + 30, 2) + le(d, at + 32, 2);
        }
        return out;
    }
    static std::vector<uint8_t> foreign(const std::vector<uint8_t> &d)
    {
        if (rr_save::good(d)) return d;
        try { for (auto &f : unzip(d)) if (rr_save::good(f)) return f; } catch (const std::exception &) {}
        // An emulator's memory card (.ps2) with 16 check bytes after every 512: without them it reads as the plain kind.
        if (d.size() > 1u << 20 && d.size() % 528 == 0 && !std::memcmp(d.data(), "Sony PS2 Memory Card Format", 27))
        {
            std::vector<uint8_t> plain; plain.reserve(d.size() / 528 * 512);
            for (size_t at = 0; at < d.size(); at += 528) plain.insert(plain.end(), d.begin() + long(at), d.begin() + long(at + 512));
            return foreign(plain);
        }
        for (size_t at = 0; at + rr_save::kSize <= d.size(); at += 4) // psu, and memory cards holding it in one piece
            if (d[at] == 8 && d[at + 1] == 0 && d[at + 0x18] < 2) { std::vector<uint8_t> one(d.begin() + long(at), d.begin() + long(at + rr_save::kSize)); if (rr_save::good(one)) return one; }
        return {};
    }
    // ---- marks: saves/<id>.mark says whether a save ever met a cheat (fun cheats, or a cheat code taken) or came from outside
    // (a file the player put in the folder). The game in play carries its own (auto.mark) into every save made from it.
    static Mark readMark(const std::string &id)
    {
        const auto d = readFile(savePath(id, ".mark").c_str(), 256); const std::string t(d.begin(), d.end());
        return {t.find("cheat") != t.npos, t.find("outside") != t.npos};
    }
    static void writeMark(const std::string &id, Mark m)
    {
        const std::string t = std::string(m.cheat ? "cheat\n" : "") + (m.outside ? "outside\n" : "") + (!m.cheat && !m.outside ? "own\n" : "");
        writeFile(savePath(id, ".mark"), t.data(), t.size());
    }
    static void markTick() // every picture: a cheat used now marks the game in play
    {
        if (rr_touch::cheatUsed && !playing.cheat) { playing.cheat = true; writeMark("auto", playing); if (!currentId.empty()) writeMark(currentId, playing); }
    }
    static void markTag(float right, float y, Mark m) // red tags, right-aligned at right
    {
        for (int k = 0; k < 2; ++k)
        {
            if (!(k ? m.outside : m.cheat)) continue;
            const char *t = k ? (indo() ? "Save luar" : "Outside save") : "Cheated"; const float size = 0.034f * H, w = wordWidth(t, size) + 0.03f * H;
            right -= w; DrawRectangleRounded({right, y, w, 0.052f * H}, 0.4f, 6, k ? Color{40, 120, 220, 255} : Color{210, 40, 40, 255}); word(t, right + w / 2, y + 0.026f * H, size, WHITE, true);
            right -= 0.01f * H;
        }
    }
    // ---- the list
    static bool saveOnly = false; // choosing where to save
    struct Slot { std::string id, when; std::vector<uint8_t> data; rr_save::Summary sum; time_t time = 0; Texture2D picture{}; Mark mark; };
    static std::vector<Slot> slots;
    static void setCurrent(const std::string &id) { currentId = id; writeFile(savesDir() + "current.txt", id.data(), id.size()); }
    // Names: the player's name is the first of two 11-byte records at 2 (8 letters and a 0, as the game's name entry writes them);
    // the record tables (0x180-0x1900) and the championship results (0x1918 + 100 each) hold the name of whoever set them,
    // in fields of at least 9 bytes (seen in a PS2 save: 68 record and 13 result fields with the player's name).
    static bool nameChar(char c) { return std::isalnum(uint8_t(c)) || c == ' '; }
    static void renamePlayer(std::vector<uint8_t> &d, const std::string &name)
    {
        std::string old; for (int i = 2; i < 11 && d[i]; ++i) old += char(d[i]);
        const auto put = [&](size_t at) { for (size_t i = 0; i < 9; ++i) d[at + i] = i < name.size() ? uint8_t(name[i]) : 0; };
        if (old.size() >= 2)
            for (size_t at = 0x180; at + 9 < 0x1900; ++at)
                if (!d[at - 1] && !std::memcmp(&d[at], old.data(), old.size()) && !d[at + old.size()]) put(at);
        if (old.size() >= 2) // the championship results: 13 of 100 bytes from 0x1910 (place, time, then the name at +8)
            for (size_t at = 0x1918; at < 0x1918 + 13 * 100; at += 100)
                if (!std::memcmp(&d[at], old.data(), old.size()) && !d[at + old.size()]) put(at);
        put(2);
        const uint32_t sum = rr_save::sum(d.data()); std::memcpy(d.data() + 0x2540, &sum, 4);
    }
    static int editWhat = 0; static std::string editText, editId; // 1 a save's name, 2 the player's name
    static int slotOpen = -1, slotSure = 0; static float slotScroll = 0; static std::string slotNote; static double slotNoteAt = -10;
    static bool inPlay(const std::string &id) { return id == (currentId.empty() ? "auto" : currentId); }
    static void scanSaves()
    {
        for (auto &s : slots) if (s.picture.id) UnloadTexture(s.picture);
        slots.clear(); slotOpen = -1;
        std::vector<std::string> files;
        if (DIR *dir = opendir(savesDir().c_str())) { while (const dirent *e = readdir(dir)) files.emplace_back(e->d_name); closedir(dir); }
        const auto has = [&](const std::string &f) { return std::find(files.begin(), files.end(), f) != files.end(); };
        for (const auto &f : std::vector<std::string>(files)) // unpack what the player put here
        {
            const size_t dot = f.rfind('.');
            if (f[0] == '.' || (dot != f.npos && (f.substr(dot) == ".sav" || f.substr(dot) == ".png" || f.substr(dot) == ".new" || f.substr(dot) == ".mark"))) continue;
            const std::string id = dot == f.npos ? f : f.substr(0, dot);
            if (has(id + ".sav")) continue;
            if (const auto d = foreign(readFile((savesDir() + f).c_str(), 16u << 20)); !d.empty() && writeFile(savePath(id, ".sav"), d.data(), d.size())) { files.push_back(id + ".sav"); writeMark(id, {false, true}); files.push_back(id + ".mark"); }
        }
        // A .sav with no mark: from outside, once marks exist (saves/.marks); before that every save was made here.
        const bool marking = has(".marks");
        for (const auto &f : std::vector<std::string>(files))
            if (f.size() > 4 && f.substr(f.size() - 4) == ".sav" && !has(f.substr(0, f.size() - 4) + ".mark")) writeMark(f.substr(0, f.size() - 4), {false, marking});
        if (!marking) writeFile(savesDir() + ".marks", "1", 1);
        for (const auto &f : files)
        {
            if (f.size() < 5 || f.substr(f.size() - 4) != ".sav") continue;
            Slot s; s.id = f.substr(0, f.size() - 4); s.data = readFile(savePath(s.id, ".sav").c_str(), 1u << 16);
            if (!rr_save::good(s.data)) continue;
            s.sum = rr_save::look(s.data);
            struct stat st{}; if (!stat(savePath(s.id, ".sav").c_str(), &st)) s.time = st.st_mtime;
            s.mark = readMark(s.id);
            char t[40]; std::strftime(t, sizeof t, "%d-%m-%Y  %H:%M", std::localtime(&s.time)); s.when = t;
            if (const auto p = readFile(savePath(s.id, ".png").c_str(), 4u << 20); !p.empty())
                if (Image im = LoadImageFromMemory(".png", p.data(), int(p.size())); im.data) { s.picture = LoadTextureFromImage(im); UnloadImage(im); GenTextureMipmaps(&s.picture); SetTextureFilter(s.picture, TEXTURE_FILTER_TRILINEAR); }
            slots.push_back(std::move(s));
        }
        if (!currentId.empty() && !has(currentId + ".sav")) setCurrent("");
        // The autosave and the slot in play are the same game: one card. Without a slot of its own the autosave is that card.
        std::erase_if(slots, [](const Slot &s) { return (s.id == "auto" && (saveOnly || !currentId.empty())) || (s.id == "auto-before" && saveOnly); });
        std::sort(slots.begin(), slots.end(), [](const Slot &a, const Slot &b) { if (inPlay(a.id) != inPlay(b.id)) return inPlay(a.id); return a.time > b.time; });
    }
    static std::string slotTitle(const std::string &id)
    {
        if (id == "auto") return indo() ? "Simpan Otomatis" : "Autosave";
        if (id == "auto-before") return indo() ? "Cadangan Otomatis" : "Autosave Backup";
        if (id.rfind("slot-", 0) == 0) return "Slot " + id.substr(5);
        return id;
    }
    static void slotPicture(const Slot &s, Rectangle r)
    {
        if (s.picture.id)
        {
            const float w = float(s.picture.width), h = std::min(float(s.picture.height), w * r.height / r.width);
            DrawTexturePro(s.picture, Rectangle{0, (s.picture.height - h) / 2, w, h}, r, Vector2{0, 0}, 0, WHITE);
        }
        else
        {
            DrawRectangleGradientEx(r, Color{40, 34, 120, 255}, Color{16, 12, 40, 255}, Color{120, 60, 16, 255}, Color{60, 40, 130, 255});
            say("RUMBLE RACING", r.x + r.width / 2, r.y + r.height / 2, r.height * 0.18f, Color{255, 255, 255, 150}, true);
        }
    }
    static void inUse(float x, float y) // the mark on the slot in play
    {
        const char *t = indo() ? "Dipakai" : "In use"; const float size = 0.034f * H, w = wordWidth(t, size) + 0.03f * H;
        DrawRectangleRounded({x, y, w, 0.052f * H}, 0.4f, 6, kYellow); word(t, x + w / 2, y + 0.026f * H, size, BLACK, true);
    }
    static void bar(Rectangle r, int percent)
    {
        DrawRectangleRounded(r, 1, 6, Color{255, 255, 255, 50});
        if (percent > 0) DrawRectangleRounded({r.x, r.y, std::max(r.height, r.width * percent / 100.0f), r.height}, 1, 6, kYellow);
    }
    static void note(const char *id, const char *en) { slotNote = indo() ? id : en; slotNoteAt = GetTime(); }
    static bool importing = false, newAsked = false; // the import list is up; New Slot asks: from the start, or a copy of the game in play
    static void openSaves(bool saving = false) { saveOnly = saving; importing = newAsked = false; frontPage = fpSave; slotNoteAt = -10; slotScroll = 0; saveNow(); scanSaves(); press.armed = false; }
    static std::vector<uint8_t> nowState() { std::lock_guard lock(rr_save::mutex); return rr_save::state; }
    static std::string playerOf(const Slot &s) { return s.sum.name.empty() ? (indo() ? "Pemain 1" : "Player 1") : s.sum.name; }
    static bool putSave(const std::string &id)
    {
        const auto d = nowState(); saveNow(); // the slot played until now keeps all of it
        if (!rr_save::good(d) || !writeFile(savePath(id, ".sav"), d.data(), d.size())) { note("Gagal menyimpan.", "Could not save."); return false; }
        setCurrent(id); writeMark(id, playing);
        if (lastShot.data) writeShot(id); else copyFile(savePath("auto", ".png"), savePath(id, ".png"));
        note("Tersimpan.", "Saved.");
        return true;
    }
    static void nameEditor(const Slot &s);
    static std::string freeSlot() { int n = 1; while (FileExists(savePath("slot-" + std::to_string(n), ".sav").c_str())) ++n; return "slot-" + std::to_string(n); }
    static void keepBackup() // the game in play, before another one takes its place: a slot has it already, one without goes to the backup
    {
        saveNow();
        if (!currentId.empty()) return;
        copyFile(savePath("auto", ".sav"), savePath("auto-before", ".sav")); copyFile(savePath("auto", ".png"), savePath("auto-before", ".png")); copyFile(savePath("auto", ".mark"), savePath("auto-before", ".mark"));
    }
    static void startFresh() // a new slot with the game's own new data, and that is the game in play from now on
    {
        std::vector<uint8_t> d, now = nowState(); { std::lock_guard lock(rr_save::mutex); d = rr_save::blank; }
        if (!rr_save::good(d)) { note("Gagal membuat data baru.", "Could not make new data."); return; }
        if (rr_save::good(now)) { std::copy_n(now.begin() + 0x1900, 14, d.begin() + 0x1900); const uint32_t sum = rr_save::sum(d.data()); std::memcpy(d.data() + 0x2540, &sum, 4); } // the sound settings stay
        const std::string id = freeSlot();
        if (!writeFile(savePath(id, ".sav"), d.data(), d.size())) { note("Gagal menyimpan.", "Could not save."); return; }
        keepBackup(); std::remove(savePath("auto", ".png").c_str()); writeFile(savePath("auto", ".sav"), d.data(), d.size()); // shown right away
        if (lastShot.data) { UnloadImage(lastShot); lastShot = {}; }
        shotNew = false; setCurrent(id); playing = {}; rr_touch::cheatUsed = false; writeMark(id, playing); writeMark("auto", playing);
        { std::lock_guard lock(rr_save::mutex); rr_save::state = d; rr_save::load = std::move(d); }
        RUNTIME_LOG("[save] new data in " << id << std::endl);
        note("Data baru dimulai.", "New data started.");
    }
    static void newSlotBox()
    {
        focusPage(4004);
        const float wide = 1.50f * H, high = 0.48f * H; const Rectangle box{(W - wide) / 2, (H - high) / 2, wide, high};
        DrawRectangle(0, 0, int(W), int(H), Color{0, 0, 0, 170}); DrawRectangleRec(box, Color{6, 6, 22, 240}); silver(box);
        say(indo() ? "Slot Baru" : "New Slot", W / 2, box.y + 0.080f * H, 0.060f * H, kYellow, true);
        say(indo() ? "Mulai Baru: data kosong, dari nol." : "Start Fresh: empty data, from the beginning.", W / 2, box.y + 0.165f * H, 0.042f * H, WHITE, true);
        const std::string old = currentId.empty() ? (indo() ? "Progres sekarang masuk ke Cadangan Otomatis." : "The game in play goes to Autosave Backup.") : (indo() ? "Progres sekarang tetap ada di " : "The game in play stays in ") + slotTitle(currentId) + ".";
        say(old.c_str(), W / 2, box.y + 0.225f * H, 0.042f * H, kText, true);
        const float w = 0.42f * H, g = 0.035f * H, y = box.y + high - 0.150f * H, x = W / 2 - w * 1.5f - g;
        if (pill({x, y, w, 0.10f * H}, indo() ? "Batal" : "Cancel", false) || padBack() || backKey()) { newAsked = false; press.armed = false; return; }
        if (pill({x + w + g, y, w, 0.10f * H}, indo() ? "Salin Progres" : "Copy Progress", false)) { putSave(freeSlot()); scanSaves(); newAsked = false; press.armed = false; return; }
        if (pill({x + (w + g) * 2, y, w, 0.10f * H}, indo() ? "Mulai Baru" : "Start Fresh", true)) { startFresh(); scanSaves(); newAsked = false; press.armed = false; }
    }
    // ---- import: the saves of this game found on the phone (RumbleRacing, Download, Documents and the folders in them), to choose from
    struct Import { std::string name, folder; std::vector<uint8_t> data; rr_save::Summary sum; time_t time = 0; };
    static std::vector<Import> imports; static std::mutex importMutex; static std::atomic<bool> importBusy{false};
    static float importScroll = 0;
    static void findImports() // on its own thread: many files may have to be read
    {
        namespace fs = std::filesystem;
        std::vector<Import> now; std::set<std::string> seen; int files = 0;
        const std::string own = savesDir();
        const std::function<void(const fs::path &, int)> walk = [&](const fs::path &dir, int depth) {
            std::error_code ec;
            for (fs::directory_iterator i(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && i != end; i.increment(ec))
            {
                std::error_code one; const std::string path = i->path().string(), name = i->path().filename().string();
                if (name.empty() || name[0] == '.') continue;
                if (i->is_directory(one))
                {
                    if (depth > 0 && name != "Android" && name != "disc" && path + "/" != own) walk(i->path(), depth - 1);
                    continue;
                }
                const uint64_t size = i->file_size(one); if (one || !size || size > 17u << 20) continue;
                std::string x = i->path().extension().string(); for (char &ch : x) ch = char(std::tolower(uint8_t(ch)));
                static const std::set<std::string> kinds{".psu", ".zip", ".sav", ".ps2", ".mc2", ".mcd", ".bin", ".xps", ".sps"};
                if ((!kinds.count(x) && size != rr_save::kSize) || (size < rr_save::kSize && x != ".zip") || /* a packed one can be small */ !seen.insert(path).second || ++files > 600) continue;
                auto d = foreign(readFile(path.c_str(), 17u << 20)); if (d.empty()) continue;
                Import f; f.name = name; f.folder = i->path().parent_path().filename().string(); f.sum = rr_save::look(d); f.data = std::move(d);
                struct stat st{}; if (!stat(path.c_str(), &st)) f.time = st.st_mtime;
                now.push_back(std::move(f));
            }
        };
        walk(rr_path::dir(), 2);
        if (rr_path::visible) { walk("/storage/emulated/0/Download", 2); walk("/storage/emulated/0/Documents", 2); walk("/storage/emulated/0", 2); }
        std::sort(now.begin(), now.end(), [](const Import &a, const Import &b) { return a.time > b.time; });
        RUNTIME_LOG("[save] import: " << now.size() << " saves in " << files << " files" << std::endl);
        { std::lock_guard lock(importMutex); imports = std::move(now); }
        importBusy = false;
    }
    static void openImport()
    {
        importing = true; importScroll = 0; press.armed = false;
        if (!importBusy.exchange(true)) { { std::lock_guard lock(importMutex); imports.clear(); } std::thread(findImports).detach(); }
    }
    static void takeImport(const Import &f) // into the save folder, then its page is open with the Load button
    {
        std::string id;
        for (const Slot &s : slots) if (s.id != "auto" && s.id != "auto-before" && s.data == f.data) id = s.id;
        if (!id.empty()) note("Save ini sudah ada.", "This save is already here.");
        else
        {
            for (const char ch : f.name.substr(0, f.name.rfind('.'))) if ((nameChar(ch) || ch == '-' || ch == '_' || ch == '(' || ch == ')') && id.size() < 20) id += ch;
            while (!id.empty() && id.back() == ' ') id.pop_back();
            while (!id.empty() && id.front() == ' ') id.erase(id.begin());
            if (id.empty() || id == "auto" || id == "auto-before" || id == "current") id = indo() ? "Impor" : "Import";
            if (FileExists(savePath(id, ".sav").c_str())) { int n = 2; while (FileExists(savePath(id + " " + std::to_string(n), ".sav").c_str())) ++n; id += " " + std::to_string(n); }
            if (!writeFile(savePath(id, ".sav"), f.data.data(), f.data.size())) { note("Gagal mengimpor.", "Could not import."); return; }
            writeMark(id, {false, true}); note("Berhasil diimpor.", "Imported.");
        }
        scanSaves(); importing = false; slotScroll = 0; slotSure = 0; press.armed = false;
        for (size_t i = 0; i < slots.size(); ++i) if (slots[i].id == id) slotOpen = int(i);
    }
    static void importMenu()
    {
        focusPage(4003);
        DrawRectangle(0, 0, int(W), int(H), Color{4, 4, 16, 175});
        const float left = 0.07f * W, wide = 0.86f * W, top = 0.235f * H, rh = 0.125f * H, gap = 0.020f * H, low = H - 0.16f * H;
        say(indo() ? "Impor Save" : "Import Save", left, 0.075f * H, 0.072f * H, kYellow);
        if (GetTime() - slotNoteAt < 3) say(slotNote.c_str(), left + wide - wordWidth(slotNote.c_str(), 0.050f * H), 0.078f * H, 0.050f * H, WHITE);
        sayFit(rr_path::visible ? (indo() ? "Save Rumble Racing di folder RumbleRacing, Download dan Documents (.psu, .zip, .sav, .ps2):" : "Rumble Racing saves in the folders RumbleRacing, Download and Documents (.psu, .zip, .sav, .ps2):")
                                : (indo() ? "Save Rumble Racing di Android/data/com.rumble.port/files (.psu, .zip, .sav, .ps2):" : "Rumble Racing saves in Android/data/com.rumble.port/files (.psu, .zip, .sav, .ps2):"), left, 0.165f * H, 0.038f * H, wide, kText);
        std::unique_lock lock(importMutex); const int n = int(imports.size());
        const float most = std::max(0.0f, n * (rh + gap) - (low - top));
        static float from = 0; static bool slid = false;
        if (press.pressed) { from = importScroll; slid = false; }
        if (press.down && press.armed) { const float d = press.now.y - press.start.y; if (std::abs(d) > 0.03f * H) slid = true; if (slid) importScroll = from - d; }
        if (padMode && focusSet && focus.height == rh) { if (focus.y < top) importScroll -= top - focus.y; else if (focus.y + rh > low) importScroll += focus.y + rh - low; }
        importScroll = std::clamp(importScroll, 0.0f, most);
        if (static float shown = 0; shown != importScroll) { if (padMode && focus.height == rh) focus.y -= importScroll - shown; shown = importScroll; }
        int taken = -1;
        BeginScissorMode(0, int(top - 0.01f * H), int(W), int(low - top + 0.02f * H));
        for (int i = 0; i < n; ++i)
        {
            const Import &f = imports[size_t(i)]; const Rectangle r{left, top + i * (rh + gap) - importScroll, wide, rh};
            if (!padMode && (r.y > low || r.y + rh < top)) continue;
            const bool on = !slid && held(r); char t[120], when[40]; std::strftime(when, sizeof when, "%d-%m-%Y", std::localtime(&f.time));
            DrawRectangleRec(r, Color{6, 6, 24, 225}); DrawRectangleLinesEx(r, on ? 4 : 2, on ? kYellow : Color{170, 178, 190, 220});
            std::snprintf(t, sizeof t, "%d%%", f.sum.percent); const float pw = wordWidth(t, 0.054f * H);
            say(t, r.x + wide - pw - 0.03f * H, r.y + rh / 2, 0.054f * H, kYellow);
            sayFit(f.name, r.x + 0.03f * H, r.y + rh * 0.32f, 0.044f * H, wide - pw - 0.10f * H, on ? kYellow : WHITE);
            std::snprintf(t, sizeof t, "%s   %s %d/13   %s", f.sum.name.empty() ? (indo() ? "Pemain 1" : "Player 1") : f.sum.name.c_str(), indo() ? "Piala" : "Cups", f.sum.cups, when);
            sayFit(std::string(t) + "   " + f.folder, r.x + 0.03f * H, r.y + rh * 0.72f, 0.035f * H, wide - pw - 0.10f * H, Color{170, 175, 230, 255});
            if (!slid && clicked(r) && (padMode || (press.now.y > top && press.now.y < low))) taken = i;
        }
        EndScissorMode();
        if (!n)
        {
            const bool busy = importBusy; static const char *dots[] = {"", ".", "..", "..."};
            const std::string a = busy ? std::string(indo() ? "Mencari save" : "Looking for saves") + dots[int(GetTime() * 2) % 4] : indo() ? "Belum ada save yang ditemukan." : "No save found yet.";
            say(a.c_str(), W / 2, 0.46f * H, 0.056f * H, WHITE, true);
            if (!busy) say(indo() ? "Taruh file save di folder Download, lalu tekan Cari Lagi." : "Put the save file in the Download folder, then press Search Again.", W / 2, 0.55f * H, 0.042f * H, kText, true);
        }
        const float by = H - 0.135f * H, bw = 0.42f * H; static bool waiting = false;
        if (taken >= 0) { const Import f = imports[size_t(taken)]; lock.unlock(); takeImport(f); return; }
        lock.unlock();
        if (pill({W - 0.07f * H - bw, by, bw, 0.080f * H}, indo() ? "Pilih dari Folder" : "Choose from Folder", n == 0)) { waiting = android_pick::open(); press.armed = false; if (!waiting) note("File tidak bisa dibaca.", "Cannot read the file."); }
        if (!importBusy && pill({W - 0.11f * H - bw * 2, by, bw, 0.080f * H}, indo() ? "Cari Lagi" : "Search Again", false)) openImport();
        if (std::string path; waiting)
            if (const int got = android_pick::take(path); got)
            {
                waiting = false; Import f;
                if (got == 1)
                {
                    std::vector<uint8_t> d;
                    if (FILE *in = android_pick::openFile(path))
                    {
                        std::fseek(in, 0, SEEK_END); const long size = std::ftell(in); std::rewind(in);
                        if (size > 0 && size <= 17 << 20) { d.resize(size_t(size)); d.resize(std::fread(d.data(), 1, d.size(), in)); }
                        std::fclose(in);
                    }
                    f.data = foreign(d); f.name = std::filesystem::path(path).filename().string();
                    if (!f.data.empty()) { takeImport(f); return; }
                    note("Bukan save Rumble Racing USA.", "Not a Rumble Racing USA save.");
                }
                else if (got == -2) note("File tidak bisa dibaca.", "Cannot read the file.");
            }
        if (backKnob()) { importing = false; press.armed = false; }
    }
    static void eggList(const Slot &s) // the easter eggs of a save: the car each one gives, found or not
    {
        focusPage(4003);
        DrawRectangle(0, 0, int(W), int(H), Color{0, 0, 0, 170});
        const Rectangle box{W / 2 - 0.86f * H, 0.10f * H, 1.72f * H, 0.80f * H};
        DrawRectangleRec(box, Color{6, 6, 22, 240}); silver(box);
        char t[96]; std::snprintf(t, sizeof t, "%s  %d/%d", indo() ? "Easter Egg" : "Easter Eggs", s.sum.eggs, rr_save::kEggs);
        say(t, W / 2, box.y + 0.065f * H, 0.056f * H, kYellow, true);
        say(indo() ? "Tiap telur tersembunyi di trek membuka satu mobil." : "Each egg hidden on a track opens one car.", W / 2, box.y + 0.120f * H, 0.034f * H, Color{200, 200, 220, 255}, true);
        for (int i = 0; i < rr_save::kEggs; ++i)
        {
            const bool got = s.sum.eggMask >> i & 1; const float x = box.x + 0.12f * H + float(i / 7) * 0.80f * H, y = box.y + 0.20f * H + float(i % 7) * 0.068f * H;
            if (got) DrawCircleV({x, y}, 0.016f * H, kYellow); else DrawRing({x, y}, 0.012f * H, 0.017f * H, 0, 360, 24, Color{150, 156, 170, 220});
            const std::string car = guestText(peek<uint32_t>(0x1eac80 + uint32_t(rr_save::kFirstEggCar + i) * 28));
            say(car.c_str(), x + 0.04f * H, y, 0.040f * H, got ? WHITE : Color{140, 146, 160, 255});
            say(got ? (indo() ? "sudah" : "found") : (indo() ? "belum" : "not yet"), x + 0.58f * H, y, 0.032f * H, got ? kYellow : Color{140, 146, 160, 255}, true);
        }
        if (pill({W / 2 - 0.18f * H, box.y + box.height - 0.12f * H, 0.36f * H, 0.085f * H}, "Back", true) || padBack() || backKey()) { editWhat = 0; press.armed = false; }
    }
    static void saveMenu()
    {
        if (importing && !saveOnly) { importMenu(); return; }
        focusPage(slotOpen < 0 ? 4000 : 4001);
        DrawRectangle(0, 0, int(W), int(H), Color{4, 4, 16, 175});
        const float left = 0.07f * W, wide = 0.86f * W, gap = 0.035f * H, top = 0.155f * H, cw = (wide - gap * 2) / 3, ph = cw * 0.45f, ch = ph + 0.165f * H;
        const int cards = int(slots.size()) + 1, lines = (cards + 2) / 3; const float most = std::max(0.0f, lines * (ch + gap) - (H - top - 0.16f * H));
        static float from = 0; static bool slid = false;
        if (slotOpen < 0)
        {
            if (press.pressed) { from = slotScroll; slid = false; }
            if (press.down && press.armed) { const float d = press.now.y - press.start.y; if (std::abs(d) > 0.03f * H) slid = true; if (slid) slotScroll = from - d; }
            if (padMode && focusSet) { if (focus.y < top) slotScroll -= top - focus.y; else if (focus.y + ch > H - 0.16f * H) slotScroll += focus.y + ch - (H - 0.16f * H); }
            const float before = slotScroll;
            slotScroll = std::clamp(slotScroll, 0.0f, most); (void)before;
            if (static float shown = 0; shown != slotScroll) { if (padMode) focus.y -= slotScroll - shown; shown = slotScroll; }
        }
        int pickedCard = -1;
        BeginScissorMode(0, int(top - 0.02f * H), int(W), int(H - top - 0.13f * H));
        for (int i = 0; i < cards; ++i)
        {
            const Rectangle r{left + float(i % 3) * (cw + gap), top + float(i / 3) * (ch + gap) - slotScroll, cw, ch};
            if (!padMode && (r.y > H || r.y + r.height < 0)) continue;
            const bool on = slotOpen < 0 && !newAsked && !slid && held(r);
            DrawRectangleRec(r, Color{6, 6, 24, 225});
            if (i == 0)
            {
                say("+", r.x + cw / 2, r.y + ch * 0.40f, 0.16f * H, on ? kYellow : WHITE, true);
                say(indo() ? "Slot Baru" : "New Slot", r.x + cw / 2, r.y + ch * 0.72f, 0.050f * H, on ? kYellow : WHITE, true);
            }
            else
            {
                const Slot &s = slots[size_t(i - 1)]; const float x = r.x + 0.025f * H, y = r.y + ph; char t[80];
                slotPicture(s, {r.x, r.y, cw, ph});
                std::snprintf(t, sizeof t, "%d%%", s.sum.percent); const float pw = wordWidth(t, 0.046f * H);
                sayFit(slotTitle(s.id), x, y + 0.033f * H, 0.044f * H, cw - 0.05f * H - pw - 0.03f * H, on || inPlay(s.id) ? kYellow : WHITE);
                say(t, r.x + cw - 0.025f * H - pw, y + 0.033f * H, 0.046f * H, kYellow);
                if (inPlay(s.id)) inUse(r.x + 0.015f * H, r.y + 0.015f * H);
                markTag(r.x + cw - 0.015f * H, r.y + 0.015f * H, s.mark);
                bar({x, y + 0.063f * H, cw - 0.05f * H, 0.010f * H}, s.sum.percent);
                std::snprintf(t, sizeof t, "%s   %s %d/13   %s %d/%d", playerOf(s).c_str(), indo() ? "Piala" : "Cups", s.sum.cups, indo() ? "Telur" : "Eggs", s.sum.eggs, rr_save::kEggs);
                sayFit(t, x, y + 0.098f * H, 0.036f * H, cw - 0.05f * H, kText);
                sayFit(inPlay(s.id) && s.id != "auto" ? s.when + (indo() ? "   Otomatis" : "   Autosave") : s.when, x, y + 0.138f * H, 0.034f * H, cw - 0.05f * H, Color{170, 175, 230, 255});
            }
            const bool used = i > 0 && inPlay(slots[size_t(i - 1)].id);
            DrawRectangleLinesEx(r, on || used ? 4 : 2, on || used ? kYellow : Color{170, 178, 190, 220});
            if (slotOpen < 0 && !newAsked && !slid && clicked(r) && (padMode || (press.now.y > top && press.now.y < H - 0.15f * H))) pickedCard = i;
        }
        EndScissorMode();
        say(saveOnly ? (indo() ? "Simpan ke Slot Mana?" : "Save to Which Slot?") : indo() ? "Muat dan Simpan" : "Load and Save", left, 0.075f * H, 0.072f * H, kYellow);
        if (GetTime() - slotNoteAt < 3) say(slotNote.c_str(), left + wide - wordWidth(slotNote.c_str(), 0.050f * H), 0.078f * H, 0.050f * H, WHITE);
        if (pickedCard == 0)
        {
            if (!saveOnly) { newAsked = true; press.armed = false; return; }
            putSave(freeSlot()); scanSaves(); return;
        }
        if (newAsked) { newSlotBox(); return; }
        if (pickedCard > 0) { slotOpen = pickedCard - 1; slotSure = 0; press.armed = false; return; }
        if (slotOpen < 0)
        {
            say(saveOnly ? (indo() ? "Pilih slot baru, atau slot lama untuk ditimpa." : "Choose a new slot, or an old one to overwrite.") : indo() ? "Progres tersimpan otomatis ke slot yang dipakai." : "Your progress is saved by itself into the slot in use.", W / 2, H - 0.095f * H, 0.040f * H, Color{200, 200, 220, 255}, true);
            if (!saveOnly && pill({W - 0.07f * H - 0.42f * H, H - 0.135f * H, 0.42f * H, 0.080f * H}, indo() ? "Impor Save" : "Import Save", false)) { openImport(); return; }
            if (backKnob()) fadeTo([] { frontPage = fpNone; press.armed = false; });
            return;
        }
        const Slot s = slots[size_t(slotOpen)];
        if (editWhat == 3) { eggList(s); return; }
        if (editWhat) { nameEditor(s); return; }
        DrawRectangle(0, 0, int(W), int(H), Color{0, 0, 0, 150});
        // Picture and facts on top, the career bar, a row for names and eggs, then the main buttons.
        const Rectangle box{W / 2 - 0.86f * H, 0.07f * H, 1.72f * H, 0.86f * H};
        DrawRectangleRec(box, Color{6, 6, 22, 240}); silver(box);
        const Rectangle pic{box.x + 0.05f * H, box.y + 0.06f * H, 0.80f * H, 0.80f * H * 0.45f}; slotPicture(s, pic); DrawRectangleLinesEx(pic, 2, Color{170, 178, 190, 220});
        const float x = pic.x + pic.width + 0.05f * H, vx = x + 0.22f * H, room = box.x + box.width - 0.05f * H - vx; float y = pic.y + 0.10f * H; char t[96];
        const auto row = [&](const char *a, const std::string &v) { say(a, x, y, 0.040f * H, Color{170, 175, 230, 255}); sayFit(v, vx, y, 0.040f * H, room, WHITE); y += 0.052f * H; };
        const bool used = inPlay(s.id), mine = s.id != "auto" && s.id != "auto-before", other = mine && !used; // the one in play is neither loaded, overwritten nor deleted
        sayFit(slotTitle(s.id), x, pic.y + 0.03f * H, 0.056f * H, box.x + box.width - 0.05f * H - x, kYellow);
        row(indo() ? "Pemain" : "Player", playerOf(s));
        std::snprintf(t, sizeof t, "%d/13 (%d %s)", s.sum.cups, s.sum.gold, indo() ? "emas" : "gold"); row(indo() ? "Piala" : "Cups", t);
        std::snprintf(t, sizeof t, "%d/36", s.sum.cars); row(indo() ? "Mobil" : "Cars", t);
        std::snprintf(t, sizeof t, "%d/15", std::min(s.sum.tracks, 15)); row(indo() ? "Trek" : "Tracks", t);
        std::snprintf(t, sizeof t, "%d/%d", s.sum.eggs, rr_save::kEggs); row(indo() ? "Telur" : "Eggs", t);
        row(indo() ? "Tanggal" : "Date", s.when);
        if (used) inUse(pic.x + 0.015f * H, pic.y + 0.015f * H);
        markTag(pic.x + pic.width - 0.015f * H, pic.y + 0.015f * H, s.mark);
        const float careerY = pic.y + pic.height + 0.060f * H;
        std::snprintf(t, sizeof t, "%s %d%%", indo() ? "Karier" : "Career", s.sum.percent); say(t, pic.x, careerY, 0.048f * H, kYellow);
        bar({pic.x + 0.36f * H, careerY - 0.008f * H, box.x + box.width - pic.x - 0.42f * H, 0.016f * H}, s.sum.percent);
        { // names and eggs
            const int k = mine ? 3 : 2; const float w = 0.46f * H, g = 0.045f * H, sy = careerY + 0.065f * H; float sx = W / 2 - (w * k + g * (k - 1)) / 2;
            const auto small = [&](const char *label) { const Rectangle r{sx, sy, w, 0.080f * H}; sx += w + g; return pill(r, label, false); };
            if (mine && small(indo() ? "Ganti Nama Save" : "Rename Save")) { editWhat = 1; editId = s.id; editText = s.id.rfind("slot-", 0) == 0 ? "" : s.id; ime::show(editText); press.armed = false; }
            if (small(indo() ? "Ganti Nama Pemain" : "Rename Player")) { editWhat = 2; editId = s.id; editText = s.sum.name; ime::show(editText); press.armed = false; }
            if (small(indo() ? "Lihat Telur" : "See Eggs")) { editWhat = 3; press.armed = false; }
        }
        const int n = 1 + (other ? 2 : 0) + (saveOnly && used) + (!saveOnly && !used); const float bw = 0.36f * H, bg = 0.045f * H, by = box.y + box.height - 0.135f * H; float bx = W / 2 - (bw * n + bg * (n - 1)) / 2;
        const auto button = [&](const char *label, bool bright) { const Rectangle r{bx, by, bw, 0.090f * H}; bx += bw + bg; return pill(r, label, bright); };
        if (button("Back", false) || padBack() || backKey()) { slotOpen = -1; press.armed = false; return; }
        if (other && button(slotSure == 1 ? (indo() ? "Yakin hapus?" : "Really?") : indo() ? "Hapus" : "Delete", slotSure == 1))
        {
            if (slotSure != 1) slotSure = 1;
            else { std::remove(savePath(s.id, ".sav").c_str()); std::remove(savePath(s.id, ".png").c_str()); std::remove(savePath(s.id, ".mark").c_str()); note("Dihapus.", "Deleted."); scanSaves(); return; }
        }
        if (saveOnly && used && button(indo() ? "Simpan" : "Save", true)) { putSave(s.id); scanSaves(); return; }
        if (other && button(slotSure == 2 ? (indo() ? "Yakin timpa?" : "Really?") : indo() ? "Timpa" : "Overwrite", saveOnly || slotSure == 2))
        {
            if (slotSure != 2) slotSure = 2;
            else { putSave(s.id); scanSaves(); return; }
        }
        if (!saveOnly && !used && button(indo() ? "Muat" : "Load", true))
        {
            // What was being played stays available: in its slot, or as the backup (which may be the one loaded now: its picture first).
            copyFile(savePath(s.id, ".png"), savePath("auto-next", ".png"));
            if (!mine && !currentId.empty()) for (const char *end : {".sav", ".png", ".mark"}) std::remove(savePath(s.id, end).c_str()); // the backup is the game in play now
            keepBackup();
            std::remove(savePath("auto", ".png").c_str()); std::rename(savePath("auto-next", ".png").c_str(), savePath("auto", ".png").c_str());
            if (lastShot.data) { UnloadImage(lastShot); lastShot = {}; }
            shotNew = false; playing = s.mark; rr_touch::cheatUsed = false; writeMark("auto", playing); // the cheats still on mark it again in the next race
            { std::lock_guard lock(rr_save::mutex); rr_save::load = rr_save::state = s.data; }
            writeFile(savePath("auto", ".sav"), s.data.data(), s.data.size());
            setCurrent(mine ? s.id : "");
            note("Berhasil dimuat.", "Loaded."); scanSaves(); press.armed = false; return;
        }
    }
    // Typing a new name with the phone's keyboard (it covers the lower half, so everything sits at the top).
    static void nameEditor(const Slot &s)
    {
        focusPage(4002);
        const bool player = editWhat == 2; const size_t most = player ? 8 : 24;
        if (!ime::open) ime::show(editText);
        if (std::string t = ime::current(); t != editText)
            { editText.clear(); for (const char c : t) if ((player ? nameChar(c) : nameChar(c) || c == '-' || c == '_' || c == '(' || c == ')') && editText.size() < most) editText += c; }
        DrawRectangle(0, 0, int(W), int(H), Color{0, 0, 0, 200});
        say(player ? (indo() ? "Nama Pemain" : "Player Name") : (indo() ? "Nama Save" : "Save Name"), W / 2, 0.075f * H, 0.060f * H, kYellow, true);
        const Rectangle field{W / 2 - 0.75f * H, 0.135f * H, 1.5f * H, 0.115f * H};
        DrawRectangleRec(field, Color{6, 6, 30, 240}); DrawRectangleLinesEx(field, 3, kYellow);
        const std::string shown = editText + (std::fmod(GetTime(), 1.0) < 0.5 ? "_" : " ");
        say(shown.c_str(), field.x + 0.03f * H, field.y + field.height / 2, 0.060f * H, WHITE);
        char t[96]; std::snprintf(t, sizeof t, indo() ? "Huruf, angka, spasi; paling banyak %zu" : "Letters, digits, spaces; at most %zu", most);
        say(t, W / 2, field.y + field.height + 0.045f * H, 0.034f * H, Color{200, 200, 220, 255}, true);
        if (clicked(field)) ime::show(editText);
        std::string name = editText; while (!name.empty() && name.back() == ' ') name.pop_back(); while (!name.empty() && name.front() == ' ') name.erase(name.begin());
        const float bw = 0.36f * H, bh = 0.085f * H;
        const bool leave = pill({0.04f * H, 0.02f * H, bw, bh}, indo() ? "Batal" : "Cancel", false) || padBack() || backKey();
        const bool ok = pill({W - 0.04f * H - bw, 0.02f * H, bw, bh}, indo() ? "Simpan" : "Save", !name.empty());
        if (ok && !name.empty())
        {
            if (!player)
            {
                if (name == s.id) {}
                else if (FileExists(savePath(name, ".sav").c_str()) || name == "auto" || name == "auto-before" || name == "current") { note("Nama itu sudah dipakai.", "That name is taken."); return; }
                else
                {
                    std::rename(savePath(s.id, ".sav").c_str(), savePath(name, ".sav").c_str()); std::rename(savePath(s.id, ".png").c_str(), savePath(name, ".png").c_str()); std::rename(savePath(s.id, ".mark").c_str(), savePath(name, ".mark").c_str());
                    if (currentId == s.id) setCurrent(name);
                    note("Nama diganti.", "Renamed.");
                }
            }
            else
            {
                // The game in play: its name goes into the game too, and from there into every save after.
                std::vector<uint8_t> d = inPlay(s.id) ? nowState() : s.data;
                if (rr_save::good(d))
                {
                    renamePlayer(d, name);
                    if (inPlay(s.id)) { { std::lock_guard lock(rr_save::mutex); rr_save::load = rr_save::state = d; } keepState(d); }
                    else writeFile(savePath(s.id, ".sav"), d.data(), d.size());
                    note("Nama pemain diganti.", "Player renamed.");
                }
            }
        }
        if (ok || leave)
        {
            editWhat = 0; ime::hide(); press.armed = false;
            const std::string keep = !player && ok && !name.empty() && !FileExists(savePath(s.id, ".sav").c_str()) ? name : s.id;
            scanSaves(); for (size_t i = 0; i < slots.size(); ++i) if (slots[i].id == keep) slotOpen = int(i);
        }
    }
    static bool covers(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b) // all that b has opened and won, a has too
    {
        if (!std::equal(a.begin() + 2, a.begin() + 13, b.begin() + 2)) return false; // another player
        for (int i = 0; i < 36 * 3 + 16; ++i) if (b[0x1a + i] == 1 && a[0x1a + i] != 1) return false;
        for (int c = 0; c < 13; ++c)
        {
            const size_t at = 0x1910 + size_t(c) * 100; uint32_t ta, tb; std::memcpy(&ta, &a[at + 4], 4); std::memcpy(&tb, &b[at + 4], 4);
            if (tb && (!ta || int8_t(a[at]) > int8_t(b[at]))) return false;
        }
        return true;
    }
    static void startSaves()
    {
        mkdir(savesDir().c_str(), 0770);
        auto d = readFile(savePath("auto", ".sav").c_str(), 1u << 16);
        // Until 1.0.4 the slot marked in use kept what it had when it was saved or loaded. The autosave goes on into it now; what the
        // slot has and the autosave lacks (or a file put there by hand) is first kept as a save of its own.
        {
            const auto c = readFile((savesDir() + "current.txt").c_str(), 256); currentId.assign(c.begin(), c.end());
            const auto slot = currentId.empty() ? std::vector<uint8_t>{} : readFile(savePath(currentId, ".sav").c_str(), 1u << 16);
            if (currentId == "auto" || currentId == "auto-before" || !rr_save::good(slot)) { if (!currentId.empty()) setCurrent(""); }
            else if (!rr_save::good(d)) { d = slot; writeMark("auto", readMark(currentId)); }
            else if (slot != d)
            {
                const Mark now = readMark("auto"), had = readMark(currentId);
                if (!covers(d, slot) || (now.cheat && !had.cheat) || had.outside != now.outside)
                {
                    std::string base = currentId.rfind("slot-", 0) == 0 ? "Slot " + currentId.substr(5) : currentId, id = base += rr_lang::indonesian() ? " lama" : " old";
                    for (int n = 2; FileExists(savePath(id, ".sav").c_str()); ++n) id = base + " " + std::to_string(n);
                    for (const char *end : {".sav", ".png", ".mark"}) copyFile(savePath(currentId, end), savePath(id, end));
                    RUNTIME_LOG("[save] " << currentId << " differed from the autosave: kept as " << id << std::endl);
                }
                writeFile(savePath(currentId, ".sav"), d.data(), d.size()); writeMark(currentId, now); copyFile(savePath("auto", ".png"), savePath(currentId, ".png"));
            }
        }
        if (rr_save::good(d)) { std::lock_guard lock(rr_save::mutex); rr_save::load = std::move(d); }
        playing = readMark("auto");
        rr_save::boot = true;
    }
    // ---- codes (the PS2's password screen)
    static std::string codeText;
    static void openCodes() { frontPage = fpCode; codeText.clear(); rr_save::cheatResult = 0; slotNoteAt = -10; press.armed = false; }
    static void codeMenu()
    {
        DrawRectangle(0, 0, int(W), int(H), Color{4, 4, 16, 175});
        focusPage(4100);
        say(indo() ? "Kode Cheat" : "Cheat Code", W / 2, 0.085f * H, 0.072f * H, kYellow, true);
        const float cw = 0.105f * H, x0 = W / 2 - cw * 4.5f;
        for (int i = 0; i < 9; ++i)
        {
            const Rectangle r{x0 + cw * float(i) + 4, 0.15f * H, cw - 8, 0.115f * H};
            DrawRectangleRounded(r, 0.18f, 6, Color{6, 6, 30, 230}); DrawRectangleRoundedLinesEx(r, 0.18f, 6, 2, i == int(codeText.size()) ? kYellow : Color{170, 178, 190, 200});
            if (i < int(codeText.size())) { const char t[2] = {codeText[size_t(i)], 0}; say(t, r.x + r.width / 2, r.y + r.height / 2, 0.072f * H, WHITE, true); }
        }
        const int got = rr_save::cheatResult.exchange(0);
        if (got == 1) note("Kode salah.", "Wrong code.");
        else if (got == 2) note("Semua mobil, trek, dan cup terbuka!", "All cars, tracks and cups unlocked!");
        else if (got >= 200) { slotNote = (indo() ? "Mobil terbuka: " : "Car unlocked: ") + guestText(peek<uint32_t>(0x1eac80 + uint32_t(got - 200) * 28)); slotNoteAt = GetTime(); }
        else if (got >= 100) note("Kejuaraan terbuka!", "Championship unlocked!");
        if (got > 1) { codeText.clear(); rr_touch::cheatUsed = true; } // a code taken: the game in play is marked Cheated
        if (GetTime() - slotNoteAt < 4) say(slotNote.c_str(), W / 2, 0.315f * H, 0.048f * H, kYellow, true);
        static const char *rows[] = {"1234567890", "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM"};
        const float k = 0.150f * H, h = 0.116f * H;
        const auto key = [&](Rectangle r, const char *t) {
            r.x += 4; r.y += 4; r.width -= 8; r.height -= 8; const bool on = held(r);
            DrawRectangleRounded(r, 0.2f, 6, on ? Color{255, 212, 0, 240} : Color{20, 20, 70, 235}); DrawRectangleRoundedLinesEx(r, 0.2f, 6, 2, Color{150, 156, 170, 160});
            if (on) word(t, r.x + r.width / 2, r.y + r.height / 2, 0.056f * H, BLACK, true); else say(t, r.x + r.width / 2, r.y + r.height / 2, 0.056f * H, WHITE, true);
            return clicked(r);
        };
        for (int y = 0; y < 4; ++y)
        {
            const int n = int(std::strlen(rows[y])); const float x = W / 2 - k * float(n) / 2;
            for (int i = 0; i < n; ++i) { const char t[2] = {rows[y][i], 0}; if (key({x + k * float(i), 0.365f * H + h * float(y), k, h}, t) && codeText.size() < 9) codeText += t[0]; }
        }
        if (key({W / 2 + k * 3.5f, 0.365f * H + h * 3, k * 1.6f, h}, "Erase") && !codeText.empty()) codeText.pop_back();
        const bool full = codeText.size() == 9;
        if (pill({0.885f * W - 0.34f * H, H - 0.135f * H, 0.34f * H, 0.080f * H}, "Ok", full) && full) { std::lock_guard lock(rr_save::mutex); rr_save::cheat = codeText; }
        if (backKnob()) fadeTo([] { frontPage = fpNone; press.armed = false; });
    }
