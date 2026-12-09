    // local: the race's pause menu, remade for fingers. Included by android_touch.inl (inside its namespace).
    // It keeps the game's look (its own silver frame and font from the disc) and drives the game's own pause code.
    enum PausePage { pMain, pAudio, pGraphics, pAsk, pControls };
    static PausePage pausePage = pMain, settingsBack = pMain; // settingsBack: where the settings' back arrow goes
    // Buttons (arrows), PS2 style (analog stick: hold stunt and lean it) or gyro; shared with the main menu's settings.
    static int controlPreset() { const int stick = rr_gfx::get(rr_gfx::gStick), tilt = rr_gfx::get(rr_gfx::gGyro); return !tilt ? stick : !stick ? 2 : -1; }
    static void useControlPreset(int p) { rr_gfx::value[rr_gfx::gStick] = p == 1; rr_gfx::value[rr_gfx::gGyro] = p == 2; rr_gfx::save(); }
    struct PauseInput { bool down = false, released = false, pressed = false, armed = false; Vector2 start{}, now{}; } press;
    static constexpr Color kYellow{255, 230, 0, 255}, kText{240, 240, 240, 255};
    static bool fingerOn(Rectangle r) { return press.down && press.armed && CheckCollisionPointRec(press.start, r) && CheckCollisionPointRec(press.now, r); }
    static bool tapped(Rectangle r) { return press.released && press.armed && CheckCollisionPointRec(press.start, r) && CheckCollisionPointRec(press.now, r); }
    static bool held(Rectangle r) { return fingerOn(r) || focused(r); } // or a gamepad
    static bool clicked(Rectangle r) { focusAdd(r); return tapped(r) || padClick(r); }
    static void say(const char *t, float x, float y, float size, Color c, bool centred = false)
    {
        const float d = size * 0.07f;
        word(t, x + d, y + d, size, Color{0, 0, 0, uint8_t(c.a * 0.8f)}, centred); word(t, x, y, size, c, centred);
    }
    // 1AF2D0: eight pieces of one sheet around a box, offsets in PS2 pixels.
    static void silver(Rectangle b, float scale = 1.15f)
    {
        DrawRectangleRec(b, Color{4, 4, 10, 185});
        const float k = H / 448 * scale, r = b.x + b.width, d = b.y + b.height;
        const auto piece = [&](int index, float x, float y, float w, float h, float sw, float sh) {
            if (const Picture *p = findAt(0x500 + (index >> 8), 0x300 + (index & 255))) DrawTexturePro(p->texture, Rectangle{0.3f, 0.3f, sw - 0.6f, sh - 0.6f}, Rectangle{x, y, w, h}, Vector2{0, 0}, 0, WHITE);
        };
        if (!findAt(0x540, 0x3a0)) { DrawRectangleLinesEx(b, 4, Color{180, 190, 200, 255}); return; }
        piece(0x00d0, b.x - 5 * k, b.y + 6 * k, 5 * k, b.height - 20 * k, 5, 4);
        piece(0x10c0, b.x + 6 * k, b.y - 5 * k, b.width - 46 * k, 6 * k, 4, 6);
        piece(0x20c0, r - 4 * k, b.y + 16 * k, 9 * k, b.height - 22 * k, 9, 4);
        piece(0x10d0, b.x + 39 * k, d - 2 * k, b.width - 46 * k, 8 * k, 4, 8);
        piece(0x00c0, b.x - 5 * k, b.y - 5 * k, 12 * k, 12 * k, 12, 11);
        piece(0x40a0, r - 40 * k, b.y - 16 * k, 45 * k, 32 * k, 44, 32);
        piece(0x4080, b.x - 5 * k, d - 14 * k, 44 * k, 32 * k, 43, 32);
        piece(0x20d0, r - 7 * k, d - 6 * k, 12 * k, 12 * k, 11, 11);
    }
    static void arrowhead(float x, float y, float k, bool right, Color c)
    {
        if (right) DrawTriangle(Vector2{x - k * 0.5f, y - k}, Vector2{x - k * 0.5f, y + k}, Vector2{x + k * 0.7f, y}, c);
        else DrawTriangle(Vector2{x + k * 0.5f, y - k}, Vector2{x - k * 0.7f, y}, Vector2{x + k * 0.5f, y + k}, c);
    }
    static bool strip(Rectangle r, const char *label, bool link = false)
    {
        const bool on = held(r);
        if (on) DrawRectangleRec(r, Color{16, 16, 84, 235});
        else DrawRectangle(int(r.x + r.width * 0.02f), int(r.y + r.height) - 1, int(r.width * 0.96f), 1, Color{255, 255, 255, 28});
        say(label, r.x + 0.035f * H, r.y + r.height / 2, 0.050f * H, on ? kYellow : kText);
        if (link) arrowhead(r.x + r.width - 0.05f * H, r.y + r.height / 2, 0.016f * H, true, on ? kYellow : Color{255, 255, 255, 150});
        return clicked(r);
    }
    // A row with "< value >": -1 / +1 when an arrow (or either half of the value) is tapped.
    static int choice(Rectangle r, const char *label, const char *value, float wide)
    {
        focusAdd(r, true); const int turn = strip(r, label) && padMode ? 1 : padTurn(r);
        const float x = r.x + r.width - wide - 0.02f * H; const Rectangle left{x, r.y, wide / 2, r.height}, right{x + wide / 2, r.y, wide / 2, r.height};
        const float y = r.y + r.height / 2, box = r.height * 0.40f;
        DrawRectangleRounded(Rectangle{x, y - box, wide, box * 2}, 0.35f, 6, Color{0, 0, 0, 120});
        arrowhead(x + 0.035f * H, y, 0.018f * H, false, fingerOn(left) ? kYellow : WHITE);
        arrowhead(x + wide - 0.035f * H, y, 0.018f * H, true, fingerOn(right) ? kYellow : WHITE);
        say(value, x + wide / 2, y, 0.042f * H, kYellow, true);
        return tapped(left) ? -1 : tapped(right) ? 1 : turn;
    }
    static bool onOff(Rectangle r, const char *label, bool on)
    {
        const bool hit = strip(r, label);
        const float w = 0.125f * H, h = 0.062f * H, x = r.x + r.width - w - 0.04f * H, y = r.y + r.height / 2;
        DrawRectangleRounded(Rectangle{x, y - h / 2, w, h}, 1, 10, on ? Color{255, 212, 0, 255} : Color{70, 74, 84, 255});
        DrawCircleV(Vector2{on ? x + w - h / 2 : x + h / 2, y}, h * 0.40f, on ? Color{16, 16, 16, 255} : Color{215, 215, 215, 255});
        say(on ? "On" : "Off", x - 0.085f * H, y, 0.042f * H, on ? kYellow : Color{190, 190, 190, 255}, true);
        return hit;
    }
    static int slider(Rectangle r, const char *label, int value) // 0..127; the wanted value while a finger drags, else -1
    {
        const float x0 = r.x + r.width * 0.50f, x1 = r.x + r.width - 0.13f * H, y = r.y + r.height / 2;
        focusAdd(r, true); strip(r, label);
        const int turn = padTurn(r); if (turn) value = std::clamp(value + turn * 6, 0, 127);
        const Rectangle grip{x0 - 0.04f * H, r.y, x1 - x0 + 0.08f * H, r.height};
        const bool drag = press.down && press.armed && CheckCollisionPointRec(press.start, grip);
        if (drag) value = int(std::clamp((press.now.x - x0) / (x1 - x0), 0.0f, 1.0f) * 127 + 0.5f);
        const float x = x0 + (x1 - x0) * value / 127.0f;
        DrawRectangleRounded(Rectangle{x0, y - 0.008f * H, x1 - x0, 0.016f * H}, 1, 6, Color{255, 255, 255, 60});
        DrawRectangleRounded(Rectangle{x0, y - 0.008f * H, std::max(x - x0, 0.016f * H), 0.016f * H}, 1, 6, Color{255, 212, 0, 255});
        icon(iDisc, x, y, 0.056f * H, drag ? kYellow : WHITE);
        char text[8]; std::snprintf(text, sizeof text, "%d", (value * 100 + 63) / 127);
        say(text, x1 + 0.065f * H, y, 0.042f * H, kYellow, true);
        return drag || turn ? value : -1;
    }
    static void pauseMenu(bool front = false) // front: only the settings, over the main menus
    {
        const int count = GetTouchPointCount(); const Vector2 p = count ? GetTouchPosition(0) : press.now;
        static double lastSeen = -1; const bool opened = GetTime() - lastSeen > 0.3; lastSeen = GetTime();
        if (opened) { press = {}; pausePage = front ? pGraphics : pMain; }
        if (front && pausePage == pMain) { frontSettings = false; lastSeen = -1; publish(0); return; }
        press.pressed = count > 0 && !press.down; press.released = !count && press.down;
        if (press.pressed) press.start = p;
        press.down = count > 0; press.now = p;
        if (!count && !press.released) press.armed = true; // the finger that opened a page must be lifted first
        publish(0); fade = 1; focusPage(2000 + pausePage + (front ? 100 : 0));
        const auto go = [&](PausePage to) { pausePage = to; press.armed = false; };
        auto &m = rr_touch::menu;
        const uint32_t config = peek<uint32_t>(0x1f21c0); const bool replay = config && peek<uint32_t>(config + 0x2c), series = peek<uint8_t>(0x228887) != 0;
        static int asked = 0; static const char *question = "";
        static int tab = 0;
        DrawRectangle(0, 0, int(W), int(H), Color{0, 0, 0, 70});

        // Grouped as the main menu's settings: language sits in Settings > Display; layout, gameplay and gamepad under Controls.
        struct Item { const char *label; int act, row; }; // act 0 game row, 1 audio, 2 gauges, 4 graphics, 5 ask first, 8 controls
        std::vector<Item> items; int row = 0;
        items.push_back({"Continue", 0, row++});
        items.push_back({"Audio Options", 1, row++});
        items.push_back({"Settings", 4, 0});
        items.push_back({"Controls", 8, 0});
        items.push_back({"Gauges", 2, row++});
        if (!series) items.push_back({"Restart Race", 5, row++});
        if (replay) items.push_back({"Restart Replay", 5, row++});
        items.push_back({replay ? "Quit Replay" : series ? "Quit Series" : "Quit Race", 5, row++});

        const float rowH = (pausePage == pGraphics ? 0.085f : std::min(0.094f, 0.76f / float(items.size()))) * H, head = 0.115f * H;
        float wide = 1.10f * H, high = head + rowH * float(items.size()) + 0.015f * H;
        if (pausePage == pAudio) { wide = 1.30f * H; high = head + rowH * 6 + 0.015f * H; }
        if (pausePage == pGraphics) { wide = 1.50f * H; high = head + 0.095f * H + rowH * 7 + 0.015f * H; }
        if (pausePage == pAsk) { wide = 1.00f * H; high = 0.36f * H; }
        if (pausePage == pControls) { wide = 1.20f * H; high = head + rowH * 4 + 0.015f * H; }
        const Rectangle box{(W - wide) / 2, (H - high) / 2 + 0.008f * H, wide, high};
        if (front) DrawRectangleRec(box, Color{4, 4, 10, 200});
        silver(box);
        const Rectangle inside{box.x + 0.012f * H, box.y + head, box.width - 0.024f * H, box.height - head};
        DrawRectangleRec(Rectangle{box.x, box.y, box.width, head - 0.008f * H}, Color{6, 6, 46, 120});
        static constexpr const char *titles[] = {"Race Paused", "Audio Options", "Settings", "", "Controls"};
        say(pausePage == pAsk ? question : pausePage == pMain && replay ? "Replay Paused" : front ? "Settings" : titles[pausePage], W / 2, box.y + head * 0.47f, 0.064f * H, kYellow, true);
        const auto line = [&](float i) { return Rectangle{inside.x, inside.y + rowH * i, inside.width, rowH}; };
        const PausePage up = pausePage == pGraphics ? settingsBack : pMain; // one step back
        if (pausePage == pAudio || pausePage == pGraphics || pausePage == pControls)
        {
            const Rectangle back{box.x, box.y, 0.17f * H, head};
            arrowhead(box.x + 0.075f * H, box.y + head * 0.47f, 0.026f * H, false, fingerOn(back) ? kYellow : WHITE);
            if (tapped(back)) { go(up); return; }
        }
        if (padBack() || (padMode && padHit[bStart])) { padHit[bStart] = false; if (pausePage == pMain) ask(3, 0, 0x40); else go(up); return; }
        if (press.released && press.armed && !CheckCollisionPointRec(press.start, Rectangle{box.x - 0.06f * H, box.y - 0.06f * H, box.width + 0.12f * H, box.height + 0.12f * H})
            && !CheckCollisionPointRec(press.now, box)) { if (pausePage == pMain) ask(3, 0, 0x40); else go(up); return; } // beside the box: one step back

        if (pausePage == pMain)
        {
            for (size_t i = 0; i < items.size(); ++i)
            {
                const auto &t = items[i]; const Rectangle r = line(float(i));
                if (t.act == 2)
                {
                    static constexpr const char *names[] = {"Minimum", "Standard", "Full"};
                    const uint32_t car = peek<uint32_t>(0x1f22a0), pad = peek<uint32_t>(car + 0x158);
                    if (const int d = choice(r, t.label, names[std::min<int>(peek<uint8_t>(pad + 1), 2)], 0.46f * H)) ask(3, uint32_t(t.row), d < 0 ? 0x8000 : 0x2000);
                    continue;
                }
                if (!strip(r, t.label, t.act == 1 || t.act == 4 || t.act == 8)) continue;
                if (t.act == 0) ask(3, uint32_t(t.row), 0x40);
                else if (t.act == 1) go(pAudio);
                else if (t.act == 4) { settingsBack = pMain; go(pGraphics); }
                else if (t.act == 8) go(pControls);
                else { asked = t.row; question = t.label; go(pAsk); }
                return;
            }
        }
        else if (pausePage == pControls) // as the main menu's Controls
        {
            static constexpr const char *names[3] = {"Buttons", "PS2 style", "Gyro"};
            const int now = controlPreset();
            if (const int d = choice(line(0), "Control preset", now < 0 ? "Custom" : names[now], 0.50f * H)) useControlPreset(now < 0 ? 0 : (now + d + 3) % 3);
            if (strip(line(1), "Layout", true)) { editing = true; editorSample = front; fingers.clear(); press.armed = false; return; }
            if (strip(line(2), "Gameplay", true)) { tab = 3; settingsBack = pControls; go(pGraphics); return; }
            if (strip(line(3), "Gamepad", true)) { padPage = true; press.armed = false; return; }
        }
        else if (pausePage == pAsk)
        {
            say("Are you sure?", W / 2, inside.y + 0.03f * H, 0.046f * H, kText, true);
            for (int i = 0; i < 2; ++i)
            {
                const float w = 0.38f * H; const Rectangle r{W / 2 + (i ? 0.02f * H : -0.02f * H - w), inside.y + 0.095f * H, w, 0.105f * H};
                DrawRectangleRounded(r, 0.25f, 6, held(r) ? Color{255, 212, 0, 255} : Color{16, 16, 84, 235}); DrawRectangleRoundedLinesEx(r, 0.25f, 6, 2, Color{190, 198, 208, 255});
                say(i ? "YES" : "NO", r.x + w / 2, r.y + r.height / 2, 0.056f * H, held(r) ? BLACK : WHITE, true);
                if (clicked(r)) { if (i) ask(3, uint32_t(asked) | 2u << 4, 0x40); go(pMain); return; }
            }
        }
        else if (pausePage == pAudio)
        {
            static constexpr struct { const char *label; uint32_t at; } volumes[4] = {{"Effects Volume", 0x1f36c3}, {"Engine Volume", 0x1f36ca}, {"Music Volume", 0x1f36c5}, {"Voice Volume", 0x1f36c8}};
            for (int i = 0; i < 4; ++i)
            {
                const int have = peek<uint8_t>(volumes[i].at) & 127, want = slider(line(float(i)), volumes[i].label, have);
                if (want >= 0 && want != have) m.volume[i] = want;
            }
            static constexpr const char *often[] = {"Off", "Low", "Medium", "High"}, *modes[] = {"Mono", "Stereo", "Dolby"};
            const int voice = std::clamp(peek<int32_t>(config + 0x34), -1, 2);
            if (const int d = choice(line(4), "Voice Frequency", often[voice + 1], 0.46f * H); d && config >= 0x100000)
                { const int32_t v = (voice + 1 + d + 4) % 4 - 1; std::memcpy(ram + (config & 0x1ffffff) + 0x34, &v, 4); }
            const int sound = std::min<int>(peek<uint8_t>(0x1f36c1), 2);
            if (const int d = choice(line(5), "Sound Mode", modes[sound], 0.46f * H)) ram[0x1f36c1] = uint8_t((sound + d + 3) % 3);
        }
        else
        {
            using namespace rr_gfx;
            static constexpr const char *tabs[4] = {"Display", "Quality", "Effects", "Gameplay"};
            const float w = (inside.width - 0.04f * H) / 4; bool changed = false;
            if (padMode && (padHit[bL1] || padHit[bR1])) { tab = (tab + (padHit[bL1] ? 3 : 1)) % 4; focusSet = false; }
            for (int i = 0; i < 4; ++i)
            {
                const Rectangle r{inside.x + 0.02f * H + w * i, inside.y, w, 0.080f * H};
                DrawRectangleRec(Rectangle{r.x + 3, r.y, r.width - 6, r.height}, tab == i ? Color{16, 16, 84, 235} : Color{0, 0, 0, 110});
                if (tab == i) DrawRectangle(int(r.x) + 3, int(r.y + r.height) - 4, int(r.width) - 6, 4, kYellow);
                say(tabs[i], r.x + w / 2, r.y + r.height / 2, 0.046f * H, tab == i ? kYellow : kText, true);
                if (focused(r)) DrawRectangleLinesEx(r, 3, kYellow);
                if (clicked(r)) tab = i;
            }
            const auto at = [&](int i) { Rectangle r = line(float(i)); r.y += 0.090f * H; return r; };
            const auto option = [&](int i, Id id) {
                const auto &o = kOption[id]; const int v = get(id);
                if (o.count == 2 && !std::strcmp(o.names[1], "On")) { if (onOff(at(i), o.label, v)) { value[id] = !v; changed = true; } }
                else if (const int d = choice(at(i), o.label, o.names[v], 0.66f * H)) { value[id] = (v + d + o.count) % o.count; changed = true; }
            };
            if (tab == 0)
            {
                const int now = preset();
                if (const int d = choice(at(0), "Preset", now < 0 ? "Custom" : kPresetName[now], 0.66f * H))
                    { usePreset(now < 0 ? (d < 0 ? 0 : 3) : (now + d + kPresets) % kPresets); changed = true; }
                option(1, gRes); option(2, gScreen); option(3, gFps); option(4, gCounter);
                option(5, gLang);
            }
            else if (tab == 1) { option(0, gDetail); option(1, gHd); option(2, gAniso); option(3, gFilter); option(4, gFog); }
            else if (tab == 3) { option(0, gStick); option(1, gGyro); option(2, gTilt); option(3, gEasyStunt); option(4, gStuntAssist); option(5, gAutoSteer); option(6, gReport); }
            else { option(0, gShadow); option(1, gSkid); option(2, gDust); option(3, gGlow); option(4, gSun); option(5, gBlur); }
            if (changed) save();
        }
    }
