    // local: the gamepad's settings: a picture of it, what every button does, and the calibration. Included by android_touch.inl.
    static const char *padActionName(int a)
    {
        static constexpr const char *en[aActions] = {"None", "Gas", "Brake", "Drift", "Power-Up 1", "Power-Up 2", "Stunt", "Look Back", "Change Camera", "Horn", "Reset Car", "Pause", "Steer Left", "Steer Right"};
        static constexpr const char *id[aActions] = {"Kosong", "Gas", "Rem", "Drift", "Power-Up 1", "Power-Up 2", "Stunt", "Lihat Belakang", "Ganti Kamera", "Klakson", "Reset Mobil", "Jeda", "Belok Kiri", "Belok Kanan"};
        return (indo() ? id : en)[a];
    }
    static int padLook()
    {
        if (padStyle) return padStyle;
        const int v = pads.empty() ? 0 : pads.back().vendor;
        return v == 0x054c ? 2 : v == 0x057e ? 3 : 1;
    }
    static const char *padName(int b, int look)
    {
        static constexpr const char *names[3][12] = {{"A", "B", "X", "Y", "LB", "RB", "LT", "RT", "LS", "RS", "<<", ">>"}, {"", "", "", "", "L1", "R1", "L2", "R2", "L3", "R3", "<<", ">>"}, {"A", "B", "X", "Y", "L", "R", "ZL", "ZR", "LS", "RS", "-", "+"}};
        return b < 12 ? names[look - 1][b] : "";
    }
    static void padSign(int b, int look, float x, float y, float s, Color c) // the button's own mark
    {
        const float k = s * 0.30f, t = std::max(2.0f, s * 0.08f);
        if (b >= bUp && b <= bRight)
        {
            const float a = (b == bUp ? -90 : b == bDown ? 90 : b == bLeft ? 180 : 0) * DEG2RAD; const auto at = [&](float u, float v) { return Vector2{x + (u * std::cos(a) - v * std::sin(a)) * k, y + (u * std::sin(a) + v * std::cos(a)) * k}; };
            DrawTriangle(at(-0.7f, -1), at(-0.7f, 1), at(1, 0), c);
        }
        else if (look == 2 && b <= bY)
        {
            if (b == bA) { DrawLineEx({x - k, y - k}, {x + k, y + k}, t, c); DrawLineEx({x - k, y + k}, {x + k, y - k}, t, c); }
            else if (b == bB) DrawRing({x, y}, k * 1.1f - t, k * 1.1f, 0, 360, 32, c);
            else if (b == bX) DrawRectangleLinesEx({x - k, y - k, k * 2, k * 2}, t, c);
            else { const Vector2 p[3] = {{x, y - k * 1.1f}, {x - k * 1.1f, y + k * 0.8f}, {x + k * 1.1f, y + k * 0.8f}}; for (int i = 0; i < 3; ++i) DrawLineEx(p[i], p[(i + 1) % 3], t, c); }
        }
        else
        {
            const char *n = padName(b, look); float size = s * 0.72f;
            if (const float w = wordWidth(n, size); w > s * 0.95f) size *= s * 0.95f / w;
            word(n, x, y, size, c, true);
        }
    }
    static Vector2 padSpot(int b, int look) // on the picture; 1 = its size
    {
        static constexpr Vector2 all[bButtons] = {{0.27f, 0.03f}, {0.345f, -0.045f}, {0.195f, -0.045f}, {0.27f, -0.12f}, {-0.27f, -0.235f}, {0.27f, -0.235f}, {-0.27f, -0.30f}, {0.27f, -0.30f}, {-0.27f, -0.05f}, {0.14f, 0.10f}, {-0.075f, -0.09f}, {0.075f, -0.09f},
            {-0.14f, 0.052f}, {-0.14f, 0.148f}, {-0.188f, 0.10f}, {-0.092f, 0.10f}};
        static constexpr int nintendo[4] = {bB, bA, bY, bX};
        return all[look == 3 && b <= bY ? nintendo[b] : b];
    }
    static void padPicture(float cx, float cy, float u, int look, int chosen)
    {
        const auto at = [&](float x, float y) { return Vector2{cx + x * u, cy + y * u}; };
        const auto body = [&](float e, Color c) {
            for (float s : {-1.0f, 1.0f})
            {
                DrawCircleV(at(0.27f * s, -0.045f), (0.172f + e) * u, c);
                for (int i = 0; i <= 24; ++i) { const float k = i / 24.0f; DrawCircleV(at((0.30f + 0.085f * k) * s, 0.02f + 0.25f * k), (0.135f - 0.045f * k + e) * u, c); }
            }
            DrawRectangleRounded({cx - (0.30f + e) * u, cy - (0.212f + e) * u, (0.60f + e * 2) * u, (0.40f + e * 2) * u}, 0.35f, 16, c);
        };
        const Color off{70, 76, 92, 255}, rim{176, 184, 196, 255}, on = kYellow;
        for (int b : {bL2, bR2, bL1, bR1})
        {
            const Vector2 p = padSpot(b, look); const float w = b >= bL2 ? 0.13f : 0.18f, h = b >= bL2 ? 0.075f : 0.06f; const Rectangle r{cx + (p.x - w / 2) * u, cy + (p.y - h / 2) * u, w * u, h * u};
            DrawRectangleRounded(r, 0.6f, 8, off);
            if (b >= bL2 && padNow[b] > 0.02f) DrawRectangleRounded({r.x, r.y + r.height * (1 - std::min(1.0f, padNow[b])), r.width, r.height * std::min(1.0f, padNow[b])}, 0.6f, 8, on);
            else if (padDown[b]) DrawRectangleRounded(r, 0.6f, 8, on);
            DrawRectangleRoundedLinesEx(r, 0.6f, 8, chosen == b ? 5.0f : 2.0f, chosen == b ? on : rim);
        }
        body(0.008f, rim); body(0, Color{34, 37, 48, 255});
        DrawRectangleRounded({cx - 0.09f * u, cy - 0.18f * u, 0.18f * u, 0.052f * u}, 0.5f, 8, Color{16, 18, 26, 255}); word("RUMBLE", cx, cy - 0.154f * u, 0.036f * u, kYellow, true);
        const auto stick = [&](Vector2 p, float x, float y, int b) {
            const float r = 0.078f * u; const bool lit = padDown[b] || chosen == b;
            DrawCircleV(p, r, Color{16, 18, 26, 255}); DrawRing(p, r * 0.95f, r, 0, 360, 48, rim);
            const Vector2 q{p.x + x * r * 0.42f, p.y + y * r * 0.42f}; DrawCircleV(q, r * 0.70f, padDown[b] ? on : off); DrawRing(q, r * 0.60f, r * 0.70f, 0, 360, 48, lit || std::abs(x) + std::abs(y) > 0.1f ? on : rim);
        };
        stick(at(-0.27f, -0.05f), padNow[bLX], padNow[bLY], bL3); stick(at(0.14f, 0.10f), padNow[bRX], padNow[bRY], bR3);
        DrawCircleV(at(-0.14f, 0.10f), 0.085f * u, Color{16, 18, 26, 255});
        for (int b = 0; b < bButtons; ++b)
        {
            if (b >= bL1 && b <= bR3) { if (b < bL3) { const Vector2 s = padSpot(b, look); padSign(b, look, cx + s.x * u, cy + s.y * u, 0.05f * u, padDown[b] ? BLACK : WHITE); } continue; }
            const Vector2 s = padSpot(b, look), p = at(s.x, s.y); const bool pill = b == bSelect || b == bStart, cross = b >= bUp; const float r = (pill ? 0.022f : cross ? 0.027f : 0.036f) * u;
            const Color fill = padDown[b] ? on : off;
            if (cross) { const Rectangle q{p.x - r, p.y - r, r * 2, r * 2}; DrawRectangleRounded(q, 0.35f, 6, fill); if (chosen == b) DrawRectangleRoundedLinesEx(q, 0.35f, 6, 5, on); }
            else { DrawCircleV(p, r, fill); DrawRing(p, r * (chosen == b ? 0.80f : 0.90f), r, 0, 360, 40, chosen == b ? on : rim); }
            if (!pill) padSign(b, look, p.x, p.y, r * 1.45f, padDown[b] ? BLACK : WHITE);
        }
    }
    // ---- calibration: every button in turn; the first thing that moves is it
    static int wizardStep = 0, wizardPad = 0; static bool wizardWait = true; static float wizardRest[48]; static std::map<int, int> wizardGot; static double wizardSince = 0;
    static Pad *wizardDevice() { for (auto &p : pads) if (p.id == wizardPad) return &p; return nullptr; }
    static void padWizardRun(int look)
    {
        static constexpr int order[bAll] = {bA, bB, bX, bY, bL1, bR1, bL2, bR2, bSelect, bStart, bUp, bDown, bLeft, bRight, bL3, bR3, bLX, bLY, bRX, bRY};
        Pad *p = wizardDevice();
        const auto finish = [&](bool keep) {
            if (keep && p) { for (const auto &[b, r] : wizardGot) { padCalibration[p->name][b] = r; p->raw[b] = {r}; } padSave(); }
            padWizard = false; std::fill(std::begin(padHit), std::end(padHit), false); press.armed = false;
        };
        if (!p || wizardStep >= bAll) { finish(p != nullptr); return; }
        const int b = order[wizardStep];
        const auto next = [&] { ++wizardStep; wizardWait = true; wizardSince = GetTime(); };
        bool still = true;
        for (bool k : p->key) still = still && !k;
        if (wizardWait)
        {
            for (int a = 0; a < 48; ++a) still = still && (std::abs(p->axis[a] - wizardRest[a]) < 0.3f || wizardStep == 0);
            if (still && GetTime() - wizardSince > 0.35) { wizardWait = false; if (wizardStep == 0) std::copy(std::begin(p->axis), std::end(p->axis), wizardRest); }
        }
        else
        {
            int raw = 0;
            for (int a = 0; a < 48 && !raw; ++a)
                if (const float d = p->axis[a] - wizardRest[a]; std::abs(d) > 0.6f) raw = b < bButtons && wizardRest[a] < -0.8f ? 2000 + a : 1000 + a * 2 + (d < 0);
            if (b < bButtons) for (int k = 1; k < 400; ++k) if (p->key[k]) raw = k; // a key says more than the axis that moves with it
            if (b >= bButtons && (raw < 1000 || raw >= 2000)) raw = 0;
            if (raw) { wizardGot[b] = raw; next(); }
        }
        const Rectangle box{W / 2 - 0.60f * H, 0.70f * H, 1.20f * H, 0.25f * H};
        DrawRectangleRec(box, Color{6, 6, 22, 250}); silver(box);
        static constexpr const char *en[4] = {"Push the left stick right", "Push the left stick down", "Push the right stick right", "Push the right stick down"}, *id[4] = {"Dorong stik kiri ke kanan", "Dorong stik kiri ke bawah", "Dorong stik kanan ke kanan", "Dorong stik kanan ke bawah"};
        char t[96];
        if (b >= bButtons) std::snprintf(t, sizeof t, "%s", (indo() ? id : en)[b - bButtons]); else std::snprintf(t, sizeof t, "%s", indo() ? "Tekan tombol yang menyala kuning" : "Press the button shown in yellow");
        say(t, W / 2, box.y + 0.055f * H, 0.052f * H, kYellow, true);
        std::snprintf(t, sizeof t, "%d / %d", wizardStep + 1, int(bAll)); say(t, W / 2, box.y + 0.110f * H, 0.038f * H, kText, true);
        if (pill({W / 2 - 0.40f * H, box.y + 0.145f * H, 0.36f * H, 0.075f * H}, indo() ? "Lewati" : "Skip", false)) next();
        if (pill({W / 2 + 0.04f * H, box.y + 0.145f * H, 0.36f * H, 0.075f * H}, indo() ? "Batal" : "Cancel", false) || IsKeyPressed(KEY_BACK)) finish(false);
        (void)look;
    }
    static void padScreen()
    {
        static int edit = -1;
        feel(); publish(0); rr_touch::menu.slider = -1; broad = 1.10f; italic = true;
        focusPage(5000 + edit);
        const int look = padLook(); static constexpr int order[bAll] = {bA, bB, bX, bY, bL1, bR1, bL2, bR2, bSelect, bStart, bUp, bDown, bLeft, bRight, bL3, bR3, bLX, bLY, bRX, bRY};
        DrawRectangle(0, 0, int(W), int(H), Color{4, 4, 16, 215});
        say("Gamepad", 0.06f * W, 0.065f * H, 0.066f * H, kYellow);
        const std::string device = pads.empty() ? std::string(indo() ? "Belum ada gamepad. Sambungkan lalu tekan tombol apa saja." : "No gamepad yet. Connect one and press any button.") : pads.back().name;
        say(device.c_str(), W / 2, 0.068f * H, 0.040f * H, pads.empty() ? kText : WHITE, true);
        int chosen = padWizard && wizardStep < bButtons ? order[wizardStep] : edit;
        const float u = 0.86f * H, cx = W / 2, cy = 0.485f * H;
        static constexpr int columns[2][8] = {{bL2, bL1, bL3, bSelect, bUp, bLeft, bRight, bDown}, {bR2, bR1, bStart, bY, bX, bB, bA, bR3}};
        const float ch = 0.080f * H, step = 0.085f * H, cw = std::max(0.30f * H, W / 2 - 0.47f * H - 0.05f * W);
        Rectangle chips[bButtons]{};
        for (int s = 0; s < 2; ++s) for (int i = 0; i < 8; ++i)
        {
            const int b = columns[s][i]; const Rectangle r{s ? W - 0.05f * W - cw : 0.05f * W, 0.125f * H + step * i, cw, ch}; chips[b] = r;
            const bool mine = edit < 0 && !padWizard && (held(r) || padDown[b]); if (mine && chosen < 0 && (held(r) || padDown[b])) chosen = b;
        }
        for (int b = 0; b < bButtons; ++b) // from the words to the buttons
        {
            const Rectangle r = chips[b]; const bool right = r.x > W / 2; const Vector2 s = padSpot(b, look), to{cx + s.x * u, cy + s.y * u}, from{right ? r.x : r.x + r.width, r.y + r.height / 2};
            const Color c = chosen == b || padDown[b] ? kYellow : Color{150, 158, 190, 90}; const Vector2 bend{cx + (right ? 0.47f : -0.47f) * 0.96f * H, from.y};
            DrawLineEx(from, bend, 2, c); DrawLineEx(bend, to, 2, c);
        }
        padPicture(cx, cy, u, look, chosen);
        for (int s = 0; s < 2; ++s) for (int i = 0; i < 8; ++i)
        {
            const int b = columns[s][i]; const Rectangle r = chips[b]; const bool on = chosen == b || padDown[b];
            DrawRectangleRounded(r, 0.3f, 8, on ? Color{30, 30, 110, 240} : Color{10, 10, 34, 235}); DrawRectangleRoundedLinesEx(r, 0.3f, 8, on ? 3.0f : 1.5f, on ? kYellow : Color{150, 158, 170, 160});
            const float bx = s ? r.x + 0.055f * H : r.x + r.width - 0.055f * H;
            padSign(b, look, bx, r.y + ch / 2, 0.056f * H, on ? kYellow : Color{190, 196, 220, 255});
            const char *t = padActionName(padMap[b]); float size = 0.042f * H; if (const float w = wordWidth(t, size), room = cw - 0.14f * H; w > room) size *= room / w;
            const float tx = s ? r.x + 0.105f * H : r.x + 0.03f * H;
            say(t, tx, r.y + ch / 2, size, padMap[b] ? on ? kYellow : WHITE : Color{130, 134, 150, 255});
            if (edit < 0 && !padWizard && clicked(r)) { edit = b; press.armed = false; }
        }
        if (!padWizard && edit < 0)
        {
            { // the right stick's ways: tap the right stick of the picture (no row of its own: it crowded the page)
                const Vector2 rs{cx + 0.14f * u, cy + 0.10f * u}; // where padPicture draws it
                if (clicked({rs.x - 0.09f * u, rs.y - 0.09f * u, 0.18f * u, 0.18f * u})) { edit = 99; press.armed = false; }
            }
            const float w = 0.34f * H, h = 0.072f * H, y = 0.893f * H, gap = 0.04f * H; float x = W / 2 - (w * 4 + gap * 3) / 2;
            const auto key = [&](const char *t) { const Rectangle r{x, y, w, h}; x += w + gap; return pill(r, t, false); };
            static constexpr const char *looks[4] = {"Auto", "Xbox", "PlayStation", "Nintendo"}; char t[40]; std::snprintf(t, sizeof t, indo() ? "Tipe: %s" : "Type: %s", looks[padStyle]);
            const bool leave = key("Back") || padBack() || IsKeyPressed(KEY_BACK);
            if (key(t)) { padStyle = (padStyle + 1) % 4; padSave(); }
            if (key(indo() ? "Kalibrasi" : "Calibrate") && !pads.empty())
            {
                padWizard = true; wizardStep = 0; wizardWait = true; wizardGot.clear(); wizardSince = GetTime(); wizardPad = pads.back().id;
            }
            if (key(indo() ? "Kembalikan Awal" : "Defaults"))
            {
                std::copy(std::begin(kPadFirst), std::end(kPadFirst), padMap); std::fill(std::begin(padStickMap), std::end(padStickMap), uint8_t(aNone));
                if (!pads.empty()) { padCalibration.erase(pads.back().name); pads.clear(); } // found again, as new, at the next press
                padSave();
            }
            if (leave) { padPage = false; press.armed = false; }
        }
        else if (padWizard) padWizardRun(look);
        else if (edit == 99) // the four ways of the right stick, each with a job (none: the stick turns the camera)
        {
            static constexpr const char *ways[2][sWays] = {{"Right stick up", "Right stick down", "Right stick left", "Right stick right"}, {"Stik kanan atas", "Stik kanan bawah", "Stik kanan kiri", "Stik kanan kanan"}};
            const float rowH = 0.095f * H; const Rectangle box{W / 2 - 0.62f * H, 0.16f * H, 1.24f * H, 0.125f * H + rowH * sWays + 0.03f * H};
            DrawRectangle(0, 0, int(W), int(H), Color{0, 0, 0, 140}); DrawRectangleRec(box, Color{6, 6, 22, 250}); silver(box);
            say(indo() ? "Stik kanan" : "Right stick", W / 2, box.y + 0.058f * H, 0.056f * H, kYellow, true);
            bool done = padBack() || IsKeyPressed(KEY_BACK);
            if (!done && press.released && press.armed && !CheckCollisionPointRec(press.start, box) && !CheckCollisionPointRec(press.now, box)) done = true;
            for (int w = 0; w < sWays && !done; ++w)
            {
                const Rectangle r{box.x + 0.03f * H, box.y + 0.125f * H + rowH * w, box.width - 0.06f * H, rowH - 6};
                const std::string t = std::string(ways[indo()][w]) + ": " + (padStickMap[w] || padStickJobs() ? rr_lang::tr(padActionName(padStickMap[w])) : w == sUp ? (indo() ? "gas (PS2)" : "gas (PS2)") : w == sDown ? (indo() ? "rem (PS2)" : "brake (PS2)") : indo() ? "kamera" : "camera"); // no jobs: as on the PS2
                if (padStickValue(padNow, w) > 0.5f) DrawRectangleRec(r, Color{90, 80, 10, 170});
                if (strip(r, t.c_str())) { edit = 100 + w; press.armed = false; break; }
            }
            if (done) { edit = -1; press.armed = false; }
        }
        else
        {
            const float rowH = 0.080f * H; const Rectangle box{W / 2 - 0.60f * H, 0.13f * H, 1.20f * H, 0.125f * H + rowH * 7 + 0.03f * H};
            DrawRectangle(0, 0, int(W), int(H), Color{0, 0, 0, 140}); DrawRectangleRec(box, Color{6, 6, 22, 250}); silver(box);
            uint8_t &slot = edit >= 100 ? padStickMap[edit - 100] : padMap[edit]; // a button, or a way of the right stick
            if (edit < 100) padSign(edit, look, box.x + 0.08f * H, box.y + 0.058f * H, 0.075f * H, kYellow);
            say(indo() ? "Pilih fungsi tombol" : "What should it do?", W / 2, box.y + 0.058f * H, 0.056f * H, kYellow, true);
            bool done = padBack() || IsKeyPressed(KEY_BACK);
            if (!done && press.released && press.armed && !CheckCollisionPointRec(press.start, box) && !CheckCollisionPointRec(press.now, box)) done = true;
            for (int i = 0; i < aActions; ++i)
            {
                const int a = (i + 1) % aActions; const Rectangle r{box.x + 0.03f * H + (i / 7) * 0.58f * H, box.y + 0.125f * H + rowH * (i % 7), 0.56f * H, rowH - 6};
                if (a == slot) { focusFirst(r); DrawRectangleRec(r, Color{90, 80, 10, 170}); }
                if (strip(r, padActionName(a))) { slot = uint8_t(a); padSave(); done = true; }
                if (done) break;
            }
            if (done) { edit = -1; press.armed = false; }
        }
        broad = 1; italic = false;
    }
