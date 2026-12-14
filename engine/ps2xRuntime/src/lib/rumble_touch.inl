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
    void onStepStart(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static const uint32_t cap = [] { const char *v = std::getenv("PS2_STEP_CAP"); const int n = v ? std::atoi(v) : 60; return uint32_t(std::clamp(n, 40, 120)); }();
        static auto last = std::chrono::steady_clock::now();
        const auto now = std::chrono::steady_clock::now(); const double real = std::chrono::duration<double>(now - last).count(); last = now;
        static double owed = 0; // real time not yet given to the race, in 1/1200 s; jitter both ways evens out
        if (const uint32_t guest = word(ram, 0x1f22b4); ctx->pc == 0x173d30 && cap > 40 && rr_hud::racing && real < 0.25 && guest >= 10 && guest <= cap)
        {
            owed = std::clamp(owed + real * 1200 - guest, -40.0, 120.0);
            if (const uint32_t more = uint32_t(std::min(owed, double(cap - guest))); owed > 4 && more) { put(ram, 0x1f22b4, guest + more); owed -= more; }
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
                        std::fprintf(stderr, "[finish] racer %u (%s, driver %d) time %.2f s, clock %.2f s, difficulty %d laps %d%c", i, ram[0x1f2170 + i * 8 + 1] ? "AI" : "player",
                            ram[0x1f2170 + i * 8 + 2], word(ram, r + 0x10c) / 1200.0, word(ram, 0x1f22b8) / 1200.0, ram[0x228875], ram[0x228892], 10);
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
    void onRaceUpdate(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == 0x166110) replayTest(ram);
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
            { const EeScheduler::Whole whole(runtime->eeScheduler()); powerUp(ram, ctx, runtime); }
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
                const float inverse = word(ram, 0x1f28fc) ? rr_touch::hud.load() : word(ram, 0x1f21d0) <= 2 ? rr_touch::wide.load() : 1.0f;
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
    void onFrontCycle(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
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
            // PS2_TEST_AGAIN=1 (a test, with PS2_RUMBLE_DEV_FINISH): the results choose Restart Race by themselves (=3: Show Replay, with PS2_TEST_REPLAY).
            static const bool again = std::getenv("PS2_TEST_AGAIN") != nullptr; static int shown = 0; static uint32_t races = 0;
            const bool press = again && ++shown % 200 == 0; static const uint32_t way = [] { const char *v = std::getenv("PS2_TEST_AGAIN"); return v && *v == '2' ? 2u : v && *v == '3' ? 1u : 0u; }(); if (press) std::fprintf(stderr, "[again] race %u%c", ++races + 1, 10);
            if (const uint32_t r = press ? 1u | way << 16 : takeRequest(5))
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
        hook(0x1bb8f0, sunGlare, onSunGlare); hook(0x17f500, powerUp, onPowerUp);
        hook(0x166480, frame, onFrame); hook(0x1b3210, pauseBox, onPauseBox); hook(0x173d30, stepStart, onStepStart); hook(0x166110, raceUpdate, onRaceUpdate);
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
