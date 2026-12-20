    // local: the race's pause menu, remade for fingers. Included by android_touch.inl (inside its namespace).
    // It keeps the game's look (its own silver frame and font from the disc) and drives the game's own pause code.
    enum PausePage { pMain, pAudio, pGraphics, pAsk, pControls, pCheat };
    static PausePage pausePage = pMain, settingsBack = pMain; // settingsBack: where the settings' back arrow goes
    // Buttons (arrows), PS2 style (analog stick: hold stunt and lean it), PS2 + arrows (arrows on the ground; in the air
    // the stick and the hold-to-stunt button, #337) or gyro; shared with the main menu's settings.
    static constexpr int kControlPresets = 4;
    static constexpr const char *kControlName[kControlPresets] = {"Buttons", "PS2 style", "PS2 + arrows", "Gyro"};
    static int controlPreset() { const int stick = rr_gfx::get(rr_gfx::gStick), tilt = rr_gfx::get(rr_gfx::gGyro); return !tilt ? stick : !stick ? 3 : -1; }
    static void useControlPreset(int p) { rr_gfx::value[rr_gfx::gStick] = p == 3 ? 0 : p; rr_gfx::value[rr_gfx::gGyro] = p == 3; rr_gfx::save(); }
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
    // Left-aligned text kept within room: smaller first (to 70%), then cut with "..".
    static void sayFit(const std::string &text, float x, float y, float size, float room, Color c)
    {
        std::string t = rr_lang::tr(text.c_str());
        if (const float w = wordWidth(t.c_str(), size); w > room && room > 0) size *= std::max(0.7f, room / w);
        if (wordWidth(t.c_str(), size) > room) { while (t.size() > 1 && wordWidth((t + "..").c_str(), size) > room) t.pop_back(); while (!t.empty() && t.back() == ' ') t.pop_back(); t += ".."; }
        say(t.c_str(), x, y, size, c);
    }
    // The game's silver frame (1AF2D0 puts eight pieces of one sheet around a box). The disc pieces are a few PS2 pixels
    // and look soft when stretched to a phone screen, so the same shape is drawn here at the screen's own size: measured
    // from a screenshot of the disc frame (edges in PS2 pixels from the box: 5 left, top and right, 6 bottom; a tab up
    // at the top right and one down at the bottom left), lit at the outer edge and shaded toward the box. It is made once
    // per size into a small picture of a box 90 x 60 and put together in nine parts: corners as they are, sides stretched.
    struct SilverSheet { float k = 0; Texture2D texture{}; };
    static float silverBox(float px, float py, float x0, float y0, float x1, float y1, const float (&r)[4]) // signed distance; r: tl tr br bl
    {
        const float cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, qx = px - cx, qy = py - cy;
        const float rr = qx > 0 ? (qy > 0 ? r[2] : r[1]) : (qy > 0 ? r[3] : r[0]);
        const float ax = std::abs(qx) - (x1 - x0) / 2 + rr, ay = std::abs(qy) - (y1 - y0) / 2 + rr;
        return std::min(std::max(ax, ay), 0.0f) + std::hypot(std::max(ax, 0.0f), std::max(ay, 0.0f)) - rr;
    }
    static constexpr float kSilverW = 90, kSilverH = 60, kSilverL = 5, kSilverT = 16, kSilverR = 5, kSilverB = 18;
    static const SilverSheet &silverSheet(float k)
    {
        static std::vector<SilverSheet> made;
        for (const auto &m : made) if (std::abs(m.k - k) < 0.01f) return m;
        const int w = int(std::ceil((kSilverL + kSilverW + kSilverR) * k)) + 2, h = int(std::ceil((kSilverT + kSilverH + kSilverB) * k)) + 2;
        auto *pixels = static_cast<uint8_t *>(RL_MALLOC(size_t(w) * h * 4));
        const float x = 1 + kSilverL * k, y = 1 + kSilverT * k, r = x + kSilverW * k, d = y + kSilverH * k;
        const float outer[4] = {3 * k, 3 * k, 4 * k, 3 * k}, tab1[4] = {1 * k, 12 * k, 0, 0}, tab2[4] = {0, 0, 1.5f * k, 12 * k}, hole[4] = {2 * k, 8 * k, 2 * k, 8 * k};
        const auto mix = [](float a, float b, float t) { return a + (b - a) * t; };
        for (int j = 0; j < h; ++j)
            for (int i = 0; i < w; ++i)
            {
                const float px = i + 0.5f, py = j + 0.5f;
                const float out = std::min({silverBox(px, py, x - 5 * k, y - 5 * k, r + 5 * k, d + 6 * k, outer), silverBox(px, py, r - 34 * k, y - 16 * k, r + 5 * k, y + 20 * k, tab1),
                                            silverBox(px, py, x - 5 * k, d - 20 * k, x + 34 * k, d + 18 * k, tab2)});
                const float in = silverBox(px, py, x, y, r, d, hole);
                const float cover = std::clamp(0.5f - out, 0.0f, 1.0f) * std::clamp(0.5f + in, 0.0f, 1.0f);
                const float lit = std::clamp(1 - std::max(-out / k, 0.0f) / 3, 0.0f, 1.0f), shade = std::clamp(1 - std::max(in / k, 0.0f) / 2.5f, 0.0f, 1.0f) * 0.9f;
                const float c[3] = {mix(mix(162, 250, lit), 95, shade), mix(mix(175, 251, lit), 103, shade), mix(mix(186, 252, lit), 115, shade)};
                uint8_t *o = pixels + (size_t(j) * w + i) * 4;
                for (int n = 0; n < 3; ++n) o[n] = uint8_t(std::clamp(c[n] + 0.5f, 0.0f, 255.0f));
                o[3] = uint8_t(cover * 255 + 0.5f);
            }
        SilverSheet m; m.k = k; m.texture = LoadTextureFromImage(Image{pixels, w, h, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8}); RL_FREE(pixels);
        SetTextureFilter(m.texture, TEXTURE_FILTER_BILINEAR); SetTextureWrap(m.texture, TEXTURE_WRAP_CLAMP);
        if (made.size() >= 6) { UnloadTexture(made.front().texture); made.erase(made.begin()); }
        made.push_back(m);
        return made.back();
    }
    static void silver(Rectangle b, float scale = 1.15f)
    {
        DrawRectangleRec(b, Color{4, 4, 10, 185});
        const float k = H / 448 * scale; const SilverSheet &s = silverSheet(k);
        // columns and rows: [outer edge .. box edge + a] as it is, the middle stretched, [box end - c .. outer edge] as it is
        const float a = std::min(40 * k, b.width / 2), c = std::min(40 * k, b.width - a), t = std::min(14 * k, b.height / 2), u = std::min(12 * k, b.height - t);
        const float sx[4] = {1, 1 + (kSilverL * k) + a, 1 + (kSilverL + kSilverW) * k - c, 1 + (kSilverL + kSilverW + kSilverR) * k};
        const float sy[4] = {1, 1 + kSilverT * k + t, 1 + (kSilverT + kSilverH) * k - u, 1 + (kSilverT + kSilverH + kSilverB) * k};
        const float dx[4] = {b.x - kSilverL * k, b.x + a, b.x + b.width - c, b.x + b.width + kSilverR * k};
        const float dy[4] = {b.y - kSilverT * k, b.y + t, b.y + b.height - u, b.y + b.height + kSilverB * k};
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
            {
                // a stretched part takes one column (row) from the middle of the sheet, where the frame is the same all along
                const float x0 = i == 1 ? (sx[1] + sx[2]) / 2 - 0.5f : sx[i], x1 = i == 1 ? x0 + 1 : sx[i + 1];
                const float y0 = j == 1 ? (sy[1] + sy[2]) / 2 - 0.5f : sy[j], y1 = j == 1 ? y0 + 1 : sy[j + 1];
                if (dx[i + 1] - dx[i] <= 0 || dy[j + 1] - dy[j] <= 0) continue;
                DrawTexturePro(s.texture, Rectangle{x0, y0, x1 - x0, y1 - y0}, Rectangle{dx[i], dy[j], dx[i + 1] - dx[i], dy[j + 1] - dy[j]}, Vector2{0, 0}, 0, WHITE);
            }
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
        (void)link; // no arrow on a row that opens a page: only rows with a value carry arrows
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
        const float h = std::min(0.062f * H, r.height * 0.82f), w = h * 2.0f, x = r.x + r.width - w - 0.04f * H, y = r.y + r.height / 2;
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
        Vector2 p = press.now; const int count = touchHere(p);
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
        if (!replay && !front && !rr_touch::online.load()) items.push_back({"Cheats", 9, 0}); // online: none
        if (!series) items.push_back({"Restart Race", 5, row++});
        if (replay) items.push_back({"Restart Replay", 5, row++});
        items.push_back({replay ? "Quit Replay" : series ? "Quit Series" : "Quit Race", 5, row++});

        const float rowH = (pausePage == pGraphics ? (tab == 3 || tab == 0 ? 0.595f / 8 : 0.085f) : std::min(0.094f, 0.76f / float(items.size()))) * H, head = 0.115f * H;
        float wide = 1.10f * H, high = head + rowH * float(items.size()) + 0.015f * H;
        if (pausePage == pAudio) { wide = 1.30f * H; high = head + rowH * 6 + 0.015f * H; }
        if (pausePage == pGraphics) { wide = 1.50f * H; high = head + 0.095f * H + 0.595f * H + 0.015f * H; } // 7 rows; Gameplay fits 9 in them
        if (pausePage == pAsk) { wide = 1.00f * H; high = 0.36f * H; }
        if (pausePage == pControls) { wide = 1.20f * H; high = head + rowH * 4 + 0.015f * H; }
        if (pausePage == pCheat) { wide = 1.30f * H; high = head + 0.085f * H * 6 + 0.075f * H; }
        const Rectangle box{(W - wide) / 2, (H - high) / 2 + 0.008f * H, wide, high};
        if (front) DrawRectangleRec(box, Color{4, 4, 10, 200});
        silver(box);
        const Rectangle inside{box.x + 0.012f * H, box.y + head, box.width - 0.024f * H, box.height - head};
        DrawRectangleRec(Rectangle{box.x, box.y, box.width, head - 0.008f * H}, Color{6, 6, 46, 120});
        static constexpr const char *titles[] = {"Race Paused", "Audio Options", "Settings", "", "Controls", "Cheats"};
        say(pausePage == pAsk ? question : pausePage == pMain && replay ? "Replay Paused" : front ? "Settings" : titles[pausePage], W / 2, box.y + head * 0.47f, 0.064f * H, kYellow, true);
        const auto line = [&](float i) { return Rectangle{inside.x, inside.y + rowH * i, inside.width, rowH}; };
        const PausePage up = pausePage == pGraphics ? settingsBack : pMain; // one step back
        if (pausePage == pAudio || pausePage == pGraphics || pausePage == pControls || pausePage == pCheat)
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
                if (!strip(r, t.label, t.act == 1 || t.act == 4 || t.act == 8 || t.act == 9)) continue;
                if (t.act == 0) ask(3, uint32_t(t.row), 0x40);
                else if (t.act == 1) go(pAudio);
                else if (t.act == 4) { settingsBack = pMain; go(pGraphics); }
                else if (t.act == 8) go(pControls);
                else if (t.act == 9) go(pCheat);
                else { asked = t.row; question = t.label; go(pAsk); }
                return;
            }
        }
        else if (pausePage == pControls) // as the main menu's Controls
        {
            const int now = controlPreset();
            if (const int d = choice(line(0), "Control preset", now < 0 ? "Custom" : kControlName[now], 0.50f * H)) useControlPreset(now < 0 ? 0 : (now + d + kControlPresets) % kControlPresets);
            if (strip(line(1), "Layout", true)) { editing = true; editorSample = front; fingers.clear(); press.armed = false; return; }
            if (strip(line(2), "Gameplay", true)) { tab = 3; settingsBack = pControls; go(pGraphics); return; }
            if (strip(line(3), "Gamepad", true)) { padPage = true; press.armed = false; return; }
        }
        else if (pausePage == pCheat) // fun cheats for this run of the app; the save they touch is marked (android_save.inl)
        {
            static constexpr struct { const char *label; uint32_t bit; } rows[] = {{"Unlimited Nitro", rr_touch::cNitro}, {"Endless Power-Ups", rr_touch::cPowerUps},
                {"Super Speed", rr_touch::cSpeed}, {"Invincible", rr_touch::cInvincible}, {"Super Grip", rr_touch::cGrip}, {"Fast Stunts", rr_touch::cStunt}};
            const float ch = 0.085f * H;
            static bool agreed = false; static int waiting = -1; // the first cheat of a run of the app asks first
            if (waiting >= 0)
            {
                say("Use cheats?", W / 2, inside.y + 0.05f * H, 0.050f * H, kYellow, true);
                say("Saves made from this game will be marked Cheated.", W / 2, inside.y + 0.13f * H, 0.038f * H, kText, true);
                for (int i = 0; i < 2; ++i)
                {
                    const float w = 0.38f * H; const Rectangle r{W / 2 + (i ? 0.02f * H : -0.02f * H - w), inside.y + 0.22f * H, w, 0.105f * H};
                    DrawRectangleRounded(r, 0.25f, 6, held(r) ? Color{255, 212, 0, 255} : Color{16, 16, 84, 235}); DrawRectangleRoundedLinesEx(r, 0.25f, 6, 2, Color{190, 198, 208, 255});
                    say(i ? "Yes" : "No", r.x + w / 2, r.y + r.height / 2, 0.046f * H, held(r) ? BLACK : WHITE, true);
                    if (tapped(r)) { if (i) { agreed = true; rr_touch::cheats = rr_touch::cheats.load() | rows[waiting].bit; } waiting = -1; press.armed = false; return; }
                }
                return;
            }
            for (size_t i = 0; i < std::size(rows); ++i)
            {
                const uint32_t have = rr_touch::cheats.load();
                if (onOff(Rectangle{inside.x, inside.y + ch * float(i), inside.width, ch}, rows[i].label, have & rows[i].bit))
                    { if (!agreed && !(have & rows[i].bit)) { waiting = int(i); press.armed = false; } else rr_touch::cheats = have ^ rows[i].bit; }
            }
            say("A save made after a cheat is marked Cheated.", W / 2, inside.y + ch * 6 + 0.035f * H, 0.036f * H, kText, true);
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
                else if (const int d = choice(at(i), o.label, o.names[v], 0.66f * H)) { value[id] = turned(id, v, d); changed = true; }
            };
            if (tab == 0)
            {
                const int now = preset();
                if (const int d = choice(at(0), "Preset", now < 0 ? "Custom" : kPresetName[now], 0.66f * H))
                    { usePreset(now < 0 ? (d < 0 ? 0 : 3) : (now + d + kPresets) % kPresets); changed = true; }
                option(1, gRes); option(2, gScreen); option(3, gFps); option(4, gCounter);
                option(5, gLang); option(6, gAutoRes); option(7, gVersion);
            }
            else if (tab == 1) { option(0, gDetail); option(1, gHd); option(2, gAniso); option(3, gFilter); option(4, gFog); }
            else if (tab == 3) { option(0, gStick); option(1, gFixedStick); option(2, gGyro); option(3, gTilt); option(4, gStuntAssist); option(5, gAutoSteer); option(6, gPedalSlide); option(7, gReport); }
            else { option(0, gShadow); option(1, gSkid); option(2, gDust); option(3, gGlow); option(4, gSun); option(5, gBlur); }
            if (changed) save();
        }
    }
