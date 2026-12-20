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
            if (uint32_t r = takeRequest(1))
            {
                const uint8_t row = r >> 16 & 255;
                if (row < count)
                {
                    if (ram[fe + 8] != row)
                    {
                        ram[fe + 8] = row; ram[fe + 0xd0] = 0; ram[fe + 0xd1] = 0xf0; ram[fe + 0xd2] = 1; // as the game does on up/down
                        // A left/right press waits for the next list call: in the same call the game still turned the row that was
                        // chosen before (tap the cars arrow, then the laps arrow: the cars went up too; the owner, 2026-12-10).
                        if (r & 0xa000) { uint32_t none = 0; rr_touch::menu.request.compare_exchange_strong(none, r); r &= ~0xa000u; }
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
                { const EeScheduler::Whole whole(runtime->eeScheduler()); sunGlare(ram, ctx, runtime); }
                std::memcpy(ram + sun + 0x10, c, 12);
                return;
            }
        }
        sunGlare(ram, ctx, runtime);
    }
    // 164D80 turns the time since the last frame into the step gp+BC4 (1200 a second: COP0 Count / 245760) and keeps it to
    // 10..40. Count is the guest's clock: the scheduler credits each frame its vsyncs and never repays a host that falls
    // behind, so a phone drawing 20 frames a second races at 2/3 speed (30 FPS mode: 40 a frame; 60 FPS mode: 20).
    // While racing, a step shorter than the real time since the last frame (host clock) gets the real time, up to 60
    // (1/20 s); gaps over 0.25 s (loading, pause) are left alone. 173D30 has no other caller and runs right after the
    // clamp, before the replay records (12 bits a step) or plays one back. PS2_STEP_CAP=40 gives the original back.
    PS2Runtime::RecompiledFunction stepStart;
    // PS2_FIXED_STEP=1 (for online races, docs/ONLINE_PLAN.md A1; off by default): the race only ever moves in steps of 20 (1/60 s),
    // each with its own clock, whatever the phone draws: a picture holds none, one or more of them and what is left over waits for
    // the next picture. A picture without a step (over 60 FPS) draws the race as it stands.
    struct Fixed { double left = 0; std::array<uint32_t, 2> held{}; bool none = false, on = false, sweeps = false; } fixedStep;
    uint32_t padAt(uint8_t *ram, uint32_t player) // the pad record of a player's racer (racer+158), 0: none
    {
        const uint32_t car = player < word(ram, 0x1f21d0) && player < 2 ? word(ram, 0x1f22a0 + player * 4) & 0x1ffffff : 0;
        const uint32_t p = car >= 0x100000 && car < 0x1fff000 ? word(ram, car + 0x158) & 0x1ffffff : 0;
        return p >= 0x100000 && p < 0x1fff000 ? p : 0;
    }
    bool netRacing(uint8_t *ram); // rumble_net.inl: a race with others is on
    int netFrame(uint8_t *ram); // rumble_net.inl: two games race on one clock (-1: no net)
    void fixStep(uint8_t *ram) // the step of this picture to a whole number of 20s
    {
        auto &s = fixedStep;
        s.left = word(ram, 0x1f22b8) < 20 ? 20 : s.left + word(ram, 0x1f22b4); // a race begins with one step: nothing can be drawn before it
        double n = std::clamp(std::floor((s.left + 7) / 20), 0.0, 6.0); // 7: uneven pictures around 60 a second keep one step each
        s.left = std::min(s.left - n * 20, 60.0);
        if (const int k = netFrame(ram); k >= 0) { n = k; s.left = 0; } // online: the shared clock says
        s.none = n == 0;
        put(ram, 0x1f22b4, uint32_t(n) * 20);
        for (uint32_t i = 0; i < 2; ++i) if (const uint32_t p = padAt(ram, i)) s.held[i] = word(ram, p + 0x14); // the buttons of the last step
    }
    // The pause menu of a race with others (2026-12-19): nobody else stands still, so ours does not either. 1F2145 (the pad that paused, -1:
    // none) is what stops the clock (164D80) and the race (166110): it reads -1 from 173D30, which 164D80 calls before it looks, until 166480
    // draws; the menu and the rest of the frame see the pause as ever. The player's pad is let go for the steps: it works the menu.
    // 165C80 puts the clock and the step back (1F22B0, 1F22AC) as the menu closes: they are kept at the present ones.
    struct OnlinePause { int by = -1; uint32_t pad = 0, at = 0; std::array<uint8_t, 0x14> was{}; } onlinePause;
    void pauseHide(uint8_t *ram)
    {
        static const bool on = [] { const char *v = std::getenv("PS2_ONLINE_PAUSE"); return !(v && *v == '0'); }();
        auto &p = onlinePause; const bool open = on && int8_t(ram[0x1f2145]) >= 0 && ram[0x1f21e4] == 4 && netRacing(ram);
        if (open != rr_touch::pausedOnline.load())
        {
            rr_touch::pausedOnline = open; if (open) p.at = word(ram, 0x1f22b8);
            std::fprintf(stderr, "[net] clock %u: the pause menu %s (%u)%c", word(ram, 0x1f22b8), open ? "open, the race goes on" : "closed", p.at, 10);
        }
        if (open) { p.by = int8_t(ram[0x1f2145]); ram[0x1f2145] = 0xff; }
    }
    void pausePad(uint8_t *ram) // before the steps
    {
        auto &p = onlinePause; if (p.by < 0 || p.pad) return;
        p.pad = padAt(ram, 0); if (!p.pad) return;
        std::memcpy(p.was.data(), ram + p.pad, p.was.size()); std::memset(ram + p.pad + 4, 128, 4); put(ram, p.pad + 0xc, 0); put(ram, p.pad + 0x10, 0);
    }
    void pauseShow(uint8_t *ram) // before the drawing
    {
        auto &p = onlinePause; if (p.by < 0) return;
        if (p.pad) { std::memcpy(ram + p.pad + 4, p.was.data() + 4, 4); std::memcpy(ram + p.pad + 0xc, p.was.data() + 0xc, 8); }
        ram[0x1f2145] = uint8_t(p.by); p.by = -1; p.pad = 0; put(ram, 0x1f22b0, word(ram, 0x1f22b8)); put(ram, 0x1f22ac, word(ram, 0x1f22b4));
        const uint32_t car = word(ram, 0x1f22a0) & 0x1ffffff; // our race is over: the menu goes, the results come
        if (ram[0x1f21e4] != 4 || (car >= 0x100000 && car < 0x1fff000 && word(ram, car + 0x10c))) ram[0x1f2144] = 0xff;
    }
    void onStepStart(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == 0x173d30) pauseHide(ram);
        static const uint32_t cap = [] { const char *v = std::getenv("PS2_STEP_CAP"); const int n = v ? std::atoi(v) : 60; return uint32_t(std::clamp(n, 40, 120)); }();
#if !defined(__ANDROID__)
        // PS2_TEST_RACING=1 (PC tests): the mark only the phone's window sets, so PS2_TEST_VSYNC and the real time below count here too.
        if (static const bool mark = std::getenv("PS2_TEST_RACING") != nullptr; mark) rr_hud::racing = ram[0x1f21e4] == 4;
#endif
        static auto last = std::chrono::steady_clock::now();
        const auto now = std::chrono::steady_clock::now(); const double real = std::chrono::duration<double>(now - last).count(); last = now;
        static double owed = 0; // real time not yet given to the race, in 1/1200 s; jitter both ways evens out
        if (const uint32_t guest = word(ram, 0x1f22b4); ctx->pc == 0x173d30 && cap > 40 && rr_hud::racing && real < 0.25 && guest >= 10 && guest <= cap)
        {
            owed = std::clamp(owed + real * 1200 - guest, -40.0, 120.0);
            if (const uint32_t more = uint32_t(std::min(owed, double(cap - guest))); owed > 4 && more) { put(ram, 0x1f22b4, guest + more); owed -= more; }
            else if (fixedSteps() && owed < -4) { const uint32_t less = std::min(uint32_t(-owed), guest); put(ram, 0x1f22b4, guest - less); owed += less; } // 45 FPS: 26.7 comes as 27
        }
        else owed = 0;
        // Tests only. PS2_TEST_STEP=n: every frame steps n (1200 a second), so PC and phone run the same steps.
        // PS2_TEST_DUMP=file: each racing frame appends clock, step | racers << 16, guest Count, vsync 0x2000 bytes of racer 0 (1F2280) and 0x2000 of its car (racer+A8), 1200 frames.
        if (ctx->pc == 0x173d30)
        {
            if (static const int fixed = [] { const char *v = std::getenv("PS2_TEST_STEP"); return v ? std::atoi(v) : 0; }(); fixed > 0) put(ram, 0x1f22b4, uint32_t(fixed));
            // PS2_TEST_STEPS=n: every race frame another step, 14 to n, as on a slow phone (a replay plays what was recorded).
            if (static const uint32_t most = [] { const char *v = std::getenv("PS2_TEST_STEPS"); return v ? uint32_t(std::atoi(v)) : 0u; }(); most > 14 && !replaying(ram)) { static uint32_t r = 99; r = r * 1103515245u + 12345u; put(ram, 0x1f22b4, 14 + (r >> 16) % (most - 13)); }
            static std::FILE *dump = [] { const char *v = std::getenv("PS2_TEST_DUMP"); return v ? std::fopen(v, "wb") : nullptr; }();
            static int dumped = 0;
            if (static bool gridShown = false; !gridShown && (dump || std::getenv("PS2_TEST_STEP")) && word(ram, 0x1f2270))
            {
                gridShown = true; // the race grid, 8 bytes a slot from 1F2170: +1 controller (0 player), +2 driver, +3 level, +6 car model
                std::fprintf(stderr, "[grid] %.24s:", reinterpret_cast<const char *>(ram + 0x228724)); std::fprintf(stderr, " b0 %d b1 %d 873c %g tab", ram[0x2288b0], ram[0x2288b1], double(*reinterpret_cast<const float *>(ram + 0x22873c))); for (uint32_t i = 0; i < 12; ++i) std::fprintf(stderr, " %g", double(reinterpret_cast<const float *>(ram + 0x1e84d0)[i])); std::fprintf(stderr, " |"); for (uint32_t i = 0; i < 64; ++i) std::fprintf(stderr, i % 8 ? "%02x" : " %02x", ram[0x1f2170 + i]); std::fprintf(stderr, "%c", 10);
            }
            // PS2_TEST_STEP: each racer's finish (racer+10C, ticks of 1/1200 s) once it is there, for difficulty tests.
            if (static uint32_t finished = 0; std::getenv("PS2_TEST_STEP") && word(ram, 0x1f22b8) > 0)
            {
                if (word(ram, 0x1f22b8) < 3600) finished = 0; // a new race
                for (uint32_t i = 0; i < word(ram, 0x1f2270) && i < 8; ++i)
                    if (const uint32_t r = word(ram, 0x1f2280 + i * 4) & 0x1ffffff; r && !(finished >> i & 1) && word(ram, r + 0x10c))
                    {
                        finished |= 1u << i;
                        const uint32_t g = ram[r + 0x137] < 8 ? ram[r + 0x137] : i; // the grid's slot (the list changes its order in the race: its index is not the slot)
                        std::fprintf(stderr, "[finish] racer %u (%s, driver %d) time %.2f s, clock %.2f s, difficulty %d laps %d%c", i, ram[0x1f2170 + g * 8 + 1] ? "AI" : "player",
                            ram[0x1f2170 + g * 8 + 2], word(ram, r + 0x10c) / 1200.0, word(ram, 0x1f22b8) / 1200.0, ram[0x228875], ram[0x228892], 10);
                    }
            }
            if (static bool told = false; !told && std::getenv("PS2_TEST_STEP") && word(ram, 0x1f22b8) >= 48000) // 40 s: each racer's AI byte (car+3B) and place
            {
                told = true; std::fprintf(stderr, "[ai] 873c %g:", double(*reinterpret_cast<const float *>(ram + 0x22873c)));
                for (uint32_t i = 0; i < word(ram, 0x1f2270) && i < 8; ++i)
                {
                    const uint32_t r = word(ram, 0x1f2280 + i * 4) & 0x1ffffff, car = r ? word(ram, r + 0xa8) & 0x1ffffff : 0;
                    const float *pos = reinterpret_cast<const float *>(ram + r + 0x40);
                    std::fprintf(stderr, " [%u b%d %.0f,%.0f,%.0f]", i, car ? ram[car + 0x3b] : -1, double(pos[0]), double(pos[1]), double(pos[2]));
                }
                std::fprintf(stderr, "%c", 10);
            }
            // PS2_TEST_ORIENT=file (tests): each racing frame, clock, step and the player car's matrix (3x3 at *1F1CA8) and place, as text.
            if (static std::FILE *orient = [] { const char *v = std::getenv("PS2_TEST_ORIENT"); return v ? std::fopen(v, "w") : nullptr; }(); orient && word(ram, 0x1f22b8))
                if (const uint32_t o = word(ram, 0x1f1ca8); o >= 0x100000 && o < 0x1fff000)
                {
                    const float *m = reinterpret_cast<const float *>(ram + o);
                    std::fprintf(orient, "%u %u %g %g %g %g %g %g %g %g %g %g %g %g\n", word(ram, 0x1f22b8), word(ram, 0x1f22b4), m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10], m[12], m[13], m[14]);
                }
            if (const uint32_t racer = word(ram, 0x1f2280); dump && racer && dumped < 1200)
            {
                static uint32_t frames = 0; ++frames;
                const uint32_t head[4] = {word(ram, 0x1f22b8), word(ram, 0x1f22b4) | word(ram, 0x1f2270) << 16, word(ram, 0x1f2098), runtime->eeScheduler().currentVSyncTick() > 0 ? uint32_t(runtime->eeScheduler().currentVSyncTick()) : 0};
                std::fwrite(head, 4, 4, dump); std::fwrite(ram + (racer & 0x1ffffff), 1, 0x2000, dump);
                const uint32_t car = word(ram, racer + 0xa8) & 0x1ffffff; std::fwrite(ram + (car && car < 0x1ffe000 ? car : 0), 1, 0x2000, dump); // the car object (145050 builds it)
                if (++dumped == 1200) std::fclose(dump);
            }
        }
        if (ctx->pc == 0x173d30 && fixedSteps() && !replaying(ram)) fixStep(ram); // a replay has its steps from the recording
        // PS2_TEST_FRAME_MS=n (rumble.cfg, tests only): sleep n ms a frame, so a fast phone runs as a slow one.
        if (static const int slow = [] { const char *v = std::getenv("PS2_TEST_FRAME_MS"); return v ? std::atoi(v) : 0; }(); slow > 0 && !(std::getenv("PS2_TEST_REPLAY") && replaying(ram))) // (the replay test: a slow race, a fast replay)
            std::this_thread::sleep_for(std::chrono::milliseconds(slow));
        if (rr_hud::racing) { ++rr_touch::raceFrames; rr_touch::raceSteps += int(word(ram, 0x1f22b4)); }
        // PS2_TEST_FPSLOG=1 (tests only): each second of a race, race frames, mean step and the longest real gap between frames.
        if (static const bool fpsLog = std::getenv("PS2_TEST_FPSLOG") != nullptr; fpsLog && rr_hud::racing)
        {
            static auto since = now; static int frames = 0, steps = 0; static double longest = 0;
            ++frames; steps += int(word(ram, 0x1f22b4)); longest = std::max(longest, real);
            if (const double span = std::chrono::duration<double>(now - since).count(); span >= 1)
            {
                std::fprintf(stderr, "[fps] clock %.1f frames %.0f step %d longest %.0f ms%c", word(ram, 0x1f22b8) / 1200.0, frames / span, steps / std::max(frames, 1), longest * 1000, 10);
                since = now; frames = 0; steps = 0; longest = 0;
            }
        }
        stepStart(ram, ctx, runtime);
        if (rr_lag::on()) graphics_thread::orderedGs([m = rr_lag::step()] { rr_lag::drawing = m; }); // 173D30 reads the pad
    }
    // 1670A0 runs a race frame as 164D80 (the step gp+BC4), 166110 (the race: cars, AI, clock; no drawing) and 166480
    // (drawing). At a 1/30 s step some cars rock on the grid and Thor (driver 31) can tumble before the start, worst with
    // Stinger right in front of it (tested on the PC with a phone's grid, PS2_TEST_GRID); at 1/60 s it settles. So until
    // the race clock 1F22B8 (1200 a second, from 0 at the countdown) passes PS2_COUNTDOWN_SPLIT (default 6000: the countdown
    // and about 1.5 s after GO), a step over 20 runs 166110 twice with half steps: same real time, no slow motion. The
    // rule reads only the clock and the step, so a replay plays it the same way. PS2_COUNTDOWN_SPLIT=0 turns it off.
    // The whole race too (report #114, video of a car "twitching" in the air): a step over 20 is cut into pieces of at most 20.
    // Measured on the PC (PS2_TEST_STEP, the player car's matrix at *1F1CA8 every frame, Flip Out, Thor with the dev AI): the
    // share of frames whose turn reverses the one before was 0.1% at a step of 20, 1.4% at 30, 13% at 40 (the game's own
    // limit, 4 degrees) and 60-64% at 50-60 (16-20 degrees), the steps a phone drawing 20-30 frames gets from onStepStart.
    // The car's physics (143150) keeps one call to 1/60 s while the rest moves the whole step. PS2_RACE_SPLIT=0: only the countdown.
    PS2Runtime::RecompiledFunction raceUpdate;
    bool raceSplitting = false; // guest thread only
    // PS2_TEST_REPLAY=seconds (a test, PC): the race ends after that long; "Show Replay" in the results then plays it, and every race frame
    // of both goes to replay.txt (replay?, clock, step, then every car's place), to see where the replay leaves the race (#356).
    void replayTest(uint8_t *ram)
    {
        static const int after = [] { const char *v = std::getenv("PS2_TEST_REPLAY"); return v ? std::atoi(v) : 0; }();
        const uint32_t race = word(ram, 0x1f21c0), car = word(ram, 0x1f22a0), clock = word(ram, 0x1f22b8);
        if (!after || race < 0x100000 || race >= 0x1fff000 || car < 0x100000 || car >= 0x1fff000) return;
#if defined(__ANDROID__)
        static std::FILE *f = std::fopen(rr_path::file("replay.txt").c_str(), "w");
#else
        static std::FILE *f = std::fopen("replay.txt", "w");
#endif
        if (!f) return;
        const uint32_t replay = word(ram, race + 0x2c);
        // The recording (1F4D30): pad entries of 6 bytes from +10 (cursor +18), step entries of 3 from +20 (cursor +24), +2: over.
        if (const uint32_t r = word(ram, 0x1f4d30) & 0x1ffffff; r >= 0x100000 && r < 0x1f00000)
        {
#if !defined(__ANDROID__)
            if (static bool set = false; !set && replay) // PS2_TEST_REPLAY_WATCH: (hex address): who writes there while a replay plays
                if (const char *v = std::getenv("PS2_TEST_REPLAY_WATCH")) { set = true; rumbleWatch(ram, uint32_t(std::strtoul(v, nullptr, 16))); }
#endif
            static uint32_t n = 0, over = 0; const uint32_t at = word(ram, r + 0x18) & 0x1ffffff, st = word(ram, r + 0x24) & 0x1ffffff;
            if (++n % 600 == 0 || ram[r + 2] != over)
            {
                over = ram[r + 2]; std::fprintf(stderr, "[rec] %s clock %u: at %x, pad entry %d, step entry %d, over %u, left %d; pad", replay ? "replay" : "race", clock, r, int(at - word(ram, r + 0x10)) / 6, int(st - word(ram, r + 0x20)) / 3, over, int(word(ram, 0x1f21dc)));
                for (uint32_t i = 0; i < 18; ++i) std::fprintf(stderr, " %02x", ram[at + i]); std::fprintf(stderr, "; step"); for (uint32_t i = 0; i < 6; ++i) std::fprintf(stderr, " %02x", ram[st + i]); std::fputc(10, stderr);
            }
        }
        std::fprintf(f, "%u %u %u", replay, clock, word(ram, 0x1f22b4));
        for (uint32_t i = 0; i < word(ram, 0x1f2270) && i < 8; ++i)
            if (const uint32_t r = word(ram, 0x1f2280 + i * 4) & 0x1ffffff) { const float *p = reinterpret_cast<const float *>(ram + r + 0x40); std::fprintf(f, " %.9g %.9g %.9g", double(p[0]), double(p[1]), double(p[2])); }
        const uint32_t pad = checked(word(ram, car + 0x158), 0x20); std::fprintf(f, " pad"); for (uint32_t i = 0; i < 0x20; i += 4) std::fprintf(f, " %08x", word(ram, pad + i));
        std::fprintf(f, "\n"); std::fflush(f);
        if (!replay && word(ram, car + 0x10c)) rr_touch::testRaceOver = true;
        if (!replay && clock > 3600u + after * 1200u && clock < 1u << 30 && !word(ram, car + 0x10c)) { const int16_t laps = int16_t(word(ram, race + 0xc)); std::memcpy(ram + car + 0xf2, &laps, 2); }
    }
    // Tests of the fixed step. PS2_TEST_STEPPAD=seed: the player's pad is made from the number of the step alone, so races at other frame
    // rates get the same buttons in the same steps. PS2_TEST_STEPLOG=file: before each step its clock and, of every car, place and speed to the last bit.
    std::string diceTaken; // for the log, see onDiceLogic
    void stepTest(uint8_t *ram, uint32_t clock)
    {
        static const uint32_t seed = [] { const char *v = std::getenv("PS2_TEST_STEPPAD"); return v ? uint32_t(std::atoi(v)) : 0u; }();
        if (const uint32_t p = seed && !replaying(ram) ? padAt(ram, 0) : 0)
        {
            const uint32_t n = clock / 20; const double t = n / 60.0 + seed;
            const uint32_t slot = 0x1f2800 + ram[p] * 0x34u, fire = word(ram, slot + 0x1c), gas = word(ram, slot + 0xc); // 173F60: +C gas; +1C the first power-up
            const auto at = [&](uint32_t k) { return k > 240 ? gas | (k % 90 < 8 ? fire : 0) : 0u; };
            ram[p + 4] = uint8_t(128 + 70 * std::sin(t * 0.9) + 45 * std::sin(t * 2.3 + 1)); ram[p + 5] = 0x40; ram[p + 6] = 0x80; ram[p + 7] = 0x40; ram[p + 3] = 1;
            put(ram, p + 0xc, at(n)); put(ram, p + 0x10, at(n ? n - 1 : 0));
        }
        // PS2_TEST_STEPRAM=clock[,clock]: the whole RAM before those steps, in steplog.clock.bin
        if (static const char *at = std::getenv("PS2_TEST_STEPRAM"), *to = std::getenv("PS2_TEST_STEPLOG"); at && to && !replaying(ram))
            for (const char *c = at; *c;) { char *e; const uint32_t v = uint32_t(std::strtoul(c, &e, 10)); if (e == c) break; c = *e == ',' ? e + 1 : e;
                if (v == clock) if (std::FILE *o = std::fopen((std::string(to) + "." + std::to_string(v) + ".bin").c_str(), "wb")) { std::fwrite(ram, 1, 0x2000000, o); std::fclose(o); } }
        static std::FILE *f = [] { const char *v = std::getenv("PS2_TEST_STEPLOG"); return v ? std::fopen(v, "w") : nullptr; }();
        if (!f) return;
        std::fprintf(f, "%u %u", replaying(ram) ? 1u : 0u, clock);
        for (uint32_t i = 0; i < word(ram, 0x1f2270) && i < 8; ++i)
        {
            const uint32_t r = word(ram, 0x1f2280 + i * 4) & 0x1ffffff, v = r ? word(ram, r + 0xec) & 0x1ffffff : 0, b = v >= 0x100000 && v < 0x1fff000 ? word(ram, v + 0xc) & 0x1ffffff : 0;
            if (b < 0x100000 || b >= 0x1fff000) { std::fprintf(f, " -"); continue; }
            for (uint32_t o : {0xd0u, 0xd4u, 0xd8u, 0x60u, 0x64u, 0x68u}) std::fprintf(f, " %08x", word(ram, b + o));
        }
        if (!diceTaken.empty()) { std::fprintf(f, " |%s", diceTaken.c_str()); diceTaken.clear(); }
        std::fprintf(f, "\n"); if (clock % 1200 == 0) std::fflush(f);
    }
    // The game has two sets of random numbers. 127E70 (place 1F01F0, table 1F0200) is the race's, which a replay begins as the race
    // did, but 1272E0 and 127550, run by 124A00 at the start of every picture, now and then take from it: the steps keep their own.
    // 127ED0 (1F0194, 1F01A0) is for what is seen and heard: wheel dust (13F580) takes from it only for cars in the picture. But the AI
    // (178C90, 175F20, 177140, 179E50) and the power-ups (17F790, 17FDB0) take from it too, so those have a set of their own, begun
    // from the race's. Before this the number of pictures changed the race (Car Go, PC: 30 and 120 a second left 60 at 13.2 s).
    using Dice = std::array<uint32_t, 21>; // the place, then the table
    Dice raceDice{}, mindDice{}, pictureDice{};
    static constexpr uint32_t kLogicDice = 0x1f01f0, kEffectDice = 0x1f0194;
    static constexpr uint32_t diceWord(uint32_t of, uint32_t i) { return i ? (of == kLogicDice ? 0x1f01fcu : 0x1f019cu) + i * 4 : of; }
    Dice diceAt(uint8_t *ram, uint32_t of) { Dice d; for (uint32_t i = 0; i < 21; ++i) d[i] = word(ram, diceWord(of, i)); return d; }
    void putDice(uint8_t *ram, uint32_t of, const Dice &d) { for (uint32_t i = 0; i < 21; ++i) put(ram, diceWord(of, i), d[i]); }
    void firstDice(uint8_t *ram) { raceDice = mindDice = diceAt(ram, kLogicDice); for (uint32_t i = 1; i < 21; ++i) mindDice[i] ^= 0x9e3779b8u; }
    // PS2_TEST_STEPDICE=1: the step log also has who (return address) took a number in the step before, in order (l: the race's, e: the AI's).
    PS2Runtime::RecompiledFunction diceLogic, diceEffect, sweepDead;
    std::array<uint32_t, 2> diceDraws{}; // how many numbers were taken: the race's (127E70), the AI's (127ED0 by the AI); the puppet counts them
    void diceTold(char kind, uint32_t by) { static const bool told = std::getenv("PS2_TEST_STEPDICE") != nullptr; if (!told) return; char s[16]; std::snprintf(s, sizeof s, " %c%x", kind, by); diceTaken += s; }
    void onDiceLogic(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime) { if (fixedStep.on && ctx->pc == 0x127e70) { diceTold('l', getRegU32(ctx, 31)); ++diceDraws[0]; } diceLogic(ram, ctx, runtime); }
    void onDiceEffect(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t by = getRegU32(ctx, 31);
        if (!fixedStep.on || ctx->pc != 0x127ed0 || by < 0x174000 || by >= 0x181000) { diceEffect(ram, ctx, runtime); return; }
        diceTold('e', by); ++diceDraws[1];
        const Dice seen = diceAt(ram, kEffectDice); putDice(ram, kEffectDice, mindDice);
        diceEffect(ram, ctx, runtime);
        mindDice = diceAt(ram, kEffectDice); putDice(ram, kEffectDice, seen);
    }
    // 16C2C0 gives dead objects back at the end of a picture, on the second one after their end, and only then counts them as gone
    // (127720), which starts the clock of the next (1279B0) and sets its place in the list. So with steps it belongs to the step.
    void onSweepDead(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t by = getRegU32(ctx, 31);
        if (fixedStep.sweeps && ctx->pc == 0x16c2c0 && by > 0x166480 && by < 0x166d00) { ctx->pc = by; return; }
        sweepDead(ram, ctx, runtime);
    }
    // PS2_TEST_STEPCOST=1 (docs/ONLINE_PLAN.md A2): what one step costs, from its start to the start of the next, in ms: time passed and, for
    // this thread alone, time on the processor. Every 10 s of race a line, and one for the whole race so far. Also the time from picture to picture.
    struct Cost
    {
        std::vector<float> wall, cpu, all, allCpu, frame; std::chrono::steady_clock::time_point at{}, picture{}; double cpuAt = 0; bool open = false;
        static double cpuNow()
        {
#if defined(_WIN32)
            return 0; // GetThreadTimes only counts in 15.6 ms
#else
            timespec t{}; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return double(t.tv_sec) * 1000 + double(t.tv_nsec) / 1e6;
#endif
        }
        static bool on() { static const bool v = std::getenv("PS2_TEST_STEPCOST") != nullptr; return v; }
        static std::string line(std::vector<float> v)
        {
            if (v.empty()) return "-";
            std::sort(v.begin(), v.end()); double s = 0; for (float x : v) s += x;
            const auto q = [&](double p) { return double(v[std::min(v.size() - 1, size_t(p * double(v.size())))]); };
            char b[120]; std::snprintf(b, sizeof b, "mean %.2f median %.2f 95%% %.2f 99%% %.2f worst %.2f", s / double(v.size()), q(.5), q(.95), q(.99), double(v.back())); return b;
        }
        void start() { if (on()) { at = std::chrono::steady_clock::now(); cpuAt = cpuNow(); open = true; } }
        void end(uint32_t clock)
        {
            if (!open) return;
            open = false; if (clock < 1200) { all.clear(); allCpu.clear(); wall.clear(); cpu.clear(); frame.clear(); return; } // the first second loads
            wall.push_back(std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - at).count()); cpu.push_back(float(cpuNow() - cpuAt));
            all.push_back(wall.back()); allCpu.push_back(cpu.back());
            if (wall.size() < 600) return;
            std::fprintf(stderr, "[cost] %u s: step %s | cpu %s%c", clock / 1200, line(wall).c_str(), line(cpu).c_str(), 10); std::fprintf(stderr, "[cost] picture to picture %s%c", line(frame).c_str(), 10);
            std::fprintf(stderr, "[cost] race so far, %zu steps: %s | cpu %s%c", all.size(), line(all).c_str(), line(allCpu).c_str(), 10);
            wall.clear(); cpu.clear(); frame.clear();
        }
        void drawn() { if (!on()) return; const auto now = std::chrono::steady_clock::now(); if (const float ms = std::chrono::duration<float, std::milli>(now - picture).count(); ms < 1000) frame.push_back(ms); picture = now; }
    } cost;
#include "rumble_state.inl"
    bool onlineArmed = false; // an online race asked for in the menus (armOnline): until the front end runs again after it
    // Online every car and track is open: the unlock records (cars 228742, 36 x 3 classes, tracks +108, cups +124; 228723 the last
    // class; what the code APMSSWDRO sets, rumble_save.inl) are set while picking and for the race's set-up, so both games also
    // set the race up alike (1877D0 takes the egg cars from them), and put back at the race's first step: a save never sees them.
    static uint8_t lockSaved[1 + 124 + 14 * 13]; static bool unlockedNow = false;
    static constexpr uint32_t kLocks = 0x228742, kLockLen = 124 + 14 * 13;
    void onlineUnlock(uint8_t *ram)
    {
        if (unlockedNow) return;
        lockSaved[0] = ram[0x228723]; std::memcpy(lockSaved + 1, ram + kLocks, kLockLen); unlockedNow = true;
        std::memset(ram + kLocks, 1, 108 + 16); for (int i = 0; i < 13; ++i) ram[kLocks + 124 + i * 14] = 1; ram[0x228723] = 1;
        std::fprintf(stderr, "[online] every car and track open for now%c", 10);
    }
    void onlineRelock(uint8_t *ram)
    {
        if (!unlockedNow) return;
        ram[0x228723] = lockSaved[0]; std::memcpy(ram + kLocks, lockSaved + 1, kLockLen); unlockedNow = false;
        std::fprintf(stderr, "[online] the own locks back%c", 10);
    }
#include "rumble_net.inl"
#include "rumble_puppet.inl"
    bool netRacing(uint8_t *ram) { return net.racing(ram); }
    int netFrame(uint8_t *ram) { return net.frame(ram); }
    // The steps of a picture, each a guest call to its end (as the pieces below), with its own clock. A button counts as newly pressed
    // only in the first step. Without a step the race stands still as in the game's own pause of a replay (1F20D0: 166110 then
    // only gets the views ready), and the buttons of the last step stay the last ones, so a press then is not lost.
    // The sound's talk with the other processor is not in the memory that is put back, so it would wait for answers that came already.
    PS2Runtime::RecompiledFunction soundA, soundB;
    void onSoundA(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime) { if (sense.trying && ctx->pc == 0x1ab5f0) { ctx->pc = getRegU32(ctx, 31); return; } soundA(ram, ctx, runtime); }
    void onSoundB(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime) { if (sense.trying && ctx->pc == 0x1ad500) { ctx->pc = getRegU32(ctx, 31); return; } soundB(ram, ctx, runtime); }
    // One try of the test above: six steps, then the memory as it was, and 166110 is entered again for the next. False: nothing (more) to try.
    bool senseTry(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t end = word(ram, 0x1f22b8);
        if (word(ram, 0x1f22b4) != 20 || replaying(ram) || sense.clock == end + 1) return false;
        if (Sense::wanted(end, 1200)) sense.old.assign(ram, ram + 0x2000000);
        if (!Sense::wanted(end, 0) || sense.old.empty()) return false;
        uint8_t *scratch = runtime->memory().getScratchpad();
        if (sense.clock != end) { sense.clock = end; sense.trial = 0; sense.base.assign(ram, ram + 0x2000000); std::memcpy(sense.pad.data(), scratch, 0x4000); sense.find(ram); }
        if (sense.trial >= sense.tries()) { sense.clock = end + 1; if (Sense::log()) std::fflush(Sense::log()); return false; }
        sense.trying = true; if (sense.trial < 3) std::fprintf(stderr, "[sense] %u: try %zu of %zu%c", end, sense.trial, sense.tries(), 10);
        sense.poke(ram, sense.trial); putDice(ram, kLogicDice, raceDice); raceSplitting = fixedStep.on = fixedStep.sweeps = true;
        std::vector<GuestInvocation> calls;
        for (uint32_t s = 0; s < Sense::steps(); ++s)
            for (uint32_t at : {0x16c2c0u, 0x166110u})
            {
                GuestInvocation call{};
                call.kind = GuestInvocationKind::HleCall; call.tag = at; call.context = *ctx; call.context.pc = at;
                SET_GPR_U32(&call.context, 29, (getRegU32(ctx, 29) - 0x100) & ~15u); SET_GPR_U32(&call.context, 31, 0);
                call.onComplete = [ram, scratch, s, at, race = raceDice, mind = mindDice](const R5900Context &, R5900Context &resume) {
                    if (at != 0x166110) return;
                    if (s + 1 < Sense::steps())
                    {
                        put(ram, 0x1f22b8, word(ram, 0x1f22b8) + 20);
                        for (uint32_t k = 0; k < 2; ++k) if (const uint32_t p = padAt(ram, k)) put(ram, p + 0x10, word(ram, p + 0xc));
                        return;
                    }
                    sense.measure(ram); ++sense.trial; sense.trying = false;
                    std::memcpy(ram, sense.base.data(), 0x2000000); std::memcpy(scratch, sense.pad.data(), 0x4000); raceDice = race; mindDice = mind;
                    raceSplitting = fixedStep.on = false; resume.pc = 0x166110;
                };
                calls.push_back(std::move(call));
            }
        ctx->pc = 0x166110;
        runtime->eeScheduler().bindMainContextForSyscall(*ctx, ram);
        runtime->eeScheduler().invokeCurrentSequence(std::move(calls));
    }
    void fixedUpdate(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (static const bool sensing = std::getenv("PS2_TEST_SENSE") != nullptr; sensing && senseTry(ram, ctx, runtime)) return;
        const bool replay = replaying(ram), dealt = replay && smooth.count;
        const uint32_t total = word(ram, 0x1f22b4), end = word(ram, 0x1f22b8), ret = getRegU32(ctx, 31), parts = total / 20, from = dealt ? smooth.first : 0;
        smooth.count = 0; raceSplitting = true; fixedStep.on = fixedStep.sweeps = true; cost.drawn();
        std::array<uint32_t, 2> before{}; for (uint32_t i = 0; i < 2; ++i) if (const uint32_t p = padAt(ram, i)) before[i] = word(ram, p + 0x10);
        const auto begin = [this_ram = ram, parts, end, from](uint32_t i) {
            uint8_t *ram = this_ram; const uint32_t clock = end - 20 * (parts - 1 - i);
            put(ram, 0x1f22b4, 20); put(ram, 0x1f22b8, clock);
            if (from + i) for (uint32_t k = 0; k < 2; ++k) if (const uint32_t p = padAt(ram, k)) put(ram, p + 0x10, word(ram, p + 0xc));
            if (unlockedNow) onlineRelock(ram);
            // PS2_RUMBLE_DEV_FINISH with fixed steps (online): the same quick last lap as in onFrame, from the step
            if (static const int quick = [] { const char *v = std::getenv("PS2_RUMBLE_DEV_FINISH"); return v ? std::atoi(v) : 0; }(); quick && clock > 3600u + quick * 1200u)
                if (const uint32_t car = word(ram, 0x1f22a0) & 0x1ffffff, race = word(ram, 0x1f21c0) & 0x1ffffff; car >= 0x100000 && car < 0x1fff000 && race >= 0x100000 && race < 0x1fff000 && !word(ram, car + 0x10c))
                { const int16_t laps = int16_t(word(ram, race + 0xc)); std::memcpy(ram + car + 0xf2, &laps, 2); }
            carStateRace(ram, clock); stepTest(ram, clock); netCorrectRest(ram, clock); net.step(ram, clock); cost.start(); // net: rumble_net.inl, off unless PS2_NET_PORT
        };
        const auto step = [&](uint32_t at, std::function<void(const R5900Context &, R5900Context &)> done) {
            GuestInvocation call{};
            call.kind = GuestInvocationKind::HleCall; call.tag = at;
            call.context = *ctx; call.context.pc = at;
            SET_GPR_U32(&call.context, 29, (getRegU32(ctx, 29) - 0x100) & ~15u);
            SET_GPR_U32(&call.context, 31, 0);
            call.onComplete = std::move(done);
            return call;
        };
        const uint32_t still = word(ram, 0x1f20d0);
        if (parts)
        {
            if (end <= total) firstDice(ram); // the first step of a race or a replay
            pictureDice = diceAt(ram, kLogicDice); putDice(ram, kLogicDice, raceDice); begin(0);
        }
        else
        {
            put(ram, 0x1f20d0, 1);
            if (!replay && fixedStep.none && onlinePause.by < 0) for (uint32_t i = 0; i < 2; ++i) if (const uint32_t p = padAt(ram, i)) put(ram, p + 0x14, fixedStep.held[i]);
        }
        std::vector<GuestInvocation> calls;
        const auto sweep = [&] { if (parts) calls.push_back(step(0x16c2c0, [](const R5900Context &, R5900Context &) {})); };
        sweep();
        for (uint32_t i = 0; i + 1 < parts; ++i, sweep()) calls.push_back(step(0x166110, [ram, begin, i](const R5900Context &, R5900Context &) { cost.end(word(ram, 0x1f22b8)); begin(i + 1); }));
        calls.push_back(step(0x166110, [ram, total, end, ret, before, still, parts](const R5900Context &, R5900Context &resume) {
            cost.end(end);
            put(ram, 0x1f22b4, total); put(ram, 0x1f22b8, end);
            if (parts) { raceDice = diceAt(ram, kLogicDice); putDice(ram, kLogicDice, pictureDice); } else put(ram, 0x1f20d0, still);
            for (uint32_t i = 0; i < 2; ++i) if (const uint32_t p = padAt(ram, i)) put(ram, p + 0x10, before[i]);
            raceSplitting = fixedStep.on = false; resume.pc = ret; }));
        ctx->pc = ret;
        runtime->eeScheduler().bindMainContextForSyscall(*ctx, ram);
        runtime->eeScheduler().invokeCurrentSequence(std::move(calls));
    }
    void onRaceUpdate(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == 0x166110) replayTest(ram);
        if (ctx->pc == 0x166110 && !raceSplitting) pausePad(ram);
        if (fixedSteps() && ctx->pc == 0x166110 && !raceSplitting && word(ram, 0x1f22b4) % 20 == 0 && int8_t(ram[0x1f2145]) < 0 && !word(ram, 0x1f20d0)) { fixedUpdate(ram, ctx, runtime); return; }
        if (ctx->pc == 0x166110 && !raceSplitting) fixedStep.sweeps = false;
        static const uint32_t until = [] { const char *v = std::getenv("PS2_COUNTDOWN_SPLIT"); return uint32_t(v ? std::max(0, std::atoi(v)) : 6000); }();
        static const bool whole = [] { const char *v = std::getenv("PS2_RACE_SPLIT"); return !(v && *v == '0'); }();
        const uint32_t step = word(ram, 0x1f22b4);
        const bool dealt = !raceSplitting && smooth.count && replaying(ram); // a replay's pieces, some of them in this picture (onReplayPlay)
        if (raceSplitting || (!dealt && step <= 20) || step > 120 || !(whole || (until && word(ram, 0x1f22b8) < until))) { raceUpdate(ram, ctx, runtime); return; }
        // Both halves run as guest calls the scheduler takes to the end, even when 166110 leaves for the dispatcher midway
        // (calls through pointers do), then the frame goes on at its return address.
        raceSplitting = true;
        const uint32_t ret = getRegU32(ctx, 31);
        const uint32_t parts = dealt ? smooth.count : (step + 19) / 20; // pieces of at most 20, as even as they go: 45 = 15 + 15 + 15, 50 = 17 + 17 + 16
        const uint32_t from = smooth.first; smooth.count = 0;
        uint32_t ahead = 0; for (uint32_t i = from + parts; dealt && i < smooth.parts; ++i) ahead += smooth.piece[i];
        const uint32_t clock = word(ram, 0x1f22b8) + ahead; put(ram, 0x1f22b8, clock); // in the race all pieces saw the clock of the last
        const auto piece = [step, parts, dealt, from](uint32_t i) { return dealt ? smooth.piece[from + i] : step / parts + (i < step % parts ? 1u : 0u); };
        put(ram, 0x1f22b4, piece(0));
        const auto half = [&](std::function<void(const R5900Context &, R5900Context &)> done) {
            GuestInvocation call{};
            call.kind = GuestInvocationKind::HleCall; call.tag = 0x166110;
            call.context = *ctx; call.context.pc = 0x166110;
            SET_GPR_U32(&call.context, 29, (getRegU32(ctx, 29) - 0x100) & ~15u); // below the frame's stack, unused while it waits
            SET_GPR_U32(&call.context, 31, 0);
            call.onComplete = std::move(done);
            return call;
        };
        std::vector<GuestInvocation> calls;
        for (uint32_t i = 0; i + 1 < parts; ++i)
            calls.push_back(half([ram, next = piece(i + 1)](const R5900Context &, R5900Context &) { put(ram, 0x1f22b4, next); }));
        calls.push_back(half([ram, step, ret, ahead, clock](const R5900Context &, R5900Context &resume) { put(ram, 0x1f22b4, step); if (ahead && word(ram, 0x1f22b8) == clock) put(ram, 0x1f22b8, clock - ahead); raceSplitting = false; resume.pc = ret; }));
        ctx->pc = ret;
        runtime->eeScheduler().bindMainContextForSyscall(*ctx, ram);
        runtime->eeScheduler().invokeCurrentSequence(std::move(calls));
    }
    // Stunts need no hook: the touch controls hold the d-pad with the stunt button (android_touch.inl), and 173F60 turns
    // that into the car's roll and flip (+A14, +A15) and clears +A18, the time held with no way (it brakes the spin in 1378D0).
    // 17F500(car, power-up, ...) sends a power-up backwards when the look-back button (1F2824 + 34 * layout) is held.
    // A downward swipe asks for the same without turning the camera.
    PS2Runtime::RecompiledFunction powerUp;
    // C2: our player's use, for the other game (rumble_net.inl). a3 as 17F500 will take it: for kinds 0, 2, 3 and 7 (a2 0) the player's
    // look-back button gives 0 (behind) or 3000 (17F558-17F59C); the other's car there is a computer car's, which takes a3 as given.
    void netUsed(uint8_t *ram, R5900Context *ctx, uint32_t car)
    {
        if (!net.racing(ram) || car < 0x100000 || car >= 0x1fff000 || net.theirs(ram, car)) return;
        const uint32_t kind = getRegU32(ctx, 5), a2 = getRegU32(ctx, 6); int32_t a3 = int32_t(getRegU32(ctx, 7));
        if ((kind == 0 || kind == 2 || kind == 3 || kind == 7) && !a2 && ram[car + 0xc6] == 1)
        {
            const uint32_t pad = checked(word(ram, car + 0x158), 0x20); const uint32_t rear = word(ram, 0x1f2824 + (ram[pad] & 1) * 0x34);
            a3 = word(ram, pad + 0xc) & rear ? 0 : 0xbb8;
        }
        if (kind < 12) net.used(word(ram, 0x1f22b8), net.slot(ram, car), uint8_t(kind), uint8_t(a2), a3);
    }
    void onPowerUp(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t car = getRegU32(ctx, 4); uint32_t back = rr_touch::throwBack, until = back ? back : rr_touch::throwFront.load();
        bool aimed = until && int32_t(until - rr_touch::now()) > 0;
        const bool mine = ctx->pc == 0x17f500 && car == word(ram, 0x1f22a0), replay = replaying(ram);
        if (replay) // a replay throws as the race did, not as the thumb does now
        {
            aimed = false;
            for (const auto &t : extra.throws) if (mine && t.when == extra.when) { aimed = true; back = uint32_t(t.v); }
        }
        else if (mine && aimed) extra.throws.push_back({extra.when, back ? 1u : 0u});
        if (ctx->pc == 0x17f500 && aimed && car == word(ram, 0x1f22a0) && car >= 0x100000 && car < 0x1fff000)
        {
            if (!replay) { rr_touch::throwBack = 0; rr_touch::throwFront = 0; }
            RUNTIME_LOG("[touch] power-up " << getRegU32(ctx, 5) << (back ? " back" : " front") << std::endl);
            const uint32_t pad = checked(word(ram, car + 0x158), 0x20), held = word(ram, pad + 0xc);
            const uint32_t rear = word(ram, 0x1f2824 + (ram[pad] & 1) * 0x34);
            put(ram, pad + 0xc, back ? held | rear : held & ~rear);
            netUsed(ram, ctx, car);
            { const EeScheduler::Whole whole(runtime->eeScheduler()); powerUp(ram, ctx, runtime); }
            put(ram, pad + 0xc, held);
            return;
        }
        if (ctx->pc == 0x17f500) netUsed(ram, ctx, car & 0x1ffffff); // our player's, and the computer cars' when they are ours
        powerUp(ram, ctx, runtime);
    }
    PS2Runtime::RecompiledFunction cameraUpdate, cameraDerive;
    struct { uint32_t view = 0; bool armed = false; float own[16]{}; } swing;
    int tagWhy[5] = {}; // calls, behind, no body, no view, none made
    uint32_t stateAt(uint8_t *ram, uint32_t at);
    // The view the picture is drawn from, for nametags: of the game's cameras (1F1C40, 1F1C68 of them) the one that has the own car
    // ahead, near the middle (the "current" one, 1F1C6C, was another on the owner's phone: camera 6 of 7, every tag off to the left).
    uint32_t tagView(uint8_t *ram, uint32_t me)
    {
        const int count = std::min<int>(8, int32_t(word(ram, 0x1f1c68))); if (count <= 0 || me < 0x100000 || me >= 0x1fff000) return 0;
        const uint32_t veh = stateAt(ram, me + 0xec), body = veh ? stateAt(ram, veh + 0xc) : 0; if (!body) return 0;
        float p[3]; std::memcpy(p, ram + body + 0xd0, 12); uint32_t best = 0; float bestOff = 400;
        for (int c = 0; c < count; ++c)
        {
            const uint32_t camera = word(ram, 0x1f1c40 + c * 4); if (camera < 0x100000 || camera >= 0x1ffff00 || camera & 3) continue;
            const uint32_t view = word(ram, camera); if (view < 0x100000 || view >= 0x1fff000 || view & 15) continue;
            float m[16]; std::memcpy(m, ram + view, 64); float o[4];
            for (int j = 0; j < 4; ++j) o[j] = p[0] * m[j] + p[1] * m[4 + j] + p[2] * m[8 + j] + m[12 + j];
            if (!(o[3] > 0.5f && o[3] < 40)) continue;
            const float off = std::fabs(o[0] / o[3] - 2048); if (off < bestOff) { bestOff = off; best = view; }
        }
        return best;
    }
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
            // Nametags (online): the view's world-to-picture matrix at view+0 (rows: a point times it gives x, y, w; x / w, y / w in the
            // GS's coordinates, 2048 the middle; found 2026-12-17 from a dump, the player's car at 2048.03), each car's middle (body+D0)
            // raised 0.5 (just over its roof). w: in front when above 0.5.
            // nametags: made in onCameraDerive, right after the game made the view (made here, the phone had last frame's view: 2026-12-17)
            if (static int idle = 0; net.on || onlineArmed) idle = 0;
            else if (idle++ == 0) rr_net::putTags(nullptr, 0);
            // PS2_TEST_VIEWDUMP=clock (a test, nametags): the player's view, 0x600 bytes as floats, and every car's position, once
            if (static const uint32_t at = [] { const char *v = std::getenv("PS2_TEST_VIEWDUMP"); return v ? uint32_t(std::atoi(v)) : 0u; }(); at && word(ram, 0x1f22b8) >= at)
                if (static bool done = false; !done)
                    if (const uint32_t view = playerView(ram); view)
                    {
                        done = true; std::fprintf(stderr, "[view] at %08x clock %u:", view, word(ram, 0x1f22b8));
                        for (uint32_t o = 0; o < 0x600; o += 4) { float f; std::memcpy(&f, ram + view + o, 4); std::fprintf(stderr, " %g", f); }
                        std::fprintf(stderr, "%c", 10);
                        for (uint32_t i = 0; i < 8 && i < word(ram, 0x1f2270); ++i)
                            if (const uint32_t r = word(ram, 0x1f2280 + i * 4) & 0x1ffffff, veh = r >= 0x100000 && r < 0x1fff000 ? stateAt(ram, r + 0xec) : 0, body = veh ? stateAt(ram, veh + 0xc) : 0; body)
                            { float q[3]; std::memcpy(q, ram + body + 0xd0, 12); std::fprintf(stderr, "[view] car %u racer %06x player %u at %g %g %g%c", i, r, unsigned(r == (word(ram, 0x1f22a0) & 0x1ffffff)), q[0], q[1], q[2], 10); }
                        rumbleShot("D:/Project/Rumble Racing/toolchain/test/d1/view.png");
                    }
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
    // Nametags from a view just made (onCameraDerive): only the view that shows the own car close ahead near the middle.
    void makeTags(uint8_t *ram, uint32_t view)
            {
                rr_net::Tag tags[8]; int n = 0; const uint32_t me = word(ram, 0x1f22a0) & 0x1ffffff;
                if (net.on && me >= 0x100000 && me < 0x1fff000 && !rr_net::afterOnline.exchange(true)) // the race's names, once: mine here, the other's as its car is seen
                {
                    const std::string mine = [] { const char *v = std::getenv("PS2_NET_NAME"); return std::string(v && *v ? v : "Player"); }();
                    rr_net::raceBroken = false; rr_net::resultDue = true; rr_net::raceAway = 0;
                    const std::lock_guard<std::mutex> g(rr_net::raceNamesMutex); for (auto &x : rr_net::raceNames) x.clear();
                    rr_net::raceNames[ram[me + 0x137] & 7] = mine; for (size_t s = 0; s < 8; ++s) if (s != net.seat && net.live >> s & 1) rr_net::raceNames[net.slotOf[s] & 7] = net.nameOf(net.slotOf[s]); std::fprintf(stderr, "[online] results will lead back to the room%c", 10);
                }
                if (view) for (uint32_t i = 0; i < 8 && i < word(ram, 0x1f2270); ++i)
                {
                    static const bool tagMe = std::getenv("PS2_TEST_TAGME") != nullptr; // a test: a tag over the own car too
                    const uint32_t r = word(ram, 0x1f2280 + i * 4) & 0x1ffffff; if ((r == me && !tagMe) || r < 0x100000 || r >= 0x1fff000) continue;
                    const uint32_t veh = stateAt(ram, r + 0xec), body = veh ? stateAt(ram, veh + 0xc) : 0; if (!body) { ++tagWhy[2]; continue; }
                    float m[16], p[3]; std::memcpy(m, ram + view, 64); std::memcpy(p, ram + body + 0xd0, 12); static const float raise = [] { const char *v = std::getenv("PS2_TEST_TAGRAISE"); return v ? float(std::atof(v)) : 0.3f; }(); p[1] += raise; // 0.3: just over the roof (with y right, 2026-12-20: the roof ~0.25 over body+D0)
                    const float v[4] = {p[0], p[1], p[2], 1}; float o[4];
                    for (int j = 0; j < 4; ++j) o[j] = v[0] * m[j] + v[1] * m[4 + j] + v[2] * m[8 + j] + v[3] * m[12 + j];
                    if (!(o[3] > 0.5f) || !std::isfinite(o[0] / o[3]) || !std::isfinite(o[1] / o[3])) { ++tagWhy[1]; continue; }
                    // x: the wide view's scale (view+478, set in onCameraDerive before the game makes the matrix) is in this matrix already
                    // (x focal 183 = 305 x 0.6 in a wide dump, 2026-12-20); narrowed again before, tags sat toward the middle in the wide view
                    // y: the view's units are the field's lines (view+48C, 224: the matrix's y focal 178 = 305 x 1.1667 / 2, a dump 2026-12-20), the
                    // picture drawn (ps2_runtime.cpp) is 448 lines: twice as far from the middle (before, tags hung halfway to the middle: the tester)
                    float lines = 224; std::memcpy(&lines, ram + view + 0x48c, 4); if (!(lines >= 100 && lines <= 600)) lines = 224;
                    rr_net::Tag &t = tags[n++]; t = {}; t.x = o[0] / o[3]; t.y = 2048 + (o[1] / o[3] - 2048) * (448 / lines); t.depth = o[3];
                    const bool player = net.drives(ram, r), gone = !player && net.on && net.seatOf[ram[r + 0x137] & 7] < 8 && net.away >> net.seatOf[ram[r + 0x137] & 7] & 1; t.kind = player || gone || r == me ? 1 : 2;
                    std::snprintf(t.name, sizeof t.name, "%s", r == me ? "ME" : gone ? (net.nameOf(ram[r + 0x137]) + " (BOT)").c_str() : player ? net.nameOf(ram[r + 0x137]).c_str() : "BOT");
                }
                if (static const bool log = std::getenv("PS2_TEST_TAGLOG") != nullptr; log) if (static int k = 0; ++k > 600 && k < 608)
                    std::fprintf(stderr, "[tags] made %d: view %08x, camera %u of %d, racers %u, me %08x, net.on %d armed %d%c", n, view, word(ram, 0x1f1c6c), int32_t(word(ram, 0x1f1c68)), word(ram, 0x1f2270), me, int(net.on), int(onlineArmed), 10);
                // online: every 5 s (300 calls) why the tags are as they are (owner's phone showed none 2026-12-17)
                ++tagWhy[0]; if (!view) ++tagWhy[3]; if (!n) ++tagWhy[4];
                if (static auto last = std::chrono::steady_clock::now(); std::chrono::steady_clock::now() - last > std::chrono::seconds(5))
                {
                    last = std::chrono::steady_clock::now(); float nar = 0; if (view) std::memcpy(&nar, ram + view + 0x478, 4);
                    std::fprintf(stderr, "[tags] made: %d calls, %d no view, %d none, %d behind, %d no body; now view %08x camera %u of %d, narrow %.2f%c", tagWhy[0], tagWhy[3], tagWhy[4], tagWhy[1], tagWhy[2], view, word(ram, 0x1f1c6c), int32_t(word(ram, 0x1f1c68)), nar, 10);
                    for (int &x : tagWhy) x = 0;
                    // each camera: where it puts the own car (x, y, w), and the car's place
                    if (const uint32_t veh = stateAt(ram, me + 0xec), body = veh ? stateAt(ram, veh + 0xc) : 0; body)
                    {
                        float p[3]; std::memcpy(p, ram + body + 0xd0, 12); std::string t = "[tags] own car " + std::to_string(p[0]) + "," + std::to_string(p[1]) + "," + std::to_string(p[2]) + ":";
                        for (int c = 0; c < std::min<int>(8, int32_t(word(ram, 0x1f1c68))); ++c)
                        {
                            const uint32_t camera = word(ram, 0x1f1c40 + c * 4); if (camera < 0x100000 || camera >= 0x1ffff00 || camera & 3) continue;
                            const uint32_t v = word(ram, camera); if (v < 0x100000 || v >= 0x1fff000 || v & 15) { t += " c" + std::to_string(c) + " -"; continue; }
                            float m[16]; std::memcpy(m, ram + v, 64); float o[4]; for (int j = 0; j < 4; ++j) o[j] = p[0] * m[j] + p[1] * m[4 + j] + p[2] * m[8 + j] + m[12 + j];
                            char b[96]; std::snprintf(b, sizeof b, " c%d %08x %.0f,%.0f w%.1f", c, v, o[0] / o[3], o[1] / o[3], o[3]); t += b;
                        }
                        std::fprintf(stderr, "%s%c", t.c_str(), 10);
                    }
                }
                // the picture shown is a frame behind the view just made (the owner: tags a little ahead of the cars, 2026-12-17): put the tags of
                // PS2_TAG_DELAY frames ago (1)
                static const int delay = [] { const char *v = std::getenv("PS2_TAG_DELAY"); return v ? std::clamp(std::atoi(v), 0, 3) : 1; }();
                static rr_net::Tag past[4][8]; static int pastN[4] = {}, at = 0;
                std::memcpy(past[at], tags, sizeof tags); pastN[at] = n; const int from = (at + 4 - delay) % 4; at = (at + 1) % 4;
                rr_net::putTags(past[from], pastN[from]);
            }
    void onCameraDerive(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const float yaw = rr_touch::lookYaw, pitch = rr_touch::lookPitch;
        const uint32_t view = getRegU32(ctx, 4);
        if (ctx->pc == 0x154750 && swing.armed && view == playerView(ram) && lookAtPuppet(ram, view, swing.own)) { swing.armed = false; swing.view = view; } // rumble_puppet.inl (a test)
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
                const float inverse = word(ram, 0x1f28fc) ? rr_touch::hud.load() : word(ram, 0x1f21d0) <= 2 ? rr_touch::wide.load() : 1.0f;
                scale = given = 1 / inverse;
                std::memcpy(ram + view + 0x478, &scale, 4); std::memcpy(ram + view + 0x480, &inverse, 4);
            }
        }
        cameraDerive(ram, ctx, runtime);
        if ((net.on || onlineArmed) && view >= 0x100000 && view < 0x1fff000 && !(view & 15))
            if (const uint32_t me = word(ram, 0x1f22a0) & 0x1ffffff; me >= 0x100000 && me < 0x1fff000)
                if (const uint32_t veh = stateAt(ram, me + 0xec), body = veh ? stateAt(ram, veh + 0xc) : 0; body)
                {
                    float m[16], p[3], o[4]; std::memcpy(m, ram + view, 64); std::memcpy(p, ram + body + 0xd0, 12);
                    for (int j = 0; j < 4; ++j) o[j] = p[0] * m[j] + p[1] * m[4 + j] + p[2] * m[8 + j] + m[12 + j];
                    // every 5 s, one frame's views as made (which is the picture's? owner's phone, 2026-12-17)
                    static auto last = std::chrono::steady_clock::now(); static uint32_t logClock = 0; static std::string line;
                    const uint32_t clock = word(ram, 0x1f22b8);
                    if (std::chrono::steady_clock::now() - last > std::chrono::seconds(5)) { last = std::chrono::steady_clock::now(); logClock = clock; line = "[tags] views made at clock " + std::to_string(clock) + ":"; }
                    if (logClock && clock == logClock) { char b[80]; std::snprintf(b, sizeof b, " %08x %.0f,%.0f w%.2f cam %u", view, o[0] / o[3], o[1] / o[3], o[3], word(ram, 0x1f1c6c)); line += b; }
                    else if (logClock) { std::fprintf(stderr, "%s%c", line.c_str(), 10); logClock = 0; }
                    if (view == playerView(ram)) makeTags(ram, view);
                }
    }
    // Drawing functions the graphics settings leave out, all called by the frame function 166480:
    // 1BA530 darkens the picture under the cars' silhouettes, 1CF7D0 skid marks, 134890 loose particles, 162290/1BF100/1B6C70 lamp and
    // flame sprites, 1BD2E0/1BD270 the sun's glare, 15D200 blends the last picture over this one (speed, boost).
    struct Skip { uint32_t at; rr_gfx::Id setting; PS2Runtime::RecompiledFunction own; };
    Skip skips[] = {{0x1ba530, rr_gfx::gShadow}, {0x1cf7d0, rr_gfx::gSkid}, {0x134890, rr_gfx::gDust}, {0x162290, rr_gfx::gGlow}, {0x1bf100, rr_gfx::gGlow},
        {0x1b6c70, rr_gfx::gGlow}, {0x1bd2e0, rr_gfx::gSun}, {0x1bd270, rr_gfx::gSun}, {0x15d200, rr_gfx::gBlur}};
    bool skidRingsBroken(uint8_t *ram);
    template <int I> void onSkip(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == skips[I].at && !rr_gfx::get(skips[I].setting)) { ctx->pc = getRegU32(ctx, 31); return; }
        if (skips[I].at == 0x1cf7d0 && ctx->pc == 0x1cf7d0 && skidRingsBroken(ram)) { ctx->pc = getRegU32(ctx, 31); return; }
        skips[I].own(ram, ctx, runtime);
    }
    // 131150 makes particles; its optional ones (the flames of the nitro at the exhaust) only while 1F08CC is exactly 0, the game being at
    // full detail. World detail Low and Medium set it above 0, and the flames stayed away though the player had the effects on. So with
    // dust or glow on it sees 0 here, and only here. PS2_FLAMES=0: as before.
    PS2Runtime::RecompiledFunction makePuffs;
    void onMakePuffs(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static const bool on = [] { const char *v = std::getenv("PS2_FLAMES"); return !(v && *v == '0'); }();
        const uint32_t less = word(ram, 0x1f08cc); const int detail = rr_gfx::get(rr_gfx::gDetail);
        if (ctx->pc != 0x131150 || !on || !less || detail > 1 || !(rr_gfx::get(rr_gfx::gDust) || rr_gfx::get(rr_gfx::gGlow))) { makePuffs(ram, ctx, runtime); return; }
        put(ram, 0x1f08cc, 0);
        { const EeScheduler::Whole whole(runtime->eeScheduler()); makePuffs(ram, ctx, runtime); }
        put(ram, 0x1f08cc, less);
    }
    // 1624A0 (out a0, radius f12, point a2) copies every non-empty cell of the track grid in a square around a point into out and
    // returns how many, with no limit. 1CE6E0 (drawing, from 1CEC10 for each object of 16B4C0) gives it a struct with room for 80
    // (0x140 bytes; a matrix at +140, the list pointer at +170 and its count at +174 follow). With up to 139 cells, the rest spill
    // over those, and 1CEB00 then loops over wild memory (PC Passing Through with power-up spam: frozen at clock 67360, the count
    // written by pc 16262C). Wrapping the original and putting back what spilled is not enough: the scheduler can stop it midway
    // and run the rest outside the hook. So this is 1624A0 itself, from its disassembly, stopping at 80 for that caller.
    PS2Runtime::RecompiledFunction gridGather;
    int32_t gridCell(float value, uint32_t size)
    {
        // cvt.w.s truncates; the EE saturates out-of-range values. Below 0 gives 0, above size-1 gives size-1.
        int32_t at = value >= 2147483520.0f ? INT32_MAX : value <= -2147483648.0f ? INT32_MIN : value == value ? int32_t(value) : INT32_MAX;
        const int32_t last = int32_t(size) - 1;
        return at < 0 ? 0 : last < at ? last : at;
    }
    float gridFloat(uint8_t *ram, uint32_t at) { const uint32_t bits = word(ram, at); float value; std::memcpy(&value, &bits, 4); return value; }
    void onGridGather(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        (void)runtime;
        const uint32_t out = getRegU32(ctx, 4), point = getRegU32(ctx, 6), ra = getRegU32(ctx, 31);
        float radius; std::memcpy(&radius, &ctx->f[12], 4);
        const uint32_t grid = word(ram, word(ram, 0x1f16f0 + 0x7cc) + 0xc);
        const uint32_t w = word(ram, grid + 0x10) & 0xffff, h = word(ram, grid + 0x10) >> 16;
        const float dx = gridFloat(ram, point) - gridFloat(ram, grid + 0x20), dz = gridFloat(ram, point + 8) - gridFloat(ram, grid + 0x28);
        const int32_t x1 = gridCell(dx + radius, w), z1 = gridCell(dz + radius, h), x0 = gridCell(dx - radius, w), z0 = gridCell(dz - radius, h);
        const uint32_t cap = ra >= 0x1ce6e0 && ra < 0x1ceafc ? 0x140 / 4 : UINT32_MAX;
        uint32_t n = 0, more = 0;
        for (int32_t z = z0; z <= z1; ++z)
            for (int32_t x = x0; x <= x1; ++x)
                if (const uint32_t cell = word(ram, grid + 0x50 + (uint32_t(z) * w + uint32_t(x)) * 4))
                {
                    if (n < cap) put(ram, out + n++ * 4, cell);
                    else ++more;
                }
        if (more)
            if (static int told = 0; told++ < 10)
                std::fprintf(stderr, "[grid] %u cells for room of %u at clock %u, kept %u (radius %g)%c", n + more, cap, word(ram, 0x1f22b8), n, radius, 10);
        SET_GPR_U32(ctx, 2, n);
        ctx->pc = ra;
    }
    // 1CE570 closes a drawing packet: +608 qwords are added to +610 and +574 moves on, inside one of two 160000-byte buffers at +570.
    // 16B4C0 walks the entities listed at s6+CD4 (s1 points at the slot) and draws each one's +7C through 1CEC10.
    PS2Runtime::RecompiledFunction drawObject;
    // 1CEC10 (object a0, 0x25E0 bytes) writes drawing packets into the object. On PC (Passing Through, clock 68880) a draw list
    // still held an entity whose memory 164D80 had reused for floats, so the "object" was 465D7880 and the packets landed in
    // read-only data (vfprintf's jump table at 1E7410: jump to FF at clock 92080). Draw only objects inside game memory.
    void onDrawObject(uint8_t *ram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t object = getRegU32(ctx, 4);
        if (object < 0x24b010 || object + 0x25e0 > 0x1fef000 || (object & 0xf))
        {
            static int told = 0, skipped = 0;
            ++skipped;
            if (told < 4 || (skipped & (skipped - 1)) == 0)
            {
                ++told;
                const uint32_t slot = getRegU32(ctx, 17), entity = slot < 0x2000000 ? word(ram, slot) : 0;
                std::fprintf(stderr, "[draw] 1CEC10 object %x is not game memory (entity %x, slot %x), clock %u: not drawn (%d so far)%c", object, entity, slot, word(ram, 0x1f22b8), skipped, 10);
            }
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        drawObject(ram, ctx, rt);
    }
    // The game's allocator (120E60) keeps its free-space boundaries in a table that 120B10 allocates once with 1201F0(0x1010):
    // room for 1028 words. Nothing ever checks that size (the 0x403/0x302 it stores are never read). With heavy fragmentation
    // (power-ups fired back to back) the table grew to 1921 entries on PC, ran into the arena, and the allocator then handed
    // out blocks inside the main stack (1FEF000..1FFF000): drawing into them overwrote return addresses and the game jumped
    // to 0 (PC Passing Through, clock 74040). Give the table 16K entries instead.
    PS2Runtime::RecompiledFunction allocTable;
    void onAllocTable(uint8_t *ram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t ra = getRegU32(ctx, 31);
        if (ra >= 0x120b10 && ra < 0x120ba4 && getRegU32(ctx, 4) == 0x1010) SET_GPR_U32(ctx, 4, 0x10010);
        allocTable(ram, ctx, rt);
    }
    // 1CEB00 walks the +174 entries of 0x80 bytes at +170 of the same struct (the scratchpad, 70000000: 0x80 of them fill it); 1CE6E0 stops at 0x80 of them. Anything else means
    // the struct was overwritten: skip that frame's walk and say so, rather than loop over wild memory.
    PS2Runtime::RecompiledFunction gridShift;
    void onGridShift(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t s = word(ram, 0x1f16f0 - 0x3bf0), at = word(ram, s + 0x170), n = word(ram, s + 0x174);
        if (n <= 0x80 && ((at < 0x2000000 && at + n * 0x80 <= 0x2000000) || (at >= 0x70000000 && at + n * 0x80 <= 0x70004000))) { gridShift(ram, ctx, runtime); return; }
        if (static int told = 0; told++ < 10) std::fprintf(stderr, "[grid] list at %x+170 broken at clock %u: %x entries at %x, skipped%c", s, word(ram, 0x1f22b8), n, at, 10);
        ctx->pc = getRegU32(ctx, 31);
    }
    // Skid marks (#208): each car keeps a pool of 30 marks (0x1330 bytes each; made by 1CFD00, freed by 1CFC50; pools chained at
    // +23FA0/+23FA4, the first at heads+0x3EC). A mark joins one of 251 shared rings heads[i] (array at *(gp-0x3BC4); next +1320,
    // prev +1324, its head slot +132C). 1CFC50 frees a pool without taking its marks out of those rings; a pool made later in the
    // same memory turns such a mark into a ring of its own (1CF6E0) while its neighbours still point at it, and the skid drawing
    // 1CF7D0 then walks that ring for ever (the freeze in #207/#208). Take the pool's marks out first. PS2_SKID_FIX=0: only log.
    PS2Runtime::RecompiledFunction skidDrop;
    void onSkidDrop(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static const bool off = [] { const char *v = std::getenv("PS2_SKID_FIX"); return v && *v == '0'; }();
        const uint32_t pool = getRegU32(ctx, 4), heads = word(ram, 0x1edb2c);
        int linked = 0;
        for (int i = 0; i < 30; ++i)
        {
            const uint32_t n = pool + uint32_t(i) * 0x1330, next = word(ram, n + 0x1320), prev = word(ram, n + 0x1324), head = word(ram, n + 0x132c);
            // A mark never used in this pool holds old bytes there: only links that agree both ways count.
            const bool inRing = next != n && next && prev && next < 0x2000000 && prev < 0x2000000 && word(ram, next + 0x1324) == n && word(ram, prev + 0x1320) == n;
            const bool isHead = head >= heads && head < heads + 251 * 4 && word(ram, head) == n;
            if (!inRing && !isHead) continue;
            ++linked;
            if (off) continue;
            if (isHead) put(ram, head, inRing ? next : 0);
            if (inRing) { put(ram, prev + 0x1320, next); put(ram, next + 0x1324, prev); }
            put(ram, n + 0x1320, n); put(ram, n + 0x1324, n);
        }
        if (static int told = 0; told++ < 4)
            std::fprintf(stderr, "[skid] pool %x freed at clock %u with %d marks still in rings%s%c", pool, word(ram, 0x1f22b8), linked, off ? " (left there)" : ", taken out", 10);
        skidDrop(ram, ctx, runtime);
    }
    // Before 1CF7D0 walks the rings: one that does not come back to its head would never end (#207/#208). Log it, skip the frame.
    bool skidRingsBroken(uint8_t *ram)
    {
        const uint32_t heads = word(ram, 0x1edb2c);
        if (!heads || heads >= 0x2000000) return false;
        for (uint32_t i = 0; i < 251; ++i)
        {
            const uint32_t head = word(ram, heads + i * 4);
            if (!head) continue;
            uint32_t n = head, steps = 0;
            do { n = word(ram, n + 0x1320); } while (n && n < 0x2000000 && n != head && ++steps < 4000);
            if (n == head) continue;
            if (static int told = 0; told++ < 10)
            {
                // where it went round: walk again and print the first nodes
                std::string path; uint32_t m = head;
                for (int k = 0; k < 8 && m && m < 0x2000000; ++k) { char b[64]; std::snprintf(b, sizeof b, " %x(n%x p%x h%x)", m, word(ram, m + 0x1320), word(ram, m + 0x1324), word(ram, m + 0x132c)); path += b; m = word(ram, m + 0x1320); }
                std::fprintf(stderr, "[skid] ring %u (slot %x) does not close at clock %u, head %x, ends at %x after %u:%s%c", i, heads + i * 4, word(ram, 0x1f22b8), head, n, steps, path.c_str(), 10);
            }
            return true;
        }
        return false;
    }
    // The game lowers its own detail when a frame takes too long: 1F08CC (0 none .. 1 most) and 1F4B1C (load, 50 = easy).
    PS2Runtime::RecompiledFunction frame;
    void onFrame(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == 0x166480) pauseShow(ram);
        // Log for missing power-ups (report #69): every power-up a car comes to hold (+134, 0xFF empty; cars listed at 1F2280),
        // and every 10 s of a race the count so far, the power-up option (228876) and the game's own detail cut (1F08CC, 1F4B1C).
        if (ctx->pc == 0x166480 && ram[0x1f21e4] == 4)
        {
            static uint8_t held[8]; static uint32_t taken = 0, mine = 0, lastClock = 0, nextNote = 0;
            const uint32_t clock = word(ram, 0x1f22b8), me = word(ram, 0x1f22a0);
            if (clock < lastClock) { taken = mine = 0; nextNote = 0; std::fill(std::begin(held), std::end(held), 0xff); }
            lastClock = clock;
            for (unsigned i = 0; i < 8; ++i)
                if (const uint32_t car = word(ram, 0x1f2280 + i * 4); car >= 0x100000 && car < 0x2000000 - 0x180)
                {
                    const uint8_t now = ram[car + 0x134];
                    if (now != held[i] && now != 0xff) { ++taken; std::fprintf(stderr, "[powerup] car %u%s %x holds %u at %.1f s%c", i, car == me ? " (player)" : "", car, now, clock / 1200.0, 10); }
                    held[i] = now;
                }
            static uint8_t myHeld = 0xff;
            if (me >= 0x100000 && me < 0x2000000 - 0x180)
            {
                if (const uint8_t now = ram[me + 0x134]; now != myHeld && now != 0xff) { ++mine; std::fprintf(stderr, "[powerup] player %x holds %u at %.1f s%c", me, now, clock / 1200.0, 10); }
                myHeld = ram[me + 0x134];
            }
            if (clock >= nextNote)
            {
                nextNote = clock + 12000;
                float cut; std::memcpy(&cut, ram + 0x1f08cc, 4);
                std::fprintf(stderr, "[powerup] %.0f s: taken %u (player %u %x), option %u, detail cut %.2f load %u%c", clock / 1200.0, taken, mine, me, ram[0x228876], cut, word(ram, 0x1f4b1c), 10);
            }
        }
        // Each change of the player's stunt button and way, race and replay alike, read from the pad (car +158: +C held), which
        // the replay records and plays back: the lists should match (reports #72/#74). +A14/+A15 are no use here, the physics
        // clears them once used (1447A0, 1455D4). Stunt button 1F2828 + 34 * pad layout; up/down flip, left/right roll.
        if (ctx->pc == 0x166480 && ram[0x1f21e4] == 4)
            if (const uint32_t car = word(ram, 0x1f22a0); car >= 0x100000 && car < 0x1fff000)
            {
                const uint32_t pad = checked(word(ram, car + 0x158), 0x20), held = word(ram, pad + 0xc), button = word(ram, 0x1f2828 + (ram[pad] & 1) * 0x34);
                const int roll = held & 0x8000 ? -1 : held & 0x2000 ? 1 : 0, flip = held & 0x1000 ? 1 : held & 0x4000 ? -1 : 0;
                const uint32_t now = button && (held & button) ? 0x100u | uint32_t(roll + 1) << 4 | uint32_t(flip + 1) : 0u;
                static uint32_t was = 0;
                if (now != was)
                {
                    const uint32_t config = word(ram, 0x1f21c0);
                    const bool replay = config >= 0x100000 && config < 0x1fff000 && word(ram, config + 0x2c);
                    std::fprintf(stderr, "[stunt] %s %s roll %d flip %d at %.2f s%c", replay ? "replay" : "race", now ? "held" : "let go", now ? roll : 0, now ? flip : 0,
                        word(ram, 0x1f22b8) / 1200.0, 10);
                    was = now;
                }
            }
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
        // PS2_TEST_VEHDUMP=file (a test, the cars' figures): at race clock 6000 (and 30000), each racer's grid slot, model and vehicle+0..A00
        if (static std::FILE *vd = [] { const char *v = std::getenv("PS2_TEST_VEHDUMP"); return v ? std::fopen(v, "wb") : nullptr; }(); vd && ctx->pc == 0x166480 && ram[0x1f21e4] == 4)
            if (static int done = 0; done < 2 && word(ram, 0x1f22b8) >= (done ? 30000u : 6000u) && word(ram, 0x1f22b8) < 1u << 30)
            {
                ++done;
                for (uint32_t i = 0; i < 8 && i < word(ram, 0x1f2270); ++i)
                {
                    const uint32_t r = word(ram, 0x1f2280 + i * 4) & 0x1ffffff; if (r < 0x100000 || r >= 0x1fff000) continue;
                    const uint32_t veh = stateAt(ram, r + 0xec); if (!veh) continue; const uint8_t slot = ram[r + 0x137] & 7;
                    uint32_t head[4] = {uint32_t(done), slot, ram[0x1f2170 + slot * 8 + 6], uint32_t(ram[0x1f2170 + slot * 8 + 2] | ram[0x1f2170 + slot * 8 + 3] << 8)};
                    std::fwrite(head, 4, 4, vd); std::fwrite(ram + veh, 1, 0xa00, vd); std::fwrite(ram + r, 1, 0x200, vd);
                }
                std::fflush(vd); std::fprintf(stderr, "[vehdump] %d%c", done, 10);
            }
        // PS2_TEST_PRESSX=clock (a test): from that race clock on, X every 1.5 s (through the results and what comes after them),
        // and a picture of each press to dir/xN.png when PS2_TEST_FELOG=dir.
        if (static const uint32_t pressAt = [] { const char *v = std::getenv("PS2_TEST_PRESSX"); return v ? uint32_t(std::atoi(v)) : 0u; }(); pressAt && ctx->pc == 0x166480)
        {
            static uint32_t frames = 0; static bool armed = false; const uint32_t clock = word(ram, 0x1f22b8);
            if (!armed && ram[0x1f21e4] == 4 && clock >= pressAt && clock < 1u << 30) armed = true;
            if (armed)
            {
                ++frames; rr_touch::testButtons = frames % 90 < 6 ? 0x40 : 0;
                if (frames % 90 == 3) { static int n = 0; std::fprintf(stderr, "[pressx] X %d, phase %u, clock %u%c", n, ram[0x1f21e4], clock, 10);
                    if (const char *dir = std::getenv("PS2_TEST_FELOG")) rumbleShot((std::string(dir) + "/x" + std::to_string(n) + ".png").c_str()); ++n; }
            }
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
    // 191A80 draws the car select screen, once for each player (loop 191E28-193B00, $s1 = player). The words (class list,
    // car name) go through 1A32F0 (it picks the 2D layer: 12C1B0, at 0x1A334C) into the font queue at [gp-7C40], which
    // goes out once, at the end of the frame (12B700 from 0x1846D4), into the layer chosen last: player 2's. So player 1's
    // words came out under player 2's scissor (y 112-223) and were cut (owner phone log and captures, PC replay: all font
    // sprites in player 2's part, half at player 1's y 19-64). Now, when player 2's turn starts (0x193258), the queue goes
    // out first into the layer player 1's words picked (12C1B0's layer is [gp-7C3C] +0xC, +0x10, +0x14; pointer +0x8).
    PS2Runtime::RecompiledFunction viewLayer; static uint32_t wordsLayer[4]; static bool wordsSeen = false;
    void onViewLayer(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t back = getRegU32(ctx, 31), table = word(ram, getRegU32(ctx, 28) - 0x7c3c);
        const bool good = ctx->pc == 0x12c1b0 && table >= 0x100000 && table < 0x1fff000;
        if (good && back == 0x193260 && getRegU32(ctx, 17) == 0) wordsSeen = false;
        if (good && back == 0x193260 && getRegU32(ctx, 17) > 0 && wordsSeen && runtime->hasFunction(0x12b700))
        {
            uint32_t now[4]; for (int k = 0; k < 4; ++k) now[k] = word(ram, table + 8 + 4 * k);
            for (int k = 0; k < 4; ++k) put(ram, table + 8 + 4 * k, wordsLayer[k]);
            const R5900Context saved = *ctx;
            ctx->pc = 0x12b700; ctx->r[31] = _mm_set_epi64x(0, 0x193260);
            { const EeScheduler::Whole whole(runtime->eeScheduler()); runtime->lookupFunction(0x12b700)(ram, ctx, runtime); }
            *ctx = saved;
            for (int k = 0; k < 4; ++k) put(ram, table + 8 + 4 * k, now[k]);
            wordsSeen = false;
        }
        { const EeScheduler::Whole whole(runtime->eeScheduler()); viewLayer(ram, ctx, runtime); }
        if (good && back == 0x1a3354) { for (int k = 0; k < 4; ++k) wordsLayer[k] = word(ram, table + 8 + 4 * k); wordsSeen = true; }
    }
    // D: an online race from the Online page, without a restart. What a start with online.cfg sets (main.cpp) is set here instead,
    // on the game's thread at a front-end cycle: the settings as environment, fixed steps, a new Net, the online hooks, the grid and
    // the direct race (from the menus, as PS2_TEST_AGAIN). Back in the front end after that race: the settings go, fixed steps off.
    std::vector<std::string> onlineKeys;
    void disarmOnline()
    {
        for (const auto &k : onlineKeys) rr_net::setEnv(k, ""); onlineKeys.clear();
        std::destroy_at(&net); std::construct_at(&net); fixedOn = 0; onlineArmed = false; rr_net::pingMs = -1; rr_net::cutLeft = 0; rr_net::silentMs = 0; rr_net::relayed = false;
        RUNTIME_LOG("[online] the race is over: back to the menus without the net" << std::endl);
    }
    // 186AB0 opens car 22+i for each egg bit i of the race (0x1F21C0 +0x20) not yet open. Online the bits come from the cars opened
    // for the race's set-up (onlineUnlock), not from eggs: an online race opens no car (17 Dec: it opened all 14 egg cars of a save).
    PS2Runtime::RecompiledFunction eggOpen = nullptr;
    void onEggOpen(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (rr_touch::online.load() || onlineArmed || unlockedNow) { std::fprintf(stderr, "[online] no egg cars from an online race%c", 10); SET_GPR_U32(ctx, 2, 0); ctx->pc = getRegU32(ctx, 31); return; }
        eggOpen(ram, ctx, runtime);
    }
    void armOnline(PS2Runtime &runtime, const std::string &config)
    {
        if (onlineArmed) disarmOnline();
        size_t at = 0;
        while (at < config.size())
        {
            const size_t end = std::min(config.find('\n', at), config.size()); std::string row = config.substr(at, end - at); at = end + 1; while (!row.empty() && (row.back() == '\r' || row.back() == ' ')) row.pop_back();
            if (const size_t e = row.find('='); e != std::string::npos && e > 0) { rr_net::setEnv(row.substr(0, e), row.substr(e + 1)); onlineKeys.push_back(row.substr(0, e)); }
        }
        std::destroy_at(&net); std::construct_at(&net); fixedOn = std::getenv("PS2_FIXED_STEP") ? 1 : 0; onlineArmed = true;
        const auto hook = [&](uint32_t at, PS2Runtime::RecompiledFunction &original, PS2Runtime::RecompiledFunction mine) {
            if (!runtime.hasFunction(at) || runtime.lookupFunction(at) == mine) return;
            original = runtime.lookupFunction(at); runtime.replaceFunction(at, mine);
        };
        if (fixedSteps()) { hook(0x127e70, diceLogic, onDiceLogic); hook(0x127ed0, diceEffect, onDiceEffect); hook(0x16c2c0, sweepDead, onSweepDead); }
        hook(0x178140, aiThinkA, onAiThink<&aiThinkA>); hook(0x178c90, aiThinkB, onAiThink<&aiThinkB>); hook(0x1760b0, catchUp, onCatchUp);
        hook(0x180a60, giveOwn, onGive); hook(0x17f790, pupPowerOwn, onPupPowerUps); hook(0x17fdb0, skillStartOwn, onSkillStart);
        applyUpgrades(runtime); applyDirectRace(runtime, true);
        RUNTIME_LOG("[online] armed from the menus: " << onlineKeys.size() << " settings, fixed steps " << fixedSteps() << std::endl);
    }
    // The room's picks on the game's own screens (rr_net::pick): from the menus 100 and 200 the first item is taken (fe+8 = 0, X)
    // to the cars (1200); there the way back (200) is taken back, and for another player the way on (1300): that is its pick,
    // the screen stays. The host goes on to the tracks (1300); its race (next 0) is the pick, the records (1400) are taken back.
    // Taken back = the next screen FFFF (tested PS2_TEST_FEHOLD); the picks: driver 22889A, class 22889C, track 2288B0*2+B1.
    void nativePick(uint8_t *ram, uint32_t fe)
    {
        auto &p = rr_net::pick; const int want = p.want.load();
        static int cycles = 0, squareFor = 0; ++cycles;
        if (!want)
        {
            if (p.stage.load()) { p.stage = 0; rr_touch::testButtons = 0; rr_touch::padBlock = 0; rr_touch::padInject = 0; squareFor = 0; if (!onlineArmed) onlineRelock(ram); }
            // out of the room (left, or it is gone) while on the game's car or track screen: back out to the menus with Triangle
            if (p.leave.load())
            {
                uint16_t m = 0; std::memcpy(&m, ram + fe, 2); static int beat = 0;
                if ((m == 1200 || m == 1300 || m == 1400 || m == 200) && !onlineArmed) rr_touch::testButtons = ++beat % 30 < 4 ? 0x10 : 0;
                else { p.leave = 0; beat = 0; rr_touch::testButtons = 0; std::fprintf(stderr, "[online] out of the room: the game is back on screen %u%c", m, 10); }
            }
            return;
        }
        p.leave = 0;
        onlineUnlock(ram);
        uint16_t m, nx; std::memcpy(&m, ram + fe, 2); std::memcpy(&nx, ram + fe + 4, 2); const uint16_t none = 0xffff;
        const auto held = [&](bool withTrack)
        {
            std::memcpy(ram + fe + 4, &none, 2);
            p.car = ram[0x22889a] % 36 + 36 * std::min<int>(ram[0x22889c], 2); if (withTrack) p.track = ram[0x2288b0] * 2 + ram[0x2288b1];
            p.stage = 4; ++p.serial;
            std::fprintf(stderr, "[online] picked on screen %u: car %d (driver %u class %u) track %d%c", m, p.car.load(), ram[0x22889a], ram[0x22889c], p.track.load(), 10);
        };
        rr_touch::padInject = 0; rr_touch::padBlock = 0;
        if ((m == 100 || m == 200) && p.stage.load() < 2)
        {
            p.stage = 1;
            if (nx == none && cycles % 45 < 6) { ram[fe + 8] = 0; ram[fe + 9] = 0; rr_touch::padInject = 0x40; } // X on the first item
        }
        else if (m == 1200)
        {
            if (nx == 200) std::memcpy(ram + fe + 4, &none, 2);
            else if (nx == 1300 && want == 2) held(false);
            else if (p.stage.load() < 2) p.stage = 2;
        }
        else if (m == 1300)
        {
            // X here starts the game's own race at once (next 0 comes too late to take back: tested 17 Dec), so X and Square are
            // kept from the game; the player's X is answered with a Square of ours: the records screen (1400) writes the track
            // (2288B0/B1), and that way is taken back: the pick.
            rr_touch::padBlock = 0x40 | 0x80;
            if (p.stage.load() < 3) { p.stage = 3; rr_touch::padBlocked = 0; squareFor = 0; } // the X that came here is not a pick
            if (rr_touch::padBlocked.exchange(0) & 0x40) squareFor = 6;
            if (squareFor > 0) { --squareFor; rr_touch::padInject = 0x80; }
            if (nx == 1400) { held(true); squareFor = 0; }
            else if (nx == 0) held(true); // should not come: X is kept back
        }
    }
    void onFrontCycle(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // PS2_TEST_FADE (a test): the front end's own fade: 1F29F4 -1 going dark, 1 coming back, 0 none; 1F29F0 counts 0-256 by 1F22B4 a frame
        if (static const bool t = std::getenv("PS2_TEST_FADE") != nullptr; t && ctx->pc == 0x183c10)
        {
            static int16_t was = 0; static auto at = std::chrono::steady_clock::now(); static int frames = 0; int16_t way; std::memcpy(&way, ram + 0x1f29f4, 2); ++frames;
            if (way != was) { const auto now = std::chrono::steady_clock::now(); std::fprintf(stderr, "[fade] %d after %d frames, %.0f ms, step %d, screen %d%c", was, frames, std::chrono::duration<double, std::milli>(now - at).count(), int(word(ram, 0x1f22b4)), int(word(ram, word(ram, 0x1f28fc)) & 0xffff), 10); was = way; at = now; frames = 0; }
        }
        if (static const bool t = std::getenv("PS2_TEST_UISOUND") != nullptr; t && ctx->pc == 0x183c10) if (static int n = 0; ++n % 60 == 0) { static constexpr int ids[] = {0x48, 0x5c, 0x46, 0x47}; rr_touch::menu.sound = ids[n / 60 % 4]; std::fprintf(stderr, "[ui] sound %x%c", ids[n / 60 % 4], 10); } // a test on the PC
        if (ctx->pc == 0x183c10) if (const int id = rr_touch::menu.sound.exchange(0)) guestRun(ram, ctx, runtime, 0x1ab7d0, uint32_t(id), 0xffffffffu, 0, 0); // a tap on one of our own pages: the game's own sound
        if (ctx->pc == 0x183c10)
        {
            // PS2_TEST_ONLINE_MENU=file (a test on the PC): after ~10 s of front-end cycles, that file's settings are asked for as the Online page would
            if (static const char *t = std::getenv("PS2_TEST_ONLINE_MENU"); t) if (static int cycles = 0; ++cycles == 600)
                if (std::FILE *f = std::fopen(t, "rb")) { char b[1024]; const size_t n = std::fread(b, 1, sizeof b, f); std::fclose(f); rr_net::requestOnline(std::string(b, n)); }
            // PS2_TEST_ROOM="host|join CODE CAR LOBBY [NAME]" (a test on the PC, which has no finger pages): ~10 s in, into the room;
            // the host starts the cars when someone is there, each picks CAR and is ready, and the room's race is asked for.
            if (static const char *t = std::getenv("PS2_TEST_ROOM"); t)
            {
                static int cycles = 0, car = 0, state = -9, phase = -9; static bool open = false, picked = false, raced = false; static char role[8], code[12], lobby[80], name[16] = "Tester";
                if (++cycles == 600 && std::sscanf(t, "%7s %11s %d %79s %15s", role, code, &car, lobby, name) >= 4)
                { open = true; if (std::getenv("PS2_TEST_LAN")) { rr_net::lanRoom = true; if (role[0] == 'h') std::fprintf(stderr, "[lan] serves: %d%c", rr_net::lanServe(rr_net::crc32(ram + 0x100000, 0xd0000), code), 10); } /* a LAN room: the host is the lobby */ rr_net::partyOpen(lobby, code, role[0] == 'h', rr_net::crc32(ram + 0x100000, 0xd0000), name, 1); if (const char *b = std::getenv("PS2_TEST_BOTS")) rr_net::partyBots(std::atoi(b)); if (const char *k = std::getenv("PS2_TEST_TOKEN")) rr_net::partyAuth(k); if (const char *l = std::getenv("PS2_TEST_ROOMLAPS")) rr_net::partyLaps(std::atoi(l)); }
                if (open)
                {
                    const rr_net::PartyView v = rr_net::party();
                    if (v.state != state || v.phase != phase) { state = v.state; phase = v.phase; std::fprintf(stderr, "[online] room %s: state %d phase %d, %zu here, %d s left%c", code, v.state, v.phase, v.members.size(), v.left, 10); }
                    static const size_t wanted = std::getenv("PS2_TEST_PLAYERS") ? size_t(std::atoi(std::getenv("PS2_TEST_PLAYERS"))) : 2; // the test waits for that many
                    if (v.state == 1 && v.phase == 0 && v.seat == 0 && v.members.size() >= wanted && cycles % 60 == 0 && !v.quick) rr_net::partyGo();
                    if (v.state == 1 && v.phase == 0 && v.quick && v.members.size() >= wanted && cycles % 120 == 0) rr_net::partyReady(true); // quickplay (code QUICK): ready
                    // the picks on the game's own screens (nativePick; PS2_TEST_FEKEYS presses there), else CAR at once
                    const bool native = std::getenv("PS2_TEST_FEKEYS") != nullptr || car < 0; static int sent = 0; // CAR -1: picked by hand
                    if (v.state == 1 && v.phase == 1 && native) { rr_net::pick.want = v.seat == 0 && !v.quick ? 1 : 2;
                        if (const int s = rr_net::pick.serial.load(); s != sent) { sent = s; rr_net::partyPick(rr_net::pick.car, true, v.seat == 0 ? rr_net::pick.track.load() : -1); } }
                    if (v.state == 1 && v.phase == 1 && !native && !picked && cycles % 180 == 0) { picked = true; rr_net::partyPick(car, true); }
                    if (v.phase != 2) raced = false;
                    if (v.phase == 0) picked = false;
                    if (v.state == 1 && v.phase == 2 && !raced && v.members.size() >= 2)
                    {
                        const std::string cfg = rr_net::raceConfig(v, lobby, name, ram); raced = true; // the room stays: after the race, BACK
                        std::fprintf(stderr, "[online] room %s: race%c%s", code, 10, cfg.c_str()); rr_net::requestOnline(cfg);
                    }
                }
            }
            if (const uint32_t fe = word(ram, 0x1f28fc) & 0x1ffffff; fe >= 0x100000 && fe < 0x1fff000)
            {
                uint16_t screen = 0, nx = 0; std::memcpy(&screen, ram + fe, 2); std::memcpy(&nx, ram + fe + 4, 2);
                if (rr_net::afterOnline.load() && screen != 0 && screen != 1974)
                {
                    if (nx != 0xffff && nx != 100 && nx != 0 && nx != 1974) { std::fprintf(stderr, "[online] after the race: screen %u would go to %u, the main menu instead%c", screen, nx, 10); const uint16_t m = 100; std::memcpy(ram + fe + 4, &m, 2); }
                    if (screen == 100) { rr_net::afterOnline = false; rr_net::partyBack(); rr_net::backToRoom = true; std::fprintf(stderr, "[online] back at the menus: to the room%c", 10); }
                }
                nativePick(ram, fe);
            }
            if (std::string c = rr_net::takeOnlineRequest(); !c.empty()) { onlineUnlock(ram); std::fprintf(stderr, "[online] the race begins; left from the picks: stage %d, kept back %x, pressed %x, silent %d ms%c", rr_net::pick.stage.load(), unsigned(rr_touch::padBlock), unsigned(rr_touch::padInject), rr_net::silentMs.load(), 10); rr_net::pick.want = 0; rr_net::pick.stage = 0; rr_touch::testButtons = 0; rr_touch::padBlock = 0; rr_touch::padInject = 0; rr_touch::padBlocked = 0; /* the track screen's hold on X and Square (nativePick) must not go into the race: the host drove backwards, 19 Dec */ armOnline(*runtime, c); }
            else if (onlineArmed && net.tried) disarmOnline();
        }
        // PS2_TEST_FELOG=dir (a test): each change of the front end's screen number (fe+0, and fe+4 the next) is printed with the
        // Single Race picks (track 2288B0/B1, player 1's controller/driver/class at 1F2171) and its picture saved as dir/feN_SCREEN.png.
        if (static const char *dir = std::getenv("PS2_TEST_FELOG"); dir && ctx->pc == 0x183c10)
            if (const uint32_t fe = word(ram, 0x1f28fc) & 0x1ffffff; fe >= 0x100000 && fe < 0x1fff000)
            {
                static int seen = -1, n = 0; uint16_t m, nx; std::memcpy(&m, ram + fe, 2); std::memcpy(&nx, ram + fe + 4, 2);
                static uint32_t picks = 0; const uint32_t p = ram[0x2288b0] | ram[0x2288b1] << 8 | ram[0x1f2172] << 16 | ram[0x1f2173] << 24;
                if (m != seen || p != picks)
                {
                    std::fprintf(stderr, "[fe] screen %u next %u | track %u/%u driver %u class %u ctrl %u | fe+462 %02x%02x%02x%02x%c", m, nx, ram[0x2288b0], ram[0x2288b1], ram[0x1f2172], ram[0x1f2173], ram[0x1f2171],
                                 ram[fe + 0x462], ram[fe + 0x463], ram[fe + 0x464], ram[fe + 0x465], 10);
                    rumbleShot((std::string(dir) + "/fe" + std::to_string(n++) + "_" + std::to_string(m) + ".png").c_str());
                    seen = m; picks = p;
                }
                // PS2_TEST_FEHOLD=1 (with FELOG): the car screen's way on (1200 -> 1300) and the track screen's race (1300 -> 0) are taken
                // back (next = FFFF) and the picks printed: can a screen be held so?
                if (static const bool hold = [] { const char *v = std::getenv("PS2_TEST_FEHOLD"); return v && *v; }(); hold && ((m == 1200 && nx == 1300) || (m == 1300 && nx == 0)))
                {
                    const uint16_t none = 0xffff; std::memcpy(ram + fe + 4, &none, 2);
                    std::fprintf(stderr, "[fe] held %u -> %u: driver %u class %u (22889A %u 22889C %u) track %u/%u carousel %u%c", m, nx, ram[0x1f2172], ram[0x1f2173], ram[0x22889a], ram[0x22889c], ram[0x2288b0], ram[0x2288b1], ram[fe + 0x8f4], 10);
                }
                // PS2_TEST_FEKEYS="SCREEN=K,K,..;SCREEN=..." (with FELOG): 1.5 s into a screen its keys are pressed one a second, once
                // per visit. Keys: X O T S U D L R ST L1 R1.
                if (static const char *script = std::getenv("PS2_TEST_FEKEYS"); script)
                {
                    static int on = -1, cycles = 0; static size_t next = 0; static std::vector<std::string> list;
                    if (m != on)
                    {
                        on = m; cycles = 0; next = 0; list.clear(); const std::string all(script), want = std::to_string(m) + "=";
                        for (size_t a = 0; a < all.size();) { size_t b = all.find(';', a); if (b == std::string::npos) b = all.size(); const std::string part = all.substr(a, b - a);
                            if (part.rfind(want, 0) == 0) { std::string k = part.substr(want.size()); for (size_t c = 0; c <= k.size();) { size_t d = k.find(',', c); if (d == std::string::npos) d = k.size(); if (d > c) list.push_back(k.substr(c, d - c)); c = d + 1; } }
                            a = b + 1; }
                    }
                    static bool mine = false; ++cycles; if (mine) { rr_touch::testButtons = 0; mine = false; }
                    if (next < list.size() && cycles >= 90 && (cycles - 90) % 60 < 8)
                    {
                        static const std::pair<const char *, uint16_t> names[] = {{"X", 0x40}, {"O", 0x20}, {"T", 0x10}, {"S", 0x80}, {"U", 0x1000}, {"D", 0x4000}, {"L", 0x8000}, {"R", 0x2000}, {"ST", 0x0800}, {"L1", 0x04}, {"R1", 0x08}};
                        for (const auto &[n, bit] : names) if (list[next] == n) { rr_touch::testButtons = bit; mine = true; }
                        if (list[next][0] == '@' && (cycles - 90) % 60 == 7) { const uint16_t to = uint16_t(std::atoi(list[next].c_str() + 1)); std::memcpy(ram + fe + 4, &to, 2); } // @N: the next screen is N
                        if (list[next][0] == '#' && (cycles - 90) % 60 == 7) { if (std::FILE *f = std::fopen((std::string(dir) + "/fe_" + list[next].substr(1) + ".bin").c_str(), "wb")) { std::fwrite(ram + fe, 1, 0x1040, f); std::fwrite(ram + 0x228700, 1, 0x200, f); std::fclose(f); } } // #NAME: the fe block and 228700.. saved
                        if ((cycles - 90) % 60 == 7) { std::fprintf(stderr, "[fe] pressed %s on %u (fe+8f4.. %02x %02x %02x, 1F2171 %02x%02x%02x)%c", list[next].c_str(), m, ram[fe + 0x8f4], ram[fe + 0x8f6], ram[fe + 0x8f9], ram[0x1f2171], ram[0x1f2172], ram[0x1f2173], 10);
                            static int shot = 0; rumbleShot((std::string(dir) + "/p" + std::to_string(shot++) + "_" + list[next] + ".png").c_str()); ++next; }
                    }
                }
            }
        if (ctx->pc == 0x183c10) { rr_touch::menu.frontTime = rr_touch::now(); save::tick(ram, ctx, runtime);
            // PS2_TEST_UNLOCK=N (a test): ~6 s in the main menu, then the "new car" screen (1800), N=2: and one for a class after it; every
            // change of the screen number is printed.
            static const int unlock = [] { const char *v = std::getenv("PS2_TEST_UNLOCK"); return v && *v ? std::atoi(v) : 0; }();
            if (const uint32_t fe = word(ram, 0x1f28fc); unlock && fe >= 0x100000 && fe < 0x1fff000)
            {
                static int left = -1, waited = 0; static uint32_t was = 0; const uint32_t ids = word(ram, fe);
                const int id = int16_t(ids & 0xffff);
                if (id == 100 && left < 0 && ++waited > 360 && !(word(ram, 0x1f29f4) & 0xffff)) // no change of screen going on (gp+1304)
                {
                    left = 0; put(ram, fe + 0xaac, 3); // a car
                    for (uint32_t f : {0xab0u, 0xab4u, 0xab8u, 0xabcu}) put(ram, fe + f, 0xffffffffu);
                    put(ram, fe + 0xabc, unlock > 1 ? 1 : 0xffffffffu); put(ram, fe + 0xac0, 0); // and a class
                    put(ram, fe + 4, (word(ram, fe + 4) & 0xffff0000u) | 1800);
                    put(ram, 0x1f29f4, word(ram, 0x1f29f4) | 0xffff); put(ram, 0x1f29f0, 0); // as 184388 does
                }
                const uint32_t now = (ids & 0xffff) | (word(ram, fe + 4) & 0xffff) << 16;
                if (now != was) { was = now; std::fprintf(stderr, "[unlock] %u id %d before %d next %d, 918 %u, in/out %u/%u%c", rr_touch::now(), id, int(int16_t(ids >> 16)), int(int16_t(now >> 16)), ram[(fe + 0x918) & 0x1ffffff], ram[(fe + 6) & 0x1ffffff], ram[(fe + 7) & 0x1ffffff], 10); }
            }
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
            // an online race over: who won, as seen here, to the lobby (two that agree: a trophy, server/lobby quickplay); a broken race says nothing
            if (rr_net::afterOnline.load() && rr_net::resultDue.exchange(false) && !rr_net::raceBroken.load())
                if (const uint32_t first = word(ram, 0x1f2280) & 0x1ffffff; first >= 0x100000 && first < 0x1fff000)
                {
                    std::string who; { const std::lock_guard<std::mutex> g(rr_net::raceNamesMutex); who = rr_net::raceNames[ram[first + 0x137] & 7]; if (rr_net::raceAway >> (ram[first + 0x137] & 7) & 1) who.clear(); } // away: the computer won
                    rr_net::partyWon(who.empty() ? "-" : who); std::fprintf(stderr, "[online] the winner: %s%c", who.empty() ? "a computer car" : who.c_str(), 10);
                }
            // PS2_TEST_AGAIN=1 (a test, with PS2_RUMBLE_DEV_FINISH): the results choose Restart Race by themselves (=3: Show Replay, with PS2_TEST_REPLAY).
            static const bool again = std::getenv("PS2_TEST_AGAIN") != nullptr; static int shown = 0; static uint32_t races = 0;
            static const bool roomTest = std::getenv("PS2_TEST_ROOM") != nullptr;
            const bool press = (again || (roomTest && rr_net::afterOnline.load())) && ++shown % 200 == 0; static const uint32_t way = [] { const char *v = std::getenv("PS2_TEST_AGAIN"); return v && *v == '2' ? 2u : v && *v == '3' ? 1u : 0u; }(); if (press) std::fprintf(stderr, "[again] race %u%c", ++races + 1, 10);
            if (const uint32_t r = press ? 1u | (roomTest ? 2u : way) << 16 : takeRequest(5))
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
#if !defined(__ANDROID__)
        if (std::getenv("PS2_TEST_HOOKS")) // PC tests: the Android hooks too, to compare a run with a phone
#endif
    {
        const auto hook = [&](uint32_t at, PS2Runtime::RecompiledFunction &original, PS2Runtime::RecompiledFunction mine) {
            if (!runtime.hasFunction(at) || runtime.lookupFunction(at) == mine) return;
            original = runtime.lookupFunction(at); runtime.replaceFunction(at, mine);
        };
        hook(0x12b3a0, lang::Draw::own, lang::Draw::run); hook(0x12b890, lang::Width::own, lang::Width::run); hook(0x12b8b0, lang::Lines::own, lang::Lines::run);
        hook(0x129ee0, lang::Pictures::own, lang::Pictures::run); hook(0x1a75a0, lang::fetch, lang::onFetch); hook(0x1676c0, lang::card, lang::onCard);
        hook(0x167c20, cardScreen, onCardScreen); hook(0x12c1b0, viewLayer, onViewLayer);
        hook(0x183c10, frontCycle, onFrontCycle); hook(0x19d4d0, rowHelp, onRowHelp); hook(0x1b2fa0, results, onResults); hook(0x1a27a0, padHints, onPadHints);
        hook(0x19f880, touchList, onTouchList); hook(0x19be70, touchValue, onTouchValue);
        hook(0x15c1e0, cameraUpdate, onCameraUpdate); hook(0x154750, cameraDerive, onCameraDerive);
        hook(0x1bb8f0, sunGlare, onSunGlare); hook(0x17f500, powerUp, onPowerUp); hook(0x186ab0, eggOpen, onEggOpen);
        hook(0x166480, frame, onFrame); hook(0x1b3210, pauseBox, onPauseBox); hook(0x173d30, stepStart, onStepStart); hook(0x166110, raceUpdate, onRaceUpdate);
        if (fixedSteps()) { hook(0x127e70, diceLogic, onDiceLogic); hook(0x127ed0, diceEffect, onDiceEffect); hook(0x16c2c0, sweepDead, onSweepDead); }
        if (std::getenv("PS2_TEST_SENSE")) { hook(0x1ab5f0, soundA, onSoundA); hook(0x1ad500, soundB, onSoundB); }
        if (std::getenv("PS2_TEST_PUPPET") || std::getenv("PS2_TEST_PUPPET_RECORD") || std::getenv("PS2_NET_PORT")) { hook(0x178140, aiThinkA, onAiThink<&aiThinkA>); hook(0x178c90, aiThinkB, onAiThink<&aiThinkB>); }
        if (std::getenv("PS2_NET_PORT")) hook(0x1760b0, catchUp, onCatchUp);
        if (std::getenv("PS2_TEST_NET_RNG")) hook(0x127e70, rngOwn, onRng);
        if (std::getenv("PS2_TEST_NET_RNG") || std::getenv("PS2_NET_PORT")) hook(0x180a60, giveOwn, onGive);
        if (std::getenv("PS2_NET_PORT")) { hook(0x17f790, pupPowerOwn, onPupPowerUps); hook(0x17fdb0, skillStartOwn, onSkillStart); }
        if (std::getenv("PS2_TEST_NET_WATCH")) [&]<int... I>(std::integer_sequence<int, I...>) { (hook(watched[I], watchOwn[I], onWatch<I>), ...); }(std::make_integer_sequence<int, int(std::size(watched))>{}); // rumble_puppet.inl
        [&]<int... I>(std::integer_sequence<int, I...>) { (hook(skips[I].at, skips[I].own, onSkip<I>), ...); }(std::make_integer_sequence<int, int(std::size(skips))>{});
        hook(0x1cfc50, skidDrop, onSkidDrop); hook(0x131150, makePuffs, onMakePuffs); hook(0x1624a0, gridGather, onGridGather); hook(0x1ceb00, gridShift, onGridShift); hook(0x1cec10, drawObject, onDrawObject); hook(0x1201f0, allocTable, onAllocTable); hook(0x1a2240, touchPopup, onTouchPopup); hook(0x1b3cd0, touchPause, onTouchPause);
        return;
    }
#if !defined(__ANDROID__)
        // PC: only the frame step hook, and only for the PS2_TEST_STEP / PS2_TEST_DUMP comparisons with a phone.
        if ((std::getenv("PS2_TEST_STEP") || std::getenv("PS2_TEST_DUMP") || std::getenv("PS2_TEST_REPLAY")) && runtime.hasFunction(0x173d30) && runtime.lookupFunction(0x173d30) != onStepStart)
        { stepStart = runtime.lookupFunction(0x173d30); runtime.replaceFunction(0x173d30, onStepStart); }
        if (runtime.hasFunction(0x166110) && runtime.lookupFunction(0x166110) != onRaceUpdate) { raceUpdate = runtime.lookupFunction(0x166110); runtime.replaceFunction(0x166110, onRaceUpdate); } // as on the phone
#endif
    }
