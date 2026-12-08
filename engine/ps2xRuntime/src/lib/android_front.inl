    // local: the front end's menus and the race results, remade for fingers. Included by android_touch.inl.
    // The game still runs every menu; rr_touch::front makes the GS leave out its own flat drawings (2) while ours are shown.
    static std::string guestText(uint32_t at)
    {
        std::string s;
        for (at &= 0x1ffffff; at >= 0xc0000 && at < 0x1ffff00 && s.size() < 250 && ram[at]; ++at) s += ram[at] == '{' ? '-' : char(ram[at]);
        return s;
    }
    static std::string spoken(std::string s)
    {
        s = rr_lang::tr(s.c_str());
        for (char &c : s) if (c == '{') c = '-';
        return s;
    }
    static std::string spoken(uint32_t at) // translated first: the dictionary knows the game's own spelling
    {
        std::string s;
        for (uint32_t a = at & 0x1ffffff; a >= 0xc0000 && a < 0x1ffff00 && s.size() < 250 && ram[a]; ++a) s += char(ram[a]);
        return spoken(s);
    }
    static std::vector<std::string> wrap(const std::string &text, float size, float width)
    {
        std::vector<std::string> rows(1); std::string one;
        const auto add = [&] {
            if (one.empty()) return;
            const std::string joined = rows.back().empty() ? one : rows.back() + " " + one;
            if (!rows.back().empty() && wordWidth(joined.c_str(), size) > width) rows.push_back(one); else rows.back() = joined;
            one.clear();
        };
        for (char c : text) { if (c == ' ' || c == '|') { add(); if (c == '|') rows.emplace_back(); } else one += c; }
        add();
        return rows;
    }
    static void feel()
    {
        static double seen = -1; const bool fresh = GetTime() - seen > 0.3; seen = GetTime();
        const int count = GetTouchPointCount(); const Vector2 p = count ? GetTouchPosition(0) : press.now;
        if (fresh) { press = {}; press.down = count > 0; press.start = press.now = p; }
        press.pressed = count > 0 && !press.down; press.released = !count && press.down;
        if (press.pressed) press.start = p;
        press.down = count > 0; press.now = p;
        if (!count && !press.released) press.armed = true;
        fade = 1;
    }
    static bool pill(Rectangle r, const char *label, bool bright) // the game's silver frame, small
    {
        const bool on = held(r); if (bright) focusFirst(r);
        if (on) DrawRectangleRec(r, Color{30, 30, 120, 220});
        silver(r, 0.72f);
        float size = 0.050f * H;
        if (const float w = wordWidth(rr_lang::tr(label), size); w > r.width * 0.88f) size *= r.width * 0.88f / w;
        say(label, r.x + r.width / 2, r.y + r.height / 2, size, on || bright ? kYellow : kText, true);
        return clicked(r);
    }
    static double tapUntil = 0; static uint32_t tapMask = 0;
    static int tapMore = 0;
    static void tap(uint32_t mask, int times = 1) { tapMask = mask; tapUntil = GetTime() + 0.09; tapMore = times - 1; }
    static bool popupBox()
    {
        auto &m = rr_touch::menu;
        if (!rr_touch::fresh(m.popupTime)) return false;
        focusPage(3000); const bool two = m.popup >> 31;
        if (padBack()) { ask(2, two ? 0 : 1, 0x40); return true; }
        const float wide = 1.15f * H, size = 0.050f * H;
        const auto rows = wrap(spoken(m.popupText), size, wide - 0.14f * H);
        const float high = 0.25f * H + 0.062f * H * float(rows.size());
        const Rectangle box{(W - wide) / 2, (H - high) / 2, wide, high};
        DrawRectangle(0, 0, int(W), int(H), Color{0, 0, 0, 110}); DrawRectangleRec(box, Color{4, 4, 10, 190}); silver(box);
        for (size_t i = 0; i < rows.size(); ++i) say(rows[i].c_str(), W / 2, box.y + 0.075f * H + 0.062f * H * float(i), size, kYellow, true);
        const float w = 0.38f * H, y = box.y + high - 0.155f * H;
        if (two)
        {
            if (pill({W / 2 - w - 0.025f * H, y, w, 0.11f * H}, "No", false)) ask(2, 0, 0x40);
            if (pill({W / 2 + 0.025f * H, y, w, 0.11f * H}, "Yes", true)) ask(2, 1, 0x40);
        }
        else if (pill({W / 2 - w / 2, y, w, 0.11f * H}, "Ok", true)) ask(2, 1, 0x40);
        return true;
    }
    static bool backKnob()
    {
        const size_t n = focusList.size(); const bool hit = pill({0.07f * H, H - 0.135f * H, 0.30f * H, 0.080f * H}, "Back", false);
        focusList.resize(n); // a gamepad has a button for it
        return hit || padBack() || IsKeyPressed(KEY_BACK);
    }
    static void silverArrow(float x, float y, float size, bool right, bool on)
    {
        y += size * 0.12f; // the picture sits high in its box
        if (const Picture *p = find(84))
        {
            const float w = p->texture.width / 2.0f, h = float(p->texture.height);
            DrawTexturePro(p->texture, Rectangle{right ? w : 0, 0, w, h}, Rectangle{x - size / 2, y - size / 2 * h / w, size, size * h / w}, Vector2{0, 0}, 0, on ? kYellow : WHITE);
        }
        else arrowhead(x, y, size * 0.3f, right, on ? kYellow : WHITE);
    }
    static void spark(float x, float y, float size) // beside the chosen row, as on the PS2
    {
        const float s = size * (1 + 0.12f * std::sin(float(GetTime()) * 5));
        BeginBlendMode(BLEND_ADDITIVE);
        DrawCircleGradient(int(x), int(y), s, Color{120, 110, 200, 110}, Color{0, 0, 0, 0}); DrawCircleGradient(int(x), int(y), s * 0.35f, Color{255, 255, 255, 200}, Color{0, 0, 0, 0});
        DrawRectangleGradientH(int(x - s * 1.6f), int(y) - 1, int(s * 1.6f), 2, Color{0, 0, 0, 0}, Color{255, 255, 255, 150}); DrawRectangleGradientH(int(x), int(y) - 1, int(s * 1.6f), 2, Color{255, 255, 255, 150}, Color{0, 0, 0, 0});
        EndBlendMode();
    }
    static void groove(Rectangle r) { DrawRectangleRounded(r, 0.7f, 10, Color{4, 4, 26, 130}); DrawRectangleRoundedLinesEx(r, 0.7f, 10, 2, Color{120, 124, 60, 190}); }
#include "android_save.inl"
    // The list as the game shows it: slanted words straight on the picture, the chosen one yellow. Only the rows are further apart.
    static void listMenu(uint32_t fe, int id)
    {
        auto &m = rr_touch::menu; const uint32_t list = m.list, count = std::min<uint32_t>(m.count, 12);
        if (!count) return;
        std::vector<int> rows; // below 0 ours: -1 graphics, -2 saves, -3 codes, -4 language, -5 gamepad
        for (uint32_t i = 0; i < count; ++i)
        {
            if (id == 100 && i == 4) rows.push_back(-4);
            if (id == 100 && i == 5) rows.push_back(-2);
            if (id != 400 || (i != 2 && i != 5)) rows.push_back(int(i)); // without the PS2's memory card and controller pages
        }
        if (id == 400) { rows.push_back(-3); rows.push_back(-5); rows.push_back(-1); }
        const int n = int(rows.size()), chosen = peek<uint8_t>(fe + 8);
        const float rowH = std::min(0.094f * H, (id == 100 ? 0.66f : 0.60f) * H / n), top = (id == 100 ? 0.545f : 0.515f) * H - rowH * n / 2, x = 0.155f * W, size = std::min(0.068f * H, rowH * 0.80f);
        const float px = 0.475f * W, pw = 0.345f * W;
        static int lastPick = -1; static double pickedAt = 0;
        focusPage(10000 + id);
        int want = -1;
        for (int line = 0; line < n; ++line)
        {
            const int i = rows[line]; const float y = top + rowH * (line + 0.5f);
            const std::string label = i == -1 ? std::string(indo() ? "Pengaturan Game" : "Game Settings") : i == -2 ? std::string(indo() ? "Muat dan Simpan" : "Load and Save") : i == -3 ? std::string(indo() ? "Kode Cheat" : "Cheat Codes") : i == -4 ? std::string(indo() ? "Bahasa" : "Language") : i == -5 ? std::string("Gamepad") : spoken(peek<uint32_t>(list + i * 0x20));
            const bool sound = id == 500 && i >= 0 && i < 4, value = i == -4 || (i >= 0 && !sound && (m.values >> i & 1));
            const Rectangle name{x - 0.12f * H, y - rowH / 2, (sound || value ? px - 0.02f * H : 0.60f * W) - x + 0.12f * H, rowH}, box{px, y - rowH * 0.40f, pw, rowH * 0.80f}, area{px - 0.02f * H, y - rowH / 2, pw + 0.04f * H, rowH};
            if (i == chosen) focusFirst(name);
            const bool on = held(name) || ((sound || value) && fingerOn(area)) || (lastPick == i && GetTime() - pickedAt < 0.3) || (!press.down && !padMode && i == chosen);
            if (on) spark(x - 0.045f * H, y, 0.045f * H);
            say(label.c_str(), x, y, size, on ? kYellow : WHITE);
            if (sound || value) focusAdd(name, true);
            const int turn = sound || value ? padTurn(name) : 0;
            if (sound)
            {
                const int have = peek<uint8_t>(0x22a03c + i) & 127; const float x0 = px + 0.05f * H, x1 = px + pw - 0.15f * H;
                const bool drag = press.down && press.armed && CheckCollisionPointRec(press.start, area); int v = have;
                if (drag) { v = int(std::clamp((press.now.x - x0) / (x1 - x0), 0.0f, 1.0f) * 127 + 0.5f); want = i << 8 | v; }
                if (turn) { v = std::clamp(have + turn * 6, 0, 127); want = i << 8 | v; }
                groove(box);
                const float at = x0 + (x1 - x0) * v / 127.0f;
                DrawRectangleRounded({x0, y - 0.007f * H, x1 - x0, 0.014f * H}, 1, 6, Color{255, 255, 255, 60}); DrawRectangleRounded({x0, y - 0.007f * H, std::max(at - x0, 0.014f * H), 0.014f * H}, 1, 6, kYellow);
                DrawRectangleRounded({at - 0.012f * H, y - 0.027f * H, 0.024f * H, 0.054f * H}, 0.4f, 6, Color{60, 64, 74, 255}); DrawRectangleRounded({at - 0.009f * H, y - 0.024f * H, 0.018f * H, 0.048f * H}, 0.4f, 6, drag ? kYellow : Color{205, 212, 222, 255});
                char t[8]; std::snprintf(t, sizeof t, "%d", (v * 100 + 63) / 127); say(t, x1 + 0.08f * H, y, size * 0.8f, drag ? kYellow : WHITE, true);
            }
            else if (value)
            {
                const Rectangle less{area.x, area.y, area.width * 0.4f, rowH}, more{area.x + area.width * 0.4f, area.y, area.width * 0.6f, rowH};
                groove(box);
                silverArrow(px + 0.06f * H, y, 0.062f * H, false, fingerOn(less)); silverArrow(px + pw - 0.06f * H, y, 0.062f * H, true, fingerOn(more));
                const bool down = tapped(less) || turn < 0, up = tapped(more) || turn > 0;
                const std::string t = i == -4 ? std::string(rr_gfx::kOption[rr_gfx::gLang].names[rr_gfx::get(rr_gfx::gLang)]) : spoken(std::string(m.valueText[i])); float s = size * 0.88f;
                if (const float w = wordWidth(t.c_str(), s), room = pw - 0.22f * H; w > room) s *= room / w;
                say(t.c_str(), px + pw / 2, y, s, on ? kYellow : WHITE, true);
                if (i == -4 && (down || up)) { rr_gfx::value[rr_gfx::gLang] = !rr_gfx::get(rr_gfx::gLang); rr_gfx::save(); }
                else if (down || up) { ask(1, uint32_t(i), down ? 0x8000 : 0x2000); lastPick = i; pickedAt = GetTime(); }
            }
            if (clicked(name))
            {
                lastPick = i; pickedAt = GetTime();
                if (id == 800 && i < 2) { openSaves(i == 1); return; } // the memory card's Load and Save
                if (i == -1) frontSettings = true;
                else if (i == -5) { padPage = true; press.armed = false; return; }
                else if (i == -2) { openSaves(); return; }
                else if (i == -3) { openCodes(); return; }
                else if (i == -4) { rr_gfx::value[rr_gfx::gLang] = !rr_gfx::get(rr_gfx::gLang); rr_gfx::save(); }
                else if (!sound) ask(1, uint32_t(i), value && !(id == 400 && i < 4) && peek<int16_t>(list + i * 0x20 + 0x14) < 0 ? 0x2000 : 0x40);
            }
        }
        m.slider = want;
        if (rr_touch::fresh(m.helpTime)) say(spoken(m.helpText.load()).c_str(), 0.54f * W, H - 0.095f * H, 0.044f * H, kYellow, true);
        if (id != 100 && backKnob()) tap(0x10);
    }
    // 190D00: the letters sit in a 9 x 4 grid with Space, Back and End below. +932/+936 hold the cursor, +91D the name.
    static void nameMenu(uint32_t fe)
    {
        static const char *rows[4] = {"abcdefghi", "jklmnopqr", "stuvwxyz0", "123456789"};
        focusPage(3100);
        const float cell = 0.118f * H, wide = cell * 9 + 0.05f * H, high = cell * 5 + 0.20f * H; const Rectangle box{(W - wide) / 2, (H - high) / 2, wide, high};
        DrawRectangleRec(box, Color{4, 4, 14, 190}); silver(box);
        const uint32_t player = peek<uint8_t>(fe + 0x91b) & 1; const std::string name = guestText(fe + 0x91d + player * 10);
        say("Enter a name.", box.x + 0.05f * H, box.y + 0.06f * H, 0.044f * H, kYellow);
        const Rectangle field{W / 2 - 0.10f * H, box.y + 0.015f * H, wide / 2 + 0.05f * H, 0.10f * H};
        DrawRectangleRounded(field, 0.2f, 6, Color{0, 0, 0, 150});
        say((name + "_").c_str(), field.x + 0.03f * H, field.y + field.height / 2, 0.064f * H, WHITE);
        const auto hit = [&](int col, int row) {
            const int16_t c = int16_t(col), r = int16_t(row); std::memcpy(ram + fe + 0x932, &c, 2); std::memcpy(ram + fe + 0x936, &r, 2); tap(0x40);
        };
        const float x0 = box.x + 0.025f * H, y0 = box.y + 0.135f * H;
        const auto key = [&](Rectangle r, const char *t, bool bright) {
            r.x += 4; r.y += 4; r.width -= 8; r.height -= 8; const bool on = held(r);
            DrawRectangleRounded(r, 0.2f, 6, on || bright ? Color{255, 212, 0, 240} : Color{20, 20, 70, 235});
            word(t, r.x + r.width / 2, r.y + r.height / 2, 0.056f * H, on || bright ? BLACK : WHITE, true);
            return clicked(r);
        };
        for (int y = 0; y < 4; ++y) for (int x = 0; x < 9; ++x)
        {
            const char t[2] = {rows[y][x], 0};
            if (key({x0 + cell * x, y0 + cell * y, cell, cell}, t, false)) hit(x, y);
        }
        const float y = y0 + cell * 4 + 0.01f * H;
        if (key({x0, y, cell * 3, cell}, "Space", false)) hit(0, 4);
        if (key({x0 + cell * 3, y, cell * 3, cell}, "Erase", false)) hit(3, 4);
        if (key({x0 + cell * 6, y, cell * 3, cell}, "Done", true)) hit(6, 4);
        if (backKnob()) tap(0x10);
    }
    // Cars, tracks, cups, records: the game's own picture, touched directly. Swipe to leaf through, tap a neighbour, a class or the thing itself.
    static void pictureMenu(uint32_t fe, int id)
    {
        uint32_t mask = 0; int times = 1;
        const float w = 0.34f * H, h = 0.080f * H, y = H - 0.135f * H, right = 0.885f * W; const bool pick = id == 1200 || id == 1300;
        if (pill({right - w, y, w, h}, pick ? "Choose" : "Continue", true)) mask = 0x40;
        focusList.clear(); // a gamepad goes to the game itself
        if (id == 1300 && pill({right - w * 2 - 0.06f * H, y, w, h}, "Records", false)) mask = 0x80;
        focusList.clear(); focusSet = false;
        if (pill({0.07f * H, H - 0.135f * H, 0.30f * H, 0.080f * H}, "Back", false) || IsKeyPressed(KEY_BACK)) mask = 0x10;
        focusList.clear(); focusSet = false;
        if (!mask && press.released && press.armed)
        {
            const float dx = press.now.x - press.start.x, dy = press.now.y - press.start.y;
            const float sx = (press.now.x - W / 2) / (H * 4 / 3) + 0.5f, sy = press.now.y / H; // in the game's 4:3 picture
            if (std::max(std::abs(dx), std::abs(dy)) > 0.07f * H) mask = std::abs(dx) > std::abs(dy) ? (dx < 0 ? 0x2000 : 0x8000) : (dy < 0 ? 0x4000 : 0x1000);
            else if (id == 1200 && sx < 0.27f && sy > 0.05f && sy < 0.36f)
            {
                const int now = peek<uint8_t>(fe + 0x78e), to = sy < 0.165f ? 0 : sy < 0.26f ? 1 : 2;
                if (now < 3 && now != to) { mask = to > now ? 0x4000 : 0x1000; times = std::abs(to - now); }
            }
            else if (pick && sy < 0.30f) mask = sx < 0.43f ? 0x8000 : sx > 0.70f ? 0x2000 : 0;
            else if (press.now.x < 0.13f * W) mask = 0x8000;
            else if (press.now.x > 0.87f * W) mask = 0x2000;
            else if (sy > 0.30f && sy < 0.84f && pick) mask = 0x40;
        }
        if (mask) tap(mask, times);
    }
    // ---- wide menu pictures
    static std::vector<uint8_t> menuThumbs;
    static bool menuPictureFor(const std::vector<uint32_t> &pixels, uint32_t w, uint32_t h, std::vector<uint32_t> &out, uint32_t &outW, uint32_t &outH)
    {
        float mean[192]{};
        for (uint32_t y = 0; y < 448; ++y) for (uint32_t x = 0; x < w; ++x)
            for (int c = 0; c < 3; ++c) mean[(y / 56 * 8 + x / 64) * 3 + c] += float(pixels[y * w + x] >> (8 * c) & 255);
        int best = -1; float least = 1e9f;
        for (size_t i = 0; i + 192 <= menuThumbs.size(); i += 192)
        {
            float sum = 0; for (int k = 0; k < 192; ++k) { const float d = mean[k] / (56 * 64) - menuThumbs[i + k]; sum += d * d; }
            if (sum < least) { least = sum; best = int(i / 192); }
        }
        if (best < 0 || least / 192 > 36) { RUNTIME_LOG("[menu] no wide picture, closest " << best << " error " << least / 192 << std::endl); return false; }
        char name[16]; std::snprintf(name, sizeof name, "%02d.png", best);
        const auto file = readFile((std::string(kMenu) + name).c_str(), 4u << 20);
        Image image = file.empty() ? Image{} : LoadImageFromMemory(".png", file.data(), int(file.size()));
        if (!image.data) return false;
        ImageFormat(&image, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
        outW = uint32_t(image.width); outH = uint32_t(uint64_t(image.height) * h / 512);
        out.assign(static_cast<uint32_t *>(image.data), static_cast<uint32_t *>(image.data) + size_t(outW) * std::min(outH, uint32_t(image.height)));
        out.resize(size_t(outW) * outH);
        for (auto &p : out) p = (p & 0xffffff) | 0x80000000u;
        UnloadImage(image);
        return true;
    }
    static void findMenuPictures()
    {
        menuThumbs = readFile((std::string(kMenu) + "index.bin").c_str(), 1u << 16);
        if (menuThumbs.size() >= 192) rr_touch::menuPicture = menuPictureFor;
    }
    static int frontLast = 0; static double frontShown = 0;
    static bool frontMenu()
    {
        auto &m = rr_touch::menu; const uint32_t fe = peek<uint32_t>(0x1f28fc);
        if (!fe || !rr_touch::fresh(m.frontTime)) { rr_touch::front = 0; return false; }
        const int id = peek<int16_t>(fe);
        if (id == 0 || id == 1974 || id == 2000) { rr_touch::front = 1; return false; } // between screens
        feel(); m.slider = -1;
        const bool list = rr_touch::fresh(m.listTime), popup = rr_touch::fresh(m.popupTime);
        const bool ours = list || popup || id == 100 || id == 200 || id == 300 || id == 400 || id == 500 || id == 1100;
        rr_touch::front = ours ? 2 : 1;
        if (frontLast != id) { frontLast = id; frontShown = GetTime(); press.armed = false; }
        broad = 1.10f; italic = true;
        if (popup) popupBox();
        else if (GetTime() - frontShown > 0.25)
        {
            if (list && frontPage == fpSave) saveMenu();
            else if (list && frontPage == fpCode) codeMenu();
            else if (list) listMenu(fe, id);
            else if (id == 1100) nameMenu(fe);
            else if (!ours) pictureMenu(fe, id);
        }
        broad = 1; italic = false;
        if (tapMore && GetTime() > tapUntil + 0.30) { --tapMore; tapUntil = GetTime() + 0.09; }
        publish((GetTime() < tapUntil ? tapMask : 0) | (ours ? 0 : padNative()));
        return true;
    }
    static bool introMenu()
    {
        if (!rr_touch::fresh(rr_touch::introTime)) return false;
        focusPage(3200); feel(); publish(0); rr_touch::front = 0; broad = 1.10f; italic = true;
        say("Port by PotatoRecomp", W / 2, 0.255f * H, 0.046f * H, kText, true);
        say("Yanpei (Cholifbima)", W / 2, 0.335f * H, 0.080f * H, kYellow, true);
        static const char *const about[2][3] = {
            {"This is a fan-made project, just for fun. It is not an official EA product.", "We do not support piracy. Bring your own disc (BYOD): play with your own legal copy of the game.", "Rumble Racing and all of its content belong to Electronic Arts."},
            {"Ini proyek penggemar yang dibuat untuk seru-seruan, bukan produk resmi EA.", "Kami tidak mendukung pembajakan. Gunakan salinan game asli milikmu sendiri (BYOD).", "Rumble Racing dan seluruh isinya adalah milik Electronic Arts."}};
        float line = 0.44f * H;
        for (const char *t : about[indo()]) { for (const auto &r : wrap(t, 0.044f * H, 1.62f * H)) { say(r.c_str(), W / 2, line, 0.044f * H, WHITE, true); line += 0.056f * H; } line += 0.014f * H; }
        const float w = 0.52f * H, h = 0.11f * H, gap = 0.06f * H, y = 0.82f * H;
        if (pill({W / 2 - w - gap / 2, y, w, h}, "Support", false)) { press.armed = false; OpenURL("https://sociabuzz.com/cholif28"); }
        if (pill({W / 2 + gap / 2, y, w, h}, indo() ? "Lanjut" : "Continue", true)) rr_touch::introGo = true;
        broad = 1; italic = false;
        return true;
    }
    static bool resultMenu()
    {
        auto &m = rr_touch::menu;
        if (!rr_touch::fresh(m.resultTime)) return false;
        focusPage(3300); feel(); publish(0); rr_touch::front = 2; broad = 1.10f; italic = true;
        const uint32_t race = peek<uint32_t>(0x1f21c0), count = std::clamp<uint32_t>(peek<uint32_t>(0x1f2270), 1, 8);
        const bool stunts = peek<uint32_t>(race + 0x28) == 1, series = peek<uint8_t>(0x228887) != 0;
        const float rowH = 0.070f * H, wide = 1.62f * H, head = 0.165f * H, high = head + rowH * count + 0.02f * H, x = (W - wide) / 2;
        const Rectangle box{x, std::max(0.04f * H, (0.82f * H - high) / 2), wide, high};
        DrawRectangleRec(box, Color{4, 4, 10, 60}); silver(box);
        DrawRectangleRec({box.x, box.y, box.width, 0.10f * H}, Color{6, 6, 46, 120});
        say((std::string(rr_lang::tr("Race Results for")) + " " + guestText(0x228724)).c_str(), W / 2, box.y + 0.050f * H, 0.060f * H, kYellow, true);
        const float total = box.x + wide * 0.66f, best = box.x + wide * 0.87f;
        say(stunts ? "Points" : "Total", total, box.y + 0.132f * H, 0.040f * H, Color{150, 160, 255, 255}, true); say(stunts ? "Time" : "Best Lap", best, box.y + 0.132f * H, 0.040f * H, Color{150, 160, 255, 255}, true);
        for (uint32_t i = 0; i < count; ++i)
        {
            const uint32_t car = peek<uint32_t>(0x1f2280 + i * 4), slot = peek<uint8_t>(car + 0x137) & 7; const bool mine = peek<uint8_t>(car + 0xc6) == 1;
            if (car < 0x100000 || car >= 0x1fff000) continue;
            const float y = box.y + head + rowH * (i + 0.5f), size = 0.046f * H;
            if (mine) DrawRectangleRec({box.x + 0.012f * H, y - rowH / 2, wide - 0.024f * H, rowH}, Color{16, 16, 84, 235});
            const Color c = mine ? Color{60, 255, 90, 255} : kText; char t[64];
            std::snprintf(t, sizeof t, "%u.", i + 1); say(t, box.x + 0.06f * H, y, size, c);
            const std::string name = mine ? guestText(0x228704 + peek<int8_t>(0x1f2171 + slot * 8) * 11) : guestText(peek<uint32_t>(0x1eac80 + peek<uint8_t>(0x1f2172 + slot * 8) * 28));
            say(name.c_str(), box.x + 0.14f * H, y, size, c);
            const uint32_t done = peek<uint32_t>(car + 0x10c), time = peek<uint32_t>(0x228648 + slot * 24); const int lap = peek<int32_t>(car + 0x110);
            if (stunts) std::snprintf(t, sizeof t, "%d", peek<int32_t>(0x1f231c + (peek<uint8_t>(peek<uint32_t>(car + 0x158)) & 1) * 0x5c));
            else if (!done) std::snprintf(t, sizeof t, "Racing...");
            else std::snprintf(t, sizeof t, "%02u:%02u.%02u", time / 6000, time / 100 % 60, time % 100);
            say(t, total, y, size, c, true);
            if (stunts) { if (done) std::snprintf(t, sizeof t, "%02u:%02u", time / 6000, (time + 49) / 100 % 60); else std::snprintf(t, sizeof t, "Racing..."); }
            else if (lap > 0) std::snprintf(t, sizeof t, "%02d:%02d.%02d", lap / 72000, lap / 1200 % 60, lap / 12 % 100);
            else std::snprintf(t, sizeof t, "-");
            say(t, best, y, size, c, true);
        }
        const int n = series ? 2 : 3; const float w = 0.50f * H, gap = 0.03f * H, y = H - 0.165f * H; float left = W / 2 - (w * n + gap * (n - 1)) / 2;
        for (int row = series ? 1 : 0; row < 3; ++row, left += w + gap)
            if (pill({left, y, w, 0.12f * H}, row == 0 ? "Restart Race" : row == 1 ? "Show Replay" : series ? "Continue" : "Exit Race", row == 2)) ask(5, uint32_t(row), 0x40);
        broad = 1; italic = false;
        return true;
    }
