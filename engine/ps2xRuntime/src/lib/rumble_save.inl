    // local: progress in and out of the game, and its password codes. Included by rumble_touch.inl; runs on the guest thread, in the menus.
    namespace save
    {
        // 1A4F50: the menu texts 2110 (everything), 2120.. (championships), 2140.. (cars).
        const char *const kCups[] = {"DTLEFATLU", "KOZIEC1PU", "KZOIEC2PI", "OORKIEPUC", "P1PROC1PU", "Q2PROC2YT", "P3PROC3LM", "AEPPROPUC", "ILETEC1MB", "ILCTEC2VB", "ILQTEC3PU", "LEAITEPUC", "YEAMPLOWW", "ZEAGTLUKE"};
        const char *const kCars[] = {"EHTBANREG", "REVSTRKAE", "CSSAKKSOI", "OMENLENOM", "EETMANEET", "SUMCLERAC", "ITSBERSUI", "OMENDENOM", "MNAININAV", "GOHENAROT", "PRULEHEZA", "NOGDRANOG",
            "AMENDREKA", "EAMLSTMOR", "TACACLMSI", "SETCARTOG", "LEODIAOLB", "ORLADKLLI", "LLOYROREG", "ECIMALECI", "PUSERBDRI", "ULBEDELIV", "TLACOBTLA", "PTOATRTOI", "HGIROLREL", "AMHBRAAMH",
            "UBTCKSTOH", "OPSRTISUC", "BSUIGASUM", "VTYANIYTT", "KCEROCTEK", "THTORHROT", "ABOGOBOGA", "CDAAPTNIA", "NALDSHHSD", "1AREXT1AR"};
        // 0 and O, 1 and I look alike on the keyboard and in the lists players copy from (#597: KCER0CTEK): either is taken.
        std::string plain(std::string t) { for (char &c : t) c = c == '0' ? 'O' : c == '1' ? 'I' : c; return t; }
        int code(uint8_t *ram, const std::string &typed)
        {
            const std::string t = plain(typed);
            uint8_t *cars = ram + 0x228742, *tracks = cars + 108, *cups = tracks + 16;
            if (t == "APMSSWDRO") // 186FC0
            {
                std::memset(cars, 1, 108 + 16); for (int i = 0; i < 13; ++i) cups[i * 14] = 1;
                ram[0x228723] = 1; return 2;
            }
            for (int n = 0; n < int(std::size(kCups)); ++n) // 1870C0: everything up to this championship
                if (t == plain(kCups[n]))
                {
                    int classes = 0;
                    for (int i = 0; i <= n; ++i)
                    {
                        if (i < 13) cups[i * 14] = 1;
                        if (i > 11) ram[0x228723] = 1;
                        const uint32_t row = 0x1eba18 + i * 32;
                        if (const uint32_t track = word(ram, row + 8) * 2 + word(ram, row + 12) - 1; track < 16) tracks[track] = 1;
                        if (!i) continue;
                        for (int k = 0; k < 3; ++k)
                        {
                            int16_t car; std::memcpy(&car, ram + 0x1ebbe0 + (i * 3 + k - 3) * 2, 2);
                            if (car >= 0 && car < 36) cars[car * 3] = 1;
                        }
                        if (word(ram, row)) classes = int(word(ram, row + 4)) + 1;
                    }
                    for (int c = 1; c <= std::min(classes, 2); ++c) for (int i = 0; i < 36; ++i) if (cars[i * 3] == 1) cars[i * 3 + c] = 1;
                    return 100 + n;
                }
            for (int n = 0; n < int(std::size(kCars)); ++n)
                if (t == plain(kCars[n])) { cars[n * 3] = 1; for (int c = 1; c < 3; ++c) if (cars[c] == 1) cars[n * 3 + c] = 1; return 200 + n; }
            return 1;
        }
        void tick(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
        {
            static uint32_t count = 0;
            if (!rr_save::boot) return;
            std::vector<uint8_t> load; std::string cheat;
            {
                std::lock_guard lock(rr_save::mutex); if (rr_save::blank.empty()) rr_save::blank = rr_save::pack(ram); load.swap(rr_save::load); cheat.swap(rr_save::cheat);
            }
            if (rr_save::good(load))
            {
                rr_save::unpack(ram, load);
                if (const uint32_t race = word(ram, 0x1f21c0); race >= 0x100000 && race < 0x1fff000) put(ram, race + 0x20, 0);
                static constexpr struct { uint32_t set, from; } sounds[] = {{0x1ac4c0, 0}, {0x1ac620, 1}, {0x1ac510, 2}, {0x1ac5c0, 3}, {0x1ac3c0, 5}};
                for (const auto &s : sounds)
                {
                    const R5900Context saved = *ctx;
                    ctx->pc = s.set; ctx->r[4] = _mm_set_epi64x(0, load[0x1900 + s.from]); ctx->r[31] = _mm_set_epi64x(0, 0x183c10);
                    runtime->lookupFunction(s.set)(ram, ctx, runtime);
                    *ctx = saved;
                }
            }
            if (!cheat.empty()) rr_save::cheatResult = code(ram, cheat);
            if (count++ % 30 == 0 || !cheat.empty() || !load.empty())
            {
                auto now = rr_save::pack(ram);
                std::lock_guard lock(rr_save::mutex);
                if (now != rr_save::state) { rr_save::state = std::move(now); ++rr_save::version; }
            }
        }
    }
    PS2Runtime::RecompiledFunction cardScreen; // 167C20: "checking for a memory card" before the menus, now the port's opening screen; 0 = go on
    void onCardScreen(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (ctx->pc == 0x167c20)
        {
            static const bool dev = std::getenv("PS2_RUMBLE_DEV_RACE");
            if (rr_touch::introGo || !rr_save::boot || dev) { ctx->r[2] = _mm_setzero_si128(); ctx->pc = getRegU32(ctx, 31); return; }
            const uint32_t gp = getRegU32(ctx, 28);
            put(ram, gp + 0x990, 0); put(ram, gp + 0xbc8, 0); // no words, no card
            if (const uint32_t fe = word(ram, gp + 0x120c); fe >= 0x100000 && fe < 0x1fff000) put(ram, fe + 0xcc, 0);
            rr_touch::introTime = rr_touch::now();
        }
        cardScreen(ram, ctx, runtime);
    }
