    // local: the save files and their screen, and the code screen. Included by android_front.inl. files/saves holds NAME.sav (the PS2's own
    // save file) and NAME.png (a picture of the last race); a .zip or .psu put there is unpacked by itself.
    static constexpr const char *kSaves = "/storage/emulated/0/Android/data/com.rumble.port/files/saves/";
    enum FrontPage { fpNone, fpSave, fpCode };
    static FrontPage frontPage = fpNone;
    static bool indo() { return rr_lang::indonesian(); }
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
    static std::string savePath(const std::string &id, const char *end) { return std::string(kSaves) + id + end; }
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
            if (const auto old = readFile(savePath("auto", ".sav").c_str(), 1u << 16); rr_save::good(d) && old != d)
            {
                if (!writeFile(savePath("auto", ".sav"), d.data(), d.size())) RUNTIME_ERROR("[save] cannot write auto.sav" << std::endl);
                if (shotNew) { writeShot("auto"); shotNew = false; }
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
        for (size_t at = 0; at + rr_save::kSize <= d.size(); at += 4) // psu, and memory cards holding it in one piece
            if (d[at] == 8 && d[at + 1] == 0 && d[at + 0x18] < 2) { std::vector<uint8_t> one(d.begin() + long(at), d.begin() + long(at + rr_save::kSize)); if (rr_save::good(one)) return one; }
        return {};
    }
    // ---- the list
    static bool saveOnly = false; // choosing where to save
    struct Slot { std::string id, when; std::vector<uint8_t> data; rr_save::Summary sum; time_t time = 0; Texture2D picture{}; };
    static std::vector<Slot> slots;
    static int slotOpen = -1, slotSure = 0; static float slotScroll = 0; static std::string slotNote; static double slotNoteAt = -10;
    static void scanSaves()
    {
        for (auto &s : slots) if (s.picture.id) UnloadTexture(s.picture);
        slots.clear(); slotOpen = -1;
        std::vector<std::string> files;
        if (DIR *dir = opendir(kSaves)) { while (const dirent *e = readdir(dir)) files.emplace_back(e->d_name); closedir(dir); }
        const auto has = [&](const std::string &f) { return std::find(files.begin(), files.end(), f) != files.end(); };
        for (const auto &f : std::vector<std::string>(files)) // unpack what the player put here
        {
            const size_t dot = f.rfind('.');
            if (f[0] == '.' || (dot != f.npos && (f.substr(dot) == ".sav" || f.substr(dot) == ".png" || f.substr(dot) == ".new"))) continue;
            const std::string id = dot == f.npos ? f : f.substr(0, dot);
            if (has(id + ".sav")) continue;
            if (const auto d = foreign(readFile((std::string(kSaves) + f).c_str(), 16u << 20)); !d.empty() && writeFile(savePath(id, ".sav"), d.data(), d.size())) files.push_back(id + ".sav");
        }
        for (const auto &f : files)
        {
            if (f.size() < 5 || f.substr(f.size() - 4) != ".sav") continue;
            Slot s; s.id = f.substr(0, f.size() - 4); s.data = readFile(savePath(s.id, ".sav").c_str(), 1u << 16);
            if (!rr_save::good(s.data)) continue;
            s.sum = rr_save::look(s.data);
            struct stat st{}; if (!stat(savePath(s.id, ".sav").c_str(), &st)) s.time = st.st_mtime;
            char t[40]; std::strftime(t, sizeof t, "%d-%m-%Y  %H:%M", std::localtime(&s.time)); s.when = t;
            if (const auto p = readFile(savePath(s.id, ".png").c_str(), 4u << 20); !p.empty())
                if (Image im = LoadImageFromMemory(".png", p.data(), int(p.size())); im.data) { s.picture = LoadTextureFromImage(im); UnloadImage(im); GenTextureMipmaps(&s.picture); SetTextureFilter(s.picture, TEXTURE_FILTER_TRILINEAR); }
            slots.push_back(std::move(s));
        }
        if (saveOnly) std::erase_if(slots, [](const Slot &s) { return s.id == "auto" || s.id == "auto-before"; });
        std::sort(slots.begin(), slots.end(), [](const Slot &a, const Slot &b) { if ((a.id == "auto") != (b.id == "auto")) return a.id == "auto"; return a.time > b.time; });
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
    static void bar(Rectangle r, int percent)
    {
        DrawRectangleRounded(r, 1, 6, Color{255, 255, 255, 50});
        if (percent > 0) DrawRectangleRounded({r.x, r.y, std::max(r.height, r.width * percent / 100.0f), r.height}, 1, 6, kYellow);
    }
    static void note(const char *id, const char *en) { slotNote = indo() ? id : en; slotNoteAt = GetTime(); }
    static void openSaves(bool saving = false) { saveOnly = saving; frontPage = fpSave; slotNoteAt = -10; slotScroll = 0; scanSaves(); press.armed = false; }
    static std::vector<uint8_t> nowState() { std::lock_guard lock(rr_save::mutex); return rr_save::state; }
    static std::string playerOf(const Slot &s) { return s.sum.name.empty() ? (indo() ? "Pemain 1" : "Player 1") : s.sum.name; }
    static bool putSave(const std::string &id)
    {
        const auto d = nowState();
        if (!rr_save::good(d) || !writeFile(savePath(id, ".sav"), d.data(), d.size())) { note("Gagal menyimpan.", "Could not save."); return false; }
        if (lastShot.data) writeShot(id); else copyFile(savePath("auto", ".png"), savePath(id, ".png"));
        note("Tersimpan.", "Saved.");
        return true;
    }
    static void saveMenu()
    {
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
            const bool on = slotOpen < 0 && !slid && held(r);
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
                say(slotTitle(s.id).c_str(), x, y + 0.033f * H, 0.044f * H, on || s.id == "auto" ? kYellow : WHITE);
                std::snprintf(t, sizeof t, "%d%%", s.sum.percent); say(t, r.x + cw - 0.025f * H - wordWidth(t, 0.046f * H), y + 0.033f * H, 0.046f * H, kYellow);
                bar({x, y + 0.063f * H, cw - 0.05f * H, 0.010f * H}, s.sum.percent);
                std::snprintf(t, sizeof t, "%s   %s %d/13", playerOf(s).c_str(), indo() ? "Piala" : "Cups", s.sum.cups); say(t, x, y + 0.098f * H, 0.036f * H, kText);
                say(s.when.c_str(), x, y + 0.138f * H, 0.034f * H, Color{170, 175, 230, 255});
            }
            DrawRectangleLinesEx(r, on ? 4 : 2, on ? kYellow : Color{170, 178, 190, 220});
            if (slotOpen < 0 && !slid && clicked(r) && (padMode || (press.now.y > top && press.now.y < H - 0.15f * H))) pickedCard = i;
        }
        EndScissorMode();
        say(saveOnly ? (indo() ? "Simpan ke Slot Mana?" : "Save to Which Slot?") : indo() ? "Muat dan Simpan" : "Load and Save", left, 0.075f * H, 0.072f * H, kYellow);
        if (GetTime() - slotNoteAt < 3) say(slotNote.c_str(), left + wide - wordWidth(slotNote.c_str(), 0.050f * H), 0.078f * H, 0.050f * H, WHITE);
        if (pickedCard == 0)
        {
            int n = 1; while (FileExists(savePath("slot-" + std::to_string(n), ".sav").c_str())) ++n;
            putSave("slot-" + std::to_string(n)); scanSaves(); return;
        }
        if (pickedCard > 0) { slotOpen = pickedCard - 1; slotSure = 0; press.armed = false; return; }
        if (slotOpen < 0)
        {
            say(saveOnly ? (indo() ? "Pilih slot baru, atau slot lama untuk ditimpa." : "Choose a new slot, or an old one to overwrite.") : indo() ? "Progres tersimpan otomatis." : "Your progress is saved by itself.", W / 2, H - 0.095f * H, 0.040f * H, Color{200, 200, 220, 255}, true);
            if (backKnob()) { frontPage = fpNone; press.armed = false; }
            return;
        }
        const Slot s = slots[size_t(slotOpen)];
        DrawRectangle(0, 0, int(W), int(H), Color{0, 0, 0, 150});
        const Rectangle box{W / 2 - 0.86f * H, 0.14f * H, 1.72f * H, 0.72f * H};
        DrawRectangleRec(box, Color{6, 6, 22, 240}); silver(box);
        const Rectangle pic{box.x + 0.05f * H, box.y + 0.06f * H, 0.80f * H, 0.80f * H * 0.45f}; slotPicture(s, pic); DrawRectangleLinesEx(pic, 2, Color{170, 178, 190, 220});
        const float x = pic.x + pic.width + 0.05f * H; float y = pic.y + 0.03f * H; char t[96];
        const auto row = [&](const char *a, const char *v) { say(a, x, y, 0.042f * H, Color{170, 175, 230, 255}); say(v, x + 0.24f * H, y, 0.042f * H, WHITE); y += 0.060f * H; };
        say(slotTitle(s.id).c_str(), x, y, 0.056f * H, kYellow); y += 0.075f * H;
        row(indo() ? "Pemain" : "Player", playerOf(s).c_str());
        std::snprintf(t, sizeof t, "%d/13 (%d %s)", s.sum.cups, s.sum.gold, indo() ? "emas" : "gold"); row(indo() ? "Piala" : "Cups", t);
        std::snprintf(t, sizeof t, "%d/36", s.sum.cars); row(indo() ? "Mobil" : "Cars", t);
        std::snprintf(t, sizeof t, "%d/15", std::min(s.sum.tracks, 15)); row(indo() ? "Trek" : "Tracks", t);
        row(indo() ? "Tanggal" : "Date", s.when.c_str());
        std::snprintf(t, sizeof t, "%s %d%%", indo() ? "Karier" : "Career", s.sum.percent); say(t, pic.x, pic.y + pic.height + 0.055f * H, 0.048f * H, kYellow);
        bar({pic.x + 0.36f * H, pic.y + pic.height + 0.048f * H, box.x + box.width - pic.x - 0.42f * H, 0.016f * H}, s.sum.percent);
        const bool mine = s.id != "auto" && s.id != "auto-before"; const int n = saveOnly ? 3 : mine ? 4 : 2; const float bw = 0.36f * H, bg = 0.045f * H, by = box.y + box.height - 0.145f * H; float bx = W / 2 - (bw * n + bg * (n - 1)) / 2;
        const auto button = [&](const char *label, bool bright) { const Rectangle r{bx, by, bw, 0.090f * H}; bx += bw + bg; return pill(r, label, bright); };
        if (button("Back", false) || padBack() || IsKeyPressed(KEY_BACK)) { slotOpen = -1; press.armed = false; return; }
        if (mine && button(slotSure == 1 ? (indo() ? "Yakin hapus?" : "Really?") : indo() ? "Hapus" : "Delete", slotSure == 1))
        {
            if (slotSure != 1) slotSure = 1;
            else { std::remove(savePath(s.id, ".sav").c_str()); std::remove(savePath(s.id, ".png").c_str()); note("Dihapus.", "Deleted."); scanSaves(); return; }
        }
        if (mine && button(slotSure == 2 ? (indo() ? "Yakin timpa?" : "Really?") : indo() ? "Timpa" : "Overwrite", saveOnly || slotSure == 2))
        {
            if (slotSure != 2) slotSure = 2;
            else { putSave(s.id); scanSaves(); return; }
        }
        if (!saveOnly && button(indo() ? "Muat" : "Load", true))
        {
            if (s.id != "auto") // what was being played stays available
            {
                if (s.id != "auto-before") { copyFile(savePath("auto", ".sav"), savePath("auto-before", ".sav")); copyFile(savePath("auto", ".png"), savePath("auto-before", ".png")); }
                copyFile(savePath(s.id, ".png"), savePath("auto", ".png"));
            }
            if (lastShot.data) { UnloadImage(lastShot); lastShot = {}; }
            shotNew = false;
            { std::lock_guard lock(rr_save::mutex); rr_save::load = s.data; }
            note("Berhasil dimuat.", "Loaded."); slotOpen = -1; press.armed = false;
        }
    }
    static void startSaves()
    {
        mkdir(kSaves, 0770);
        auto d = readFile(savePath("auto", ".sav").c_str(), 1u << 16);
        if (rr_save::good(d)) { std::lock_guard lock(rr_save::mutex); rr_save::load = std::move(d); }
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
        if (got > 1) codeText.clear();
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
        if (backKnob()) { frontPage = fpNone; press.armed = false; }
    }
