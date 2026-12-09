    // local: direct menu taps. Included by rumble_dev.cpp. The retail menu functions keep doing all the work;
    // these wrappers only report which list is on screen and place the player's choice before the game reads its buttons.
    // 19F880(list, count) list input; 19BE70(..., entry) row value; 1A2240(x, y, text, yes flag) question; 1B3CD0 race pause.
    PS2Runtime::RecompiledFunction touchList, touchValue, touchPopup, touchPause;
    uint32_t touchValues = 0;
    uint32_t takeRequest(uint32_t kind)
    {
        uint32_t v = rr_touch::menu.request.load();
        return v >> 24 == kind && rr_touch::menu.request.compare_exchange_strong(v, 0) ? v : 0;
    }
    uint32_t frontend(uint8_t *ram)
    {
        const uint32_t at = word(ram, 0x1f28fc);
        return at >= 0x100000 && at < 0x1ff0000 ? at : 0;
    }
    void onTouchList(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t fe = frontend(ram), list = getRegU32(ctx, 4), count = getRegU32(ctx, 5);
        if (ctx->pc == 0x19f880 && fe && count && count <= 16 && list >= 0x100000 && list < 0x1fff000)
        {
            auto &m = rr_touch::menu;
            m.list = list; m.count = count; m.values = touchValues; m.listTime = rr_touch::now();
            touchValues = 0;
            if (const uint32_t r = takeRequest(1))
            {
                const uint8_t row = r >> 16 & 255;
                if (row < count)
                {
                    if (ram[fe + 8] != row)
                    {
                        ram[fe + 8] = row; ram[fe + 0xd0] = 0; ram[fe + 0xd1] = 0xf0; ram[fe + 0xd2] = 1; // as the game does on up/down
                    }
                    put(ram, fe + 0xe4, word(ram, fe + 0xe4) | (r & 0xffff));
                }
            }
            if (const int32_t s = m.slider.load(); s >= 0 && word(ram, fe) % 65536 == 500 && (s >> 8) < 4)
            {
                const uint8_t row = uint8_t(s >> 8); const int have = ram[0x22a03c + row], want = s & 127;
                ram[fe + 8] = row;
                if (have != want) put(ram, fe + 0xe4, word(ram, fe + 0xe4) | (want < have ? 0x8000 : 0x2000));
            }
        }
        touchList(ram, ctx, runtime);
    }
    void onTouchValue(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == 0x19be70)
        {
            // Rows are drawn before the list reads input, so the mask is complete by then. Row = entry offset from the last list.
            const uint32_t entry = getRegU32(ctx, 7), list = rr_touch::menu.list.load();
            if (entry >= list && entry < list + 16 * 0x20) { const uint32_t row = (entry - list) / 0x20; touchValues |= 1u << row; 
                const uint32_t text = getRegU32(ctx, 8) & 0x1ffffff; char *to = rr_touch::menu.valueText[row];
                for (int i = 0; i < 39 && text < 0x1ffff00; ++i) if (!(to[i] = char(ram[text + i]))) break;
            }
        }
        touchValue(ram, ctx, runtime);
    }
    void onTouchPopup(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t fe = frontend(ram);
        if (ctx->pc == 0x1a2240 && fe)
        {
            uint32_t x = getRegU32(ctx, 4), y = getRegU32(ctx, 5), flag = getRegU32(ctx, 7);
            if (!x) x = 0x9e;
            if (!y) y = 0x51;
            rr_touch::menu.popup = (x & 0xfff) | (y & 0xfff) << 16 | (flag ? 0x80000000u : 0);
            rr_touch::menu.popupText = getRegU32(ctx, 6); rr_touch::menu.popupTime = rr_touch::now();
            if (const uint32_t r = takeRequest(2))
            {
                if (flag >= 0x100000 && flag < 0x2000000) ram[flag] = r >> 16 & 1;
                put(ram, fe + 0xe4, word(ram, fe + 0xe4) | 0x40); put(ram, fe + 0xe8, word(ram, fe + 0xe8) | 0x40);
            }
        }
        touchPopup(ram, ctx, runtime);
    }
    void placeMap(uint8_t *ram, float wide)
    {
        const auto &m = rr_hud::place[rr_hud::eMap]; const float w = 0.25f * m.s / wide, h = 0.25f * m.s;
        const float box[4] = {std::clamp(m.x - w / 2, 0.0f, 1 - w), std::clamp(m.y - h / 2, 0.0f, 1 - h), w, h};
        std::memcpy(ram + 0x1edc04, box, 16);
    }
    void onTouchPause(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == 0x1b3cd0 && int8_t(ram[0x1f2144]) >= 0)
        {
            if (const float wide = rr_touch::hud; wide > 1.01f) placeMap(ram, wide); // the layout editor runs over the pause
            int rows = 7;
            if (ram[0x1f2144] == 0) rows = (ram[0x228887] ? 5 : 6) - (word(ram, word(ram, 0x1f21c0) + 0x2c) ? 0 : 1);
            rr_touch::menu.pauseRows = rows; rr_touch::menu.pauseTime = rr_touch::now();
            static constexpr uint32_t setters[4] = {0x1ac4c0, 0x1ac620, 0x1ac510, 0x1ac5c0}; // effects, engine, music, voice
            for (int i = 0; i < 4; ++i)
                if (const int v = rr_touch::menu.volume[i].exchange(-1); v >= 0)
                {
                    const R5900Context saved = *ctx;
                    ctx->pc = setters[i]; ctx->r[4] = _mm_set_epi64x(0, v); ctx->r[31] = _mm_set_epi64x(0, 0x1b3cd0);
                    runtime->lookupFunction(setters[i])(ram, ctx, runtime);
                    *ctx = saved;
                }
            const uint32_t car = word(ram, 0x1f22a0);
            if (const uint32_t r = takeRequest(3); r && car >= 0x100000 && car < 0x1fff000)
            {
                const int row = r >> 16 & 15, answer = r >> 20 & 3;
                const uint32_t pad = checked(word(ram, car + 0x158), 0x20);
                if (row < rows)
                {
                    if (ram[0x1f2143] != row) ram[0x1f2142] = 0;
                    ram[0x1f2143] = uint8_t(row);
                    if (answer) ram[0x1f2142] = uint8_t(answer);
                    put(ram, pad + 0xc, word(ram, pad + 0xc) | (r & 0xffff));
                    put(ram, pad + 0x10, word(ram, pad + 0x10) & ~(r & 0xffff));
                }
            }
        }
        touchPause(ram, ctx, runtime);
    }
    // Free camera. 15C1E0(ticks, player) updates a player's camera; its view object holds right/up/forward/position at +2C0
    // and 154750(view) derives every matrix and the culling from it. Swing that frame around the car just before 154750,
    // and put the game's own frame back before the next update so its smoothing never sees the swing.
    // The sun's glare (1BB8F0) sends colour * 255 without a limit. Some tracks ask for more than 1, which wraps round: an orange sun
    // glares green. Keep the hue, bring the brightest part down to 1 for this one drawing.
    PS2Runtime::RecompiledFunction sunGlare;
    void onSunGlare(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t sun = word(ram, 0x1ed120);
        if (ctx->pc == 0x1bb8f0 && sun >= 0x100000 && sun < 0x1fff000 && getRegU32(ctx, 4) == sun + 0x10)
        {
            float c[3]; std::memcpy(c, ram + sun + 0x10, 12);
            if (const float top = std::max({c[0], c[1], c[2]}); top > 1)
            {
                const float lower[3] = {c[0] / top, c[1] / top, c[2] / top};
                std::memcpy(ram + sun + 0x10, lower, 12);
                sunGlare(ram, ctx, runtime);
                std::memcpy(ram + sun + 0x10, c, 12);
                return;
            }
        }
        sunGlare(ram, ctx, runtime);
    }
    // 17F500(car, power-up, ...) sends a power-up backwards when the look-back button (1F2824 + 34 * layout) is held.
    // A downward swipe asks for the same without turning the camera.
    PS2Runtime::RecompiledFunction powerUp;
    // 173F60 turns the pad into driving; the stunt directions go straight to the car (+A14 roll, +A15 pitch, +A17 stunt held).
    PS2Runtime::RecompiledFunction drive;
    void onDrive(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t car = getRegU32(ctx, 4), want = rr_touch::stunt; const bool mine = ctx->pc == 0x173f60 && want && car == word(ram, 0x1f22a0);
        drive(ram, ctx, runtime);
        if (!mine) return;
        const uint32_t body = word(ram, car + 0xec);
        if (body < 0x100000 || body >= 0x1fff000) return;
        ram[body + 0xa14] = uint8_t(int((want >> 4) & 3) - 1); ram[body + 0xa15] = uint8_t(int(want & 3) - 1); ram[body + 0xa16] = 0; ram[body + 0xa17] = 1;
        // 173F60 has already counted +A18, the time the stunt is held with no way, from the pad's centred stick: that count
        // brakes the car's spin in 1378D0 (12 to 24 times 55.6 against the turn), the PS2's way to hold a car steady in the air.
        // With a way held the PS2 clears it, as here, or a flip held slows to a crawl (seen on the phone: 2.2 rad/s, not 4.5).
        if (ram[body + 0xa14] || ram[body + 0xa15]) if (!ram[body + 0x6b0]) put(ram, body + 0xa18, 0);
    }
    void onPowerUp(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t car = getRegU32(ctx, 4), back = rr_touch::throwBack, until = back ? back : rr_touch::throwFront.load();
        if (ctx->pc == 0x17f500 && until && int32_t(until - rr_touch::now()) > 0 && car == word(ram, 0x1f22a0) && car >= 0x100000 && car < 0x1fff000)
        {
            rr_touch::throwBack = 0; rr_touch::throwFront = 0;
            RUNTIME_LOG("[touch] power-up " << getRegU32(ctx, 5) << (back ? " back" : " front") << std::endl);
            const uint32_t pad = checked(word(ram, car + 0x158), 0x20), held = word(ram, pad + 0xc);
            const uint32_t rear = word(ram, 0x1f2824 + (ram[pad] & 1) * 0x34);
            put(ram, pad + 0xc, back ? held | rear : held & ~rear);
            powerUp(ram, ctx, runtime);
            put(ram, pad + 0xc, held);
            return;
        }
        powerUp(ram, ctx, runtime);
    }
    PS2Runtime::RecompiledFunction cameraUpdate, cameraDerive;
    struct { uint32_t view = 0; bool armed = false; float own[16]{}; } swing;
    uint32_t playerView(uint8_t *ram)
    {
        if (int32_t(word(ram, 0x1f1c68)) <= 0 || word(ram, 0x1f1c6c) > 8) return 0;
        const uint32_t camera = word(ram, 0x1f1c40 + word(ram, 0x1f1c6c) * 4);
        if (camera < 0x100000 || camera >= 0x1ffff00 || camera & 3) return 0;
        const uint32_t view = word(ram, camera);
        return view >= 0x100000 && view < 0x1fff000 && !(view & 15) ? view : 0;
    }
    void onCameraUpdate(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == 0x15c1e0 && getRegU32(ctx, 4) == 0)
        {
            if (swing.view) std::memcpy(ram + swing.view + 0x2c0, swing.own, 64);
            // Where the game draws its map (one player): x, y, width, height at 1EDC04.
            if (const float wide = rr_touch::hud; wide > 1.01f)
            {
                placeMap(ram, wide);
            }
            else { const float box[4] = {0.05f, 0.62f, 0.25f, 0.25f}; std::memcpy(ram + 0x1edc04, box, 16); }
            // Power-ups, held (1EDB60, x 0.1) and working (1EDB7C, x 0.9): we draw both, so send the game's own far off the screen.
            static const bool buttons = [] { const char *v = std::getenv("PS2_TOUCH"); return !(v && *v == '0'); }();
            const float heldX = buttons ? -5.0f : 0.1f; std::memcpy(ram + 0x1edb60, &heldX, 4);
            const float workX = heldX < 0 ? heldX : 0.9f; std::memcpy(ram + 0x1edb7c, &workX, 4);
            swing.view = 0; swing.armed = word(ram, 0x1f21d0) == 1;
        }
        cameraUpdate(ram, ctx, runtime);
    }
    void onCameraDerive(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const float yaw = rr_touch::lookYaw, pitch = rr_touch::lookPitch;
        const uint32_t view = getRegU32(ctx, 4);
        if (ctx->pc == 0x154750 && swing.armed && view == playerView(ram))
        {
            swing.armed = false;
            const uint32_t object = word(ram, 0x1f1ca8);
            if ((std::abs(yaw) > 0.002f || std::abs(pitch) > 0.002f) && object >= 0x100000 && object < 0x1fff000 && !(object & 3))
            {
                std::memcpy(swing.own, ram + view + 0x2c0, 64); swing.view = view;
                float m[16], centre[3]; std::memcpy(m, swing.own, 64); std::memcpy(centre, ram + object + 0x30, 12);
                const auto turn = [&](float x, float y, float z, float angle) { // everything about an axis through the car
                    const float c = std::cos(angle), s = std::sin(angle);
                    for (int row = 0; row < 4; ++row)
                    {
                        float *v = m + row * 4, p[3];
                        for (int i = 0; i < 3; ++i) p[i] = v[i] - (row == 3 ? centre[i] : 0);
                        const float d = (x * p[0] + y * p[1] + z * p[2]) * (1 - c);
                        const float q[3] = {p[0] * c + (y * p[2] - z * p[1]) * s + x * d, p[1] * c + (z * p[0] - x * p[2]) * s + y * d,
                                            p[2] * c + (x * p[1] - y * p[0]) * s + z * d};
                        for (int i = 0; i < 3; ++i) v[i] = q[i] + (row == 3 ? centre[i] : 0);
                    }
                };
                turn(0, 1, 0, yaw);
                const float l = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
                if (l > 0.5f && l < 2) turn(m[0] / l, m[1] / l, m[2] / l, pitch);
                std::memcpy(ram + view + 0x2c0, m, 64);
            }
        }
        // +478 is the game's own horizontal scale (+480 its inverse, used for culling): a smaller one shows more of the sides.
        if (ctx->pc == 0x154750 && view >= 0x100000 && view < 0x1fff000)
        {
            static float given = 1;
            float scale; std::memcpy(&scale, ram + view + 0x478, 4);
            if (scale == 1 || scale == given)
            {
                const float inverse = word(ram, 0x1f28fc) ? rr_touch::hud.load() : word(ram, 0x1f21d0) <= 1 ? rr_touch::wide.load() : 1.0f;
                scale = given = 1 / inverse;
                std::memcpy(ram + view + 0x478, &scale, 4); std::memcpy(ram + view + 0x480, &inverse, 4);
            }
        }
        cameraDerive(ram, ctx, runtime);
    }
    // Drawing functions the graphics settings leave out, all called by the frame function 166480:
    // 1BA530 darkens the picture under the cars' silhouettes, 1CF7D0 skid marks, 134890 loose particles, 162290/1BF100/1B6C70 lamp and
    // flame sprites, 1BD2E0/1BD270 the sun's glare, 15D200 blends the last picture over this one (speed, boost).
    struct Skip { uint32_t at; rr_gfx::Id setting; PS2Runtime::RecompiledFunction own; };
    Skip skips[] = {{0x1ba530, rr_gfx::gShadow}, {0x1cf7d0, rr_gfx::gSkid}, {0x134890, rr_gfx::gDust}, {0x162290, rr_gfx::gGlow}, {0x1bf100, rr_gfx::gGlow},
        {0x1b6c70, rr_gfx::gGlow}, {0x1bd2e0, rr_gfx::gSun}, {0x1bd270, rr_gfx::gSun}, {0x15d200, rr_gfx::gBlur}};
    template <int I> void onSkip(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == skips[I].at && !rr_gfx::get(skips[I].setting)) { ctx->pc = getRegU32(ctx, 31); return; }
        skips[I].own(ram, ctx, runtime);
    }
    // The game lowers its own detail when a frame takes too long: 1F08CC (0 none .. 1 most) and 1F4B1C (load, 50 = easy).
    PS2Runtime::RecompiledFunction frame;
    void onFrame(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // The map box (1EDC04) is kept placed on every frame, menus too: a stunt challenge takes its map's place from the box
        // before the first camera update below writes it (seen on the phone: the map stayed at the 4:3 default, low left).
        if (ctx->pc == 0x166480)
        {
            if (const float wide = rr_touch::hud; wide > 1.01f) placeMap(ram, wide);
            else { const float box[4] = {0.05f, 0.62f, 0.25f, 0.25f}; std::memcpy(ram + 0x1edc04, box, 16); }
        }
        // Debug (PS2_STUNT_WORDS=1 in rumble.cfg): the words after a stunt, shown in turn every 2.5 s without a stunt. 1AFC70 draws
        // them from the player's pad (car +158): +1C the time shown, +24 the grade (-1 to 3), +26 which of four, +20 the points;
        // the words come from the table at 1ECF40 (grade + 1) * 16 + which * 4.
        if (static const bool words = [] { const char *v = std::getenv("PS2_STUNT_WORDS"); return v && *v == '1'; }(); words && ctx->pc == 0x166480)
            if (const uint32_t car = word(ram, 0x1f22a0); car >= 0x100000 && car < 0x1fff000)
                if (const uint32_t pad = word(ram, car + 0x158); pad >= 0x100000 && pad < 0x1fff000)
                {
                    static int frame = 0, n = -1;
                    if (frame++ % 150 == 0)
                    {
                        n = (n + 1) % 20;
                        const int16_t grade = int16_t(n / 4 - 1), which = int16_t(n % 4);
                        std::memcpy(ram + pad + 0x24, &grade, 2); std::memcpy(ram + pad + 0x26, &which, 2);
                        put(ram, pad + 0x20, uint32_t(500 * (n + 1)));
                        const uint32_t text = word(ram, 0x1ecf40 + (grade + 1) * 16 + which * 4);
                        RUNTIME_LOG("[stuntwords] " << n + 1 << "/20 grade " << grade << " which " << which << ": " << (text >= 0x80000 && text < 0x1fff000 ? reinterpret_cast<const char *>(ram + text) : "?") << std::endl);
                    }
                    put(ram, pad + 0x1c, uint32_t((frame % 150) * 20)); // the game's own count, 1200 a second
                }
        if (ctx->pc == 0x166480) // a stunt challenge (the event's +28 is 1, as on the results) draws its map at a fixed 4:3 place
            if (const uint32_t race = word(ram, 0x1f21c0); race >= 0x100000 && race < 0x1fff000) rr_hud::stuntEvent = word(ram, race + 0x28) == 1;
        if (const int detail = rr_gfx::get(rr_gfx::gDetail); ctx->pc == 0x166480 && detail != 2)
        {
            const float less = detail == 0 ? 1.0f : detail == 1 ? 0.4f : 0.0f;
            std::memcpy(ram + 0x1f08cc, &less, 4);
            if (detail == 3) put(ram, 0x1f4b1c, 0x32);
        }
        // Test: PS2_RUMBLE_DEV_FINISH=seconds after GO completes the player's last lap (+F2, the race's count at +C of its settings).
        static const int finish = [] { const char *v = std::getenv("PS2_RUMBLE_DEV_FINISH"); return v ? std::atoi(v) : 0; }();
        if (const uint32_t car = word(ram, 0x1f22a0), race = word(ram, 0x1f21c0), clock = word(ram, 0x1f22b8); finish && ctx->pc == 0x166480 && ram[0x1f21e4] == 4
            && clock > 3600u + finish * 1200u && clock < 1u << 30 && car >= 0x100000 && car < 0x1fff000 && race >= 0x100000 && race < 0x1fff000 && !word(ram, car + 0x10c))
        {
            const int16_t laps = int16_t(word(ram, race + 0xc)); std::memcpy(ram + car + 0xf2, &laps, 2);
        }
        frame(ram, ctx, runtime);
    }
    PS2Runtime::RecompiledFunction pauseBox; // 1B3210 draws the race's pause menu; ours is drawn by the window
    void onPauseBox(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static const bool ours = [] { const char *v = std::getenv("PS2_TOUCH"); return !(v && *v == '0'); }();
        if (ctx->pc == 0x1b3210 && ours) { ctx->pc = getRegU32(ctx, 31); return; }
        pauseBox(ram, ctx, runtime);
    }
    // 183C10 runs the front end once a frame; 19D4D0(width, height, text) shows a row's help; 1B2FA0 the race results (1F2131 row, 1F2130 answer).
#include "rumble_save.inl"
    PS2Runtime::RecompiledFunction frontCycle, rowHelp, results, padHints; // 1A27A0: the line of pad buttons
    void onFrontCycle(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == 0x183c10) { rr_touch::menu.frontTime = rr_touch::now(); save::tick(ram, ctx, runtime);
            if (const uint32_t fe = word(ram, 0x1f28fc); rr_touch::fresh(rr_touch::busy) && fe >= 0x100000 && fe < 0x1fff000) put(ram, fe + 0x18, 0); // its idle clock
        }
        frontCycle(ram, ctx, runtime);
    }
    void onPadHints(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == 0x1a27a0 && rr_touch::front) { ctx->pc = getRegU32(ctx, 31); return; }
        padHints(ram, ctx, runtime);
    }
    void onRowHelp(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == 0x19d4d0) { rr_touch::menu.helpText = getRegU32(ctx, 6); rr_touch::menu.helpTime = rr_touch::now(); }
        rowHelp(ram, ctx, runtime);
    }
    void onResults(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t car = word(ram, 0x1f22a0);
        if (ctx->pc == 0x1b2fa0 && car >= 0x100000 && car < 0x1fff000)
        {
            rr_touch::menu.resultTime = rr_touch::now();
            if (const uint32_t r = takeRequest(5))
            {
                const uint32_t pad = checked(word(ram, car + 0x158), 0x20);
                ram[0x1f2131] = uint8_t(r >> 16 & 3); ram[0x1f2130] = 2;
                put(ram, pad + 0xc, 0x40); put(ram, pad + 0x10, 0);
            }
        }
        results(ram, ctx, runtime);
    }
    void applyTouch(PS2Runtime &runtime)
    {
#if defined(__ANDROID__)
        const auto hook = [&](uint32_t at, PS2Runtime::RecompiledFunction &original, PS2Runtime::RecompiledFunction mine) {
            if (!runtime.hasFunction(at) || runtime.lookupFunction(at) == mine) return;
            original = runtime.lookupFunction(at); runtime.replaceFunction(at, mine);
        };
        hook(0x12b3a0, lang::Draw::own, lang::Draw::run); hook(0x12b890, lang::Width::own, lang::Width::run); hook(0x12b8b0, lang::Lines::own, lang::Lines::run);
        hook(0x129ee0, lang::Pictures::own, lang::Pictures::run); hook(0x1a75a0, lang::fetch, lang::onFetch); hook(0x1676c0, lang::card, lang::onCard);
        hook(0x167c20, cardScreen, onCardScreen);
        hook(0x183c10, frontCycle, onFrontCycle); hook(0x19d4d0, rowHelp, onRowHelp); hook(0x1b2fa0, results, onResults); hook(0x1a27a0, padHints, onPadHints);
        hook(0x19f880, touchList, onTouchList); hook(0x19be70, touchValue, onTouchValue);
        hook(0x15c1e0, cameraUpdate, onCameraUpdate); hook(0x154750, cameraDerive, onCameraDerive);
        hook(0x1bb8f0, sunGlare, onSunGlare); hook(0x17f500, powerUp, onPowerUp); hook(0x173f60, drive, onDrive);
        hook(0x166480, frame, onFrame); hook(0x1b3210, pauseBox, onPauseBox);
        [&]<int... I>(std::integer_sequence<int, I...>) { (hook(skips[I].at, skips[I].own, onSkip<I>), ...); }(std::make_integer_sequence<int, int(std::size(skips))>{});
        hook(0x1a2240, touchPopup, onTouchPopup); hook(0x1b3cd0, touchPause, onTouchPause);
#else
        (void)runtime;
#endif
    }
