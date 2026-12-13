    // local: the language of the game's texts. Included by rumble_dev.cpp before rumble_touch.inl.
    // 12B3A0(x, y, text) draws, 12B890(text) measures, 12B8B0(text) counts lines, 129EE0(.., .., text) finds its button pictures:
    // all get the other language's text in place of the game's own, so a switch shows at once. Texts the game joins together first
    // are exchanged where it fetches them: its pointer tables, and 1A75A0(id) for the front end.
    namespace lang
    {
        constexpr uint32_t kFrom = 0xc0000, kEnd = 0xd0000; // kernel memory on a PS2, unused here
        uint32_t next = kFrom;
        std::unordered_map<std::string_view, uint32_t> placed;
        std::unordered_map<uint32_t, uint32_t> origin;
        uint32_t swap(uint8_t *ram, uint32_t p)
        {
            if (p >= kFrom && p < kEnd)
            {
                if (rr_lang::indonesian()) return p;
                const auto it = origin.find(p);
                return it == origin.end() ? p : it->second;
            }
            if (!rr_lang::indonesian() || p < 0x100000 || p >= 0x1ffff00) return p;
            const char *own = reinterpret_cast<const char *>(ram + p); const size_t size = strnlen(own, 256);
            if (size < 2 || size > 255) return p;
            const char *t = rr_lang::find({own, size});
            if (!t) return p;
            auto &at = placed[t];
            if (!at)
            {
                const uint32_t bytes = uint32_t(std::strlen(t) + 16) & ~15u;
                if (next + bytes > kEnd) return p;
                std::memcpy(ram + next, t, std::strlen(t) + 1);
                at = next; next += bytes;
            }
            origin[at] = p;
            return at;
        }
        void tables(uint8_t *ram)
        {
            static constexpr uint32_t spans[][2] = {{0x1eb080, 0x1eb0a4}, {0x1f2058, 0x1f207c}, {0x1ece20, 0x1ecf90}, {0x1edb30, 0x1edb40}};
            for (const auto &s : spans)
                for (uint32_t a = s[0]; a < s[1]; a += 4)
                    if (const uint32_t p = word(ram, a), q = swap(ram, p); q != p) put(ram, a, q);
            // The results' question is joined straight from the program's own text: 16 bytes each, written over. The game puts colours at fixed places, so two and three letters.
            static constexpr char ask[2][2][16] = {{": **NO*/YES ?", ": NO/**YES* ?"}, {": **GA*/IYA ?", ": GA/**IYA* ?"}};
            if (ram[0x1e93b0] == ':') std::memcpy(ram + 0x1e93b0, ask[rr_lang::indonesian()], 32);
        }
        void check(uint8_t *ram)
        {
            static int had = -1; static uint32_t n = 0;
            if (const int now = rr_lang::indonesian(); now != had || (++n & 63) == 0) { had = now; tables(ram); }
        }
        template <uint32_t At, int Reg> struct Text
        {
            static inline PS2Runtime::RecompiledFunction own;
            static void run(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
            {
                if (ctx->pc == At)
                {
                    check(ram);
                    if (const uint32_t p = getRegU32(ctx, Reg), q = swap(ram, p); q != p) ctx->r[Reg] = _mm_set_epi64x(0, q);
                }
                own(ram, ctx, runtime);
            }
        };
        using Draw = Text<0x12b3a0, 4>; using Width = Text<0x12b890, 4>; using Lines = Text<0x12b8b0, 4>; using Pictures = Text<0x129ee0, 6>;
        PS2Runtime::RecompiledFunction fetch, card;
        void onFetch(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const bool start = ctx->pc == 0x1a75a0; const uint32_t id = getRegU32(ctx, 4), back = getRegU32(ctx, 31);
            { const EeScheduler::Whole whole(runtime->eeScheduler()); fetch(ram, ctx, runtime); }
            static constexpr uint32_t joined[] = {2103, 2105, 2106, 2507, 2608, 2609, 2610, 2611, 2612, 4002, 4003};
            if (start && ctx->pc == back && std::find(std::begin(joined), std::end(joined), id) != std::end(joined))
                ctx->r[2] = _mm_set_epi64x(0, swap(ram, getRegU32(ctx, 2)));
        }
        void onCard(uint8_t *ram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (ctx->pc == 0x1676c0) tables(ram);
            card(ram, ctx, runtime);
        }
    }
