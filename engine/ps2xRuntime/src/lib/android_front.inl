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
        Vector2 p = press.now; const int count = touchHere(p);
        if (fresh) { press = {}; press.down = count > 0; press.start = press.now = p; }
        press.pressed = count > 0 && !press.down; press.released = !count && press.down;
        if (press.pressed) press.start = p;
        press.down = count > 0; press.now = p;
        if (!count && !press.released) press.armed = true;
        if (pageFade.way < 0) press.armed = press.pressed = press.released = false; // the page is on its way out
        fade = 1;
    }
    static void uiSound(int id) { rr_touch::menu.sound = id; } // rumble_touch.inl onFrontCycle plays it
    static bool pill(Rectangle r, const char *label, bool bright) // the game's silver frame, small
    {
        const bool on = held(r); if (bright) focusFirst(r);
        if (on) DrawRectangleRec(r, Color{30, 30, 120, 220});
        silver(r, 0.72f);
        float size = 0.050f * H;
        if (const float w = wordWidth(rr_lang::tr(label), size); w > r.width * 0.88f) size *= r.width * 0.88f / w;
        say(label, r.x + r.width / 2, r.y + r.height / 2, size, on || bright ? kYellow : kText, true);
        const bool hit = clicked(r); if (hit && frontSettings) uiSound(0x48);
        return hit;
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
        const bool back = hit || padBack() || backKey(); if (back && frontSettings) uiSound(0x5c);
        return back;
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
    // The menus' pictures are wide whenever wide pictures are on (from files or made here, the screen not set to 4:3): the words
    // take the wide places from the first frame, so they do not jump from the 4:3 middle when the attract film hands back.
    // The main menu (screen 100) fills the wide frame on every phone, also without the wide files: its words stood in the 4:3 middle there (#238).
    static bool mainMenuWide() { const uint32_t fe = peek<uint32_t>(0x1f28fc); return fe && peek<int16_t>(fe) == 100 && rr_touch::hud > 1.01f; }
    static bool menuWide() { return rr_touch::fresh(rr_touch::wideShown) || (rr_touch::menuFiles.load() && rr_gfx::get(rr_gfx::gScreen) < 3) || mainMenuWide(); }
    // The list as the game shows it: slanted words straight on the picture, the chosen one yellow. Only the rows are further apart.
    // Quit, the last row of the main menu (players had to end the app from the recent apps). Back there asks as well.
    static bool quitAsked = false;
    static void quitGame()
    {
        saveNow(); RUNTIME_LOG("[front] quit from the menu" << std::endl);
#if defined(__ANDROID__)
        if (android_app *app = GetAndroidApp())
        {
            JNIEnv *env = nullptr; JavaVM *vm = app->activity->vm;
            if (vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6) == JNI_OK || vm->AttachCurrentThread(&env, nullptr) == JNI_OK)
            {
                jobject activity = app->activity->clazz; env->CallVoidMethod(activity, env->GetMethodID(env->GetObjectClass(activity), "finishAndRemoveTask", "()V"));
                if (env->ExceptionCheck()) { env->ExceptionClear(); ANativeActivity_finish(app->activity); }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(300)); // Android hears of it before the process is gone, or it counts as died
        }
#endif
        std::_Exit(0);
    }
    static void quitBox()
    {
        focusPage(3005);
        const float wide = 1.15f * H, high = 0.40f * H; const Rectangle box{(W - wide) / 2, (H - high) / 2, wide, high};
        DrawRectangle(0, 0, int(W), int(H), Color{0, 0, 0, 110}); DrawRectangleRec(box, Color{4, 4, 10, 190}); silver(box);
        say(indo() ? "Keluar dari game?" : "Quit the game?", W / 2, box.y + 0.085f * H, 0.058f * H, kYellow, true);
        say(indo() ? "Progres tersimpan otomatis." : "Your progress is saved by itself.", W / 2, box.y + 0.165f * H, 0.042f * H, WHITE, true);
        const float w = 0.38f * H, y = box.y + high - 0.155f * H;
        if (pill({W / 2 - w - 0.025f * H, y, w, 0.11f * H}, "No", false) || padBack() || backKey()) { quitAsked = false; press.armed = false; return; }
        if (pill({W / 2 + 0.025f * H, y, w, 0.11f * H}, "Yes", true)) quitGame();
    }
    static void listMenu(uint32_t fe, int id)
    {
        auto &m = rr_touch::menu; const uint32_t list = m.list, count = std::min<uint32_t>(m.count, 12);
        if (!count) return;
        std::vector<int> rows; // below 0 ours: -1 graphics, -2 saves, -3 codes, -4 language, -5 gamepad, -6 touch layout
        for (uint32_t i = 0; i < count; ++i)
        {
            if (id == 100 && i == 4) rows.push_back(-4);
            if (id == 100 && i == 5) rows.push_back(-2);
            if (id != 400 || (i != 2 && i != 5)) rows.push_back(int(i)); // without the PS2's memory card and controller pages
        }
        if (id == 100) rows.push_back(-8);
        if (id == 400) { rows.push_back(-3); rows.push_back(-7); rows.push_back(-1); }
        const int n = int(rows.size()), chosen = peek<uint8_t>(fe + 8);
        // Laid out on the picture as it is shown: the whole width for a wide one, else the 4:3 middle.
        const Rectangle pic = menuWide() ? whole : screen; const float L = pic.x, PW = pic.width;
        const float rowH = std::min(0.094f * H, (id == 100 ? 0.66f : 0.60f) * H / n), top = (id == 100 ? 0.545f : 0.515f) * H - rowH * n / 2, x = L + 0.155f * PW, size = std::min(0.068f * H, rowH * 0.80f);
        // Labels first: the value boxes start past the widest label beside one, so long names never run under them.
        std::vector<std::string> labels; float wideName = 0;
        for (const int i : rows)
        {
            labels.push_back(i == -8 ? std::string(indo() ? "Keluar" : "Quit") : i == -1 ? std::string(indo() ? "Pengaturan Game" : "Game Settings") : i == -2 ? std::string(indo() ? "Muat dan Simpan" : "Load and Save") : i == -3 ? std::string(indo() ? "Kode Cheat" : "Cheat Codes") : i == -4 ? std::string(indo() ? "Bahasa" : "Language") : i == -5 ? std::string("Gamepad") : i == -7 ? std::string(indo() ? "Kontrol" : "Controls") : i == -6 ? std::string(indo() ? "Atur Tata Letak" : "Edit Layout") : spoken(peek<uint32_t>(list + i * 0x20)));
            const bool beside = i == -4 || (i >= 0 && ((id == 500 && i < 4) || (m.values >> i & 1)));
            if (id == 100 && i == 1) labels.back() = indo() ? "Mabar" : "Multiplayer"; // 2 Players, inside Multiplayer
            if (beside) wideName = std::max(wideName, wordWidth(labels.back().c_str(), size));
        }
        const float right = L + 0.97f * PW, least = 0.42f * H, gapName = 0.05f * H;
        float px = std::max(L + 0.475f * PW, x + wideName + gapName), nameSize = size;
        if (px > right - least) { nameSize *= std::max(0.6f, (right - least - gapName - x) / std::max(wideName, 1.0f)); px = std::max(L + 0.475f * PW, std::min(right - least, x + wideName * nameSize / size + gapName)); }
        const float pw = std::min(0.345f * PW, right - px);
        static int lastPick = -1; static double pickedAt = 0;
        focusPage(10000 + id);
        // A row that opens one of our own pages: it sounds and stays yellow while the picture goes dark, as the game's rows do.
        const auto open = [id](int i)
        {
            press.armed = false;
            if (id == 800) openSaves(i == 1);
            else if (i == 1) openSettings(spMabar); // Multiplayer: Online, LAN or 2 Players
            else if (i == -8) quitAsked = true;
            else if (i == -1) openSettings(spRoot);
            else if (i == -7) openSettings(spControls);
            else if (i == -5) padPage = true;
            else if (i == -6) { editing = true; editorSample = true; fingers.clear(); }
            else if (i == -2) openSaves();
            else if (i == -3) openCodes();
        };
        int want = -1;
        for (int line = 0; line < n; ++line)
        {
            const int i = rows[line]; const float y = top + rowH * (line + 0.5f);
            const std::string &label = labels[line];
            const bool sound = id == 500 && i >= 0 && i < 4, value = i == -4 || (i >= 0 && !sound && (m.values >> i & 1));
            const Rectangle name{x - 0.12f * H, y - rowH / 2, (sound || value ? px - 0.02f * H : L + 0.60f * PW) - x + 0.12f * H, rowH}, box{px, y - rowH * 0.40f, pw, rowH * 0.80f}, area{px - 0.02f * H, y - rowH / 2, pw + 0.04f * H, rowH};
            if (i == chosen) focusFirst(name);
            const bool on = held(name) || ((sound || value) && fingerOn(area)) || (lastPick == i && GetTime() - pickedAt < 0.3) || (!press.down && !padMode && i == chosen);
            if (on) spark(x - 0.045f * H, y, 0.045f * H);
            say(label.c_str(), x, y, sound || value ? nameSize : size, on ? kYellow : WHITE);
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
                if (i == -4 && (down || up)) { uiSound(0x47); rr_gfx::value[rr_gfx::gLang] = !rr_gfx::get(rr_gfx::gLang); rr_gfx::save(); }
                else if (down || up) { ask(1, uint32_t(i), down ? 0x8000 : 0x2000); lastPick = i; pickedAt = GetTime(); }
            }
            if (clicked(name))
            {
                lastPick = i; pickedAt = GetTime();
                if ((id == 800 && i < 2) || (id == 100 && i == 1) || (i < 0 && i != -4)) { uiSound(0x48); if (i == -8) open(i); else fadeTo([open, i] { open(i); }); } // the memory card's Load and Save, Multiplayer, ours
                else if (i == -4) { uiSound(0x47); rr_gfx::value[rr_gfx::gLang] = !rr_gfx::get(rr_gfx::gLang); rr_gfx::save(); }
                // A row with a value (number of cars, laps...): a tap on its name only chooses it; the arrows change the value. It used
                // to press right as well, so a tap meant to move to the next row changed a number (the owner, 2026-12-10).
                else if (!sound) ask(1, uint32_t(i), value && !(id == 400 && i < 4) && peek<int16_t>(list + i * 0x20 + 0x14) < 0 ? 0 : 0x40);
            }
        }
        m.slider = want;
        if (rr_touch::fresh(m.helpTime))
        {
            const std::string help = spoken(m.helpText.load()); float hs = 0.044f * H;
            if (const float w = wordWidth(help.c_str(), hs), room = PW - 0.50f * H; w > room && room > 0) hs *= room / w; // clear of the Back knob
            say(help.c_str(), L + 0.54f * PW, H - 0.095f * H, hs, kYellow, true);
        }
        if (id == 800 && count > 2) { if (backKnob()) ask(1, 2, 0x40); } // the memory card after a race takes no back, only its Exit (#737)
        else if (id != 100 && backKnob()) tap(0x10);
        if (id == 100 && (padBack() || backKey())) { quitAsked = true; press.armed = false; }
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
    // Cars, tracks, cups, records: the game's own picture, touched directly. Swipe to leaf through, tap a neighbour or a class; the Choose button goes on.
    static void pictureMenu(uint32_t fe, int id)
    {
        uint32_t mask = 0; int times = 1;
        const float w = 0.34f * H, h = 0.080f * H, y = H - 0.135f * H, right = 0.885f * W; const bool pick = id == 1200 || id == 1300;
        // The records (1400) ask where they were opened from (fe + 2, 1971E0): from the track page (1300) only back works (#775), after a
        // race only on. 1.0.6 took the Continue away in both and nobody could leave them after a race (#874, #875).
        const bool backOnly = id == 1400 && peek<int16_t>(fe + 2) == 1300;
        if (!backOnly && pill({right - w, y, w, h}, pick ? "Choose" : "Continue", true)) mask = 0x40;
        focusList.clear(); // a gamepad goes to the game itself
        const bool online = rr_net::pick.want.load() != 0; // picks for an online room: only the Choose button chooses (the owner, 17 Dec)
        if (id == 1300 && !online && pill({right - w * 2 - 0.06f * H, y, w, h}, "Records", false)) mask = 0x80;
        focusList.clear(); focusSet = false;
        const bool onOnly = id == 1900 || id == 1800 || id == 1700 || (id == 1400 && !backOnly); // no way back from there (#735; 197E60, 19A3A0, 1971E0; 1800, 19AE10: a Back that did nothing, #1138)
        if ((!onOnly && pill({0.07f * H, H - 0.135f * H, 0.30f * H, 0.080f * H}, "Back", false)) || backKey()) mask = onOnly ? 0x40 : 0x10;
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
            // A tap on the car or track itself no longer chooses it: players went on by mistake while leafing (the owner, 18 Dec);
            // only the Choose button goes on.
        }
        if (mask) tap(mask, times);
    }
    // ---- wide menu pictures
    static std::vector<uint8_t> menuThumbs;
    // Phones with little RAM had the 4:3 pictures with black sides, for the 6 MB a wide one takes (#238, #386, #616, #617): they get it
    // two thirds as large, 2 MB, still more rows than the 4:3 one has.
    static void menuSmaller(std::vector<uint32_t> &out, uint32_t &outW, uint32_t &outH)
    {
        if (!rr_gfx::smallRam() || outW < 1200) return;
        const uint32_t w = 1072, h = uint32_t(uint64_t(outH) * w / outW); std::vector<uint32_t> small(size_t(w) * h);
        for (uint32_t y = 0; y < h; ++y)
        {
            const float sy = std::clamp((y + 0.5f) * outH / h - 0.5f, 0.0f, float(outH - 1)); const uint32_t y0 = uint32_t(sy), y1 = std::min(y0 + 1, outH - 1); const uint32_t fy = uint32_t((sy - y0) * 256);
            for (uint32_t x = 0; x < w; ++x)
            {
                const float sx = std::clamp((x + 0.5f) * outW / w - 0.5f, 0.0f, float(outW - 1)); const uint32_t x0 = uint32_t(sx), x1 = std::min(x0 + 1, outW - 1); const uint32_t fx = uint32_t((sx - x0) * 256);
                const uint32_t a = out[size_t(y0) * outW + x0], b = out[size_t(y0) * outW + x1], c = out[size_t(y1) * outW + x0], d = out[size_t(y1) * outW + x1];
                uint32_t v = 0x80000000u;
                for (int s = 0; s < 24; s += 8) v |= (((a >> s & 255) * (256 - fx) + (b >> s & 255) * fx) * (256 - fy) + ((c >> s & 255) * (256 - fx) + (d >> s & 255) * fx) * fy + 32768) >> 16 << s;
                small[size_t(y) * w + x] = v;
            }
        }
        out.swap(small); outW = w; outH = h;
    }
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
        // JPG (smaller, in the .rrpk), else PNG as tools/widebg.py writes it
        char name[16]; std::snprintf(name, sizeof name, "%02d.jpg", best);
        auto file = readFile((menuDir() + name).c_str(), 4u << 20); const char *kind = ".jpg";
        if (file.empty()) { std::snprintf(name, sizeof name, "%02d.png", best); file = readFile((menuDir() + name).c_str(), 4u << 20); kind = ".png"; }
        Image image = file.empty() ? Image{} : LoadImageFromMemory(kind, file.data(), int(file.size()));
        if (!image.data) return false;
        ImageFormat(&image, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
        outW = uint32_t(image.width); outH = uint32_t(uint64_t(image.height) * h / 512);
        out.assign(static_cast<uint32_t *>(image.data), static_cast<uint32_t *>(image.data) + size_t(outW) * std::min(outH, uint32_t(image.height)));
        out.resize(size_t(outW) * outH);
        for (auto &p : out) p = (p & 0xffffff) | 0x80000000u;
        UnloadImage(image);
        menuSmaller(out, outW, outH);
        return true;
    }
    // No wide pictures beside the disc (installed from the player's own ISO): made here from the 4:3 one, as tools/wideload.py
    // does without its retouching. The middle stays the picture itself (menus keep their places); outside it the picture's
    // edge is pulled out to the screen's sides, softer and darker towards them. Kept for the last few pictures.
    namespace widen
    {
        static void box(std::vector<float> &s, std::vector<float> &t, int w, int h, int r, bool across)
        {
            const float k = 1.0f / float(2 * r + 1); const int n = across ? w : h, lines = across ? h : w;
            for (int l = 0; l < lines; ++l)
                for (int c = 0; c < 3; ++c)
                {
                    const auto at = [&](int i) { i = std::clamp(i, 0, n - 1); return size_t(across ? l * w + i : i * w + l) * 3 + c; };
                    float sum = 0; for (int i = -r; i <= r; ++i) sum += s[at(i)];
                    for (int i = 0; i < n; ++i) { t[at(i)] = sum * k; sum += s[at(i + r + 1)] - s[at(i - r)]; }
                }
            s.swap(t);
        }
        static void gauss(std::vector<float> &s, int w, int h, float sigma) // three boxes
        {
            std::vector<float> t(s.size());
            const float ideal = std::sqrt(12 * sigma * sigma / 3 + 1); int lo = int(ideal); if (!(lo & 1)) --lo;
            const int m = int(std::lround((12 * sigma * sigma - 3 * lo * lo - 12 * lo - 9) / (-4.0f * lo - 4)));
            for (int i = 0; i < 3; ++i) { const int r = ((i < m ? lo : lo + 2) - 1) / 2; box(s, t, w, h, r, true); box(s, t, w, h, r, false); }
        }
    }
    static bool menuMade(const std::vector<uint32_t> &pixels, uint32_t w, uint32_t h, std::vector<uint32_t> &out, uint32_t &outW, uint32_t &outH)
    {
        if (rr_hud::racing || w != 512 || h < 448) return false;
        struct Made { uint64_t key; uint32_t h, outW, outH; std::vector<uint32_t> pixels; };
        static std::vector<Made> kept; static std::vector<double> fresh; static double quietUntil = 0;
        uint64_t key = 1469598103934665603ull; for (size_t i = 0; i < pixels.size(); i += 97) key = (key ^ pixels[i]) * 1099511628211ull;
        for (const auto &m : kept) if (m.key == key && m.h == h) { out = m.pixels; outW = m.outW; outH = m.outH; return true; }
        // New pictures coming fast are a film (the EA logo, the intro): left 4:3, as with wide pictures from files.
        const double now = GetTime();
        fresh.push_back(now); fresh.erase(std::remove_if(fresh.begin(), fresh.end(), [&](double t) { return now - t > 0.5; }), fresh.end());
        if (fresh.size() >= 3) quietUntil = now + 1.5;
        if (now < quietUntil) return false;

        constexpr int W = 1600, H = 720, C = 480, Q = 4, QW = W / Q, QH = H / Q; constexpr float c = 0.86f;
        float kx[W], sx[W];
        for (int X = 0; X < W; ++X)
        {
            const float t = std::abs(X + 0.5f - W / 2.0f), rem = W / 2.0f - C * c, k = std::clamp((t - C * c) / rem, 0.0f, 1.0f), pw = rem / (C * (1 - c));
            const float s = (t <= C * c ? t / C : c + (1 - c) * (1 - std::pow(1 - k, pw))) * (X + 0.5f < W / 2.0f ? -1 : 1);
            kx[X] = k; sx[X] = (s + 1) / 2 * 511;
        }
        const auto sample = [&](float x, float y, float *rgb) { // bilinear in the 4:3 picture
            x = std::clamp(x, 0.0f, 511.0f); y = std::clamp(y, 0.0f, float(h - 1));
            const int x0 = int(x), y0 = int(y), x1 = std::min(x0 + 1, 511), y1 = std::min(y0 + 1, int(h) - 1); const float fx = x - x0, fy = y - y0;
            const uint32_t a = pixels[y0 * w + x0], b = pixels[y0 * w + x1], d = pixels[y1 * w + x0], e = pixels[y1 * w + x1];
            for (int ch = 0; ch < 3; ++ch) { const auto v = [&](uint32_t p) { return float(p >> (8 * ch) & 255); }; rgb[ch] = (v(a) * (1 - fx) + v(b) * fx) * (1 - fy) + (v(d) * (1 - fx) + v(e) * fx) * fy; }
        };
        // The soft sides at a quarter of the size (they are blurred anyway): three blurs, each over more of the edge.
        std::vector<float> small(size_t(QW) * QH * 3), soft[3];
        for (int r = 0; r < QH; ++r) for (int X = 0; X < QW; ++X) sample(sx[X * Q + Q / 2], (r * Q + Q / 2) * 447.0f / (H - 1), &small[(size_t(r) * QW + X) * 3]);
        static constexpr float sigmas[3] = {6, 18, 40}, from[3] = {0, 0.2f, 0.45f};
        for (int i = 0; i < 3; ++i) { soft[i] = small; widen::gauss(soft[i], QW, QH, sigmas[i] / Q); }
        const auto softAt = [&](const std::vector<float> &s, float X, float r, int ch) { // bilinear from the quarter picture
            X = std::clamp(X / Q - 0.5f, 0.0f, float(QW - 1)); r = std::clamp(r / Q - 0.5f, 0.0f, float(QH - 1));
            const int x0 = int(X), y0 = int(r), x1 = std::min(x0 + 1, QW - 1), y1 = std::min(y0 + 1, QH - 1); const float fx = X - x0, fy = r - y0;
            const auto v = [&](int x, int y) { return s[(size_t(y) * QW + x) * 3 + ch]; };
            return (v(x0, y0) * (1 - fx) + v(x1, y0) * fx) * (1 - fy) + (v(x0, y1) * (1 - fx) + v(x1, y1) * fx) * fy;
        };
        outW = W; outH = uint32_t(823u * h / 512); out.assign(size_t(W) * outH, 0);
        for (int r = 0; r < H; ++r)
        {
            const float sy = r * 447.0f / (H - 1);
            for (int X = 0; X < W; ++X)
            {
                float rgb[3]; sample(sx[X], sy, rgb);
                const float k = kx[X];
                if (k > 0)
                    for (int i = 0; i < 3; ++i)
                        if (const float a = std::clamp((k - from[i]) / 0.25f, 0.0f, 1.0f); a > 0)
                            for (int ch = 0; ch < 3; ++ch) rgb[ch] = rgb[ch] * (1 - a) + softAt(soft[i], X + 0.5f, r + 0.5f, ch) * a;
                const float dark = 1 - 0.55f * std::pow(k, 1.5f);
                uint32_t v = 0x80000000u; for (int ch = 0; ch < 3; ++ch) v |= uint32_t(std::clamp(rgb[ch] * dark + 0.5f, 0.0f, 255.0f)) << (8 * ch);
                out[size_t(r) * W + X] = v;
            }
        }
        for (uint32_t r = H; r < outH; ++r) std::copy_n(&out[size_t(H - 1) * W], W, &out[size_t(r) * W]);
        if (static const int slow = [] { const char *v = std::getenv("PS2_TEST_WIDE_MS"); return v ? std::atoi(v) : 0; }(); slow) std::this_thread::sleep_until(std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(0, slow - int((GetTime() - now) * 1000)))); // a test: a slow phone
        for (double &t : fresh) t += GetTime() - now; // the time spent here is not time between pictures
        menuSmaller(out, outW, outH);
        kept.push_back({key, h, outW, outH, out}); if (kept.size() > 4) kept.erase(kept.begin());
        RUNTIME_LOG("[menu] wide picture made here in " << int((GetTime() - now) * 1000) << " ms" << std::endl);
        return true;
    }
    static void findMenuPictures()
    {
        if (rr_gfx::smallRam()) RUNTIME_LOG("[menu] small RAM: smaller wide pictures" << std::endl);
        if (!std::getenv("PS2_TEST_WIDE_MS")) menuThumbs = readFile((menuDir() + "index.bin").c_str(), 1u << 16);
        if (menuThumbs.size() >= 192) { rr_touch::menuFiles = true; rr_touch::menuPicture = menuPictureFor; }
        else { RUNTIME_LOG("[menu] no wide pictures beside the disc: made from the 4:3 ones" << std::endl); rr_touch::menuPicture = menuMade; }
    }
    static int frontLast = 0; static double frontShown = 0, pictureSeen = 0; static uint32_t pictureFe = 0;
    static uint32_t laterMask = 0; static double laterAt = 0; // a tap made while the screen number was away for a moment
    static bool frontMenu()
    {
        auto &m = rr_touch::menu; const uint32_t fe = peek<uint32_t>(0x1f28fc);
        // #195: on the new car screen (1800) the screen number reads -1 now and then for a few frames (log [front], 12-11);
        // each time the Back and Continue buttons waited 0.25 s again (a blink). -1 counts as between screens, and for
        // up to 0.8 s the buttons of the picture screen last seen stay.
        const auto keepPicture = [&] {
            if (!pictureSeen || GetTime() - pictureSeen > 0.8 || !pictureFe) return false;
            // A tap that met such a blink was lost: it is kept and given to the same screen when that is back;
            // never to another one, and not right after a tap that went through.
            feel(); const double was = tapUntil; const uint32_t mask = tapMask;
            broad = 1.10f; italic = true; pictureMenu(pictureFe, frontLast); broad = 1; italic = false;
            if (tapUntil != was) { if (GetTime() - was > 0.8) { laterMask = tapMask; laterAt = GetTime(); RUNTIME_LOG("[front] tap kept: screen " << frontLast << " away for a moment" << std::endl); } tapUntil = was; tapMask = mask; tapMore = 0; }
            publish((GetTime() < tapUntil ? tapMask : 0)); return true;
        };
        if (!fe || !rr_touch::fresh(m.frontTime)) { if (keepPicture()) return true; rr_touch::front = 0; return false; }
        const int id = peek<int16_t>(fe);
        if (id == 0 || (id < 0 && !rr_touch::fresh(m.listTime) && !rr_touch::fresh(m.popupTime)) || id == 1974 || id == 2000) { if (keepPicture()) return true; rr_touch::front = 1; return false; } // between screens
        feel(); m.slider = -1;
        const bool list = rr_touch::fresh(m.listTime), popup = rr_touch::fresh(m.popupTime);
        const bool ours = list || popup || id == 100 || id == 200 || id == 300 || id == 400 || id == 500 || id == 1100;
        rr_touch::front = ours ? 2 : 1;
        if (frontLast != id) { frontLast = id; frontShown = GetTime(); press.armed = false; laterMask = 0; }
        else if (laterMask) { if (GetTime() - laterAt < 1) tap(laterMask); laterMask = 0; }
        pictureSeen = 0;
        broad = 1.10f; italic = true;
        if (popup) popupBox();
        else if (GetTime() - frontShown > 0.25)
        {
            if (list && frontPage == fpSave) saveMenu();
            else if (list && frontPage == fpCode) codeMenu();
            else if (list && id == 100 && quitAsked) quitBox();
            else if (list) listMenu(fe, id);
            else if (id == 1100) nameMenu(fe);
            else if (!ours) { pictureMenu(fe, id); pictureSeen = GetTime(); pictureFe = fe; }
        }
        broad = 1; italic = false;
        if (tapMore && GetTime() > tapUntil + 0.30) { --tapMore; tapUntil = GetTime() + 0.09; }
        publish((GetTime() < tapUntil ? tapMask : 0) | (ours ? 0 : padNative()));
        return true;
    }
    // What is new: after the opening screen, once for each version (the version last shown is kept in notes_seen.txt).
    // Keep kNotesVersion in step with kVersion (android_report.inl).
    static constexpr const char *kNotesVersion = "1.1.1";
    static bool notesDue()
    {
        static int due = -1;
        if (due < 0) { const auto seen = readFile(rr_path::file("notes_seen.txt").c_str(), 64); due = std::string(seen.begin(), seen.end()).rfind(kNotesVersion, 0) != 0; }
        return due == 1;
    }
    static void notesDone()
    {
        if (FILE *f = std::fopen(rr_path::file("notes_seen.txt").c_str(), "wb")) { std::fputs(kNotesVersion, f); std::fclose(f); }
    }
    static void notesPage()
    {
        static const char *const notes[2][8] = {
            {"Online (test): up to 8 players over the internet: Multiplayer > Online.", "An online account with trophies, and a board of the best players.",
             "Competitive: players are found for you; first place = one more trophy.", "Rooms with a code for friends: computer cars 0-6 and laps 1-9.",
             "Disc images in .chd work too; more gamepads are found.", "LAN: up to 8 on one Wi-Fi without the internet (experimental).",
             "Lost the line? A bot drives your car; come back within 60 s.", "Everyone in a room needs this same version. Tell us how it goes!"},
            {"Online (tes): sampai 8 pemain lewat internet: menu Mabar > Online.", "Akun online: kumpulkan piala, lihat papan pemain terbaik.",
             "Kompetitif: lawan dicarikan otomatis; juara 1 = +1 piala.", "Kamar berkode untuk teman: bot 0-6 dan lap 1-9.",
             "File disk .chd kini bisa; lebih banyak gamepad terbaca.", "LAN: sampai 8 orang satu Wi-Fi tanpa internet (percobaan).",
             "Koneksi putus? Bot menyetir dulu; sambung lagi dalam 60 detik.", "Satu kamar harus pakai versi yang sama. Kabari kami hasilnya!"}};
        const float wide = std::min(1.62f * H, 0.92f * W), rowH = 0.062f * H, head = 0.15f * H, high = head + rowH * 8 + 0.17f * H;
        const Rectangle box{(W - wide) / 2, std::max(0.03f * H, (H - high) / 2), wide, high};
        DrawRectangle(0, 0, int(W), int(H), Color{0, 0, 0, 120});
        DrawRectangleRec(box, Color{4, 4, 10, 200}); silver(box);
        DrawRectangleRec({box.x, box.y, box.width, 0.11f * H}, Color{6, 6, 46, 140});
        say((std::string(indo() ? "Yang baru di versi " : "What's new in version ") + kNotesVersion).c_str(), W / 2, box.y + 0.055f * H, 0.062f * H, kYellow, true);
        float y = box.y + head + rowH / 2; const float x = box.x + 0.09f * H;
        for (const char *t : notes[indo()])
        {
            DrawCircleV({x - 0.035f * H, y}, 0.010f * H, kYellow);
            float s = 0.042f * H; if (const float w = wordWidth(t, s), room = wide - 0.16f * H; w > room) s *= room / w;
            say(t, x, y, s, WHITE); y += rowH;
        }
        const float w = 0.40f * H, h = 0.10f * H;
        if (pill({W / 2 - w / 2, box.y + high - h - 0.04f * H, w, h}, indo() ? "Lanjut" : "Continue", true) || padBack()) { notesDone(); press.armed = false; rr_touch::introGo = true; }
    }
    static bool introMenu()
    {
        if (!rr_touch::fresh(rr_touch::introTime)) return false;
        focusPage(3200); feel(); publish(0); rr_touch::front = 0; broad = 1.10f; italic = true;
        static bool notesUp = false;
        if (notesUp) { notesPage(); broad = 1; italic = false; return true; }
        say("Port by PotatoRecomp", W / 2, 0.255f * H, 0.046f * H, kText, true);
        say("Yanpei (Cholifbima)", W / 2, 0.335f * H, 0.080f * H, kYellow, true);
        static const char *const about[2][4] = {
            {"This is a fan-made project, just for fun. It is not an official EA product.", "We do not support piracy. Bring your own disc (BYOD): play with your own legal copy of the game.", "Rumble Racing and all of its content belong to Electronic Arts.", "This port is free. Anyone selling it is misusing it. If you like it, a donation (Support) makes the developer happy :)"},
            {"Ini proyek penggemar yang dibuat untuk seru-seruan, bukan produk resmi EA.", "Kami tidak mendukung pembajakan. Gunakan salinan game asli milikmu sendiri (BYOD).", "Rumble Racing dan seluruh isinya adalah milik Electronic Arts.", "Port ini GRATIS. Kalau ada yang menjualnya, itu penyalahgunaan. Kalau suka, donasi lewat Dukung bikin developer senang :)"}};
        // Kept inside the picture as shown (the 4:3 middle unless a wide one is up), shrinking the words until they clear the buttons.
        // The game's own dark box is about 72% of the 4:3 picture: the words stay inside it.
        // Only a picture from files has its box stretched; one made on the phone keeps the 4:3 box in the middle.
        const bool wide = rr_touch::fresh(rr_touch::wideShown) && rr_touch::menuFiles; const Rectangle pic = wide ? whole : screen;
        const float w = 0.52f * H, h = 0.11f * H, gap = 0.06f * H, y = 0.82f * H, room = std::min(1.62f * H, (wide ? 0.84f : 0.66f) * pic.width);
        if (!wide) { DrawRectangleGradientV(0, int(0.80f * H), int(W), int(0.08f * H) + 1, Color{0, 0, 0, 0}, BLACK); DrawRectangle(0, int(0.88f * H), int(W), int(0.12f * H) + 1, BLACK); } // the game's own button hints under ours
        float size = 0.044f * H;
        for (; size > 0.030f * H; size -= 0.002f * H)
        {
            float need = 0; for (const char *t : about[indo()]) need += wrap(t, size, room).size() * size * 1.27f + 0.014f * H;
            if (0.44f * H + need <= y - 0.02f * H) break;
        }
        float line = 0.44f * H;
        for (const char *t : about[indo()]) { const Color c = t == about[indo()][3] ? kYellow : WHITE; for (const auto &r : wrap(t, size, room)) { say(r.c_str(), W / 2, line, size, c, true); line += size * 1.27f; } line += 0.014f * H; }
        if (pill({W / 2 - w - gap / 2, y, w, h}, "Support", false)) { press.armed = false; OpenURL("https://sociabuzz.com/cholif28"); }
        if (pill({W / 2 + gap / 2, y, w, h}, indo() ? "Lanjut" : "Continue", true)) { if (notesDue() && !hw_share::testRunning) { notesUp = true; press.armed = false; focusPage(3210); } else rr_touch::introGo = true; }
#if defined(__ANDROID__)
        // The GPU test opens the app again and again: the opening screen goes on by itself after two seconds.
        { static double since = 0; if (!hw_share::testRunning) since = 0; else if (!since) since = GetTime(); else if (GetTime() - since > 2) rr_touch::introGo = true; }
#endif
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
            std::string online; if (rr_net::afterOnline.load()) { const std::lock_guard<std::mutex> g(rr_net::raceNamesMutex); online = rr_net::raceNames[slot]; if (!online.empty() && rr_net::raceAway >> slot & 1) online += indo() ? " (putus)" : " (lost)"; }
            const std::string name = !online.empty() ? online : rr_net::afterOnline.load() && !mine ? std::string(guestText(peek<uint32_t>(0x1eac80 + peek<uint8_t>(0x1f2172 + slot * 8) * 28))) + " (BOT)" : mine ? guestText(0x228704 + peek<int8_t>(0x1f2171 + slot * 8) * 11) : guestText(peek<uint32_t>(0x1eac80 + peek<uint8_t>(0x1f2172 + slot * 8) * 28));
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
        if (rr_net::afterOnline.load()) // online: no restart, no replay, no saving afterwards: on to the room
        {
            const float w = 0.60f * H; if (pill({W / 2 - w / 2, H - 0.165f * H, w, 0.12f * H}, indo() ? "Lanjut" : "Continue", true)) ask(5, 2, 0x40);
            broad = 1; italic = false; return true;
        }
        const int n = series ? 2 : 3; const float w = 0.50f * H, gap = 0.03f * H, y = H - 0.165f * H; float left = W / 2 - (w * n + gap * (n - 1)) / 2;
        for (int row = series ? 1 : 0; row < 3; ++row, left += w + gap)
            if (pill({left, y, w, 0.12f * H}, row == 0 ? "Restart Race" : row == 1 ? "Show Replay" : series ? "Continue" : "Exit Race", row == 2)) ask(5, uint32_t(row), 0x40);
        broad = 1; italic = false;
        return true;
    }
    // Our settings over the front menus, laid out as the game's own lists (Game Options): words on the picture, values in
    // grooves with silver arrows. Pages: the settings (graphics) and the controls, each opening smaller ones; Back goes up.
    // Steering in three ways: the arrows, the PS2's way (the stunt button held and the stick leant, a tester's wish), or a tilt.
    static double mabarLeave = 0; // 2 Players chosen: the Multiplayer page stays up until the game has left the main menu
#include "android_online.inl"
    static void settingsList()
    {
        using namespace rr_gfx;
        feel(); publish(0);
        if (mabarLeave > 0)
            if (const uint32_t fe = peek<uint32_t>(0x1f28fc); (fe && peek<int16_t>(fe) != 100) || GetTime() - mabarLeave > 3) { frontSettings = false; mabarLeave = 0; return; }
        if (onlinePages()) return;
        struct Row { std::string label, value; const char *help; int kind; std::function<void(int)> act; }; // kind 0 a page or a screen, 1 a value
        std::vector<Row> rows;
        const auto pick = [&](Id id, const char *help) {
            const auto &o = kOption[id];
            rows.push_back({spoken(o.label), spoken(o.names[get(id)]), help, 1, [id](int d) { value[id] = turned(id, get(id), d); save(); }});
        };
        const auto page = [&](const char *label, const char *help, SetPage to) { rows.push_back({spoken(label), "", help, 0, [to](int) { fadeTo([to] { setPage = to; press.armed = false; }); }}); };
        const char *title = "Game Settings";
        switch (setPage)
        {
        case spRoot:
        {
            const int now = preset();
            rows.push_back({spoken("Preset"), spoken(now < 0 ? "Custom" : kPresetName[now]), now > std::min(tierRes(), kPresets - 1) ? "Heavy for this phone. Graphics from very low to ultra." : "Graphics for your phone, from very low to ultra.", 1,
                            [now](int d) { usePreset(now < 0 ? (d < 0 ? 0 : 3) : (now + d + kPresets) % kPresets); save(); }});
            page("Display", "Resolution, screen shape and frame rate.", spDisplay);
            page("Quality", "World detail and textures.", spQuality);
            page("Effects", "Shadows, dust, glow, blur and loudness.", spEffects);
            page("Controls", "Layout, steering, stunts and gamepad.", spControls);
            page("Mod Loader", "Cars, tracks and looks from mods. Coming soon.", spMods);
            pick(gLang, "The game's language.");
            pick(gReport, "Send bug reports and crash logs.");
            pick(gUpdate, "Tells you on the main menu when a new version is out.");
            break;
        }
        case spDisplay: title = "Display";
            pick(gRes, get(gRes) > tierRes() ? "Heavy for this phone. Sharper costs more power." : "Sharper costs more power."); pick(gAutoRes, "Lowers resolution or world detail after a slow race."); pick(gScreen, "Wide fills the phone's screen."); pick(gFilms, "The EA logo and the intro. They were made in 4:3."); {
                const int held = android_display::rateHeld();
                pick(gFps, held == 1 ? "Your screen is set lower. Raise its refresh rate in the phone's settings." : held == 2 ? "More than this phone's screen can show." : "30 and 45 FPS save battery and heat.");
            } pick(gCounter, "Shows the frame rate in a corner."); pick(gVersion, "Shows the version and build in a corner.");
            break;
        case spQuality: title = "Quality";
            pick(gDetail, "How far and how much of the world is drawn."); pick(gHd, "Sharper pictures on the cars and roads."); pick(gAniso, "Keeps the road sharp in the distance.");
            pick(gFilter, "Smooth or the PS2's square pixels."); pick(gFog, "The game's own haze in the distance.");
            break;
        case spEffects: title = "Effects";
            pick(gShadow, ""); pick(gSkid, ""); pick(gDust, ""); pick(gGlow, ""); pick(gSun, ""); pick(gBlur, ""); pick(gLoud, "How loud the game is. PS2 is the original volume.");
            break;
        case spControls:
        {
            title = "Controls";
            const int now = controlPreset();
            rows.push_back({spoken("Control preset"), spoken(now < 0 ? "Custom" : kControlName[now]), now == 2 ? "Arrows steer. In the air they become a stick: hold stunt and lean it." : "Buttons: arrows. PS2 style: hold stunt and lean the stick. Gyro: tilt the phone.", 1,
                            [now](int d) { useControlPreset(now < 0 ? 0 : (now + d + kControlPresets) % kControlPresets); }});
            rows.push_back({spoken("Layout"), "", "Move and size the buttons and the race screen.", 0, [](int) { fadeTo([] { editing = true; editorSample = true; fingers.clear(); press.armed = false; }); }});
            page("Gameplay", "Steering, gyro and stunt help.", spGameplay);
            rows.push_back({spoken("Gamepad"), "", "The buttons of a connected gamepad.", 0, [](int) { fadeTo([] { padPage = true; press.armed = false; }); }});
            break;
        }
        case spGameplay: title = "Gameplay";
            pick(gStick, "Arrows, an analog stick, or arrows that become a stick in the air."); pick(gFixedStick, "The analog stick stays in its place; a thumb anywhere on the left steers from there.");
            pick(gGyro, "Steer by tilting the phone."); pick(gTilt, "How strongly a tilt steers.");
            pick(gStuntAssist, "Stunts done for you in the air.");
            pick(gAutoSteer, "The car drives and steers itself; stunts and power-ups stay yours.");
            pick(gPedalSlide, "A thumb slides between gas, brake and drift without lifting.");
            {
                // #1242: the game's files on the SD card instead of the phone; moved at the next start (android_setup.inl moveStorage).
                const std::string asked = rr_path::noted(".move-to"); const bool onCard = asked.empty() ? !rr_path::sd.empty() : asked == "sd";
                rows.push_back({spoken("Data storage"), spoken(onCard ? "SD card" : "Phone") + (asked.empty() ? "" : indo() ? " (saat game dibuka lagi)" : " (when the game opens again)"),
                    "Where the game keeps its files. They move when the game opens again; the SD card folder goes with the game when it is uninstalled unless All files access is on.", 1,
                    [onCard](int) { const bool card = !onCard; rr_path::note(".move-to", card == !rr_path::sd.empty() ? "" : card ? "sd" : "phone"); }});
            }
            pick(gRearHold, "The look back button: tap once to look back and again to return, or look back only while it is held.");
            break;
        case spMods: title = "Mod Loader"; break;
        }
        // Laid out as listMenu does on the picture: the whole width for a wide one, else the 4:3 middle.
        const Rectangle pic = menuWide() ? whole : screen; const float L = pic.x, PW = pic.width;
        const int n = int(rows.size());
        const float rowH = std::min(0.094f * H, 0.60f * H / std::max(n, 1)), top = 0.545f * H - rowH * std::max(n, 2) / 2, x = L + 0.155f * PW, size = std::min(0.068f * H, rowH * 0.80f);
        float wideName = 0; for (const auto &r : rows) if (r.kind == 1) wideName = std::max(wideName, wordWidth(r.label.c_str(), size));
        const float right = L + 0.97f * PW, least = 0.42f * H, gapName = 0.05f * H;
        float px = std::max(L + 0.475f * PW, x + wideName + gapName), nameSize = size;
        if (px > right - least) { nameSize *= std::max(0.6f, (right - least - gapName - x) / std::max(wideName, 1.0f)); px = std::max(L + 0.475f * PW, std::min(right - least, x + wideName * nameSize / size + gapName)); }
        const float pw = std::min(0.345f * PW, right - px);
        focusPage(12000 + setPage);
        static int shown = 0; static SetPage shownOn = spRoot; if (shownOn != setPage) { shownOn = setPage; shown = 0; }
        say(spoken(title).c_str(), x - 0.02f * H, top - rowH * 0.75f, size * 0.9f, kYellow);
        if (setPage == spMods)
        {
            say(indo() ? "Segera hadir" : "Coming soon", x, top + rowH * 0.5f, size, WHITE);
            say(spoken("Cars, tracks and looks from mods.").c_str(), x, top + rowH * 1.5f, size * 0.62f, Color{200, 204, 220, 255});
        }
        for (int line = 0; line < n; ++line)
        {
            const auto &r = rows[line]; const float y = top + rowH * (line + 0.5f);
            const bool value = r.kind == 1;
            const Rectangle name{x - 0.12f * H, y - rowH / 2, (value ? px - 0.02f * H : L + 0.60f * PW) - x + 0.12f * H, rowH}, box{px, y - rowH * 0.40f, pw, rowH * 0.80f}, area{px - 0.02f * H, y - rowH / 2, pw + 0.04f * H, rowH};
            if (line == 0) focusFirst(name);
            const bool on = held(name) || (value && fingerOn(area)) || focused(name) || (pageFade.way < 0 && shown == line);
            if (on) { spark(x - 0.045f * H, y, 0.045f * H); shown = line; }
            say(r.label.c_str(), x, y, value ? nameSize : size, on ? kYellow : WHITE);
            if (value)
            {
                focusAdd(name, true);
                const int turn = padTurn(name);
                const Rectangle less{area.x, area.y, area.width * 0.4f, rowH}, more{area.x + area.width * 0.4f, area.y, area.width * 0.6f, rowH};
                groove(box);
                silverArrow(px + 0.06f * H, y, 0.062f * H, false, fingerOn(less)); silverArrow(px + pw - 0.06f * H, y, 0.062f * H, true, fingerOn(more));
                float s = size * 0.88f; if (const float w = wordWidth(r.value.c_str(), s), room = pw - 0.22f * H; w > room) s *= room / w;
                say(r.value.c_str(), px + pw / 2, y, s, on ? kYellow : WHITE, true);
                if (tapped(less) || turn < 0) { shown = line; uiSound(0x47); r.act(-1); return; }
                if (tapped(more) || turn > 0 || clicked(name)) { shown = line; uiSound(0x47); r.act(1); return; }
            }
            else
            {
                if (clicked(name)) { shown = line; uiSound(0x48); r.act(0); return; }
            }
        }
        if (shown >= 0 && shown < n && *rows[shown].help)
        {
            const std::string help = spoken(rows[shown].help); float hs = 0.044f * H;
            if (const float w = wordWidth(help.c_str(), hs), room = PW - 0.50f * H; w > room && room > 0) hs *= room / w;
            say(help.c_str(), L + 0.54f * PW, H - 0.095f * H, hs, kYellow, true);
        }
        if (backKnob())
        {
            fadeTo([] { if (setPage == setTop) frontSettings = false; else setPage = setPage == spGameplay ? spControls : spRoot; press.armed = false; });
        }
    }
